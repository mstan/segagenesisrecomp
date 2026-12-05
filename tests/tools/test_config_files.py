#!/usr/bin/env python3
"""Synthetic test for the files game.toml names, through the real GenesisRecomp CLI.

No game ROM is needed. Checks:
  * code_addrs_file and runtime_exec_file are read a whole line at a time:
    comment lines of any length add no address;
  * a line that is not a hex address (trailing junk, a sign, more than 32
    bits) is reported with its line number and ignored; `0x` prefixes,
    trailing `#` comments and CRLF line endings are accepted;
  * code_addrs_file, runtime_exec_file, discovery_files and annotations
    accept absolute paths, and relative ones resolve against the game.toml
    directory whatever the current directory is;
  * a relative annotations path that exists only relative to the current
    directory is still used, with a warning.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


RAM_LAYOUT = """[ram_layout]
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


def make_rom() -> bytes:
    """2 KiB image: SSP $00FFFE00, reset $200, `nop; bra.s *` at $200."""
    rom = bytearray(b"\xff" * 0x800)
    rom[0:8] = (0x00FFFE00).to_bytes(4, "big") + (0x200).to_bytes(4, "big")
    rom[0x100:0x110] = b"SEGA MEGA DRIVE "
    rom[0x110:0x120] = b"(C)TEST 2026.NOV"
    rom[0x120:0x150] = b"SYNTHETIC".ljust(0x30)
    rom[0x150:0x180] = b"SYNTHETIC".ljust(0x30)
    rom[0x180:0x18E] = b"GM 00000000-00"
    rom[0x1A0:0x1A8] = (0).to_bytes(4, "big") + (0x7FF).to_bytes(4, "big")
    rom[0x1A8:0x1B0] = (0xFF0000).to_bytes(4, "big") + (0xFFFFFF).to_bytes(4, "big")
    rom[0x1F0:0x1F3] = b"JUE"
    rom[0x200:0x204] = bytes.fromhex("4E7160FE")
    return bytes(rom)


def recompile(exe: Path, rom: Path, config: Path, cwd: Path, out: Path) -> str:
    proc = subprocess.run([str(exe), str(rom), "--game", str(config), "--output-dir", str(out)],
                          cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    log = proc.stdout + proc.stderr
    if proc.returncode:
        raise AssertionError(f"GenesisRecomp exited {proc.returncode}\n{log}")
    return log


def expect(log: str, pattern: str, what: str) -> re.Match:
    m = re.search(pattern, log, re.MULTILINE)
    if not m:
        raise AssertionError(f"{what}: /{pattern}/ not in output\n{log}")
    return m


def main() -> int:
    repo = Path(str(__file__).replace("\\", "/")).resolve().parents[2]
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path,
                    default=repo / "recompiler" / "build" / "Release" / "GenesisRecomp.exe")
    args = ap.parse_args()
    exe = args.recompiler.resolve()
    if not exe.is_file():
        raise SystemExit(f"recompiler not found: {exe}")
    failures = []

    def check(name, fn):
        try:
            fn()
            print(f"PASS {name}")
        except AssertionError as exc:
            failures.append(name)
            print(f"FAIL {name}: {exc}")

    # A space in the path checks that nothing splits paths on blanks.
    with tempfile.TemporaryDirectory(prefix="genesis config files ") as td:
        root = Path(td)
        game = root / "game"
        other = root / "elsewhere"
        game.mkdir()
        other.mkdir()
        rom = root / "test.bin"
        rom.write_bytes(make_rom())
        (game / "ann.csv").write_text("000200,entry,\n", encoding="ascii")
        (game / "extra.toml").write_text("[functions]\nextra = [0x202]\n", encoding="ascii")

        def config(name: str, body: str) -> Path:
            path = game / name
            path.write_text('[game]\noutput_prefix = "t"\n' + body + "[functions]\nextra = [0x200]\n"
                            + RAM_LAYOUT, encoding="ascii")
            return path

        def long_comments():
            for length in (69, 300):
                (game / "addrs.txt").write_text("# " + "x" * (length - 2) + "\n000200\n", encoding="ascii")
                (game / "exec.txt").write_text("#" + "1" * (length - 1) + "\n000200\n", encoding="ascii")
                cfg = config("long.toml", 'code_addrs_file = "addrs.txt"\nruntime_exec_file = "exec.txt"\n')
                log = recompile(exe, rom, cfg, game, root / "out-long")
                n = expect(log, r"code_addrs_file '[^']*': (\d+) code addresses", "code_addrs count")
                assert n.group(1) == "1", f"{length}-char comment: code_addrs count {n.group(1)}, want 1"
                n = expect(log, r"runtime_exec_file '[^']*': (\d+) observed PCs", "runtime_exec count")
                assert n.group(1) == "1", f"{length}-char comment: runtime_exec count {n.group(1)}, want 1"

        def strict_lines():
            (game / "addrs.txt").write_bytes(
                b"000200\r\n"                  # 1 CRLF: accepted
                b"0x000202  # trailing\n"      # 2 accepted
                b"   000204\t\n"               # 3 accepted
                b"000206 junk\n"               # 4 rejected
                b"-1\n"                        # 5 rejected
                b"123456789\n"                 # 6 rejected: over 32 bits
                b"zz\n"                        # 7 rejected
                b"\n   \n# c\n"                  # 8-10 skipped
                b"000208" + b" " * 300 + b"x\n"  # 11 rejected: over-long, junk dropped
                b"00020A  # " + b"c" * 300 + b"\n")  # 12 accepted: over-long comment
            cfg = config("strict.toml", 'code_addrs_file = "addrs.txt"\n')
            log = recompile(exe, rom, cfg, game, root / "out-strict")
            n = expect(log, r"code_addrs_file '[^']*': (\d+) code addresses", "code_addrs count")
            assert n.group(1) == "4", f"code_addrs count {n.group(1)}, want 4"
            for line in (4, 5, 6, 7, 11):
                expect(log, rf"addrs\.txt:{line}: not a hex address", f"warning for line {line}")
            for line in (1, 2, 3, 12):
                assert not re.search(rf"addrs\.txt:{line}: ", log), f"line {line} reported\n{log}"

        def absolute_paths():
            (game / "addrs.txt").write_text("000200\n000202\n", encoding="ascii")
            (game / "exec.txt").write_text("000200\n", encoding="ascii")
            keys = {k: (game / f).as_posix() for k, f in
                    (("caf", "addrs.txt"), ("ref", "exec.txt"), ("df", "extra.toml"), ("ann", "ann.csv"))}
            cfg = config("abs.toml",
                         f'code_addrs_file = "{keys["caf"]}"\nruntime_exec_file = "{keys["ref"]}"\n'
                         f'discovery_files = ["{keys["df"]}"]\nannotations = "{keys["ann"]}"\n')
            log = recompile(exe, rom, cfg, other, root / "out-abs")
            expect(log, rf"code_addrs_file '{re.escape(keys['caf'])}': 2 code", "absolute code_addrs_file")
            expect(log, rf"runtime_exec_file '{re.escape(keys['ref'])}': 1 observed", "absolute runtime_exec_file")
            expect(log, rf"merged '{re.escape(keys['df'])}': \+1 extra_funcs", "absolute discovery_files")
            expect(log, rf"Annotations: 1 entries from {re.escape(keys['ann'])}", "absolute annotations")

        def relative_from_other_cwd():
            (game / "addrs.txt").write_text("000200\n000202\n", encoding="ascii")
            (game / "exec.txt").write_text("000200\n", encoding="ascii")
            cfg = config("rel.toml", 'code_addrs_file = "addrs.txt"\nruntime_exec_file = "exec.txt"\n'
                                     'discovery_files = ["extra.toml"]\nannotations = "ann.csv"\n')
            log = recompile(exe, rom, cfg, other, root / "out-rel")
            expect(log, r"code_addrs_file '[^']*': 2 code", "relative code_addrs_file")
            expect(log, r"runtime_exec_file '[^']*': 1 observed", "relative runtime_exec_file")
            expect(log, r"merged '[^']*extra\.toml': \+1 extra_funcs", "relative discovery_files")
            m = expect(log, r"Annotations: 1 entries from (.+?)\r?$", "relative annotations")
            assert Path(m.group(1)).resolve() == (game / "ann.csv").resolve(), m.group(1)
            assert "WARNING: annotations" not in log, log

        def annotations_cwd_fallback():
            (other / "cwd-ann.csv").write_text("000200,entry,\n", encoding="ascii")
            cfg = config("cwd.toml", 'annotations = "cwd-ann.csv"\n')
            log = recompile(exe, rom, cfg, other, root / "out-cwd")
            expect(log, r"WARNING: annotations 'cwd-ann\.csv' found relative to the current directory",
                   "fallback warning")
            expect(log, r"Annotations: 1 entries from cwd-ann\.csv", "fallback annotations")

        check("long comment lines add no address", long_comments)
        check("non-hex lines are reported and ignored", strict_lines)
        check("absolute paths", absolute_paths)
        check("relative paths resolve against game.toml", relative_from_other_cwd)
        check("annotations current-directory fallback", annotations_cwd_fallback)

    if failures:
        print(f"config_files: {len(failures)} failed")
        return 1
    print("config_files: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
