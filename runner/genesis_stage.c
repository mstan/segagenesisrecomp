/* genesis_stage.c -- always-on stage split, unit counters and the exit path
 * audit (see genesis_stage.h). Host-only: no value here reaches simulation. */
#include "genesis_stage.h"
#ifdef GENESIS_Z80_RECOMP
#include "z80_recomp.h"
#endif
#include <string.h>
#ifndef GENESIS_BUILD_PROFILE
#define GENESIS_BUILD_PROFILE "unspecified"
#endif
#ifndef GENESIS_EXECUTION_PROFILE
#define GENESIS_EXECUTION_PROFILE "hle"
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

GenesisStage g_gstage_cur = GSTAGE_HOST;
uint64_t     g_gstage_mark;
int          g_gstage_bank;
uint64_t     g_gstage_ticks[2][GSTAGE_COUNT];
uint64_t     g_gstage_fine_ticks[2][GSTAGE_COUNT];
int          g_gstage_fine;
uint64_t     g_gunit[2][GUNIT_COUNT];
GenesisPathAudit g_gpath;

static uint64_t s_begin_counter, s_begin_wall;
static int s_begun;

uint64_t genesis_stage_clock_portable(void)
{
#ifdef _WIN32
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return (uint64_t)v.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

uint64_t genesis_stage_clock_portable_hz(void)
{
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
#else
    return 1000000000ull;
#endif
}

void genesis_stage_begin(void)
{
    fprintf(stderr, "[PATH-AUDIT] startup profile=%s execution=%s; interpreter fallback linked\n",
            GENESIS_BUILD_PROFILE, GENESIS_EXECUTION_PROFILE);
    /* Boot work before the loop is not part of any frame. */
    memset(g_gstage_ticks, 0, sizeof g_gstage_ticks);
    memset(g_gstage_fine_ticks, 0, sizeof g_gstage_fine_ticks);
    g_gstage_fine = 0;
    memset(g_gunit, 0, sizeof g_gunit);
    g_gstage_cur = GSTAGE_HOST;
    g_gstage_bank = 0;
    s_begin_wall = genesis_stage_clock_portable();
    s_begin_counter = g_gstage_mark = gstage_now();
    s_begun = 1;
}

static const char *const k_stage_names[GSTAGE_COUNT] = {
    "host", "sim", "m68k", "z80", "vdp", "title_video", "audio_synth", "replay",
    "audio_out", "present", "pacer", "rewind", "netplay", "m68k_floor"
};
static const char *const k_unit_names[GUNIT_COUNT] = {
    "ticks", "z80_insns", "z80_cycles", "vdp_rows", "vdp_eval_rows", "producer_rows",
    "fm_samples", "psg_samples", "replay_ticks", "rewind_captures", "audio_flushes",
    "mix_frames", "presents", "ram_calls", "ram_insns", "ram_failures", "misses",
    "misses_skipped", "floor_runs", "floor_insns"
};

#if GSTAGE_RDTSC
#define GSTAGE_CLOCK_NAME "rdtsc"
#else
#define GSTAGE_CLOCK_NAME "monotonic"
#endif
/* Set per target by genesisrecomp_native_optimization (GenesisRecompOptimization.cmake). */
#if !defined(GENESIS_BUILD_IPO_MODE)
#define GENESIS_BUILD_IPO "not-set"
#elif GENESIS_BUILD_IPO_MODE
#define GENESIS_BUILD_IPO "on"
#else
#define GENESIS_BUILD_IPO "off"
#endif
#if !defined(GENESIS_BUILD_PGO_MODE)
#define GENESIS_BUILD_PGO "not-set"
#elif GENESIS_BUILD_PGO_MODE == 2
#define GENESIS_BUILD_PGO "use"
#elif GENESIS_BUILD_PGO_MODE == 1
#define GENESIS_BUILD_PGO "generate"
#else
#define GENESIS_BUILD_PGO "off"
#endif

static const char *s(const char *v) { return v && *v ? v : "?"; }

void genesis_stage_report(FILE *out, uint32_t frames)
{
    if (!s_begun || !out) return;
    (void)gstage_enter(g_gstage_cur);   /* charge the tail to the running stage */
    uint64_t wall = genesis_stage_clock_portable() - s_begin_wall;
    uint64_t counted = 0;
    for (int b = 0; b < 2; ++b)
        for (int i = 0; i < GSTAGE_COUNT; ++i) counted += g_gstage_ticks[b][i];
    /* The sim group of every tick, split in the proportions measured on the
     * marked ticks (each bank separately). Totals are unchanged. */
    static const int group[] = { GSTAGE_SIM, GSTAGE_M68K, GSTAGE_Z80, GSTAGE_VDP, GSTAGE_TITLE_VIDEO, GSTAGE_M68K_FLOOR };
    for (int b = 0; b < 2; ++b) {
        uint64_t all = 0, fine = 0;
        for (unsigned g = 0; g < sizeof group / sizeof group[0]; ++g) {
            all += g_gstage_ticks[b][group[g]];
            fine += g_gstage_fine_ticks[b][group[g]];
        }
        if (!fine) continue;
        uint64_t given = 0;
        for (unsigned g = 1; g < sizeof group / sizeof group[0]; ++g) {
            uint64_t v = (uint64_t)((double)g_gstage_fine_ticks[b][group[g]] * (double)all / (double)fine);
            g_gstage_ticks[b][group[g]] = v;
            given += v;
        }
        g_gstage_ticks[b][GSTAGE_SIM] = all > given ? all - given : 0;
    }
    double wall_s = (double)wall / (double)genesis_stage_clock_portable_hz();
    double tick_s = counted ? wall_s / (double)counted : 0.0;   /* calibrated over the run */
    double per = frames ? 1.0 / (double)frames : 0.0;
    uint64_t replayed = g_gunit[1][GUNIT_TICKS];

    fprintf(out, "[STAGES] frames=%u unpresented_ticks=%llu wall_ms=%.1f ms_per_frame=%.4f clock=%s "
                 "(exclusive; stages sum to the run; per-scanline split from every %uth tick)\n",
            frames, (unsigned long long)replayed, wall_s * 1000.0, frames ? wall_s * 1000.0 * per : 0.0,
            GSTAGE_CLOCK_NAME, GSTAGE_FINE_PERIOD);
    for (int b = 0; b < 2; ++b) {
        uint64_t bank = 0;
        for (int i = 0; i < GSTAGE_COUNT; ++i) bank += g_gstage_ticks[b][i];
        if (b == 1 && !bank) break;
        fprintf(out, "[STAGES] %s pct_of_run", b ? "unpresented" : "live");
        for (int i = 0; i < GSTAGE_COUNT; ++i)
            if (g_gstage_ticks[b][i] || !b)
                fprintf(out, " %s=%.2f", k_stage_names[i],
                        counted ? 100.0 * (double)g_gstage_ticks[b][i] / (double)counted : 0.0);
        fprintf(out, "\n[STAGES] %s us_per_frame", b ? "unpresented" : "live");
        for (int i = 0; i < GSTAGE_COUNT; ++i)
            if (g_gstage_ticks[b][i] || !b)
                fprintf(out, " %s=%.2f", k_stage_names[i], 1e6 * (double)g_gstage_ticks[b][i] * tick_s * per);
        fputc('\n', out);
    }
    for (int b = 0; b < 2; ++b) {
        if (b == 1 && !replayed) break;
        fprintf(out, "[UNITS] %s per_frame", b ? "unpresented" : "live");
        for (int i = 0; i < GUNIT_COUNT; ++i)
            fprintf(out, " %s=%.2f", k_unit_names[i], (double)g_gunit[b][i] * per);
        fprintf(out, "\n[UNITS] %s totals", b ? "unpresented" : "live");
        for (int i = 0; i < GUNIT_COUNT; ++i)
            fprintf(out, " %s=%llu", k_unit_names[i], (unsigned long long)g_gunit[b][i]);
        fputc('\n', out);
    }

    const GenesisPathAudit *p = &g_gpath;
    uint64_t u[GUNIT_COUNT];
    for (int i = 0; i < GUNIT_COUNT; ++i) u[i] = g_gunit[0][i] + g_gunit[1][i];
    fprintf(out, "[PATH-AUDIT] build profile=%s execution=%s config=%s ipo=%s pgo=%s trace_server=%d dev_trace=%d netplay_built=%d "
                 "vdp=%s z80=%s rb_digest=%s\n",
            GENESIS_BUILD_PROFILE, GENESIS_EXECUTION_PROFILE,
#ifdef NDEBUG
            "release",
#else
            "debug",
#endif
            GENESIS_BUILD_IPO, GENESIS_BUILD_PGO, p->trace_server, p->dev_trace, p->netplay_built,
            s(p->vdp_plane_impl), s(p->z80_impl), s(p->digest_impl));
    fprintf(out, "[PATH-AUDIT] code floor=always-on misses=%llu skipped=%llu floor_runs=%llu floor_insns=%llu "
                 "ram_calls=%llu ram_insns=%llu ram_failures=%llu%s\n",
            (unsigned long long)u[GUNIT_MISSES], (unsigned long long)u[GUNIT_MISSES_SKIPPED],
            (unsigned long long)u[GUNIT_FLOOR_RUNS], (unsigned long long)u[GUNIT_FLOOR_INSNS],
            (unsigned long long)u[GUNIT_RAM_CALLS], (unsigned long long)u[GUNIT_RAM_INSNS],
            (unsigned long long)u[GUNIT_RAM_FAILURES],
            u[GUNIT_MISSES_SKIPPED] || u[GUNIT_RAM_FAILURES] ? "  GAP: guest code was not executed" :
            u[GUNIT_FLOOR_INSNS] || u[GUNIT_RAM_INSNS] ? "  GAP: guest code was interpreted" : "");
    fprintf(out, "[PATH-AUDIT] services replay_recording=%d replay_ticks=%llu replay_unpresented=%llu "
                 "rewind=%d interval=%d captures=%llu netplay_active=%d\n",
            p->replay_recording, (unsigned long long)u[GUNIT_REPLAY_TICKS],
            (unsigned long long)g_gunit[1][GUNIT_REPLAY_TICKS], p->rewind_enabled, p->rewind_interval,
            (unsigned long long)u[GUNIT_REWIND_CAPTURES], p->netplay_active);
    fprintf(out, "[PATH-AUDIT] video mode=%s renderer=%s hd_scale=%d native_rows=%llu producer_rows=%llu "
                 "eval_only_rows=%llu presents=%llu\n",
            s(p->video_mode), s(p->renderer), p->hd_scale,
            (unsigned long long)u[GUNIT_VDP_ROWS], (unsigned long long)u[GUNIT_PRODUCER_ROWS],
            (unsigned long long)u[GUNIT_VDP_EVAL_ROWS], (unsigned long long)u[GUNIT_PRESENTS]);
#ifdef GENESIS_Z80_RECOMP
    fprintf(out, "[Z80-AOT] cycles=%llu native_steps=%llu fallback_steps=%llu fallback_unique_pcs=%u\n",
            (unsigned long long)z80_recomp_cycles(),
            (unsigned long long)z80_recomp_native_steps(),
            (unsigned long long)z80_recomp_fallback_steps(),
            z80_recomp_fallback_unique_pcs());
#endif
    fflush(out);
}
