#!/usr/bin/env python3
"""The code generators write their outputs in binary mode, so the generated tree has the same bytes on every host.

On Windows, a file opened with "w" is in text mode: every "\\n" is written as "\\r\\n". The generated C, the
dispatch table, the code map and the other outputs then differ from a macOS or Linux build of the same ROM.

No game ROM is needed: the fixture is a hand-encoded 1 KiB image. The test runs GenesisRecomp (with
--dump-functions and GENESIS_CYCLE_DIAG), M68kModuleRecomp and, when given, GenesisZ80Recomp, then checks:

  * no output file contains a CR byte (this is the check that fails on Windows when an output is opened "w");
  * on macOS and Linux, where "w" and "wb" write the same bytes, a small fopen interposer records the mode of
    every open, and every output file must have been opened with a mode that contains "b".

Run:
  python3 tests/tools/test_binary_outputs.py --recompiler build/GenesisRecomp --cc cc \\
      [--module-recompiler build/M68kModuleRecomp] [--z80-recompiler build-z80/GenesisZ80Recomp]
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

CONFIG = """[game]
output_prefix = "bin"
[ram_layout]
game_mode = 0
vint_runcount = 0
vint_routine = 0
plc_pending = 0
initial_ssp = 0xFFFE00
vbla_stack = 0
intr_stack = 0
player_object = 0
level_modes = []
"""

# Records "<mode>\t<path>" for every fopen to the file named by OPEN_MODE_LOG. It writes with open/write, so
# its own logging never goes through fopen.
INTERPOSER = r'''
#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__linux__)
#include <dlfcn.h>
#endif

static void record(const char *path, const char *mode)
{
    const char *log = getenv("OPEN_MODE_LOG");
    if (!log || !path || !mode) return;
    int fd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    char line[4096];
    int n = snprintf(line, sizeof line, "%s\t%s\n", mode, path);
    if (n > 0 && (size_t)n < sizeof line && write(fd, line, (size_t)n) != n) { /* best effort */ }
    close(fd);
}

#if defined(__APPLE__)
static FILE *recording_fopen(const char *path, const char *mode)
{
    record(path, mode);
    return fopen(path, mode);   /* not interposed inside this image */
}
__attribute__((used)) static const struct { const void *replacement, *original; } interposers[]
    __attribute__((section("__DATA,__interpose"))) = { { (const void *)recording_fopen, (const void *)fopen } };
#else
typedef FILE *(*fopen_fn)(const char *, const char *);
FILE *fopen(const char *path, const char *mode)
{
    static fopen_fn real;
    if (!real) real = (fopen_fn)dlsym(RTLD_NEXT, "fopen");
    record(path, mode);
    return real(path, mode);
}
FILE *fopen64(const char *path, const char *mode)
{
    static fopen_fn real;
    if (!real) real = (fopen_fn)dlsym(RTLD_NEXT, "fopen64");
    record(path, mode);
    return real(path, mode);
}
#endif
'''


def build_rom() -> bytes:
    rom = bytearray(b"\x00" * 0x400)
    rom[0:8] = bytes.fromhex("00fffe00 00000200")
    rom[0x100:0x200] = b" " * 256
    rom[0x100:0x104] = b"SEGA"
    code = {
        # entry: moveq #1,d0 / bsr.w $210 / addq.l #1,d0 / rts
        0x200: "7001 6100000c 5280 4e75",
        # $210: jmp 2(pc,d0.w) / rts (a PC-indexed JMP with no table, for the unresolved-jump-table log)
        0x210: "4efb0002 4e75",
    }
    for addr, hexcode in code.items():
        b = bytes.fromhex(hexcode.replace(" ", ""))
        rom[addr:addr + len(b)] = b
    return bytes(rom)


def run(cmd, cwd, env=None):
    p = subprocess.run([str(x) for x in cmd], cwd=cwd, env=env, capture_output=True, text=True, errors="replace")
    if p.returncode:
        raise RuntimeError(f"{cmd[0]} failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
    return p


def interposer_env(cc: Path, td: Path):
    """Build the fopen recorder; return (environment, log path), or None where it cannot apply."""
    if sys.platform == "darwin":
        lib, flags, var = td / "openmode.dylib", ["-dynamiclib"], "DYLD_INSERT_LIBRARIES"
    elif sys.platform.startswith("linux"):
        lib, flags, var = td / "openmode.so", ["-shared", "-fPIC"], "LD_PRELOAD"
    else:
        return None
    (td / "openmode.c").write_text(INTERPOSER)
    run([cc, *flags, "-O1", "-o", lib, td / "openmode.c", *([] if sys.platform == "darwin" else ["-ldl"])], td)
    log = td / "open-modes.tsv"
    env = dict(os.environ)
    env[var] = str(lib)
    env["OPEN_MODE_LOG"] = str(log)
    return env, log


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path, required=True)
    ap.add_argument("--cc", type=Path, default=Path("cc"))
    ap.add_argument("--module-recompiler", type=Path)
    ap.add_argument("--z80-recompiler", type=Path)
    args = ap.parse_args()
    module_exe = args.module_recompiler or args.recompiler.resolve().with_name(
        "M68kModuleRecomp" + (".exe" if os.name == "nt" else ""))

    with tempfile.TemporaryDirectory(prefix="genesis-binary-outputs-") as temp:
        td = Path(temp)
        (td / "game.toml").write_text(CONFIG)
        rom = build_rom()
        (td / "test.bin").write_bytes(rom)
        recorder = None if os.name == "nt" else interposer_env(args.cc, td)
        env = dict(recorder[0]) if recorder else dict(os.environ)
        env["GENESIS_CYCLE_DIAG"] = str(td / "diag" / "cycles.csv")
        (td / "diag").mkdir()

        outputs = []   # (tool, directory or file)
        run([args.recompiler.resolve(), "test.bin", "--game", "game.toml", "--output-dir", "generated",
             "--dump-functions", td / "diag" / "functions.txt"], td, env)
        outputs += [("GenesisRecomp", td / "generated"), ("GenesisRecomp", td / "diag")]

        env.pop("GENESIS_CYCLE_DIAG")
        if module_exe.is_file():
            (td / "module.bin").write_bytes(rom[0x200:0x220])
            (td / "entries.txt").write_text("0x200\n")
            (td / "module").mkdir()
            run([module_exe.resolve(), "module.bin", "0x200", "entries.txt", "module", "mod", "mod_"], td, env)
            outputs.append(("M68kModuleRecomp", td / "module"))
        else:
            print(f"SKIP M68kModuleRecomp: not found at {module_exe}")
        if args.z80_recompiler:
            (td / "z80.bin").write_bytes(bytes.fromhex("3e01 3c 18fd") + b"\x00" * (8192 - 5))  # ld a,1 / inc a / jr back to inc a
            (td / "z80").mkdir()
            run([args.z80_recompiler.resolve(), "z80", "z80.bin"], td, env)
            outputs.append(("GenesisZ80Recomp", td / "z80"))
        else:
            print("SKIP GenesisZ80Recomp: pass --z80-recompiler to check it")

        files = {}
        for tool, root in outputs:
            for p in sorted(root.rglob("*")):
                if p.is_file():
                    files[p.resolve()] = tool
        expected = ["bin_decls.h", "bin_part00.c", "bin_dispatch.c", "bin_layout.c", "bin_cycles.c", "bin_code.txt",
                    "bin_dispatch_audit.log", "bin.unresolved_jumptables.log", "functions.txt", "cycles.csv"]
        names = {p.name for p in files}
        missing = [n for n in expected if n not in names]
        if missing:
            raise AssertionError(f"expected outputs were not written: {missing}")

        failures = []
        for path, tool in files.items():
            data = path.read_bytes()
            crs = data.count(b"\r")
            if crs:
                failures.append(f"{tool}: {path.relative_to(td.resolve())}: {crs} CR bytes")
        print(f"{'FAIL' if failures else 'PASS'} no CR bytes in {len(files)} output files")

        if recorder:
            log = recorder[1]
            if not log.is_file():
                raise AssertionError("the fopen recorder logged nothing (LD_PRELOAD / DYLD_INSERT_LIBRARIES ignored?)")
            modes = {}
            for line in log.read_text().splitlines():
                mode, _, opened = line.partition("\t")
                if ("w" in mode or "a" in mode) and opened:
                    full = (td / opened).resolve() if not os.path.isabs(opened) else Path(opened).resolve()
                    modes.setdefault(full, set()).add(mode)
            text_mode = []
            for path, tool in files.items():
                written = modes.get(path)
                if not written:
                    # Every output of these tools is opened with fopen; anything else is a new writer to check.
                    text_mode.append(f"{tool}: {path.relative_to(td.resolve())}: no fopen recorded")
                elif any("b" not in m for m in written):
                    text_mode.append(f"{tool}: {path.relative_to(td.resolve())}: opened {sorted(written)}")
            failures += text_mode
            print(f"{'FAIL' if text_mode else 'PASS'} every output opened in binary mode ({len(files)} files)")
        elif os.name != "nt":
            print(f"SKIP open-mode check: no fopen interposer for {sys.platform}")

        if failures:
            print("\n".join(failures), file=sys.stderr)
            print(f"binary_outputs: {len(failures)} failures", file=sys.stderr)
            return 1
    print("binary_outputs: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
