#!/usr/bin/env python3
"""Check that a save file the runner did not load is never overwritten.

No game ROM and no title build are needed. Pass a C and a C++ compiler. The
test cuts the battery-save functions out of runner/main.c (the declarations,
sram_content_hash, runner_sram_completed .. runner_sram_flush, any helper
between the flush and the load, runner_sram_init_and_load and
runner_sram_autosave_tick) and compiles them with a small harness and the real
recomp-persistence-core writer and atomic store. Each case seeds a fresh
folder, runs the load, 60 frames of runner_sram_autosave_tick and the exit
flush the main loop runs, in its own process, and then reads the folder.

When nothing is loaded, the harness writes a blank image into SRAM, as a game
does when it finds no valid save. The autosave stores that image 30 frames
later. A save file that was there but was not loaded must survive that,
byte for byte, under its own name or moved aside next to it:

  missing, valid       baselines: no file starts a fresh save; a valid file
                       loads and is not rewritten or moved;
  wrong_size           an 8,192-byte file for a 16,384-byte cartridge SRAM
                       (another emulator's image, a truncated copy);
  short_read           a correctly sized file whose read comes back one byte
                       short (injected);
  unreadable           a correctly sized file with mode 000 (fopen EACCES);
                       skipped when running as root;
  move_fails           the wrong-size file, and moving it aside fails (link()
                       fails with EACCES, injected): the file stays where it
                       is and nothing is written this session;
  link_unsupported     the same with link() failing ENOTSUP (no hard links on
                       this filesystem): never a fall-back to a rename() that
                       could replace another file;
  unlink_fails         link() works, but the old name cannot be removed:
                       nothing is written this session;
  aside_taken          names the file would be moved to already exist for the
                       next few seconds: none of them is overwritten;
  race                 another process creates a file at the chosen name just
                       before the move (injected): that file survives, and the
                       save is kept under another name.

POSIX only (the fault injection wraps link and unlink); on Windows the test
exits 77, which CTest reports as skipped.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

SRAM = 16384
RACER = b"a file created at the target name by another process"

HARNESS = r'''
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "host_atomic_file.h"
#include "host_link.h"
#include "persist_writer.h"

#define GENESIS_HAS_RECOMP_NET 0
#define SRAM_BYTES 16384

static unsigned char g_sram[SRAM_BYTES];
static char g_dir[1024];
static int g_short_read, g_move_fails, g_link_unsupported, g_unlink_fails, g_race;
static const char RACER[] = "a file created at the target name by another process";

/* Fault injection, for the cut functions only (the persistence core is
 * compiled separately, so its own temporary file is never faked). */
static size_t harness_fread(void *p, size_t s, size_t n, FILE *f)
{
    size_t got = fread(p, s, n, f);
    return g_short_read && got ? got - 1 : got;
}
static void race(const char *target)
{
    struct stat st;
    if (!g_race || stat(target, &st) == 0) return;
    g_race = 0;
    FILE *f = fopen(target, "wb");
    if (!f || fwrite(RACER, 1, sizeof RACER - 1, f) != sizeof RACER - 1 || fclose(f)) exit(3);
    const char *b = strrchr(target, '/');
    printf("raced %s\n", b ? b + 1 : target);
}
static int harness_rename(const char *a, const char *b)
{
    if (g_move_fails) { errno = EACCES; return -1; }
    race(b);
    return rename(a, b);
}
static int harness_link(const char *a, const char *b)
{
    if (g_move_fails) { errno = EACCES; return -1; }
    if (g_link_unsupported) { errno = ENOTSUP; return -1; }
    race(b);
    return link(a, b);
}
static int harness_unlink(const char *a)
{
    if (g_unlink_fails) { errno = EACCES; return -1; }
    return unlink(a);
}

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

#define fread harness_fread
#define rename harness_rename
#define link harness_link
#define unlink harness_unlink
#include "sram_cut.inc"
#undef fread
#undef rename
#undef link
#undef unlink

int main(int argc, char **argv)
{
    if (argc != 3) return 3;
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    if (!strcmp(argv[2], "short_read")) g_short_read = 1;
    else if (!strcmp(argv[2], "move_fails")) g_move_fails = 1;
    else if (!strcmp(argv[2], "link_unsupported")) g_link_unsupported = 1;
    else if (!strcmp(argv[2], "unlink_fails")) g_unlink_fails = 1;
    else if (!strcmp(argv[2], "race")) g_race = 1;
    else if (strcmp(argv[2], "plain")) return 3;

    runner_sram_init_and_load("/roms/test.bin");
    printf("loaded=%d active=%d\n", g_loaded_seen, s_sram_active);
    if (g_loaded_seen < 0) return 3;
    if (!g_loaded_seen) {   /* the game initialises a blank save */
        memset(g_sram, 0, sizeof g_sram);
        memcpy(g_sram, "BLANK SAVE", 10);
    }
    for (uint32_t frame = 1; frame <= 60; frame++) runner_sram_autosave_tick(frame);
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
    # runner_sram_completed .. the end of runner_sram_init_and_load, with any helper in between
    body = cut(main_c, "static void runner_sram_completed(",
               "\n    if(g_game_spec.sram_loaded)g_game_spec.sram_loaded(s_sram_path,sram_buf(),sram_size(),loaded);\n}\n",
               "runner_sram_completed .. runner_sram_init_and_load")
    tick = cut(main_c, "static void runner_sram_autosave_tick(uint32_t frame_num)\n{", "\n}\n",
               "runner_sram_autosave_tick")
    return "\n".join((decls, hash_fn, body, tick))


def pattern(n, seed):
    return bytes((i * 7 + seed + (i >> 8)) & 0xFF for i in range(n))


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
    exe = td / "harness"
    p = subprocess.run([str(x) for x in (cxx, *objs, "-pthread", "-o", exe)], capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"link failed\n{p.stderr}")
    return exe


def run_case(exe, case, work):
    d = work / case
    d.mkdir()
    srm = d / "test.srm"
    orig, existing, mode = None, {}, "plain"
    if case == "valid":
        orig = pattern(SRAM, 3)
    elif case in ("wrong_size", "move_fails", "link_unsupported", "unlink_fails", "aside_taken", "race"):
        orig = pattern(8192, 5)
    elif case in ("short_read", "unreadable"):
        orig = pattern(SRAM, 9)
    if orig is not None:
        srm.write_bytes(orig)
    if case == "aside_taken":
        now = time.time()
        for k in range(6):
            name = "test.srm.rejected-" + time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(now + k))
            existing[name] = f"another file {k}".encode() * 10
            (d / name).write_bytes(existing[name])
    if case in ("short_read", "move_fails", "link_unsupported", "unlink_fails", "race"):
        mode = case
    if case == "unreadable":
        os.chmod(srm, 0)
    try:
        p = subprocess.run([str(exe), str(d), mode], capture_output=True, text=True, timeout=60)
    finally:
        for f in d.iterdir():   # the unreadable file may have been moved aside
            os.chmod(f, 0o644)
    if p.returncode:
        raise RuntimeError(f"{case}: harness exit {p.returncode}\n{p.stdout}{p.stderr}")
    files = {f.name: f.read_bytes() for f in sorted(d.iterdir())}
    return p.stdout, p.stderr, files, orig, existing


def judge(case, out, err, files, orig, existing):
    names = sorted(files)
    blank = lambda b: b is not None and len(b) == SRAM and b.startswith(b"BLANK SAVE")
    if case == "missing":
        return names == ["test.srm"] and blank(files["test.srm"]), f"files {names}"
    if case == "valid":
        return names == ["test.srm"] and files["test.srm"] == orig and "loaded=1" in out, f"files {names}"
    if case == "race":
        m = re.search(r"^raced (\S+)$", out, re.M)
        if m:
            existing = {m.group(1): RACER}
        elif orig in files.values():
            return False, "the racer never ran (no move was attempted)"
    for n, b in existing.items():
        if files.get(n) != b:
            return False, f"{n}, which was there before the move, was overwritten"
    if orig not in files.values():
        return False, f"the save file's bytes are gone; files {[(n, len(files[n])) for n in names]}"
    rejected = [n for n in names if n.startswith("test.srm.rejected-") and n not in existing]
    if case in ("move_fails", "link_unsupported", "unlink_fails"):
        # left where it is (unlink_fails may leave a second name on the same bytes); nothing written
        ok = (files.get("test.srm") == orig and all(files[n] == orig for n in rejected)
              and set(names) <= {"test.srm", *rejected, *existing} and "done active=0" in out)
        return ok, f"files {names}; {out.strip()!r}"
    # moved aside: the original under one new name; test.srm, if there, is the fresh save
    ok = len(rejected) == 1 and files[rejected[0]] == orig
    ok = ok and ("test.srm" not in files or blank(files["test.srm"]))
    return ok, f"files {names}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True, help="C compiler: a bare name is looked up on PATH")
    ap.add_argument("--cxx", required=True, help="C++ compiler: a bare name is looked up on PATH")
    args = ap.parse_args()
    if os.name == "nt":
        print("SKIP test_sram_refused: POSIX only")
        return 77
    tools = []
    for t in (args.cc, args.cxx):
        found = shutil.which(t) if "/" not in t else str(Path(t).resolve())
        if not found:
            raise SystemExit(f"compiler not found: {t}")
        tools.append(found)
    cases = ["missing", "valid", "wrong_size", "short_read", "unreadable", "move_fails", "link_unsupported",
             "unlink_fails", "aside_taken", "race"]
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        cases.remove("unreadable")
        print("skip unreadable: running as root, so mode 000 does not refuse the read")
    root = Path(__file__).resolve().parents[2]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="genesis-sram-refused-") as temp:
        td = Path(temp)
        exe = build(root, td, *tools)
        (td / "cases").mkdir()
        for case in cases:
            ok, why = judge(case, *run_case(exe, case, td / "cases"))
            print(f"{'ok  ' if ok else 'FAIL'} {case}" + ("" if ok else f": {why}"))
            bad += not ok
    if bad:
        print(f"sram_refused: {bad} of {len(cases)} cases failed")
        return 1
    print(f"sram_refused: all {len(cases)} cases passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
