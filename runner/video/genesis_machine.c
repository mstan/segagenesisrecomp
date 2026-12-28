/*
 * genesis_machine.c — clean-room own-backend scheduler (see genesis_machine.h).
 * Per-scanline frame loop driving the recompiled 68K (glue fiber), the superzazu
 * Z80, and our VDP, delivering V/H interrupts. Original implementation.
 */
#include "genesis_machine.h"
#include "genesis_remix.h"
#include "../game_spec.h"   /* local change: console_region */
#if GENESIS_HD_JOBS
#include "genesis_raster_jobs.h"
#endif
#ifdef GENESIS_Z80_RECOMP
#include "../z80_recomp.h"
#endif
#include "genesis_frame_pixels.h"
#include "genesis_dac.h"  /* authentic Genesis output-DAC color ladder */
#include "chip_trace.h"   /* [CHIP-TRACE] shared FM/PSG stream ring + g_snd_* globals */
#include "../genesis_stage.h"
#include <string.h>
#include <stdio.h>   /* [SND-TRACE] temporary sound-command lifecycle trace */

GenesisMachine g_machine;

/* ===================== [SND-TRACE] sound-command lifecycle =================
 * Always-on in-memory ring (no I/O in the hot path — PRINCIPLES #17/#18).
 * Auto-discovers the SMPS Z80 command mailbox by watching the 68K's *gameplay*
 * writes into Z80 RAM (boot upload skipped via the frame gate), and records
 * deposits, Z80 clears/sets, the V-int assert/accept phase, and BUSREQ windows.
 * Z80 *reads* are intentionally NOT recorded (idle polling storms the ring and
 * deposit+clear already tells consumed-vs-dropped). Dump via F9. Strip before
 * commit. */
/* g_snd_trace / g_snd_frame / g_snd_line now live in the shared chip_trace.c
 * (so the oracle build has them too). This scheduler still owns/advances
 * g_snd_frame + g_snd_line per scanline below. */
uint8_t       g_sndwatch[0x2000];    /* 1 = a gameplay 68K write touched this  */

#ifndef GEN_DEV_TRACE
/* Prod builds: no ring memory, no captures, dumps report "not compiled in".
 * (g_sndwatch stays zeroed — the bus checks it and never fires.) */
void snd_trace_68k_write(uint16_t off, uint8_t oldv, uint8_t newv,
                         int busreq, int reset_off)
{ (void)off; (void)oldv; (void)newv; (void)busreq; (void)reset_off; }
void snd_trace_z80(uint16_t off, uint8_t val, int is_write)
{ (void)off; (void)val; (void)is_write; }
void snd_trace_busreq(const char *what, int val) { (void)what; (void)val; }
void snd_trace_dump(const char *path)
{ (void)path; fprintf(stderr, "[SND] trace not compiled in (build with GEN_DEV_TRACE=ON)\n"); }
void z80_ram_dump(const char *path)
{ (void)path; fprintf(stderr, "[SND] z80 dump not compiled in (build with GEN_DEV_TRACE=ON)\n"); }
#else /* GEN_DEV_TRACE */
#define SND_TRACE_START_FRAME 90u    /* skip the boot driver upload            */

enum { SND_68KW = 1, SND_Z80W, SND_VASSERT, SND_VACCEPT, SND_BUS };
typedef struct {
    uint8_t  type, v1, v2, flags;    /* v1/v2: old/new or val or pending/iff   */
    uint16_t addr, pcz, line, pad;
    uint32_t frame;
    uint64_t master;
    const char *tag;                 /* BUS only: REQ / RESET_OFF / REQ-READack */
} SndEvt;
#define SND_RING_N 65536u
static SndEvt   g_snd_ring[SND_RING_N];
static unsigned g_snd_head = 0;
static SndEvt *snd_evt(uint8_t type) {
    SndEvt *e = &g_snd_ring[g_snd_head++ & (SND_RING_N - 1u)];
    e->type = type; e->frame = (uint32_t)g_snd_frame; e->line = (uint16_t)g_snd_line;
    e->master = g_machine.master_cycle;
    e->pcz = (uint16_t)g_machine.z80.pc;
    e->addr = 0; e->v1 = e->v2 = e->flags = 0; e->tag = 0;
    return e;
}

void snd_trace_68k_write(uint16_t off, uint8_t oldv, uint8_t newv,
                         int busreq, int reset_off)
{
    if (!g_snd_trace || g_snd_frame < SND_TRACE_START_FRAME) return;
    off &= 0x1FFFu;
    g_sndwatch[off] = 1;
    SndEvt *e = snd_evt(SND_68KW);
    e->addr = off; e->v1 = oldv; e->v2 = newv;
    e->flags = (uint8_t)((busreq ? 1 : 0) | (reset_off ? 2 : 0));
}
void snd_trace_z80(uint16_t off, uint8_t val, int is_write)
{
    if (!g_snd_trace || !is_write) return;     /* writes only (clears/sets) */
    SndEvt *e = snd_evt(SND_Z80W);
    e->addr = (uint16_t)(off & 0x1FFFu); e->v1 = val;
}
void snd_trace_busreq(const char *what, int val)
{
    if (!g_snd_trace || g_snd_frame < SND_TRACE_START_FRAME) return;
    SndEvt *e = snd_evt(SND_BUS);
    e->v1 = (uint8_t)val; e->tag = what;
}

/* Dump the ring oldest->newest to a file (called from the F9 handler). */
void snd_trace_dump(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[SND] dump: cannot open %s\n", path); return; }
    unsigned n = (g_snd_head < SND_RING_N) ? g_snd_head : SND_RING_N;
    for (unsigned i = n; i > 0; i--) {
        SndEvt *e = &g_snd_ring[(g_snd_head - i) & (SND_RING_N - 1u)];
        switch (e->type) {
        case SND_68KW:
            fprintf(f, "f=%u sl=%u mc=%llu 68KW   z80[$%04X] $%02X->$%02X busreq=%d reset=%d\n",
                    e->frame, e->line, (unsigned long long)e->master, e->addr, e->v1, e->v2,
                    (e->flags & 1) ? 1 : 0, (e->flags & 2) ? 1 : 0); break;
        case SND_Z80W:
            fprintf(f, "f=%u sl=%u mc=%llu Z80W   pcz=$%04X z80[$%04X]=$%02X\n",
                    e->frame, e->line, (unsigned long long)e->master, e->pcz, e->addr, e->v1); break;
        case SND_VASSERT:
            fprintf(f, "f=%u sl=%u mc=%llu VINT-ASSERT pcz=$%04X pending_was=%d iff1=%d\n",
                    e->frame, e->line, (unsigned long long)e->master, e->pcz, e->v1, e->v2); break;
        case SND_VACCEPT:
            fprintf(f, "f=%u sl=%u mc=%llu VINT-ACCEPT pcz=$%04X\n",
                    e->frame, e->line, (unsigned long long)e->master, e->pcz); break;
        case SND_BUS:
            fprintf(f, "f=%u sl=%u mc=%llu BUS    %s=%d\n",
                    e->frame, e->line, (unsigned long long)e->master, e->tag ? e->tag : "?", e->v1); break;
        }
    }
    fclose(f);
    fprintf(stderr, "[SND] dumped %u events to %s\n", n, path);
}

/* [SND-TRACE] one-shot Z80 RAM dump (the uploaded SMPS driver image) so the
 * sync-wait loop the Z80 sits in at vblank can be disassembled. */
void z80_ram_dump(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[SND] z80 dump: cannot open %s\n", path); return; }
    fwrite(g_machine.bus.z80_ram, 1, sizeof(g_machine.bus.z80_ram), f);
    fclose(f);
    fprintf(stderr, "[SND] dumped Z80 RAM (%u bytes) to %s\n",
            (unsigned)sizeof(g_machine.bus.z80_ram), path);
}
#endif /* GEN_DEV_TRACE */

/* The [CHIP-TRACE] FM/PSG register-write ring (snd_trace_chip / chip_trace_dump)
 * lives in the shared runner/chip_trace.c; both builds are captured by the
 * audio_event_push tap in audio/event_queue.c. */

/* Writer attribution: the Z80 PC for Z80-origin FM/PSG pushes (genesis_bus.c
 * sets g_snd_pcz from this at each push site; cheap scalar, all builds). */
uint32_t machine_z80_pc(void)
{
#ifdef GENESIS_Z80_RECOMP
    return (uint32_t)z80_recomp_pc();
#else
    return (uint32_t)g_machine.z80.pc;
#endif
}

/* glue.c hooks (recompiled-68K fiber + own-backend interrupt delivery). */
extern void glue_own_interrupt(int level, GVDP *vdp);
extern int  glue_own_hint_service_latched(GVDP *vdp);
extern int  glue_own_vint_service_latched(GVDP *vdp);  /* deliver a V-int latched while 68K IRQs were masked */

/* ARGB palette cache: CRAM normal/shadow/highlight, the black-bar sentinel,
 * then optional host-owned colors. Only the first 192 entries come from
 * guest CRAM; host colors are copied after drawing each row. All output
 * indices still use the same branch-free lookup. */
static uint32_t s_cram_argb[GVDP_OUTPUT_PALETTE_SIZE];

/* lvl: 0 = normal, 1 = shadow, 2 = highlight (matches GENESIS_DAC_*). Uses the
 * authentic nonlinear Genesis DAC ladder (genesis_dac.h), not linear ×36. */
static uint32_t bgr9_to_argb(uint16_t c, int lvl)
{
    return genesis_dac_cram_to_argb(c, lvl);
}
static void colour_cb(void *u, unsigned idx, uint16_t bgr9)
{
    (void)u;
    if (idx >= GVDP_CRAM_ENTRIES) return;
    s_cram_argb[idx]                          = bgr9_to_argb(bgr9, 0);
    s_cram_argb[idx + GVDP_PALETTE_SHADOW]    = bgr9_to_argb(bgr9, 1);
    s_cram_argb[idx + GVDP_PALETTE_HIGHLIGHT] = bgr9_to_argb(bgr9, 2);
}

/* VDP DMA source reads come from our own bus. */
static uint16_t vdp_bus_read(void *u, uint32_t a) { (void)u; return gbus_read16(&g_machine.bus, a); }

/* Z80 core memory callbacks -> Z80-side bus (superzazu signatures). The
 * Genesis Z80 has no separate I/O space wired up; port IN/OUT collapse onto
 * the memory bus using the 16-bit BC port address (no Genesis game driver
 * executes IN/OUT). */
static uint8_t z80_read (void *u, uint16_t a)            { return gbus_z80_read((GenesisBus *)u, a); }
static void    z80_write(void *u, uint16_t a, uint8_t v) { gbus_z80_write((GenesisBus *)u, a, v); }
static uint8_t z80_port_in(z80 *z, uint8_t port)
{
    return gbus_z80_read((GenesisBus *)z->userdata, (uint16_t)((z->b << 8) | port));
}
static void z80_port_out(z80 *z, uint8_t port, uint8_t value)
{
    gbus_z80_write((GenesisBus *)z->userdata, (uint16_t)((z->b << 8) | port), value);
}

/* Z80 reset-line pulse: restart at $0000 with interrupts disabled, leaving the
 * general-purpose registers (hardware /RESET behaviour). */
static void z80_own_reset(z80 *z)
{
    z->pc = 0;
    z->iff1 = z->iff2 = 0;
    z->halted = 0;
    z->interrupt_mode = 0;
    z->iff_delay = 0;
    z->int_pending = z->nmi_pending = 0;
    z->int_data = 0xFF;    /* IM1 ignores the data bus */
}

/* Pointer wiring shared by machine_init and machine_load_state (a raw struct
 * restore clobbers the function/user pointers with the saving process's). */
static void machine_wire_pointers(void)
{
    g_machine.vdp.bus_read       = vdp_bus_read;
    g_machine.vdp.colour_updated = colour_cb;
    g_machine.bus.vdp            = &g_machine.vdp;
    g_machine.z80.read_byte      = z80_read;
    g_machine.z80.write_byte     = z80_write;
    g_machine.z80.port_in        = z80_port_in;
    g_machine.z80.port_out       = z80_port_out;
    g_machine.z80.userdata       = &g_machine.bus;
}

void machine_init(void)
{
    memset(&g_machine, 0, sizeof(g_machine));
    machine_z80_set_irq_early(0);   /* Local change */
    gvdp_init(&g_machine.vdp);
    gbus_init(&g_machine.bus, &g_machine.vdp);
    z80_init(&g_machine.z80);       /* superzazu power-on defaults */
    z80_own_reset(&g_machine.z80);
    machine_wire_pointers();
#ifdef GENESIS_Z80_RECOMP
    z80_recomp_init();
    z80_recomp_mirror_to_interpreter(&g_machine.z80);
#endif
    /* Widescreen black-bar pillarbox colour (opaque black). */
    s_cram_argb[GVDP_WS_BAR_INDEX] = 0xFF000000u;
}

/* Local change: report the console region the cartridge header asks for.
 * The bus powers up as an overseas NTSC console ($80). A Japan-only cartridge
 * (header region "J", or new-style hex "1") checks the $A10001 version
 * register and refuses to run there; Thunder Force IV (Japan) shows its region
 * lock-out screen. Japan-only carts get a domestic NTSC console ($00). Any
 * header that allows the US or Europe keeps the default, and PAL is not
 * selected (the runner models NTSC timing only). Call after g_rom is loaded. */
extern uint8_t g_rom[0x400000];
void machine_apply_header_region(void)
{
    /* Local change: a region the port names (from the ROM file's region tag,
     * see dragdrop/genesis_dragdrop.py) wins over the header's. */
    if (g_game_spec.console_region == 'J') { g_machine.bus.version = 0x00; return; }
    if (g_game_spec.console_region == 'U') { g_machine.bus.version = 0x80; return; }
    char r[4];
    for (int i = 0; i < 3; i++) r[i] = (char)g_rom[0x1F0 + i];
    r[3] = 0;
    int japan = 0, overseas = 0;
    for (int i = 0; i < 3; i++) {
        char c = r[i];
        if (c == 'J') japan = 1;
        else if (c == 'U' || c == 'E' || c == 'A' || c == 'B') overseas = 1;
    }
    /* New-style single hex digit: bit0 Japan, bit2 Americas, bit3 Europe. */
    if (!japan && !overseas && ((r[0] >= '0' && r[0] <= '9') || (r[0] >= 'A' && r[0] <= 'F')) &&
        (r[1] == ' ' || r[1] == 0)) {
        int v = (r[0] <= '9') ? r[0] - '0' : r[0] - 'A' + 10;
        japan = v & 1; overseas = (v & 0xC) != 0;
    }
    if (japan && !overseas) g_machine.bus.version = 0x00;
}

/* ---- Own-backend save states ----------------------------------------------
 * Snapshot/restore the whole machine (VDP incl. VRAM/CRAM/VSRAM, bus incl.
 * Z80 RAM + SRAM, full superzazu Z80 core state — the embedded struct now
 * carries everything, no side blob). The format is a raw struct image,
 * private to a build. main.c owns the file container. */
/* g_snd_frame is the YM2612 timer clock (genesis_bus.c ym_abs_*_stamp:
 * absolute time = g_snd_frame * frame + stamp) as well as a trace counter.
 * Timer deadlines saved inside the bus are absolute in that clock, so a state
 * that restored them without the clock put every timer in the wrong frame
 * (found 2026-09-25, rollback audit). Both the quickstate and the rollback
 * snapshot now carry it. */
int machine_save_state(FILE *f)
{
    if (fwrite(&g_machine, sizeof g_machine, 1, f) != 1) return 0;
    { uint64_t clk = (uint64_t)g_snd_frame;
      if (fwrite(&clk, sizeof clk, 1, f) != 1) return 0; }
#ifdef GENESIS_Z80_RECOMP
    if (fwrite(&g_z80, sizeof g_z80, 1, f) != 1) return 0;
#endif
    return 1;
}

int machine_load_state(FILE *f)
{
    const GenesisSramGeometry geometry = gbus_sram_geometry(&g_machine.bus);
#if GENESIS_HD_JOBS
    /* Even a short fread can partially overwrite the hardware image. */
    gvdp_hd_reset();
#endif
    if (fread(&g_machine, sizeof g_machine, 1, f) != 1) return 0;
    gbus_sram_restore_geometry(&g_machine.bus, geometry);
    { uint64_t clk = 0;
      if (fread(&clk, sizeof clk, 1, f) != 1) return 0;
      g_snd_frame = (unsigned long)clk; }
#ifdef GENESIS_Z80_RECOMP
    if (fread(&g_z80, sizeof g_z80, 1, f) != 1) return 0;
#endif
    machine_wire_pointers();
#ifdef GENESIS_Z80_RECOMP
    z80_recomp_mirror_to_interpreter(&g_machine.z80);
#endif
    /* Rebuild the ARGB palette cache from restored CRAM (the cache is a
     * derived file-static, not part of the snapshot). */
    for (unsigned i = 0; i < GVDP_CRAM_ENTRIES; i++)
        colour_cb(NULL, i, g_machine.vdp.cram[i]);
    return 1;
}

/* ---- Rollback snapshots (see genesis_machine.h) --------------------------- */
typedef struct MachineRbTail {
    uint64_t snd_frame;       /* YM timer clock (see machine_save_state) */
    uint32_t snd_line;
    uint32_t pending_stall;   /* VDP DMA stall owed to the 68K */
    uint32_t unlimited_sprites; /* game-set sprite-limit bypass (status flags) */
    uint32_t fifo_backlog, fifo_time;   /* Local change: VDP write FIFO */
} MachineRbTail;

static void machine_scrub_pointers(GenesisMachine *m)
{
    m->vdp.bus_read = NULL;       m->vdp.bus_read_user = NULL;
    m->vdp.colour_updated = NULL; m->vdp.colour_updated_user = NULL;
    m->bus.vdp = NULL;
    m->z80.read_byte = NULL;  m->z80.write_byte = NULL;
    m->z80.port_in = NULL;    m->z80.port_out = NULL;
    m->z80.userdata = NULL;
}

size_t machine_rb_save(void *dst, size_t cap)
{
    size_t need = sizeof(GenesisMachine) + sizeof(MachineRbTail);
#ifdef GENESIS_Z80_RECOMP
    need += sizeof g_z80;
#endif
    if (!dst) return need;
    if (cap < need) return 0;
    uint8_t *o = (uint8_t *)dst;
    memcpy(o, &g_machine, sizeof g_machine);
    machine_scrub_pointers((GenesisMachine *)o);
    o += sizeof g_machine;
    MachineRbTail t;
    memset(&t, 0, sizeof t);
    t.snd_frame = (uint64_t)g_snd_frame;
    t.snd_line = (uint32_t)g_snd_line;
    t.pending_stall = gvdp_rb_pending_stall();
    t.unlimited_sprites = (uint32_t)gvdp_unlimited_sprites();
    gvdp_rb_fifo(&t.fifo_backlog, &t.fifo_time);   /* Local change */
    memcpy(o, &t, sizeof t);
    o += sizeof t;
#ifdef GENESIS_Z80_RECOMP
    memcpy(o, &g_z80, sizeof g_z80);
#endif
    return need;
}

int machine_rb_load(const void *src, size_t len)
{
    if (!src || len != machine_rb_save(NULL, 0)) return 0;
#if GENESIS_HD_JOBS
    gvdp_hd_reset();
#endif
    const uint8_t *i = (const uint8_t *)src;
    const GenesisSramGeometry geometry = gbus_sram_geometry(&g_machine.bus);
    GVDP_BusReadWord br = g_machine.vdp.bus_read;
    void *bru = g_machine.vdp.bus_read_user;
    GVDP_ColourUpdated cu = g_machine.vdp.colour_updated;
    void *cuu = g_machine.vdp.colour_updated_user;
    memcpy(&g_machine, i, sizeof g_machine);
    gbus_sram_restore_geometry(&g_machine.bus, geometry);
    i += sizeof g_machine;
    machine_wire_pointers();
    g_machine.vdp.bus_read = br;       g_machine.vdp.bus_read_user = bru;
    g_machine.vdp.colour_updated = cu; g_machine.vdp.colour_updated_user = cuu;
    MachineRbTail t;
    memcpy(&t, i, sizeof t);
    i += sizeof t;
    g_snd_frame = (unsigned long)t.snd_frame;
    g_snd_line = t.snd_line;
    gvdp_rb_set_pending_stall(t.pending_stall);
    gvdp_set_unlimited_sprites((int)t.unlimited_sprites);
    gvdp_rb_set_fifo(t.fifo_backlog, t.fifo_time);   /* Local change */
#ifdef GENESIS_Z80_RECOMP
    memcpy(&g_z80, i, sizeof g_z80);
    z80_recomp_mirror_to_interpreter(&g_machine.z80);
#endif
    for (unsigned c = 0; c < GVDP_CRAM_ENTRIES; c++)
        colour_cb(NULL, c, g_machine.vdp.cram[c]);
    return 1;
}

void machine_set_pad(int port, uint16_t buttons)
{
    if (port >= 0 && port < 2) {
        g_machine.bus.pad[port] = buttons;
        /* New read burst this frame: clear the 6-button TH edge counter so the
         * controller protocol restarts from the 3-button reads (models the
         * ~1.5ms hardware timeout between bursts). */
        g_machine.bus.pad_th_count[port] = 0;
        g_machine.bus.pad_th_prev[port]  = g_machine.bus.io_data[port] & 0x40;
    }
}

void machine_set_pad_type(int port, int six_button)
{
    if (port >= 0 && port < 2) g_machine.bus.pad_type[port] = six_button ? 1 : 0;
}

/* NTSC raster timing. */
#define LINES_TOTAL     262
#define MASTER_PER_LINE 3420u
#define M68K_PER_LINE   488u
/* Local change: on hardware the V-int follows the vblank status flag by 788
 * master cycles (~112 68K cycles) on the first vblank line; see
 * machine_run_frame_ex. */
#define M68K_VINT_DELAY 112u
/* The Z80 on Mega Drive hardware runs at 3.58 MHz = master/15, NOT the 68K's
 * 7.6 MHz: 3420/15 = 228 master cycles per Z80 cycle. (An earlier local change
 * to 488 = master/7 claimed the Z80 shared the 68K clock; that ran every
 * Z80-driven driver at 2.14x real speed and made real-time sound drivers play
 * their YM2612+PSG streams ~2x too fast. Reverted 8 Dec 2026.) */
#define Z80_PER_LINE    228u
#define MASTER_PER_Z80  (MASTER_PER_LINE / Z80_PER_LINE)   /* 3420/228 = 15 master/Z80 cyc */

/* ---- Audio write stamping -------------------------------------------------
 * FM/PSG register writes are NOT applied to the chips here. They are pushed
 * onto the shared cycle-stamped audio event queue (audio/event_queue.c) by
 * genesis_bus.c, and audio_mixer_drain() (main.c, once per wall frame) sorts
 * them by stamp and advances the chips BETWEEN writes — the same proven
 * architecture the clownmdemu gold-ref uses.
 *
 * Why not advance the chips live at each write (the previous design): the
 * Sonic 1 sound driver is 68K SMPS running inside the V-int handler, which
 * this scheduler executes as one atomic lump at the vblank line. A live
 * chip-position cursor is FROZEN for that whole driver tick, so every write
 * of the tick (including key-off->key-on retriggers) landed at the SAME
 * chip cycle. ymfm detects key edges at its per-sample envelope clock, so
 * zero-sample-spaced off->on pairs never retriggered: faint / missing /
 * tail-only notes (measured: 100% of $28 off->on pairs at gap 0, 2-6 kHz
 * band at 0.03-0.25x the reference in SFX windows).
 *
 * Stamp sources (master cycles since wall-frame start):
 *   Z80-origin writes : s_line_base + s_z80_off (raster position).
 *   68K-origin writes : g_audio_cycle_counter * 7 (per-instruction counter
 *                       bumped by generated code — keeps advancing through
 *                       the V-int handler, which is what restores real
 *                       spacing inside the driver tick), PLUS
 *                       g_68k_stamp_rebase (glue.c): during interrupt
 *                       handlers the counter sits wherever the main loop
 *                       parked, so the handler's writes are re-based to
 *                       start at the raster cursor of delivery — the 68K
 *                       SMPS driver tick lands at the vblank line on the
 *                       frame timeline, as on hardware, instead of 100+
 *                       lines early amid the Z80's DAC byte stream.
 * The two axes interleave; the mixer's stable stamp sort plus its FM
 * address/data pair guard (mixer.c) keep cross-axis interleaving safe —
 * a foreign write can never split a (latch, data) pair. */
static uint32_t s_line_base   = 0;   /* master cycle at the start of the current scanline   */
static uint32_t s_z80_off     = 0;   /* progress within the scanline, in master cycles      */

/* Stamp for Z80-origin chip writes (called from genesis_bus.c). */
uint32_t machine_z80_stamp(void)
{
    return s_line_base + s_z80_off;
}

/* Z80 position bookkeeping. Within scanline L the Z80 has executed up to
 * line-relative Z80 cycle (s_z80_line_target + z80_cycle_debt), i.e. master
 * cycle s_line_base + that * MASTER_PER_Z80: s_z80_line_target is 0 until this
 * line's step_z80 slice and Z80_PER_LINE after it. It is re-derived at every
 * scanline start, so it is never live across a wall-frame boundary (where
 * snapshots, rollback digests and co-sim hashes sample) and carries no state;
 * z80_cycle_debt, which does, is already part of the machine image. */
static uint32_t s_z80_line_target = 0;
/* Monotonic count of Z80 cycles executed by this process. Progress witness
 * for glue.c's bounded no-progress poll fallback, compared only within one
 * interrupt service; never feeds simulation otherwise. */
static uint64_t s_z80_progress = 0;
/* Host lifetime diagnostic: not guest state and never restored or rewound. */
static uint64_t s_z80_interpreted_instructions;
/* [Z80-SYNC] always-on counters (see machine_z80_sync_to). */
static uint64_t s_z80_sync_calls, s_z80_sync_runs, s_z80_sync_cycles,
                s_z80_sync_halted, s_z80_sync_halted_cycles, s_z80_sync_capped,
                s_z80_sync_early_irqs;
/* Local change: Z80 vblank IRQs machine_z80_sync_to asserted for a running
 * Z80 that an interrupt handler carried past the point where the scheduler
 * asserts it. The scheduler skips that many of its own assertions. Guest
 * state: saved with glue's scheduler state (machine_z80_irq_early). */
static uint32_t s_z80_irq_early = 0;
uint32_t machine_z80_irq_early(void) { return s_z80_irq_early; }
void machine_z80_set_irq_early(uint32_t n) { s_z80_irq_early = n; }

/* Z80 can execute now: not held in reset and the 68K does not own its bus.
 * Applies a reset pulse the 68K made while it was halted. */
static int z80_ready(GenesisMachine *m)
{
    if (!m->bus.z80_reset_off || m->bus.z80_busreq) return 0;   /* Z80 halted */
    /* The 68K pulsed the Z80 reset line while halted — restart the core at
     * $0000 now that it's released, so it runs the freshly-uploaded driver
     * from its entry point (not from a stale, pre-upload PC). */
    if (m->bus.z80_reset_pending) {
#ifdef GENESIS_Z80_RECOMP
        z80_recomp_reset();
        z80_recomp_mirror_to_interpreter(&m->z80);
#else
        z80_own_reset(&m->z80);
#endif
        m->bus.z80_reset_pending = 0;
    }
    return 1;
}

static void z80_assert_vblank_irq(GenesisMachine *m)
{
#ifdef GENESIS_Z80_RECOMP
    (void)m;
    z80_recomp_assert_irq();
#else
    m->z80.int_pending = 1;   /* level-triggered vblank IRQ assert */
#endif
}

/* Execute Z80 instructions from line-relative cycle `done` until it reaches
 * `target`; returns the cycle reached (>= target: the last instruction may
 * overshoot). Each instruction's chip writes stamp at its start cycle. */
static uint32_t z80_run_span(GenesisMachine *m, uint32_t done, uint32_t target)
{
    uint32_t start = done;
#ifndef GENESIS_Z80_RECOMP
    m->z80.cyc = 0;            /* per-slice t-state counter (kept bounded) */
#endif
#if defined(GENESIS_Z80_RECOMP) && !defined(GENESIS_Z80_STEP_PUBLICATION_REFERENCE)
    uint64_t steps_before = z80_recomp_native_steps() + z80_recomp_fallback_steps();
    done=z80_recomp_run_slice(done,target,&s_z80_off,MASTER_PER_Z80);
    gunit_add(GUNIT_Z80_INSNS,
              z80_recomp_native_steps() + z80_recomp_fallback_steps() - steps_before);
#else
    while (done < target) {
        /* Stamp chip writes made by this instruction at its start cycle
         * (master) — machine_z80_stamp() reads this for the event queue. */
        s_z80_off = done * MASTER_PER_Z80;
#ifdef GENESIS_Z80_RECOMP
        done+=z80_recomp_step_one();
        gunit_add(GUNIT_Z80_INSNS, 1);
#else
        unsigned long c0 = m->z80.cyc;
        /* A halted step only refreshes the bus; it retires no instruction. */
        if (!m->z80.halted) s_z80_interpreted_instructions++;
        z80_step(&m->z80);     /* one instruction, then interrupt processing */
        done += (uint32_t)(m->z80.cyc - c0);
        gunit_add(GUNIT_Z80_INSNS, 1);
#endif
    }
#endif
    if (done > start) {
        s_z80_progress += done - start;
        gunit_add(GUNIT_Z80_CYCLES, done - start);
    }
    return done;
}

/* Bring the Z80 up to master cycle `master_now` of the current wall frame
 * (the 68K's own time, STAMP_68K) before a 68K access to the Z80 domain made
 * inside an atomically-executed interrupt handler.
 *
 * The scheduler runs a V-int/H-int handler to completion between two Z80
 * slices, so without this the Z80 stays frozen at the delivery line for the
 * whole handler while the 68K's clock runs on. On hardware the two CPUs run
 * concurrently: a handler that stops the Z80, finds it mid-way through a
 * shared-resource sequence (Sonic 1's DAC driver flags each YM $2A
 * address/data pair in Z80 RAM $1FFD bit 7), releases the bus and retries,
 * sees the Z80 finish the sequence. Frozen, the retry can never succeed, and
 * the old shortcut that answered such reads with 0 let the handler overwrite
 * the YM address latch the Z80 was about to use (the Sonic 1 random beep:
 * the Z80's DAC byte landed in $28 key-on). Executing the Z80 for the elapsed
 * time restores the handshake for every title and every Z80-domain access.
 *
 * Time while the Z80 is halted (68K owns the bus, or reset held) passes
 * without execution, as on hardware: the position advances to `master_now`.
 * The cycles executed here are credited to z80_cycle_debt, so the following
 * scanline slices skip them: the Z80 runs the same instruction stream at the
 * same timeline positions, its chip-write stamps stay monotonic across the
 * handler, and its per-frame cycle budget is unchanged. Stamps past the wall
 * frame are legal: the mixer defers them to the following drains (the same
 * multi-frame spreading that carries a long handler's 68K writes). Sonic 1's
 * level V-int routinely runs 40+ lines past line 225, so a frame-end cap is
 * wrong. The position is capped instead at the next Z80 vblank-IRQ assertion
 * the scheduler has not made yet — the Z80 must not execute past an IRQ it
 * cannot see. Only a multi-frame handler (Sonic 1's SEGA PCM V-int) can reach
 * that; it is counted, and glue.c's bounded no-progress fallback covers a
 * poll that waits on a capped Z80. */
void machine_z80_sync_to(uint32_t master_now)
{
    GenesisMachine *m = &g_machine;
    /* The scheduler asserts the Z80 vblank IRQ after the Z80 slice of the
     * first vblank line (machine_run_frame_ex), i.e. at the end of that line.
     * The next assertion still ahead of the Z80's line is this frame's when
     * that point has not been reached yet, else the next frame's. */
    const uint32_t irq_at = ((uint32_t)gvdp_screen_height(&m->vdp) + 1u) * MASTER_PER_LINE;
    const uint32_t z80_line_pos = s_line_base + s_z80_line_target * MASTER_PER_Z80;
    const uint32_t cap = z80_line_pos >= irq_at ? LINES_TOTAL * MASTER_PER_LINE + irq_at
                                                : irq_at;
    s_z80_sync_calls++;
    /* Local change: the next IRQ point not yet asserted is the scheduler's
     * next one plus a frame for each already asserted ahead of it. */
    uint32_t cap_at = cap + s_z80_irq_early * (uint32_t)(LINES_TOTAL * MASTER_PER_LINE);
    /* Local change: a running Z80 is not held at the cap. A handler that runs
     * past a frame with the mask lowered (Gunstar Heroes: its game logic runs
     * in the V-int handler for many frames, taking nested V-ints) waits on the
     * Z80 sound driver through Z80 RAM: request the bus, test the busy flag in
     * $1FFD, release, retry. Held at the cap the Z80 never cleared the flag;
     * the no-progress bound answered each poll after 4096 reads, and the
     * watchdog stopped the game. On hardware the VDP asserts the Z80's vblank
     * IRQ on time whatever the 68000 is doing, so when the Z80 reaches the
     * cap while running, it is asserted there (as the scheduler would), the
     * cap moves a frame on, and the scheduler skips its own assertion for it
     * later (s_z80_irq_early). At most 64 frames per call. A halted Z80
     * (Sonic 1's SEGA PCM handler holds the bus) keeps the old clamp. */
    for (int frames = 0; ; frames++) {
        int clamped = master_now > cap_at;
        uint32_t now = clamped ? cap_at : master_now;
        if (now <= s_line_base) return;
        uint32_t want = (now - s_line_base) / MASTER_PER_Z80;
        uint32_t have = s_z80_line_target + m->z80_cycle_debt;
        if (want > have) {
            if (!z80_ready(m)) {
                /* Halted: no instruction can observe the clamp. */
                m->z80_cycle_debt = want - s_z80_line_target;
                s_z80_sync_halted++;
                s_z80_sync_halted_cycles += want - have;
                return;
            }
            const GenesisStage stage = gstage_enter_fine(GSTAGE_Z80);
            uint32_t done = z80_run_span(m, have, want);
            gstage_leave_fine(stage);
            m->z80_cycle_debt = done - s_z80_line_target;
            s_z80_sync_runs++;
            s_z80_sync_cycles += done - have;
        }
        if (!clamped) return;
        /* At the cap: assert the IRQ the scheduler has not made yet, if the
         * Z80 is running and has reached it. */
        if (frames >= 64 || !z80_ready(m) ||
            s_z80_line_target + m->z80_cycle_debt < (cap_at - s_line_base) / MASTER_PER_Z80) {
            s_z80_sync_capped++;   /* a running Z80 stopped short of the 68K */
            return;
        }
        z80_assert_vblank_irq(m);
        s_z80_irq_early++;
        s_z80_sync_early_irqs++;
        if (s_z80_sync_early_irqs <= 4u)   /* rare; first few only */
            fprintf(stderr, "[Z80-SYNC] vblank IRQ asserted inside a long handler #%llu (z80pc=$%04X)\n",
                    (unsigned long long)s_z80_sync_early_irqs, (unsigned)m->z80.pc);
        cap_at += LINES_TOTAL * MASTER_PER_LINE;
    }
}

uint64_t machine_z80_progress(void) { return s_z80_progress; }
uint64_t machine_z80_interpreted_instructions(void)
{
    return s_z80_interpreted_instructions;
}

void machine_z80_sync_stats(uint64_t out[6])
{
    out[0] = s_z80_sync_calls;  out[1] = s_z80_sync_runs;
    out[2] = s_z80_sync_cycles; out[3] = s_z80_sync_halted;
    out[4] = s_z80_sync_capped; out[5] = s_z80_sync_halted_cycles;
}

static void step_z80(GenesisMachine *m, uint32_t target)
{
    if (!z80_ready(m)) return;
    int pend_before =
#ifdef GENESIS_Z80_RECOMP
        z80_recomp_irq_pending();
#else
        m->z80.int_pending ? 1 : 0;
#endif
    uint32_t done = z80_run_span(m, m->z80_cycle_debt, target);
    m->z80_cycle_debt = done - target;
#ifdef GEN_DEV_TRACE
    /* [SND-TRACE] V-int acceptance: pending fell 1->0 during this slice. */
    if (g_snd_trace && pend_before &&
#ifdef GENESIS_Z80_RECOMP
        !z80_recomp_irq_pending() &&
#else
        !m->z80.int_pending &&
#endif
        g_snd_frame >= SND_TRACE_START_FRAME)
        snd_evt(SND_VACCEPT);
#else
    (void)pend_before;
#endif
}

typedef struct NativeRowContext {
    GVDP *vdp;
    int line, width, ready, indices_ready;
    uint8_t *indices;
    uint32_t *pixels;
    const GVDPRasterRow *raster;
} NativeRowContext;

static void native_row_prepare(NativeRowContext *r)
{
    if(r->indices_ready)return;
    const GenesisStage stage = gstage_enter_fine(GSTAGE_VDP);
    gunit_add(GUNIT_VDP_ROWS, 1);
    r->width=r->raster ? gvdp_compose_captured(r->raster,r->indices) :
                         gvdp_render_scanline(r->vdp,r->line,r->indices);
    const uint32_t *host_palette=r->raster ? r->raster->host_palette : gvdp_host_palette();
    if(host_palette)memcpy(s_cram_argb+GVDP_HOST_PALETTE_BASE,host_palette,
        GVDP_HOST_PALETTE_SIZE*sizeof(uint32_t));
    else if(gvdp_ext_active())for(int k=0;k<GVDP_EXT_LINES*16;++k)
        s_cram_argb[GVDP_HOST_PALETTE_BASE+k]=bgr9_to_argb(gvdp_ext_color(r->line,1+k/16,k%16),0);
    r->indices_ready=1;
    gstage_leave_fine(stage);
}
static const uint32_t *native_row_fetch(void *ctx)
{
    NativeRowContext *r=(NativeRowContext *)ctx;
    if(!r->ready){const GenesisStage stage=gstage_enter_fine(GSTAGE_VDP);
        native_row_prepare(r);genesis_pixels_expand(r->pixels,r->indices,r->width,
        s_cram_argb,GVDP_OUTPUT_PALETTE_SIZE,0xff000000u);r->ready=1;gstage_leave_fine(stage);}
    return r->pixels;
}
void genesis_indexed_sink_adapter(void *ctx,int line,const uint32_t *argb,int width)
{
    GenesisIndexedSink *pixels=(GenesisIndexedSink *)ctx;
    if(pixels && pixels->argb)pixels->argb(pixels->user,line,argb,width);
}

void machine_run_frame_ex(GenesisScanlineSink sink, void *user,
                          const GenesisScanlineProducer *producer)
{
    GenesisMachine *m = &g_machine;
    GenesisIndexedSink *pixels=sink==genesis_indexed_sink_adapter?(GenesisIndexedSink *)user:NULL;
    void *producer_user=pixels?pixels->user:user;
    int active_h = gvdp_screen_height(&m->vdp);
    static uint8_t  idxbuf[GVDP_MAX_WIDTH];
    static uint32_t rowbuf[GVDP_MAX_WIDTH];
    static GVDPRasterRow raster;

    for (int line = 0; line < LINES_TOTAL; line++) {
        unsigned irq = gvdp_begin_scanline(&m->vdp, line);
        g_snd_line = (unsigned)line;   /* [SND-TRACE] */
        s_line_base = (uint32_t)line * MASTER_PER_LINE;
        s_z80_off   = 0;   /* 68K writes during the chunk below land at the line start */
        s_z80_line_target = 0;   /* Z80 sits at line-relative z80_cycle_debt */
        gbus_hblank_mark_line(0);   /* local change: timed status H-blank (genesis_bus.c) */

        /* Advance the recompiled 68K ~one scanline (it parks at WaitForVBlank). */
        GenesisStage stage = gstage_enter_fine(GSTAGE_M68K);
        /* Local change: the first vblank line delivers the V-int M68K_VINT_DELAY
         * cycles in, not after the whole line. A main loop polling the status
         * port's vblank flag otherwise ran ~375 cycles past it before the
         * handler: Double Dragon V waits for the flag ($39232), then writes a
         * DMA command in two words; the handler's first control write ($8F02)
         * completed the half-written command, so the title text's sprite-table
         * DMA became a plain VRAM write and no text appeared. */
        if (irq & GVDP_IRQ_VBLANK) {
            glue_run_game_chunk(M68K_VINT_DELAY);
            gbus_hblank_mark_line(M68K_VINT_DELAY);   /* local change: wherever the main loop parked */
            glue_own_interrupt(6, &m->vdp);
            glue_run_game_chunk(M68K_PER_LINE - M68K_VINT_DELAY);
        } else
        glue_run_game_chunk(M68K_PER_LINE);

        /* If a prior V-int was latched while the 68K had IRQs masked (e.g. a
         * move #$2700,sr screen transition), deliver it now that the chunk above
         * may have dropped the mask — keeps v_vblank_count in step with the
         * oracle instead of losing the masked V-int. */
        glue_own_vint_service_latched(&m->vdp);
        glue_own_hint_service_latched(&m->vdp);

        /* Step the Z80 (SMPS driver) for its share of the line. */
        (void)gstage_enter_fine(GSTAGE_Z80);
        step_z80(m, Z80_PER_LINE);
        gstage_leave_fine(stage);
        s_z80_line_target = Z80_PER_LINE;   /* halted or not, the line's time passed */

        /* Deliver interrupts to the 68K (and the Z80 at vblank). */
        /* Local change: the Z80's vblank INT does not depend on the 68K's
         * V-int enable. Battletoads & Double Dragon keeps 68K V-int off
         * (reg 1 = $44) and its Z80 driver runs entirely from RST $38; tied
         * to the 68K's interrupt, it never ran and the game was silent. */
        if (irq & GVDP_IRQ_Z80) {
            /* Assert the Z80 vblank IRQ and LEAVE it pending — the Z80 takes it
             * on a later step_z80 (when IFF1 is enabled) and superzazu clears
             * int_pending on accept. The old code de-asserted immediately with
             * no Z80 step in between, so the Z80 never took the interrupt: its
             * $0038 handler never ran, the SMPS driver's main loop waited
             * forever on the per-frame flag the handler sets (e.g. Z80 RAM
             * $1C30), and no music played. */
#ifdef GEN_DEV_TRACE
            /* [SND-TRACE] pending_was=1 means last frame's V-int was never
             * accepted (sticky stack-up) — the suspected phase divergence. */
            if (g_snd_trace && g_snd_frame >= SND_TRACE_START_FRAME) {
                SndEvt *e = snd_evt(SND_VASSERT);
#ifdef GENESIS_Z80_RECOMP
                e->v1 = z80_recomp_irq_pending();
                e->v2 = z80_recomp_iff1();
#else
                e->v1 = m->z80.int_pending ? 1 : 0;   /* pending_was */
                e->v2 = m->z80.iff1        ? 1 : 0;   /* iff1        */
#endif
            }
#endif
            /* Local change: already asserted by machine_z80_sync_to when a
             * handler carried the running Z80 past this point. */
            if (s_z80_irq_early) s_z80_irq_early--;
            else z80_assert_vblank_irq(m);
        }
        /* (The V-int itself is delivered in the line's 68K chunk above.) */

        /* Render + emit active scanlines. In interlace mode 2 each raster
         * line yields TWO output rows (the even and odd fields' lines,
         * rendered progressively into a 448-row frame). */
        /* Rendering is NOT presentation-only: sprite evaluation sets the
         * status register's sprite-overflow and sprite-collision flags, which
         * the 68K reads. A NULL sink (a rollback replay) therefore still
         * evaluates sprites on every line. Background fetch/composition and
         * host drawing have no guest-visible side effects and can be omitted
         * when no output is requested (found by the determinism probe,
         * 2026-09-25: replays without rendering forked in the vdp partition
         * in 1-2 of 691 dense probe passes per game). */
        if (line < active_h) {
            stage = gstage_enter_fine(GSTAGE_VDP);
            int dbl = gvdp_interlace_double(&m->vdp);
            for (int sub = 0; sub <= dbl; sub++) {
                int row = (line << dbl) + sub;
                if (!sink) {
                    gvdp_evaluate_scanline(&m->vdp, row);
                    gunit_add(GUNIT_VDP_EVAL_ROWS, 1);
                    continue;
                }
                NativeRowContext native = { &m->vdp, row, 0, 0, 0, idxbuf, rowbuf, NULL };
                int custom = producer ? producer->enabled(producer_user) : 0;
                if (custom) {
                    /* Requested layers evaluate native sprites and consume
                     * presentation providers once. Their pixels/masks/colors
                     * survive deferred native composition. The legacy path
                     * retains its original sticky-status evaluation. */
                    if (custom & 2) {
                        if (gvdp_capture_presented_scanline(&m->vdp, row, &raster))
                            native.raster = &raster;
                        else
                            native_row_fetch(&native);
                    } else { gvdp_evaluate_scanline(&m->vdp, row); if (g_genesis_remix_tap_enabled) gvdp_remix_capture_scanline(&m->vdp, row); }
                    const GenesisStage vdp_stage = gstage_enter_fine(GSTAGE_TITLE_VIDEO);
                    producer->render(producer_user, &m->vdp, row, gvdp_active_width(&m->vdp),
                                     native_row_fetch, &native, native.raster);
                    gstage_leave_fine(vdp_stage);
                    gunit_add(GUNIT_PRODUCER_ROWS, 1);
                } else {
#if GENESIS_FINAL_PIXEL_PIPELINE
                    if(pixels && pixels->indexed) {
                        native_row_prepare(&native);
                        if(!pixels->accepts || pixels->accepts(pixels->user,row,native.width)) {
                            const GenesisStage sink_stage = gstage_enter_fine(GSTAGE_TITLE_VIDEO);
                            pixels->indexed(pixels->user,row,native.indices,native.width,s_cram_argb);
                            gstage_leave_fine(sink_stage);
                            continue;
                        }
                    }
#endif
                    const uint32_t *argb=native_row_fetch(&native);
                    const GenesisStage sink_stage = gstage_enter_fine(GSTAGE_TITLE_VIDEO);
                    sink(user,row,argb,native.width);
                    gstage_leave_fine(sink_stage);
                }
            }
            gstage_leave_fine(stage);
        }

        /* IRQ4 follows the completed active scanline. Its palette/plane
         * writes affect the next row, including a counter of223 used to
         * prepare an offscreen water palette after the last visible row. */
        /* Local change: an expiry with IE1 off goes through the same call,
         * which latches it until IE1 is on (glue_own_hint_service_latched). */
        if (irq & (GVDP_IRQ_HBLANK | GVDP_IRQ_HBLANK_PENDING)) {
            stage = gstage_enter_fine(GSTAGE_M68K);
            glue_own_interrupt(4, &m->vdp);
            gstage_leave_fine(stage);
        }

        m->master_cycle += MASTER_PER_LINE;
    }
    g_snd_frame++;   /* [SND-TRACE] */
}

void machine_run_frame(GenesisScanlineSink sink, void *user)
{
    machine_run_frame_ex(sink, user, NULL);
}
