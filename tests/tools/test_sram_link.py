#!/usr/bin/env python3
"""Check that a save file which is a symbolic link is never replaced.

No game ROM and no title build are needed. Pass a C and a C++ compiler. The
test cuts the battery-save functions out of runner/main.c (the declarations,
sram_content_hash, runner_sram_completed .. runner_sram_init_and_load and
runner_sram_autosave_tick) and compiles them with a small harness and the real
recomp-persistence-core writer and atomic store. Each case seeds a fresh game
folder (and an `other` folder for link targets), runs the load, 60 frames of
runner_sram_autosave_tick and the exit flush in its own process, and then
reads both folders.

When a save is loaded, the harness writes "SAVE-A" at $100 on frame 5 (stored
by the autosave on frame 35) and "SAVE-B" at $200 on frame 50 (stored by the
exit flush). When nothing is loaded it writes a blank image, as a game does.

  missing, valid       baselines: no file starts a fresh save; a plain file
                       loads and the writes reach it;
  dangling             test.srm links to other/absent.srm: saves are off, the
                       link is unchanged and nothing is written anywhere;
  working              test.srm links to other/real.srm: real.srm gets both
                       writes and test.srm is still the same link;
  wrong_size_target    test.srm links to an 8,192-byte other/real.srm: saves
                       are off, nothing is moved aside, both are unchanged;
  vanish               the working link, with its target removed at frame 20
                       (a drive unplugged mid-session): the stores fail, the
                       link is unchanged and no file is created;
  loop                 test.srm links to itself: saves are off, the link is
                       unchanged;
  swap_working, swap_dangling
                       a plain test.srm is replaced by a link (to another save,
                       or to nothing) while the store is in progress, after the
                       store's first link check was answered "no link" and
                       before its second check (injected on the first lstat,
                       through a test-only lstat wrapper, so the link is
                       there for the second check): the link survives; through
                       a working link, real.srm ends with the session's image.
                       Not covered, by design: a link made between the second
                       check and rename (two system calls, no I/O between
                       them). POSIX rename cannot refuse a link destination, so
                       that window is open until the persistence core does the
                       replace itself; no case here claims it closed.

No case leaves a temporary file behind. Windows runs every case but the two
swap ones, which need the lstat wrapper. An account that may not create
symbolic links there runs the baselines and then exits 77, which CTest reports
as skipped.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

SRAM = 16384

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
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "host_atomic_file.h"
#include "host_link.h"
#include "persist_writer.h"

#define GENESIS_HAS_RECOMP_NET 0
#define SRAM_BYTES 16384

static unsigned char g_sram[SRAM_BYTES];
static char g_dir[1024];

/* What the cut functions use from the rest of main.c. */
static unsigned char *sram_buf(void) { return g_sram; }
static size_t sram_size(void) { return SRAM_BYTES; }
static int sram_battery_present(void) { return 1; }
static const char *exe_relative(const char *name)
{
    static char buf[1200];
    snprintf(buf, sizeof buf, "%s/%s", g_dir, name);
    return buf;
}
static int g_loaded_seen = -1;
static void on_loaded(const char *p, const uint8_t *d, size_t n, int loaded)
{ (void)p; (void)d; (void)n; g_loaded_seen = loaded; }
static struct {
    uint32_t sram_legacy_size;
    const char *(*sram_filename)(void);
    void (*sram_loaded)(const char *, const uint8_t *, size_t, int);
    void (*sram_flushed)(const char *, const uint8_t *, size_t);
} g_game_spec = {0, NULL, on_loaded, NULL};
static struct { int replay_diagnostics; } g_app_config;
static int genesis_replay_playing(void) { return 0; }
static void genesis_replay_sram_flushed(void) {}
static unsigned genesis_rb_load_torn(void) { return 0; }   /* rb_state.c: the machine is whole */
static int genesis_replay_boot_sram(const char *p, void *d, size_t n, int *l)
{ (void)p; (void)d; (void)n; (void)l; return 1; }

#ifndef _WIN32
/* swap mode: the first lstat of test.srm, once armed, that finds no link
 * replaces test.srm with a link before returning the "no link" answer. */
static const char *g_swap_target;
static volatile int g_swap_armed;
static char g_srm_path[1200];
static int harness_lstat(const char *path, struct stat *st)
{
    int r = lstat(path, st);
    if (g_swap_armed && !strcmp(path, g_srm_path) && !(r == 0 && S_ISLNK(st->st_mode))) {
        g_swap_armed = 0;
        if ((unlink(path) != 0 && errno != ENOENT) || symlink(g_swap_target, path) != 0) _exit(3);
        printf("injected\n");
        fflush(stdout);
    }
    return r;
}
#define lstat(p, s) harness_lstat((p), (s))
#include "sram_cut.inc"
#undef lstat
#else
static const char *g_swap_target;
static int g_swap_armed;
static char g_srm_path[1200];
#include "sram_cut.inc"
#endif

int main(int argc, char **argv)
{
    const char *vanish = NULL;
    if (argc < 3) return 3;
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    if (!strcmp(argv[2], "vanish") && argc == 4) vanish = argv[3];
    else if (!strcmp(argv[2], "swap") && argc == 4) g_swap_target = argv[3];
    else if (strcmp(argv[2], "plain")) return 3;
    snprintf(g_srm_path, sizeof g_srm_path, "%s/test.srm", g_dir);

    runner_sram_init_and_load("/roms/test.bin");
    printf("loaded=%d active=%d\n", g_loaded_seen, s_sram_active);
    if (g_loaded_seen < 0) return 3;
    if (!g_loaded_seen) {   /* the game initialises a blank save */
        memset(g_sram, 0, sizeof g_sram);
        memcpy(g_sram, "BLANK SAVE", 10);
    }
    for (uint32_t frame = 1; frame <= 60; frame++) {
        if (g_loaded_seen && frame == 5) memcpy(g_sram + 0x100, "SAVE-A", 6);
        if (g_loaded_seen && frame == 50) memcpy(g_sram + 0x200, "SAVE-B", 6);
        if (vanish && frame == 20 && unlink(vanish) != 0) return 3;
        if (g_swap_target && frame == 30) g_swap_armed = 1;
        runner_sram_complete(0);
        runner_sram_autosave_tick(frame);
    }
    /* The main loop's exit path, then the final drain. */
    if (s_sram_active) {
        if (sram_content_hash() != s_sram_hash) s_sram_dirty = 1;
        if (s_sram_dirty) runner_sram_flush();
    }
    runner_sram_complete(1);
    (void)genesis_persist_destroy(s_sram_writer);
    s_sram_writer = NULL;
    printf("done active=%d\n", s_sram_active);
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
    """The battery-save code, in file order, from the declarations to the autosave tick."""
    decls = cut(main_c, "static char     s_sram_path[512]", "static int s_sram_io_pending;\n", "declarations")
    hash_fn = cut(main_c, "static uint64_t sram_content_hash(void)\n{", "\n}\n", "sram_content_hash")
    body = cut(main_c, "static void runner_sram_completed(",
               "\n    if(g_game_spec.sram_loaded)g_game_spec.sram_loaded(s_sram_path,sram_buf(),sram_size(),loaded);\n}\n",
               "runner_sram_completed .. runner_sram_init_and_load")
    tick = cut(main_c, "static void runner_sram_autosave_tick(uint32_t frame_num)\n{", "\n}\n",
               "runner_sram_autosave_tick")
    return "\n".join((decls, hash_fn, body, tick))


def build(root, td, cc, cxx):
    main_c = (root / "runner/main.c").read_text(encoding="utf-8", errors="surrogateescape")
    (td / "sram_cut.inc").write_text(extract(main_c), encoding="utf-8", errors="surrogateescape")
    (td / "harness.c").write_text(HARNESS)
    pcore = root / "external/shared-cores/recomp-persistence-core"
    if not (pcore / "src/native_writer.c").exists():
        raise SystemExit("needs the external/shared-cores/recomp-persistence-core submodule")
    inc = ["-I", td, "-I", root / "runner", "-I", pcore / "include", "-I", pcore / "src"]
    objs = []
    for tool, std, src in ((cc, "-std=gnu11", td / "harness.c"),
                           (cc, "-std=gnu11", pcore / "src/native_writer.c"),
                           (cc, "-std=gnu11", pcore / "src/atomic_file.c"),
                           (cc, "-std=gnu11", root / "runner/host_atomic_file.c"),
                           (cxx, "-std=gnu++17", pcore / "src/worker.cpp")):
        obj = td / (src.stem + ".o")
        cmd = [tool, std, "-O1", "-w", *inc, "-c", src, "-o", obj]
        p = subprocess.run([str(x) for x in cmd], capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(f"compile {src.name} failed\n{p.stderr}")
        objs.append(obj)
    exe = td / ("harness.exe" if os.name == "nt" else "harness")
    p = subprocess.run([str(x) for x in (cxx, *objs, *(["-static"] if os.name == "nt" else []), "-pthread", "-o", exe)], capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"link failed\n{p.stderr}")
    return exe


def pattern(n, seed):
    return bytes((i * 7 + seed + (i >> 8)) & 0xFF for i in range(n))


def after_writes(orig):
    b = bytearray(orig)
    b[0x100:0x106] = b"SAVE-A"
    b[0x200:0x206] = b"SAVE-B"
    return bytes(b)


def listing(d):
    """name -> ("link", link text) or ("file", bytes)."""
    # Windows returns an absolute target with a prefix that was not written.
    return {f.name: ("link", os.readlink(f).removeprefix("\\\\?\\")) if f.is_symlink() else ("file", f.read_bytes())
            for f in sorted(d.iterdir())}


def run_case(exe, case, work):
    game, other = work / case / "game", work / case / "other"
    game.mkdir(parents=True)
    other.mkdir()
    srm, real = game / "test.srm", other / "real.srm"
    orig, link_to, args = None, None, ["plain"]
    if case == "valid":
        orig = pattern(SRAM, 3)
        srm.write_bytes(orig)
    elif case in ("working", "vanish"):
        orig = pattern(SRAM, 4)
        real.write_bytes(orig)
        link_to = str(real)
        if case == "vanish":
            args = ["vanish", str(real)]
    elif case == "wrong_size_target":
        orig = pattern(8192, 5)
        real.write_bytes(orig)
        link_to = str(real)
    elif case == "dangling":
        link_to = str(other / "absent.srm")
    elif case == "loop":
        link_to = "test.srm"
    elif case in ("swap_working", "swap_dangling"):
        orig = pattern(SRAM, 6)
        srm.write_bytes(orig)
        if case == "swap_working":
            real.write_bytes(pattern(SRAM, 7))
            link_to = str(real)
        else:
            link_to = str(other / "absent.srm")
        args = ["swap", link_to]
    if link_to is not None and not case.startswith("swap_"):
        os.symlink(link_to, srm)
    p = subprocess.run([str(exe), str(game), *args], capture_output=True, text=True, timeout=60)
    if p.returncode:
        raise RuntimeError(f"{case}: harness exit {p.returncode}\n{p.stdout}{p.stderr}")
    return p.stdout, p.stderr, listing(game), listing(other), orig, link_to


def judge(case, out, err, game, other, orig, link_to):
    shown = lambda d: [(n, k, v if k == "link" else len(v)) for n, (k, v) in d.items()]
    seen = f"game {shown(game)}; other {shown(other)}; {out.strip()!r}"
    tmp = [n for n in list(game) + list(other) if ".tmp" in n]
    if tmp:
        return False, f"temporary files left {tmp}; {seen}"
    if case == "missing":
        kind, cur = game.get("test.srm", (None, None))
        ok = (list(game) == ["test.srm"] and kind == "file" and len(cur) == SRAM
              and cur.startswith(b"BLANK SAVE") and not other)
        return ok, seen
    if case == "valid":
        return game == {"test.srm": ("file", after_writes(orig))} and not other and "loaded=1" in out, seen
    link_kept = game == {"test.srm": ("link", link_to)}
    if case == "working":
        return link_kept and other == {"real.srm": ("file", after_writes(orig))} and "loaded=1" in out, seen
    if case == "vanish":
        return link_kept and not other, seen
    if case.startswith("swap_"):
        if "injected" not in out:
            return False, f"nothing injected (no store checked test.srm); {seen}"
        if case == "swap_working":
            return link_kept and other == {"real.srm": ("file", after_writes(orig))} and "loaded=1" in out, seen
        return link_kept and not other and "loaded=1" in out, seen
    off = "done active=0" in out
    if case in ("dangling", "loop"):
        return link_kept and not other and off, seen
    if case == "wrong_size_target":
        return link_kept and other == {"real.srm": ("file", orig)} and off, seen
    raise RuntimeError(f"no judge for {case}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True, help="C compiler: a bare name is looked up on PATH")
    ap.add_argument("--cxx", required=True, help="C++ compiler: a bare name is looked up on PATH")
    args = ap.parse_args()
    tools = []
    for t in (args.cc, args.cxx):
        found = shutil.which(t) if "/" not in t and "\\" not in t else str(Path(t).resolve())
        if not found:
            raise SystemExit(f"compiler not found: {t}")
        tools.append(found)
    cases = ["missing", "valid", "dangling", "working", "wrong_size_target", "vanish", "loop",
             "swap_working", "swap_dangling"]
    no_links = None
    if os.name == "nt":
        cases = [c for c in cases if not c.startswith("swap_")]
        with tempfile.TemporaryDirectory(prefix="genesis-sram-link-") as probe:
            try:
                os.symlink("nothing", Path(probe) / "link")
            except OSError as e:
                no_links = e.strerror
                cases = ["missing", "valid"]
    root = Path(__file__).resolve().parents[2]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="genesis-sram-link-") as temp:
        td = Path(temp)
        exe = build(root, td, *tools)
        for case in cases:
            ok, why = judge(case, *run_case(exe, case, td / "cases"))
            print(f"{'ok  ' if ok else 'FAIL'} {case}" + ("" if ok else f": {why}"))
            bad += not ok
    if bad:
        print(f"sram_link: {bad} of {len(cases)} cases failed")
        return 1
    print(f"sram_link: all {len(cases)} cases passed")
    if no_links:
        print(f"SKIP the link cases: this account cannot create symbolic links ({no_links})")
        return 77
    return 0


if __name__ == "__main__":
    sys.exit(main())
