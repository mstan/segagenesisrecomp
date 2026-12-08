/* genesis_stage.h -- always-on frame stage split and unit counters.
 *
 * Every host thread-of-simulation instant is charged to exactly one stage:
 * gstage_enter() charges the time since the previous mark to the stage that
 * was running and makes `s` current; gstage_leave() charges the time since
 * the previous mark to the stage being left and restores the caller's
 * stage. Nesting is exclusive (a Z80 catch-up inside a 68K bus access is Z80
 * time, not 68K time), so the stages of one run sum to its whole wall time.
 * Ticks run without a scanline sink (rollback replays, the determinism
 * probe) charge a separate bank, so live and replayed work stay apart.
 *
 * Per-scanline stages (68K, Z80, VDP, row delivery) are marked only on every
 * GSTAGE_FINE_PERIOD-th tick; on the other ticks that work is charged to the
 * enclosing sim stage, and the report splits the sim group of every tick in
 * the measured proportions of the marked ticks. Frame-level stages (audio
 * synthesis, replay, audio out, present, rewind, netplay) are timed on every
 * tick. The counter is RDTSC on x86-64 (baseline ISA, no feature check
 * needed; ticks are converted to time by a wall-clock calibration over the
 * whole run) and the host monotonic clock elsewhere.
 *
 * Nothing here enters simulation or any digest. The report is printed once
 * at exit (genesis_stage_report).
 */
#ifndef GENESIS_STAGE_H
#define GENESIS_STAGE_H
#include <stdint.h>
#include <stdio.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
#include <intrin.h>
#define GSTAGE_RDTSC 1
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include <x86intrin.h>
#define GSTAGE_RDTSC 1
#else
#define GSTAGE_RDTSC 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GenesisStage {
    GSTAGE_HOST = 0,     /* loop, input, events, scripts, persistence: not otherwise named */
    GSTAGE_SIM,          /* sim_step bookkeeping, hooks, vblank service glue */
    GSTAGE_M68K,         /* recompiled 68K: game chunks and interrupt handlers (bus included) */
    GSTAGE_Z80,          /* Z80 execution: per-line slices and 68K-access catch-up */
    GSTAGE_VDP,          /* native scanline render / sprite evaluation */
    GSTAGE_TITLE_VIDEO,  /* row delivery: title producer / row sink (custom video), framebuffer write */
    GSTAGE_AUDIO_SYNTH,  /* YM2612 + PSG synthesis (frame drain) */
    GSTAGE_REPLAY,       /* feedback replay: input row, section serialisation and hash */
    GSTAGE_AUDIO_OUT,    /* mix at the internal rate, device bridge, WAV tap */
    GSTAGE_PRESENT,      /* texture upload, render, present */
    GSTAGE_PACER,        /* waiting for the frame deadline */
    GSTAGE_REWIND,       /* rewind snapshot capture */
    GSTAGE_NETPLAY,      /* netplay admission / transport (replayed ticks charge their own stages) */
    GSTAGE_M68K_FLOOR,   /* interpreted capsules, including RAM and IRQ handlers */
    GSTAGE_COUNT
} GenesisStage;

typedef enum GenesisUnit {
    GUNIT_TICKS = 0,         /* simulation ticks */
    GUNIT_Z80_INSNS,         /* Z80 instructions (interpreter path) */
    GUNIT_Z80_CYCLES,        /* Z80 cycles executed */
    GUNIT_VDP_ROWS,          /* native rows rendered */
    GUNIT_VDP_EVAL_ROWS,     /* rows sprite-evaluated only (no sink) */
    GUNIT_PRODUCER_ROWS,     /* rows produced by the title producer */
    GUNIT_FM_SAMPLES,        /* YM2612 output frames synthesised */
    GUNIT_PSG_SAMPLES,       /* PSG output frames synthesised */
    GUNIT_REPLAY_TICKS,      /* ticks recorded into the feedback replay */
    GUNIT_REWIND_CAPTURES,   /* rewind snapshots captured */
    GUNIT_AUDIO_FLUSHES,     /* audio blocks mixed */
    GUNIT_MIX_FRAMES,        /* frames mixed at the internal rate */
    GUNIT_PRESENTS,          /* pictures presented */
    GUNIT_RAM_CALLS,         /* RAM-resident code entries run by the interpreter */
    GUNIT_RAM_INSNS,         /* instructions interpreted for RAM-resident code */
    GUNIT_RAM_FAILURES,      /* RAM code the interpreter could not run */
    GUNIT_MISSES,            /* computed-dispatch misses (ROM targets with no native entry) */
    GUNIT_MISSES_SKIPPED,    /* misses not executed: floor declined, blacklisted, or target not runnable */
    GUNIT_FLOOR_RUNS,        /* misses executed by the Tier-3 floor */
    GUNIT_FLOOR_INSNS,       /* instructions interpreted by the floor */
    GUNIT_COUNT
} GenesisUnit;

extern GenesisStage g_gstage_cur;
extern uint64_t     g_gstage_mark;
extern int          g_gstage_bank;     /* 0 live, 1 unpresented (replayed) */
extern uint64_t     g_gstage_ticks[2][GSTAGE_COUNT];
extern uint64_t     g_gstage_fine_ticks[2][GSTAGE_COUNT];  /* the marked ticks only */
extern int          g_gstage_fine;     /* this tick marks per-scanline stages */
#define GSTAGE_FINE_PERIOD 8u
extern uint64_t     g_gunit[2][GUNIT_COUNT];

uint64_t genesis_stage_clock_portable(void);   /* host monotonic ticks */
uint64_t genesis_stage_clock_portable_hz(void);

static inline uint64_t gstage_now(void)
{
#if GSTAGE_RDTSC
    return __rdtsc();
#else
    return genesis_stage_clock_portable();
#endif
}

static inline void gstage_charge(uint64_t t)
{
    uint64_t d = t - g_gstage_mark;
    g_gstage_ticks[g_gstage_bank][g_gstage_cur] += d;
    if (g_gstage_fine) g_gstage_fine_ticks[g_gstage_bank][g_gstage_cur] += d;
    g_gstage_mark = t;
}

static inline GenesisStage gstage_enter(GenesisStage s)
{
    GenesisStage prev = g_gstage_cur;
    gstage_charge(gstage_now());
    g_gstage_cur = s;
    return prev;
}

static inline void gstage_leave(GenesisStage prev)
{
    gstage_charge(gstage_now());
    g_gstage_cur = prev;
}

/* Per-scanline marks: real transitions on marked ticks, no-ops otherwise. */
static inline GenesisStage gstage_enter_fine(GenesisStage s)
{
    return g_gstage_fine ? gstage_enter(s) : g_gstage_cur;
}
static inline void gstage_leave_fine(GenesisStage prev)
{
    if (g_gstage_fine) gstage_leave(prev);
}

/* Charge the elapsed time first, so a bank change never moves time across. */
static inline int gstage_set_bank(int bank)
{
    int prev = g_gstage_bank;
    gstage_charge(gstage_now());
    g_gstage_bank = bank ? 1 : 0;
    return prev;
}

/* Start / end of one tick's per-scanline marking window. */
static inline int gstage_set_fine(int fine)
{
    int prev = g_gstage_fine;
    gstage_charge(gstage_now());
    g_gstage_fine = fine;
    return prev;
}

static inline void gunit_add(GenesisUnit u, uint64_t n) { g_gunit[g_gstage_bank][u] += n; }

/* Path-audit facts the report cannot discover itself (set once at boot). */
typedef struct GenesisPathAudit {
    const char *vdp_plane_impl, *z80_impl, *digest_impl, *video_mode, *renderer;
    int trace_server, dev_trace, netplay_built, netplay_active;
    int replay_recording, rewind_enabled, rewind_interval;
    int hd_scale;
} GenesisPathAudit;
extern GenesisPathAudit g_gpath;

void genesis_stage_begin(void);                 /* start of the measured loop */
void genesis_stage_report(FILE *out, uint32_t frames);

#ifdef __cplusplus
}
#endif
#endif
