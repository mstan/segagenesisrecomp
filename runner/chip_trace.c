/*
 * chip_trace.c — shared dev-only [CHIP-TRACE] ring (see chip_trace.h).
 * Compiled into BOTH the native and _oracle builds, but the ring + capture
 * exist ONLY when GEN_DEV_TRACE is defined (CMake option, default OFF):
 * prod builds carry the cheap stamp globals and no-op functions, no ring
 * memory, no dumps.
 */
#include "chip_trace.h"
#include <stdio.h>
#include "genesis_runtime.h"
#include "reverse_debug.h"

/* Stamp globals stay in all builds — plain scalar assignments on the write
 * path, used by the (gated) rings and harmless otherwise. */
int           g_snd_trace = 1;       /* master on/off (dev builds) */
unsigned long g_snd_frame = 0;
unsigned      g_snd_line  = 0;
unsigned long g_snd_vint  = 0;       /* cross-backend sync stamp (see chip_trace.h) */
unsigned long g_snd_mc    = 0;       /* per-frame master-cycle chip position (own backend) */
unsigned      g_snd_pcz   = 0;       /* writer attribution (Z80 PC / 0xFFFF=68K) */

#ifndef GEN_DEV_TRACE

void snd_trace_chip(int kind, uint8_t port, uint8_t val)
{ (void)kind; (void)port; (void)val; }

void chip_trace_dump(const char *path)
{
    (void)path;
    fprintf(stderr, "[CHIP] trace not compiled in (build with GEN_DEV_TRACE=ON)\n");
}

#else /* GEN_DEV_TRACE */

/* Skip the boot SMPS driver upload so the ring holds gameplay/demo writes,
 * not the one-time init blast. Must match genesis_machine.c's gate. */
#define SND_TRACE_START_FRAME 90u

typedef struct {
    uint32_t frame, wall, mc, m68k_func, a5, a6, d6;
    uint32_t ra, a0, d0, d1;        /* 68K return addr (A7[0]) + write operands */
    uint16_t line, pcz;
    uint8_t kind, port, val, pad;
} ChipEvt;
#define CHIP_RING_N 262144u          /* ~16 s of history at peak DAC rate */
static ChipEvt   g_chip_ring[CHIP_RING_N];
static unsigned  g_chip_head = 0;

void snd_trace_chip(int kind, uint8_t port, uint8_t val)
{
    if (!g_snd_trace || g_snd_frame < SND_TRACE_START_FRAME) return;
    ChipEvt *e = &g_chip_ring[g_chip_head++ & (CHIP_RING_N - 1u)];
    /* Stamp with vint (cross-backend sync key) AND wall frame (correlates with
     * the snd ring's 68KW/Z80W events, which are wall-stamped). */
    e->frame = (uint32_t)g_snd_vint; e->line = (uint16_t)g_snd_line;
    e->wall  = (uint32_t)g_snd_frame;
    e->mc    = (uint32_t)g_snd_mc;
    e->pcz   = (uint16_t)g_snd_pcz;
    /* Capture the issuing CPU context now, before the mixer drains the
     * queue and another CPU can replace the attribution globals. */
#if SONIC_REVERSE_DEBUG
    e->m68k_func = g_snd_pcz == 0xFFFFu ? g_rdb_current_func : 0;
#else
    e->m68k_func = 0;
#endif
    e->a5 = g_cpu.A[5]; e->a6 = g_cpu.A[6]; e->d6 = g_cpu.D[6];
    /* 68K-origin writes: the leaf write helper leaves the JSR return address on
     * top of the 68K stack, so A7[0] names the caller. D0/D1/A0 are the write
     * operands (register/data/table pointer). Meaningless for Z80-origin rows. */
    if (g_snd_pcz == 0xFFFFu) {
        e->ra = glue_peek32(g_cpu.A[7]) & 0xFFFFFFu;
        e->a0 = g_cpu.A[0]; e->d0 = g_cpu.D[0]; e->d1 = g_cpu.D[1];
    } else {
        e->ra = 0; e->a0 = 0; e->d0 = 0; e->d1 = 0;
    }
    e->kind  = (uint8_t)kind; e->port = port; e->val = val; e->pad = 0;
}

void chip_trace_dump(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[CHIP] dump: cannot open %s\n", path); return; }
    unsigned n = (g_chip_head < CHIP_RING_N) ? g_chip_head : CHIP_RING_N;
    for (unsigned i = n; i > 0; i--) {
        ChipEvt *e = &g_chip_ring[(g_chip_head - i) & (CHIP_RING_N - 1u)];
        /* mc=/wf=/pcz= go LAST so the existing parsers (chip_stream_diff.py
         * FM_RE, synth_replay sscanf) keep matching their prefix. */
        if (e->kind == CHIP_FM)
            fprintf(f, "f=%u sl=%u FM  p%u $%02X mc=%u wf=%u pcz=$%04X",
                    e->frame, e->line, e->port, e->val, e->mc, e->wall, e->pcz);
        else
            fprintf(f, "f=%u sl=%u PSG $%02X mc=%u wf=%u pcz=$%04X",
                    e->frame, e->line, e->val, e->mc, e->wall, e->pcz);
        fprintf(f, " pc68k=$%06X a5=$%08X a6=$%08X d6=$%08X ra=$%06X a0=$%08X d0=$%02X d1=$%02X\n",
                e->m68k_func, e->a5, e->a6, e->d6, e->ra, e->a0, e->d0 & 0xFF, e->d1 & 0xFF);
    }
    fclose(f);
    fprintf(stderr, "[CHIP] dumped %u events to %s\n", n, path);
}

#endif /* GEN_DEV_TRACE */
