#!/usr/bin/env python3
"""Check that a state load stopped part-way never reaches the save file.

No game ROM and no title build are needed. Pass a C and a C++ compiler. The
test cuts two pieces out of the runner and compiles them together with a small
harness and the real recomp-persistence-core writer and atomic store:

  runner/rb_state.c  genesis_rb_save_untracked .. genesis_rb_load (the
                     serializer, the framing walk, the negative-control helper
                     and the loader) and, where the runner has it,
                     genesis_rb_load_tagged, run over a
                     three-section table the harness supplies: "ram" (4
                     bytes), "machine" (the cartridge SRAM) and "fm" (4
                     bytes), in that order. A "ram" or "fm" section holding
                     0xDEAD is rejected by its loader, after the framing has
                     passed, as a section loader does with contents it cannot
                     use;
  runner/main.c      the battery-save functions (the declarations,
                     sram_content_hash, runner_sram_completed ..
                     runner_sram_init_and_load and runner_sram_autosave_tick),
                     as test_sram_autosave.py cuts them, and the state-file
                     writers and readers (state_needs_exec_image ..
                     load_state_file, with the two magic constants). The
                     GROWNS4 machine writers are stubs that write and read the
                     three sections; the GROWNS3 image is the real
                     genesis_rb_save blob.

Every case starts with no save file; the game writes image A and the autosave
stores it by frame 40. Then:

  whole           a whole load of state B: the file holds B (baseline);
  torn            a load whose "fm" section is rejected after "machine" has
                  already replaced SRAM with T; 120 more frames: the file
                  still holds A;
  torn_exit       the same load, then at once the main loop's exit path (hash
                  check and runner_sram_flush): the file still holds A;
  torn_early      a load whose "ram" section is rejected (SRAM not yet
                  replaced); the game, running on, writes D into SRAM; 120
                  frames and the exit path: the file still holds A;
  torn_then_whole the torn load, 60 frames, then a whole load of B: the file
                  holds B (the mark clears; baseline for the clear);
  torn_then_same  the torn load, 60 frames, then a whole load whose SRAM is T
                  as well: the file holds T (the held change is stored once
                  the machine is whole, though SRAM did not change again);
  framing         a truncated blob of T: rejected before anything is written,
                  SRAM keeps A, nothing is marked; the game then writes C:
                  the file holds C (baseline);
  episodes        torn, torn, whole, torn: genesis_rb_load_torn() reads 1, 1,
                  0, 2, with one "[rb_state]" torn line per episode;
  torn_capture    the torn load, then a capture with genesis_rb_save (as the
                  rewind ring and netplay's snapshot ring take one each frame)
                  that records genesis_rb_load_torn(); 60 frames; the capture
                  is loaded back (through genesis_rb_load_tagged where the
                  runner has it, else genesis_rb_load); 120 frames and the
                  exit path: the file still holds A. The capture holds the
                  part-restored machine, so loading it must not clear the mark;
  clean_capture   a capture taken before the torn load is loaded back the
                  same way: the file holds A again with the mark clear
                  (baseline: a capture taken while whole loads as whole).
  torn_state_file, torn_state_file_own, torn_state_file_host
                  the torn load, then a state save to a slot and, 60 frames
                  later, a load of that slot (a title without a resume point,
                  which saves the GROWNS3 rewind image, one with a resume
                  point, GROWNS4, and one with a state_size callback, whose
                  host_state.h envelope the harness reduces to the three
                  sections); 120 frames and the exit path: the file
                  still holds A. A slot saved while torn would hold the
                  part-restored machine, so the save is refused;
  state_file_whole, state_file_whole_own, state_file_whole_host
                  the game writes B, a state is saved at once (before the
                  autosave stores B), then the torn load, 60 frames, and a
                  load of that slot: the machine is whole again, so the file
                  holds B with the mark clear, for every format (GROWNS4
                  and host_state.h restore outside genesis_rb_load).

Where the runner has genesis_rb_load_torn() (GENESIS_RB_HAS_LOAD_TORN), each
case also checks the value it reads at the end.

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

SRAM = 8192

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
#include "persist_writer.h"

#define GENESIS_HAS_RECOMP_NET 0
#define GENESIS_HD_JOBS 0
#define SRAM_BYTES 8192

static unsigned char g_sram[SRAM_BYTES];
static uint32_t g_ram4, g_fm4;
static char g_dir[1024];
static atomic_int g_submitted, g_async_done;
static pthread_t g_main;

static void nap_ms(long ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }

static int harness_store(const char *path, const void *data, size_t n)
{
    int ok = genesis_atomic_file_store(path, data, n);
    if (!pthread_equal(pthread_self(), g_main)) atomic_fetch_add(&g_async_done, 1);
    return ok;
}
static int harness_submit_force(GenesisPersistWriter *w, const void *data)
{
    int r = genesis_persist_submit_force(w, data);
    if (r == 1) atomic_fetch_add(&g_submitted, 1);
    return r;
}

/* The section table rb_state.c's loader walks. */
typedef struct RbSection {
    const char *name;
    size_t (*save)(void *dst, size_t cap);
    int    (*load)(const void *src, size_t len);
} RbSection;
static size_t ram_save(void *d, size_t c) { if (d && c >= 4) memcpy(d, &g_ram4, 4); return 4; }
static size_t fm_save(void *d, size_t c) { if (d && c >= 4) memcpy(d, &g_fm4, 4); return 4; }
static size_t sram_save(void *d, size_t c) { if (d && c >= SRAM_BYTES) memcpy(d, g_sram, SRAM_BYTES); return SRAM_BYTES; }
static int ram_load(const void *s, size_t n)
{
    uint32_t v; if (n != 4) return 0; memcpy(&v, s, 4);
    if (v == 0xDEAD) return 0;
    g_ram4 = v; return 1;
}
static int machine_load(const void *s, size_t n)
{
    if (n != SRAM_BYTES) return 0; memcpy(g_sram, s, n); return 1;
}
static int fm_load(const void *s, size_t n)
{
    uint32_t v; if (n != 4) return 0; memcpy(&v, s, 4);
    if (v == 0xDEAD) return 0;
    g_fm4 = v; return 1;
}
static const RbSection k_sections[] = {
    { "ram",     ram_save,  ram_load     },
    { "machine", sram_save, machine_load },
    { "fm",      fm_save,   fm_load      },
};
#define RB_NSEC (sizeof k_sections / sizeof k_sections[0])
static const char k_magic[4] = { 'G', 'R', 'B', '2' };
static void genesis_replay_snapshot_loaded(uint64_t token) { (void)token; }
static uint64_t genesis_replay_snapshot_saved(void) { return 0; }

/* What the cut functions use from the rest of the runner. */
static unsigned char *sram_buf(void) { return g_sram; }
static size_t sram_size(void) { return SRAM_BYTES; }
static int sram_battery_present(void) { return 1; }
static const char *exe_relative(const char *name)
{
    static char buf[1200];
    snprintf(buf, sizeof buf, "%s/%s", g_dir, name);
    return buf;
}
static void on_loaded(const char *p, const uint8_t *d, size_t n, int loaded) { (void)p; (void)d; (void)n; (void)loaded; }
static void on_flushed(const char *p, const uint8_t *d, size_t n) { (void)p; (void)d; (void)n; }
static struct { void (*presentation_reset)(void); } g_video = { NULL };
static struct {
    uint32_t sram_legacy_size;
    const char *(*sram_filename)(void);
    void (*sram_loaded)(const char *, const uint8_t *, size_t, int);
    void (*sram_flushed)(const char *, const uint8_t *, size_t);
    const __typeof__(g_video) *video;
    /* What the state-file cut reads (state_size stays 0: no host_state.h). */
    const char *(*state_unavailable_reason)(void);
    size_t (*state_size)(void);
    uint32_t resume_main_loop_pc, save_resume_pc;
    void (*on_state_loaded)(void);
} g_game_spec = {0, NULL, on_loaded, on_flushed, &g_video};
static struct { int replay_diagnostics; } g_app_config;
static int genesis_replay_playing(void) { return 0; }
static void genesis_replay_sram_flushed(void) {}
static int genesis_replay_boot_sram(const char *p, void *d, size_t n, int *l)
{ (void)p; (void)d; (void)n; (void)l; return 1; }

#include "rb_cut.inc"
size_t genesis_rb_bound(void) { return SRAM_BYTES + 64; }

/* What the state-file cut uses from the rest of main.c. The GROWNS4 machine
 * writers store the harness's three sections; g_ram is only carried along. */
uint8_t g_ram[0x010000];
static struct { uint32_t game_mode_addr; } g_game_layout;
static struct { int fired; } s_load_hold = {1};
static void cancel_load_hold(void) {}
static uint64_t SDL_GetPerformanceCounter(void) { return 1; }
static uint64_t SDL_GetTicks64(void) { return 2; }
static const char *resolve_runner_path(const char *p, char *b, size_t n) { (void)b; (void)n; return p; }
static void genesis_local_states_save_started(const char *p) { (void)p; }
static void genesis_local_states_clear(void) {}
static void genesis_replay_save_requested(void) {}
static void genesis_replay_file_loaded(const char *p) { (void)p; }
static void audio_discard_playback(void) {}
static void audio_event_queue_reset(void) {}
static void runner_state_notice(const char *m, const char *p) { (void)m; (void)p; }
static uint8_t glue_peek8(uint32_t a) { (void)a; return 0; }
static void glue_restart_game_fiber(uint32_t pc) { (void)pc; }
static int game_spec_resolve_save_resume_pc(const void *spec, int has_mode, uint8_t mode, uint32_t *pc)
{ (void)spec; (void)has_mode; (void)mode; *pc = 0; return 1; }
static void glue_save_state(FILE *f) { (void)f; }
static void glue_load_state(FILE *f) { (void)f; }
static int machine_save_state(FILE *f)
{
    return fwrite(&g_ram4, 4, 1, f) == 1 && fwrite(g_sram, SRAM_BYTES, 1, f) == 1 && fwrite(&g_fm4, 4, 1, f) == 1;
}
static int machine_load_state(FILE *f)
{
    return fread(&g_ram4, 4, 1, f) == 1 && fread(g_sram, SRAM_BYTES, 1, f) == 1 && fread(&g_fm4, 4, 1, f) == 1;
}
static int ym2612_save_state(FILE *f) { (void)f; return 1; }
static int ym2612_load_state(FILE *f) { (void)f; return 1; }
static int psg_save_state(FILE *f) { (void)f; return 1; }
static int psg_load_state(FILE *f) { (void)f; return 1; }
/* The host_state.h envelope (titles with a state_size callback), reduced to
 * the three sections: it restores outside genesis_rb_load, as GROWNS4 does. */
static size_t harness_state_size(void) { return 4; }
static int host_state_save(const char *p)
{
    FILE *f = fopen(p, "wb");
    int ok = f && machine_save_state(f);
    if (f && fclose(f)) ok = 0;
    return ok;
}
static int host_state_load(const char *p)
{
    FILE *f = fopen(p, "rb");
    int ok = f && machine_load_state(f) && fgetc(f) == EOF;
    if (f) fclose(f);
    return ok;
}
#include "state_cut.inc"

#define genesis_atomic_file_store harness_store
#define genesis_persist_submit_force harness_submit_force
#include "sram_cut.inc"
#undef genesis_atomic_file_store
#undef genesis_persist_submit_force

static unsigned torn_now(void)
{
#ifdef GENESIS_RB_HAS_LOAD_TORN
    return genesis_rb_load_torn();
#else
    return 0;
#endif
}
static void fill(unsigned char *img, unsigned char seed)
{
    memset(img, 0, SRAM_BYTES);
    for (size_t i = 0; i < 64; i++) img[2 * i + 1] = (unsigned char)(seed + i);
}
/* "GRB2", u32 section count, u64 token, then u32 length + bytes per section. */
static size_t blob(unsigned char *out, uint32_t ram, unsigned char seed, uint32_t fm)
{
    size_t p = 0; uint32_t nsec = 3, four = 4, sl = SRAM_BYTES; uint64_t token = 0;
    memcpy(out + p, "GRB2", 4); p += 4;
    memcpy(out + p, &nsec, 4); p += 4;
    memcpy(out + p, &token, 8); p += 8;
    memcpy(out + p, &four, 4); p += 4; memcpy(out + p, &ram, 4); p += 4;
    memcpy(out + p, &sl, 4); p += 4; fill(out + p, seed); p += SRAM_BYTES;
    memcpy(out + p, &four, 4); p += 4; memcpy(out + p, &fm, 4); p += 4;
    return p;
}
static unsigned char g_blob[SRAM_BYTES + 64];
static int load(uint32_t ram, unsigned char seed, uint32_t fm, int truncate)
{
    size_t n = blob(g_blob, ram, seed, fm);
    int ok = genesis_rb_load(g_blob, n - (truncate ? 1 : 0));
    printf("load ram=%#x seed=%#x fm=%#x truncate=%d -> %d torn=%u\n", ram, seed, fm, truncate, ok, torn_now());
    return ok;
}
/* A capture as a snapshot holder takes one: genesis_rb_save plus the torn
 * mark at that moment; loaded back as the holder loads it. */
static unsigned char g_cap[SRAM_BYTES + 64];
static size_t g_cap_len;
static unsigned g_cap_torn;
static void capture(void)
{
    g_cap_len = genesis_rb_save(g_cap, sizeof g_cap);
    g_cap_torn = torn_now();
    printf("capture %zu bytes torn=%u\n", g_cap_len, g_cap_torn);
}
static int load_capture(void)
{
#ifdef GENESIS_RB_HAS_LOAD_TAGGED
    int ok = genesis_rb_load_tagged(g_cap, g_cap_len, g_cap_torn);
#else
    int ok = genesis_rb_load(g_cap, g_cap_len);
#endif
    printf("load capture -> %d torn=%u\n", ok, torn_now());
    return ok;
}
static void frames(uint32_t *f, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        runner_sram_autosave_tick(++*f);
        while (atomic_load(&g_async_done) < atomic_load(&g_submitted)) nap_ms(1);
    }
}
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
    if (!s_sram_active || !s_sram_writer) return 3;
    uint32_t f = 0;
    fill(g_sram, 0xA0);                 /* the game writes image A */
    frames(&f, 40);                     /* stored by the autosave */
    if (!strcmp(c, "whole")) {
        if (!load(1, 0xB0, 1, 0)) return 3;
        frames(&f, 60);
    } else if (!strcmp(c, "torn")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 120);
    } else if (!strcmp(c, "torn_exit")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
    } else if (!strcmp(c, "torn_early")) {
        if (load(0xDEAD, 0x70, 1, 0)) return 3;
        fill(g_sram, 0xD0);             /* the game keeps running and saves */
        frames(&f, 120);
    } else if (!strcmp(c, "torn_then_whole")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 60);
        if (!load(1, 0xB0, 1, 0)) return 3;
        frames(&f, 60);
    } else if (!strcmp(c, "torn_then_same")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 60);
        if (!load(1, 0x70, 1, 0)) return 3;
        frames(&f, 60);
    } else if (!strcmp(c, "framing")) {
        if (load(1, 0x70, 1, 1)) return 3;
        fill(g_sram, 0xC0);
        frames(&f, 60);
    } else if (!strcmp(c, "episodes")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        if (load(0xDEAD, 0x70, 1, 0)) return 3;
        if (!load(1, 0xB0, 1, 0)) return 3;
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
    } else if (!strcmp(c, "torn_capture")) {
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 10);
        capture();
        if (!g_cap_len) return 3;
        frames(&f, 60);
        if (!load_capture()) return 3;
        frames(&f, 120);
    } else if (!strncmp(c, "torn_state_file", 15) || !strncmp(c, "state_file_whole", 16)) {
        char slot[1100];
        snprintf(slot, sizeof slot, "%s/slot.state", g_dir);
        g_game_spec.resume_main_loop_pc = strstr(c, "_own") ? 0x1000 : 0;   /* GROWNS4, else GROWNS3 */
        g_game_spec.state_size = strstr(c, "_host") ? harness_state_size : NULL;   /* host_state.h */
        int whole = c[0] == 's';
        if (whole) {
            fill(g_sram, 0xB0);         /* the game writes B; a state is saved at once */
            if (!runner_save_state_file(slot)) return 3;
        }
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 10);
        if (!whole) printf("state save while torn -> %d\n", runner_save_state_file(slot));
        frames(&f, 60);
        { int lr = load_state_file(slot); printf("state load -> %d torn=%u\n", lr, torn_now()); }
        frames(&f, 120);
    } else if (!strcmp(c, "clean_capture")) {
        capture();
        if (!g_cap_len) return 3;
        if (load(1, 0x70, 0xDEAD, 0)) return 3;
        frames(&f, 60);
        if (!load_capture()) return 3;
        frames(&f, 120);
    } else return 3;
    exit_path();
    printf("done torn=%u\n", torn_now());
    return 0;
}
'''


def cut(text, start, end, what):
    if text.count(start) != 1:
        raise RuntimeError(f"{what}: {start!r} occurs {text.count(start)} times")
    i = text.index(start)
    j = text.find(end, i)
    if j < 0:
        raise RuntimeError(f"{what}: no end")
    return text[i:j + len(end)]


def extract_rb(rb_c):
    """genesis_rb_save_untracked .. the end of genesis_rb_load, in file order,
    then genesis_rb_load_tagged where the runner has it."""
    start = "size_t genesis_rb_save_untracked(void *dst, size_t cap)\n{"
    head = cut(rb_c, start, "\nint genesis_rb_load(const void *src, size_t len)\n{", "rb_state.c: serializer")
    i = rb_c.index(head) + len(head)
    tail = rb_c[i:rb_c.index("\n}\n", i) + 3]
    tagged = "\nint genesis_rb_load_tagged(const void *src, size_t len, unsigned torn)\n{"
    if tagged in rb_c:
        tail += cut(rb_c, tagged, "\n}\n", "rb_state.c: genesis_rb_load_tagged")
    return head + tail


def extract_sram(main_c):
    """The battery-save code, in file order, from the declarations to the autosave tick."""
    decls = cut(main_c, "static char     s_sram_path[512]", "static int s_sram_io_pending;\n",
                "main.c: declarations")
    hash_fn = cut(main_c, "static uint64_t sram_content_hash(void)\n{", "\n}\n", "main.c: sram_content_hash")
    body = cut(main_c, "static void runner_sram_completed(",
               "\n    if(g_game_spec.sram_loaded)g_game_spec.sram_loaded(s_sram_path,sram_buf(),sram_size(),loaded);\n}\n",
               "main.c: runner_sram_completed .. runner_sram_init_and_load")
    tick = cut(main_c, "static void runner_sram_autosave_tick(uint32_t frame_num)\n{", "\n}\n",
               "main.c: runner_sram_autosave_tick")
    return "\n".join((decls, hash_fn, body, tick))


def extract_state(main_c):
    """The two state-file magics, then state_needs_exec_image .. the end of load_state_file
    (runner_save_state_file, the entry every state save takes, included)."""
    magic = cut(main_c, "static const char OWN_SAVE_MAGIC[8]", ";\n", "main.c: OWN_SAVE_MAGIC")
    magic_exec = cut(main_c, "static const char OWN_SAVE_MAGIC_EXEC[8]", ";\n", "main.c: OWN_SAVE_MAGIC_EXEC")
    end = "\nint runner_load_state_file(const char *path)\n{"
    body = cut(main_c, "static int state_needs_exec_image(void)\n{", end,
               "main.c: state_needs_exec_image .. load_state_file")[:-len(end)]
    return "\n".join((magic, magic_exec, body))


def build(root, td, cc, cxx):
    rd = lambda p: (root / p).read_text(encoding="utf-8", errors="surrogateescape")
    rb_cut = extract_rb(rd("runner/rb_state.c"))
    if "genesis_rb_load_torn" in rd("runner/rb_state.h"):
        rb_cut = "#define GENESIS_RB_HAS_LOAD_TORN 1\n" + rb_cut
    if "genesis_rb_load_tagged" in rd("runner/rb_state.h"):
        rb_cut = "#define GENESIS_RB_HAS_LOAD_TAGGED 1\n" + rb_cut
    (td / "rb_cut.inc").write_text(rb_cut, encoding="utf-8", errors="surrogateescape")
    (td / "sram_cut.inc").write_text(extract_sram(rd("runner/main.c")), encoding="utf-8",
                                     errors="surrogateescape")
    (td / "state_cut.inc").write_text(extract_state(rd("runner/main.c")), encoding="utf-8",
                                      errors="surrogateescape")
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
    return exe, "GENESIS_RB_HAS_LOAD_TORN" in rb_cut


def image(seed):
    img = bytearray(SRAM)
    for i in range(64):
        img[2 * i + 1] = (seed + i) & 0xFF
    return bytes(img)


NAMES = {0xA0: "A", 0xB0: "B", 0x70: "T", 0xC0: "C", 0xD0: "D"}
# case: (image the file must hold, torn value at the end)
WANT = {
    "whole": (0xB0, 0),
    "torn": (0xA0, 1),
    "torn_exit": (0xA0, 1),
    "torn_early": (0xA0, 1),
    "torn_then_whole": (0xB0, 0),
    "torn_then_same": (0x70, 0),
    "framing": (0xC0, 0),
    "episodes": (0xA0, 2),
    "torn_capture": (0xA0, 1),
    "clean_capture": (0xA0, 0),
    "torn_state_file": (0xA0, 1),
    "torn_state_file_own": (0xA0, 1),
    "state_file_whole": (0xB0, 0),
    "state_file_whole_own": (0xB0, 0),
    "torn_state_file_host": (0xA0, 1),
    "state_file_whole_host": (0xB0, 0),
}


def judge(case, out, err, cur, has_torn):
    seed, torn = WANT[case]
    held = next((NAMES[s] for s in NAMES if cur == image(s)), "other bytes" if cur is not None else "no file")
    why = []
    if cur != image(seed):
        why.append(f"the file holds {held}, want {NAMES[seed]}")
    if has_torn:
        m = re.search(r"^done torn=(\d+)$", out, re.M)
        got = int(m.group(1)) if m else None
        if got != torn:
            why.append(f"genesis_rb_load_torn() = {got}, want {torn}")
        if case == "episodes":
            reads = [int(x) for x in re.findall(r"^load .* torn=(\d+)$", out, re.M)]
            lines = len(re.findall(r"^\[rb_state\] load: section \S+ rejected after the load began", err, re.M))
            if reads != [1, 1, 0, 2] or lines != 2:
                why.append(f"torn reads {reads}, want [1, 1, 0, 2]; {lines} torn lines, want 2")
    return not why, "; ".join(why)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True, help="C compiler: a bare name is looked up on PATH")
    ap.add_argument("--cxx", required=True, help="C++ compiler: a bare name is looked up on PATH")
    args = ap.parse_args()
    if os.name == "nt":
        print("SKIP test_rb_load_torn: POSIX only")
        return 77
    tools = []
    for t in (args.cc, args.cxx):
        found = shutil.which(t) if "/" not in t else str(Path(t).resolve())
        if not found:
            raise SystemExit(f"compiler not found: {t}")
        tools.append(found)
    root = Path(__file__).resolve().parents[2]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="genesis-rb-load-torn-") as temp:
        td = Path(temp)
        exe, has_torn = build(root, td, *tools)
        if not has_torn:
            print("note: runner/rb_state.h has no genesis_rb_load_torn(); checking the save file only")
        for case in WANT:
            d = td / case
            d.mkdir()
            p = subprocess.run([str(exe), str(d), case], capture_output=True, text=True, timeout=60)
            if p.returncode:
                raise RuntimeError(f"{case}: harness exit {p.returncode}\n{p.stdout}{p.stderr}")
            srm = d / "test.srm"
            ok, why = judge(case, p.stdout, p.stderr, srm.read_bytes() if srm.exists() else None, has_torn)
            print(f"{'ok  ' if ok else 'FAIL'} {case}" + ("" if ok else f": {why}"))
            bad += not ok
    if bad:
        print(f"rb_load_torn: {bad} of {len(WANT)} cases failed")
        return 1
    print(f"rb_load_torn: all {len(WANT)} cases passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
