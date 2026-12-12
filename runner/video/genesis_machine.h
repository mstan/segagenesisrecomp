/*
 * genesis_machine.h — clean-room own-backend: the Genesis "machine" that ties
 * our VDP + bus + superzazu Z80 together and runs the frame, replacing
 * the machine step. AGPL-free runtime teardown items #4/#5. Built behind
 * OWN_BACKEND; brought up incrementally (video first, then audio/interrupt
 * timing) against the clownmdemu oracle.
 *
 * The recompiled 68K still runs in glue.c's fiber; this scheduler drives it via
 * glue_run_game_chunk() and delivers our VDP's V/H interrupts through the
 * own-backend interrupt path (glue_own_interrupt).
 */
#ifndef GENESIS_MACHINE_H
#define GENESIS_MACHINE_H

#include <stdint.h>
#include "genesis_vdp.h"
#include "genesis_bus.h"
#include "z80.h"           /* superzazu (MIT) — the Z80 core, embedded directly */

typedef struct GenesisMachine {
    GVDP        vdp;
    GenesisBus  bus;
    z80         z80;                /* superzazu state incl. bus thunks (re-wired
                                       on load by machine_wire_pointers)        */
    uint32_t    z80_cycle_debt;     /* carry of Z80 cycles across scanlines    */
    uint32_t    master_cycle;       /* running master-clock cycle (audio stamp)*/
} GenesisMachine;

extern GenesisMachine g_machine;

/* Native CPU scheduler hook, implemented by glue.c. Use the fixed-width public
 * budget ABI on every host (uint_fast32_t is 64-bit on some platforms). */
void glue_run_game_chunk(uint32_t cycles);

/* Emit a rendered scanline (ARGB row) to the display. The host (main.c) copies
 * it into its framebuffer. */
typedef void (*GenesisScanlineSink)(void *user, int line, const uint32_t *argb, int width);
/* Optional synchronous indexed consumer. Palette/indices are current-row
 * borrowed inputs; callbacks must not mutate or advance the guest. The adapter
 * transparently forwards legacy ARGB and producer calls with the original user.
 * Existing hooks and callers retain their layout and ordinary ARGB contract. */
typedef struct GenesisIndexedSink {
    void *user;
    GenesisScanlineSink argb;
    void (*indexed)(void *user,int line,const uint8_t *indices,int width,const uint32_t *palette);
    int (*accepts)(void *user,int line,int width);
} GenesisIndexedSink;
void genesis_indexed_sink_adapter(void *ctx,int line,const uint32_t *argb,int width);

typedef const uint32_t *(*GenesisNativeRow)(void *ctx);
typedef struct GenesisScanlineProducer {
    /* Queried before rendering/status work: 1 enables custom output; bit 1
     * additionally requests immutable native layer capture for this row. */
    int (*enabled)(void *user);
    /* Supplies/delivers a complete row. Sprite status is evaluated first;
     * native_row lazily supplies the original ARGB image if required. */
    void (*render)(void *user, const GVDP *vdp, int line, int native_w,
                   GenesisNativeRow native_row, void *native_ctx,
                   const GVDPRasterRow *raster);
} GenesisScanlineProducer;

void machine_init(void);
/* Local change: set the console region register from the cartridge header (after g_rom is loaded). */
void machine_apply_header_region(void);
void machine_set_pad(int port, uint16_t buttons);  /* GPAD_* bits (12)         */
void machine_set_pad_type(int port, int six_button); /* 0 = 3-btn, 1 = 6-btn  */

/* Own-backend save states: snapshot/restore the whole machine (+ hidden Z80
 * ext bits), re-wiring internal pointers and derived caches on load. Returns
 * 1 on success. Raw-struct format, private to a build. */
#include <stdio.h>
int machine_save_state(FILE *f);
int machine_load_state(FILE *f);

/* Rollback snapshots (runner/rb_state.c). The machine image with every host
 * pointer zeroed (so the bytes are the digest domain as-is), the YM timer
 * clock g_snd_frame, the VDP's owed 68K DMA stall and, in Z80-recomp builds,
 * the recompiled Z80 state. save: dst NULL -> bytes needed. load rewires the
 * pointers and rebuilds the ARGB palette cache, like machine_load_state. */
#include <stddef.h>
size_t machine_rb_save(void *dst, size_t cap);
int    machine_rb_load(const void *src, size_t len);

/* Run the Z80 up to master cycle `master_now` of the current wall frame
 * (the 68K's STAMP_68K time) — glue.c calls it before every 68K access to the
 * Z80 domain made inside an atomically-executed interrupt handler, so the two
 * CPUs' handshakes see each other's progress. See genesis_machine.c. */
#include <stdint.h>
void machine_z80_sync_to(uint32_t master_now);
/* Monotonic executed-Z80-cycle count (progress witness, not simulation). */
uint64_t machine_z80_progress(void);
/* Local change: Z80 vblank IRQs asserted ahead of the scheduler (guest state).
 * See machine_z80_sync_to. */
uint32_t machine_z80_irq_early(void);
void machine_z80_set_irq_early(uint32_t n);
/* Process lifetime real interpreted instructions; excludes HALT refreshes. */
uint64_t machine_z80_interpreted_instructions(void);
/* [Z80-SYNC] counters: calls, runs, cycles run, halted advances, IRQ caps,
 * Z80 cycles that passed halted (68K owned the bus / reset) inside handlers. */
void machine_z80_sync_stats(uint64_t out[6]);

/* Run one full frame: per scanline, advance the 68K (fiber), step the Z80, tick
 * the VDP, deliver interrupts, and emit active scanlines via `sink`. */
void machine_run_frame(GenesisScanlineSink sink, void *user);
void machine_run_frame_ex(GenesisScanlineSink sink, void *user,
                          const GenesisScanlineProducer *producer);

#endif /* GENESIS_MACHINE_H */
