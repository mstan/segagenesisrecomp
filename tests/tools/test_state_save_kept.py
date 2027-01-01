#!/usr/bin/env python3
"""Check that a state save which fails part-way keeps the slot's previous state.

No game ROM and no title build are needed. Pass a C compiler. The test cuts the
two state writers for titles without a state_size callback out of
runner/main.c (save_exec_image .. save_state_file, with their two magic
constants and store_state_image when there is one) and the battery save's store (runner_sram_store and what it calls),
and compiles them with a small harness and the real recomp-persistence-core
atomic store. The machine writers are stubs: each writes a 192 KiB block of
one fill byte, so two saves with different fills give different files.

Each save runs in its own process, on a slot in a fresh folder (and an `other`
folder for link targets). "own" is the GROWNS4 path (a title with a resume
point), "exec" the GROWNS3 execution image (every title without one).

  own_ok, exec_ok      baselines: a second save replaces the first;
  own_full, exec_full  the second save runs under a 64 KiB file-size limit
                       (SIGXFSZ ignored; it stands in for a full disk): the
                       save fails and the slot still holds the first state;
  own_first_full, exec_first_full
                       the same with no earlier state: the save fails and no
                       slot is left behind;
  own_writer_fails     the second save's machine writer fails part-way: the
                       save fails and the slot still holds the first state;
  own_link, exec_link  the slot is a symbolic link to an existing
                       other/real.state: the state reaches real.state and the
                       slot is still the same link (fopen followed it too);
  own_dangling         the slot links to other/absent.state: the save is
                       refused, as the battery save refuses such a link, and
                       the link is unchanged and nothing is created;
  own_ok_acp, exec_ok_acp
                       the baselines with the slot in a folder named "José".
                       On Windows the harness gets that path in the ANSI code
                       page (as init_exe_dir's GetModuleFileNameA gives it),
                       which fopen took; skipped when the code page cannot
                       write the name.

No case may leave a temporary file. Windows runs the baselines, the writer
failure and, when the account may create symbolic links, the link cases; the
file-size limit is POSIX only. Off Windows tmpfile() fails in every case.
"""
import argparse
import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HARNESS = r'''
#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#include "host_atomic_file.h"
#if __has_include("host_link.h")
#include "host_link.h"
#endif

#define STATE_BLOB (192 * 1024)
uint8_t g_ram[0x010000];
static unsigned char g_fill;
static int g_exec, g_writer_fails;
static struct { const char *(*state_unavailable_reason)(void); size_t (*state_size)(void); } g_game_spec;

/* What the cut functions use from the rest of main.c. */
static const char *resolve_runner_path(const char *p, char *b, size_t n) { (void)b; (void)n; return p; }
static int state_needs_exec_image(void) { return g_exec; }
static uint64_t state_session_token(void) { return 0x1234; }
static int host_state_save(const char *p) { (void)p; return 0; }
static void genesis_local_states_save_started(const char *p) { (void)p; }
static void genesis_replay_save_requested(void) {}
static int blob(FILE *f, size_t n)
{
    static unsigned char b[STATE_BLOB];
    memset(b, g_fill, sizeof b);
    return fwrite(b, 1, n, f) == n;
}
static void glue_save_state(FILE *f) { (void)blob(f, STATE_BLOB); }
static int machine_save_state(FILE *f)
{
    if (g_writer_fails) { (void)blob(f, STATE_BLOB / 2); return 0; }
    return blob(f, STATE_BLOB);
}
static int ym2612_save_state(FILE *f) { (void)f; return 1; }
static int psg_save_state(FILE *f) { (void)f; return 1; }
static size_t genesis_rb_bound(void) { return 2 * STATE_BLOB; }
static size_t genesis_rb_save(void *d, size_t cap) { memset(d, g_fill, cap); return cap; }
static int genesis_rb_load(const void *d, size_t n) { (void)d; (void)n; return 0; }   /* load_exec_image, cut along */

#ifndef _WIN32
/* The Switch's SD card and Android have no /tmp: a save must not need tmpfile(). */
#define tmpfile() ((errno = ENOENT), (FILE *)NULL)
#endif
#include "state_cut.inc"

int main(int argc, char **argv)
{
    /* slot own|exec fill [full|writer_fails] */
    if (argc < 4 || argc > 5) return 3;
    g_exec = !strcmp(argv[2], "exec");
    g_fill = (unsigned char)strtoul(argv[3], NULL, 16);
    if (argc == 5 && !strcmp(argv[4], "writer_fails")) g_writer_fails = 1;
    else if (argc == 5 && !strcmp(argv[4], "full")) {
#ifdef _WIN32
        return 3;
#else
        struct rlimit rl = {65536, 65536};
        signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &rl)) return 3;
#endif
    } else if (argc == 5) return 3;
    printf("ok=%d\n", save_state_file(argv[1]));
    return 0;
}
'''


def cut(text, start, end, name):
    if text.count(start) != 1:
        raise RuntimeError(f"runner/main.c: {name}: {start!r} occurs {text.count(start)} times")
    i = text.index(start)
    j = text.find(end, i)
    if j < 0:
        raise RuntimeError(f"runner/main.c: {name}: no end")
    return text[i:j + len(end)]


def extract(main_c):
    """The battery save's store, then the state writers, in file order within each."""
    # From the end of the comment above the store's helpers through runner_sram_store.
    after = "so its window is the whole store. */\n"
    header = "static int runner_sram_store(const char *path, const void *data, size_t n)\n{"
    store = cut(main_c, after, header, "runner_sram_store helpers")[len(after):]
    store += cut(main_c, header, "\n#endif\n}\n", "runner_sram_store")[len(header):]
    magic = cut(main_c, "static const char OWN_SAVE_MAGIC[8]", ";\n", "OWN_SAVE_MAGIC")
    magic_exec = cut(main_c, "static const char OWN_SAVE_MAGIC_EXEC[8]", ";\n", "OWN_SAVE_MAGIC_EXEC")
    start = "static int save_exec_image(const char *resolved)\n{"
    end = "\nint runner_save_state_file(const char *path)\n{"
    writers = cut(main_c, start, end, "save_exec_image .. save_state_file")[:-len(end)]
    if "static int save_state_file(const char *path)\n{" not in writers:
        raise RuntimeError("runner/main.c: save_state_file not found before runner_save_state_file")
    # store_state_image sits above save_exec_image; older trees have none.
    image = ""
    if "static int store_state_image(" in main_c:
        image = cut(main_c, "static int store_state_image(", "\n}\n", "store_state_image")
    return "\n".join((store, magic, magic_exec, image, writers))


def build(root, td, cc):
    main_c = (root / "runner/main.c").read_text(encoding="utf-8", errors="surrogateescape")
    (td / "state_cut.inc").write_text(extract(main_c), encoding="utf-8", errors="surrogateescape")
    (td / "harness.c").write_text(HARNESS)
    pcore = root / "external/shared-cores/recomp-persistence-core"
    if not (pcore / "src/atomic_file.c").exists():
        raise SystemExit("needs the external/shared-cores/recomp-persistence-core submodule")
    inc = ["-I", td, "-I", root / "runner", "-I", pcore / "include", "-I", pcore / "src"]
    objs = []
    for src in (td / "harness.c", pcore / "src/atomic_file.c", root / "runner/host_atomic_file.c"):
        obj = td / (src.stem + ".o")
        cmd = [cc, "-std=gnu11", "-O1", "-w", *inc, "-c", src, "-o", obj]
        p = subprocess.run([str(x) for x in cmd], capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(f"compile {src.name} failed\n{p.stderr}")
        objs.append(obj)
    exe = td / ("harness.exe" if os.name == "nt" else "harness")
    p = subprocess.run([str(x) for x in (cc, *objs, *(["-static"] if os.name == "nt" else []), "-o", exe)],
                       capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"link failed\n{p.stderr}")
    return exe


def listing(d):
    """name -> ("link", link text) or ("file", bytes)."""
    # Windows returns an absolute target with a prefix that was not written.
    return {f.name: ("link", os.readlink(f).removeprefix("\\\\?\\")) if f.is_symlink() else ("file", f.read_bytes())
            for f in sorted(d.iterdir())}


def save(exe, slot, mode, fill, extra=None):
    p = subprocess.run([str(exe), str(slot), mode, fill, *([extra] if extra else [])],
                       capture_output=True, text=True, errors="replace", timeout=60)   # paths in the ANSI code page
    if p.returncode or p.stdout.strip() not in ("ok=0", "ok=1"):
        raise RuntimeError(f"harness exit {p.returncode}\n{p.stdout}{p.stderr}")
    return p.stdout.strip() == "ok=1", p.stderr


def reference(exe, work, mode, fill):
    """The bytes a successful save with this fill writes to a fresh slot."""
    d = work / f"ref-{mode}-{fill}"
    d.mkdir()
    ok, err = save(exe, d / "slot.state", mode, fill)
    if not ok:
        raise RuntimeError(f"reference save failed\n{err}")
    return (d / "slot.state").read_bytes()


def run_case(exe, case, work, refs):
    mode = case.split("_", 1)[0]
    game, other = work / case / ("Jos\u00e9" if case.endswith("_acp") else "game"), work / case / "other"
    game.mkdir(parents=True)
    other.mkdir()
    slot, real = game / "slot.state", other / "real.state"
    first, second = refs[mode, "11"], refs[mode, "22"]
    seen = lambda: f"game {[(n, k, v if k == 'link' else len(v)) for n, (k, v) in listing(game).items()]}; " \
                   f"other {[(n, k, v if k == 'link' else len(v)) for n, (k, v) in listing(other).items()]}"
    if case.endswith("_dangling"):
        absent = other / "absent.state"
        os.symlink(str(absent), slot)
        ok, err = save(exe, slot, mode, "22")
        good = not ok and listing(game) == {"slot.state": ("link", str(absent))} and not listing(other)
        return good, f"save ok={ok}; {seen()}; {err.strip()!r}"
    if case.endswith("_link"):
        real.write_bytes(b"an older state")
        os.symlink(str(real), slot)
        ok1, _ = save(exe, slot, mode, "11")
        ok2, err = save(exe, slot, mode, "22")
        good = (ok1 and ok2 and listing(game) == {"slot.state": ("link", str(real))}
                and listing(other) == {"real.state": ("file", second)})
        return good, f"saves ok={ok1},{ok2}; {seen()}; {err.strip()!r}"
    if "_first_" in case:
        ok, err = save(exe, slot, mode, "22", "full")
        return not ok and not listing(game) and not listing(other), f"save ok={ok}; {seen()}; {err.strip()!r}"
    ok1, _ = save(exe, slot, mode, "11")
    if not ok1:
        return False, f"first save failed; {seen()}"
    extra = {"ok": None, "full": "full", "writer": "writer_fails"}[case.split("_", 1)[1].split("_")[0]]
    ok2, err = save(exe, slot, mode, "22", extra)
    want = second if extra is None else first
    good = ok2 == (extra is None) and listing(game) == {"slot.state": ("file", want)} and not listing(other)
    return good, f"second save ok={ok2}; {seen()}; {err.strip()!r}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True, help="C compiler: a bare name is looked up on PATH")
    args = ap.parse_args()
    cc = shutil.which(args.cc) if "/" not in args.cc and "\\" not in args.cc else str(Path(args.cc).resolve())
    if not cc:
        raise SystemExit(f"compiler not found: {args.cc}")
    cases = ["own_ok", "exec_ok", "own_full", "exec_full", "own_first_full", "exec_first_full",
             "own_writer_fails", "own_link", "exec_link", "own_dangling", "own_ok_acp", "exec_ok_acp"]
    no_links = None
    if os.name == "nt":
        cases = [c for c in cases if "full" not in c]
        try:
            "Jos\u00e9".encode(f"cp{ctypes.windll.kernel32.GetACP()}")
        except (LookupError, UnicodeEncodeError):
            cases = [c for c in cases if not c.endswith("_acp")]
        with tempfile.TemporaryDirectory(prefix="genesis-state-save-") as probe:
            try:
                os.symlink("nothing", Path(probe) / "link")
            except OSError as e:
                no_links = e.strerror
                cases = [c for c in cases if not c.endswith(("_link", "_dangling"))]
    root = Path(__file__).resolve().parents[2]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="genesis-state-save-") as temp:
        td = Path(temp)
        exe = build(root, td, cc)
        work = td / "cases"
        work.mkdir()
        refs = {(m, f): reference(exe, work, m, f) for m in ("own", "exec") for f in ("11", "22")}
        for case in cases:
            ok, why = run_case(exe, case, work, refs)
            print(f"{'ok  ' if ok else 'FAIL'} {case}" + ("" if ok else f": {why}"))
            bad += not ok
    if bad:
        print(f"state_save_kept: {bad} of {len(cases)} cases failed")
        return 1
    print(f"state_save_kept: all {len(cases)} cases passed")
    if no_links:
        print(f"SKIP the link cases: this account cannot create symbolic links ({no_links})")
        return 77
    return 0


if __name__ == "__main__":
    sys.exit(main())
