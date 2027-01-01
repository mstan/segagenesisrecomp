#!/usr/bin/env python3
"""Check that the battery-save autosave writes each settled change once.

No game ROM and no title build are needed. Pass a C and a C++ compiler. The
test cuts the battery-save functions out of runner/main.c (the declarations,
sram_content_hash, runner_sram_completed .. runner_sram_init_and_load and
runner_sram_autosave_tick) and compiles them with a small harness and the real
recomp-persistence-core writer and atomic store, behind a counting store.

The frame loop is the main loop's: one runner_sram_autosave_tick(frame) per
frame, and nothing else polls the writer (runner_sram_complete runs with
wait=1 only, at exit and before a session change). To make the frame and the
write interleave the same way every run, a write on the worker thread waits
until the tick that started it has returned, and the harness waits for every
started write to finish before the next frame (a frame lasts longer than a
16 KiB write). A "slow" write sleeps 300 ms first instead.

  autosave        one change, 120 frames: one write and one completion, and
                  nothing left in flight;
  autosave_twice  a second change at frame 60, 150 frames: two writes and two
                  completions;
  quit_inflight   the first autosave completes; one more frame ticks; the game
                  changes SRAM; then the exit path (hash check,
                  runner_sram_flush, drain) runs while later writes are slow:
                  the file holds the newest image;
  flush_joins     a job the tick did not start is still writing the older
                  image slowly when the game changes SRAM and the exit path
                  runs: the file holds the newest image (the flush waits for
                  the job before its own store).
  store_fails     every store fails for 300 frames (an unwritable save
                  folder), then stores work again: each failed store waits
                  the 30-frame settle delay before the next try, and the
                  save lands within 40 frames once stores work again.
  store_fails_drained
                  the same, with each frame starting as the main loop's does
                  (runner_sram_complete(1) before the tick), so a failed
                  background store is seen there and not by the tick's poll:
                  the same spacing.

POSIX only (the harness uses pthreads); on Windows the test exits 77, which
CTest reports as skipped.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SRAM = 16384

HARNESS = r'''
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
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
static pthread_t g_main;
static atomic_int g_done, g_in_tick, g_slow, g_slow_after_first, g_submitted, g_async_done, g_started, g_fail;
static int g_callbacks, g_drain;
/* The frame each store was tried in (store_fails). */
static uint32_t g_frame, g_try_frames[400];
static int g_tries;

static void nap_ms(long ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }

/* The real atomic store, counted. A worker-thread write waits for the tick
 * that started it to return, or sleeps first when slow. While g_fail is set
 * every store fails, as in a folder that cannot be written. */
static int harness_store(const char *path, const void *data, size_t n)
{
    atomic_fetch_add(&g_started, 1);
    if (g_tries < 400) g_try_frames[g_tries++] = g_frame;
    int worker = !pthread_equal(pthread_self(), g_main);
    if (worker) {
        if (atomic_load(&g_slow) || (atomic_load(&g_slow_after_first) && atomic_load(&g_started) > 1)) nap_ms(300);
        else while (atomic_load(&g_in_tick)) nap_ms(1);
    }
    int ok = atomic_load(&g_fail) ? 0 : genesis_atomic_file_store(path, data, n);
    if (worker) atomic_fetch_add(&g_async_done, 1);
    atomic_fetch_add(&g_done, 1);
    return ok;
}
/* Count started jobs, so a frame can wait for each one it started. */
static int harness_submit_force(GenesisPersistWriter *w, const void *data)
{
    int r = genesis_persist_submit_force(w, data);
    if (r == 1) atomic_fetch_add(&g_submitted, 1);
    return r;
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
static void on_flushed(const char *p, const uint8_t *d, size_t n) { (void)p; (void)d; (void)n; g_callbacks++; }
static struct {
    uint32_t sram_legacy_size;
    const char *(*sram_filename)(void);
    void (*sram_loaded)(const char *, const uint8_t *, size_t, int);
    void (*sram_flushed)(const char *, const uint8_t *, size_t);
} g_game_spec = {0, NULL, on_loaded, on_flushed};
static struct { int replay_diagnostics; } g_app_config;
static int genesis_replay_playing(void) { return 0; }
static void genesis_replay_sram_flushed(void) {}
static unsigned genesis_rb_load_torn(void) { return 0; }   /* rb_state.c: the machine is whole */
static int genesis_replay_boot_sram(const char *p, void *d, size_t n, int *l)
{ (void)p; (void)d; (void)n; (void)l; return 1; }

#define genesis_atomic_file_store harness_store
#define genesis_persist_submit_force harness_submit_force
#include "sram_cut.inc"
#undef genesis_atomic_file_store
#undef genesis_persist_submit_force

static void report(const char *when)
{
    printf("%s writes=%d callbacks=%d dirty=%d io_pending=%d\n", when, atomic_load(&g_done), g_callbacks,
           s_sram_dirty, s_sram_io_pending);
    fflush(stdout);
}
static void game_writes(unsigned char seed)
{
    for (size_t i = 0; i < 64; i++) g_sram[2 * i + 1] = (unsigned char)(seed + i);
}
static void frame(uint32_t f, int settle)
{
    g_frame = f;
    if (g_drain) runner_sram_complete(1);   /* the main loop's per-frame drain, before the tick */
    atomic_store(&g_in_tick, 1);
    runner_sram_autosave_tick(f);
    atomic_store(&g_in_tick, 0);
    if (settle) while (atomic_load(&g_async_done) < atomic_load(&g_submitted)) nap_ms(1);
}
/* The main loop's exit path, then the final drain. */
static void exit_path(void)
{
    if (s_sram_active) {
        if (sram_content_hash() != s_sram_hash) s_sram_dirty = 1;
        if (s_sram_dirty) runner_sram_flush();
    }
    runner_sram_complete(1);
    (void)genesis_persist_destroy(s_sram_writer);
    s_sram_writer = NULL;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 3;
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    const char *c = argv[2];
    g_main = pthread_self();
    runner_sram_init_and_load("/roms/test.bin");
    if (g_loaded_seen != 0 || !s_sram_active || !s_sram_writer) return 3;
    memset(g_sram, 0, sizeof g_sram);
    memcpy(g_sram, "BLANK SAVE", 10);   /* the game initialises a blank save */
    if (!strcmp(c, "autosave") || !strcmp(c, "autosave_twice")) {
        uint32_t last = !strcmp(c, "autosave") ? 120 : 150;
        for (uint32_t f = 1; f <= last; f++) {
            if (f == 60 && last == 150) game_writes(0x80);
            frame(f, 1);
        }
        report("end");
    } else if (!strcmp(c, "store_fails") || !strcmp(c, "store_fails_drained")) {
        g_drain = !strcmp(c, "store_fails_drained");
        atomic_store(&g_fail, 1);
        for (uint32_t f = 1; f <= 300; f++) frame(f, 1);
        printf("failing tries=%d frames=", atomic_load(&g_started));
        for (int i = 0; i < g_tries; i++) printf("%s%u", i ? "," : "", g_try_frames[i]);
        printf("\n");
        atomic_store(&g_fail, 0);
        for (uint32_t f = 301; f <= 340; f++) frame(f, 1);
        report("end");
    } else if (!strcmp(c, "quit_inflight")) {
        atomic_store(&g_slow_after_first, 1);
        for (uint32_t f = 1; f <= 31; f++) frame(f, 1);
        frame(32, 0);
        game_writes(0xC0);
    } else if (!strcmp(c, "flush_joins")) {
        atomic_store(&g_slow, 1);
        if (harness_submit_force(s_sram_writer, sram_buf()) != 1) return 3;
        game_writes(0xC0);
    } else return 3;
    exit_path();
    report("done");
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
        cmd = [tool, std, "-O1", "-w", "-pthread", *inc, "-c", src, "-o", obj]
        p = subprocess.run([str(x) for x in cmd], capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(f"compile {src.name} failed\n{p.stderr}")
        objs.append(obj)
    exe = td / "harness"
    p = subprocess.run([str(x) for x in (cxx, *objs, "-pthread", "-o", exe)], capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"link failed\n{p.stderr}")
    return exe


def counts(out, when):
    m = re.search(rf"^{when} writes=(\d+) callbacks=(\d+) dirty=(\d+) io_pending=(\d+)$", out, re.M)
    return tuple(map(int, m.groups())) if m else None


def image(*seeds):
    img = bytearray(SRAM)
    img[:10] = b"BLANK SAVE"
    for seed in seeds:
        for i in range(64):
            img[2 * i + 1] = (seed + i) & 0xFF
    return bytes(img)


def judge(case, out, cur):
    if case in ("store_fails", "store_fails_drained"):
        # The thresholds follow from the retry schedule, not from a margin: the frame loop is deterministic (a
        # store is tried in the tick of a given frame number, never on a timer). The game's change is seen at
        # frame 1, so the first try is at frame 1 + 30 (the settle delay); each failed try restarts the 30-frame
        # wait, so the tries are at 31, 61, .., 271: at least 30 frames apart, so at most 9 in frames 1..300.
        # Before the fix the tries came one frame apart (31, 32, 33, .., 300: 270 tries).
        m = re.search(r"^failing tries=(\d+) frames=([\d,]*)$", out, re.M)
        frames = [int(x) for x in m.group(2).split(",") if x] if m else []
        gaps = [b - a for a, b in zip(frames, frames[1:])]
        spaced = bool(frames) and frames[0] >= 31 and all(g >= 30 for g in gaps)
        got = counts(out, "end")
        landed = got is not None and got[2:] == (0, 0) and cur == image()
        return (spaced and len(frames) <= 9 and landed,
                f"{len(frames)} store tries in 300 failing frames, want 1..9, the first at frame 31 or later and "
                f"each 30 or more frames after the one before (first frames {frames[:4]}, smallest gap "
                f"{min(gaps) if gaps else None}); after: (writes, completions, dirty, io_pending) = {got}, "
                f"file {'holds the save' if cur == image() else 'missing or differs'}")
    if case in ("autosave", "autosave_twice"):
        want = (1, 1, 0, 0) if case == "autosave" else (2, 2, 0, 0)
        img = image() if case == "autosave" else image(0x80)
        got = counts(out, "end")
        return got == want and cur == img, (f"(writes, completions, dirty, io_pending) = {got}, want {want}; "
                                            f"file {'matches' if cur == img else 'differs'}")
    newest, older = image(0xC0), image()
    what = "the newest image" if cur == newest else "the older image" if cur == older else "other bytes"
    return cur == newest, f"the file holds {what}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True, help="C compiler: a bare name is looked up on PATH")
    ap.add_argument("--cxx", required=True, help="C++ compiler: a bare name is looked up on PATH")
    args = ap.parse_args()
    if os.name == "nt":
        print("SKIP test_sram_autosave: POSIX only")
        return 77
    tools = []
    for t in (args.cc, args.cxx):
        found = shutil.which(t) if "/" not in t else str(Path(t).resolve())
        if not found:
            raise SystemExit(f"compiler not found: {t}")
        tools.append(found)
    cases = ["autosave", "autosave_twice", "quit_inflight", "flush_joins", "store_fails", "store_fails_drained"]
    root = Path(__file__).resolve().parents[2]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="genesis-sram-autosave-") as temp:
        td = Path(temp)
        exe = build(root, td, *tools)
        for case in cases:
            d = td / case
            d.mkdir()
            p = subprocess.run([str(exe), str(d), case], capture_output=True, text=True, timeout=60)
            if p.returncode:
                raise RuntimeError(f"{case}: harness exit {p.returncode}\n{p.stdout}{p.stderr}")
            srm = d / "test.srm"
            ok, why = judge(case, p.stdout, srm.read_bytes() if srm.exists() else None)
            print(f"{'ok  ' if ok else 'FAIL'} {case}" + ("" if ok else f": {why}"))
            bad += not ok
    if bad:
        print(f"sram_autosave: {bad} of {len(cases)} cases failed")
        return 1
    print(f"sram_autosave: all {len(cases)} cases passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
