/*
 * genesis_vdp.h — clean-room Sega Genesis / Mega Drive VDP (315-5313).
 *
 * AGPL-free runtime initiative, teardown item #4 (see LICENSING.md). This is an
 * ORIGINAL implementation written from documented hardware behaviour — the VDP
 * register map, the control-port address/code mechanism, DMA semantics, the
 * plane/sprite rendering rules, and H/V interrupt timing are all public
 * hardware facts (Sega's VDP documentation, the genvdp/Charles MacDonald notes,
 * and hardware test ROMs). NO code is copied or translated from any other
 * emulator: not clownmdemu (AGPL), not Genesis Plus GX (non-commercial), not
 * BlastEm/jgenesis (GPL). Permissively-licensed emulators (ares ISC, MAME
 * BSD-3) may be consulted ONLY as a last-resort reference for an obscure
 * hardware detail; their expression is not reproduced here.
 *
 * Output model matches what the runner's display path already consumes
 * (main.c colour_updated_cb / scanline_rendered_cb): per scanline we emit a row
 * of palette INDICES (0..63 + brightness), and CRAM writes raise colour-updated
 * events. The recompiled 68K and superzazu Z80 drive register writes through the
 * bus; this module owns only the VDP.
 */
#ifndef GENESIS_VDP_H
#define GENESIS_VDP_H

#include <stdbool.h>

#include <stdint.h>
#include <stddef.h>

/* ---- Hardware constants --------------------------------------------------- */
#define GVDP_VRAM_SIZE      0x10000            /* 64 KB byte-addressed         */
#define GVDP_CRAM_ENTRIES   64                 /* 4 palette lines * 16 colours */
#define GVDP_VSRAM_ENTRIES  40                 /* 40 scroll words (16-bit MD)  */
#define GVDP_NUM_REGISTERS  24                 /* $00..$17                     */
#define GVDP_MAX_WIDTH      512                /* H40 320 + up to 96px widescreen margin/side */
#define GVDP_MAX_HEIGHT     240                /* V30 active lines (PAL)       */
#define GVDP_SPRITES_MAX    80                 /* H40 sprite table entries     */

/* CRAM index space the scanline callback emits: 64 colours * 3 brightnesses
 * (normal / shadow / highlight). The display path maps these to ARGB. */
#define GVDP_PALETTE_NORMAL     0
#define GVDP_PALETTE_SHADOW     64
#define GVDP_PALETTE_HIGHLIGHT  128
#define GVDP_TOTAL_PALETTE      192

/* Widescreen pillarbox bar sentinel: a synthetic index one past the real
 * palette that the display path maps to a fixed bar colour (opaque black).
 * Emitted by gvdp_render_scanline for pillarbox columns ONLY when black-bar
 * mode is selected; backdrop-bar mode emits the real backdrop index instead,
 * so this stays branch-free in the index->ARGB conversion. The host sizes its
 * ARGB cache to GVDP_OUTPUT_PALETTE_SIZE and seeds this slot with black. */
#define GVDP_WS_BAR_INDEX       GVDP_TOTAL_PALETTE

/* Optional presentation colors, separate from CRAM and the bar sentinel. */
#define GVDP_HOST_PALETTE_BASE  (GVDP_WS_BAR_INDEX + 1)
#define GVDP_HOST_PALETTE_SIZE  (256 - GVDP_HOST_PALETTE_BASE)
#define GVDP_OUTPUT_PALETTE_SIZE 256

/* ---- Callbacks the VDP needs from its host ------------------------------- */
/* DMA 68k->VRAM/CRAM/VSRAM must read source words from the main bus. The host
 * supplies a reader over the 68K address space (word reads). */
typedef uint16_t (*GVDP_BusReadWord)(void *user, uint32_t address_68k);

/* Raised when a CRAM entry changes, so the host can recompute its ARGB cache
 * (mirrors clownmdemu's colour_updated callback). value = 9-bit BGR (0xBGR). */
typedef void (*GVDP_ColourUpdated)(void *user, unsigned index, uint16_t bgr9);

/* ---- VDP state ------------------------------------------------------------ */
typedef struct GVDP {
    /* Memories */
    uint8_t  vram[GVDP_VRAM_SIZE];
    uint16_t cram[GVDP_CRAM_ENTRIES];          /* stored as 9-bit BGR          */
    uint16_t vsram[GVDP_VSRAM_ENTRIES];

    /* Register file ($00..$17). */
    uint8_t  reg[GVDP_NUM_REGISTERS];

    /* Control-port address/code FSM. The control port takes two 16-bit writes;
     * together they form a 5-bit code (read/write target + DMA) and a 16-bit
     * (plus 2 high) address that auto-increments by reg[15] after each access. */
    uint8_t  control_pending;                  /* second-write latch           */
    uint8_t  code;                             /* 6-bit CD0..CD5               */
    uint16_t address;                          /* current VRAM/CRAM/VSRAM addr */
    uint8_t  address_hi;                        /* CD bits / 128KB addr extend  */

    /* Status register bits (assembled on read). */
    uint8_t  in_vblank;
    uint8_t  in_hblank;
    uint8_t  dma_active;
    uint8_t  sprite_overflow;
    uint8_t  sprite_collision;
    uint8_t  vint_pending;                     /* status bit 7 (F flag)        */

    /* Interrupt timing. */
    uint16_t hint_counter;                     /* counts down reg[10] per line */
    uint16_t scanline;                         /* current raster line          */

    /* Pending DMA (fill/copy) state, serviced incrementally. */
    uint8_t  dma_fill_pending;

    /* Host hooks. */
    GVDP_BusReadWord   bus_read;
    void              *bus_read_user;
    GVDP_ColourUpdated colour_updated;
    void              *colour_updated_user;
} GVDP;

/* ---- Lifecycle ------------------------------------------------------------ */
void gvdp_init(GVDP *v);
void gvdp_reset(GVDP *v);
/* Draw the complete SAT without per-scanline sprite/pixel dropout. Sprite
 * ordering, priority and deliberate X=0 masking remain intact. Default off. */
void gvdp_set_unlimited_sprites(int enabled);
/* Simulation, not presentation: it decides when sprite evaluation raises the
 * status register's overflow flag. Part of the rollback machine section. */
int  gvdp_unlimited_sprites(void);

/* Host sprites: additive actors a game draws from its own pattern data into
 * the sprite layer after every SAT sprite, so native sprites keep precedence
 * and plane priority, CRAM (including mid-frame palette swaps) and
 * shadow/highlight apply exactly as for hardware sprites. `line`, `total` and
 * `offset` match the current output row (offset = output column of screen
 * column 0). Write a pixel only where opaque[x] is 0. Presentation only: the
 * callback must not mutate the guest, and never raises overflow/collision.
 * For independent colors, opt in with gvdp_set_host_palette below. */
typedef struct GVDPSpriteLayer {
    int line, total, offset;
    uint8_t *index;   /* CRAM 0..63, or GVDP_HOST_PALETTE_BASE + host slot */
    uint8_t *opaque;
    uint8_t *high;    /* sprite priority bit */
} GVDPSpriteLayer;
typedef void (*GVDPHostSprites)(void *user, const struct GVDP *v,
                                const GVDPSpriteLayer *layer);
void gvdp_set_host_sprites(GVDPHostSprites draw, void *user);
/* Copy up to GVDP_HOST_PALETTE_SIZE final ARGB colors. NULL clears the
 * palette; unused slots are opaque black. Host colors obey sprite/plane
 * priority but bypass hardware shadow/highlight (the caller owns shading).
 * No guest CRAM, machine state or color callbacks are changed. Unregistering
 * the host sprite callback clears these colors too. Returns 0 for oversize. */
int gvdp_set_host_palette(const uint32_t *argb, unsigned count);

/* Extended lines (opt-in, presentation only): plane/sprite pixels drawn with
 * CRAM line 0 from VRAM tiles flagged in `tile_lines` (2048 entries: 0 = none,
 * 1..GVDP_EXT_LINES = extra line) take their colour from up to three extra
 * 16-colour lines instead of CRAM, written as host palette indices. Colours
 * are 9-bit CRAM words in two sets: rows above `split_row` use `top`, rows at
 * or below it `bottom` (a water line). NULL tile_lines turns it off. */
#define GVDP_EXT_LINES 3
void gvdp_set_ext_tiles(const uint8_t *tile_lines);
void gvdp_set_ext_colors(const uint16_t *top, const uint16_t *bottom, int split_row);
int gvdp_ext_line(unsigned tile);                     /* 0 or 1..GVDP_EXT_LINES */
uint16_t gvdp_ext_color(int row, int line, int nib); /* 9-bit colour for a row */
int gvdp_ext_active(void);
/* Borrowed 2048-entry presentation map, or NULL. The caller owns the
 * storage supplied to gvdp_set_ext_tiles; consumers must not modify it. */
const uint8_t *gvdp_ext_tiles(void);
/* Optional immutable sprite-pattern bank. Marked SAT pieces (size byte bit
 * 7, unused by hardware) read these tiles; unmarked sprites and every plane
 * always use guest VRAM. NULL disables it. The caller owns both buffers.
 * Game adapters must mask the marker before any guest size-table lookup.
 * Host pointers are presentation state, never part of serialized GVDP. */
int gvdp_set_sprite_patterns(const uint8_t *patterns, unsigned bytes,
                             const uint8_t *tile_lines);
/* Size bit 6 selects bank 1 for an independently owned sprite strip.
 * Bank 0 remains the default selected by the original setter. */
int gvdp_set_sprite_patterns_bank(unsigned bank, const uint8_t *patterns,
                                  unsigned bytes, const uint8_t *tile_lines);
const uint8_t *gvdp_sprite_patterns(unsigned size_flags, unsigned *bytes);
int gvdp_sprite_pattern_line(unsigned size_flags, unsigned tile);
/* Sprite-only explicit palette overrides. Values 1..3 in tile_lines retain
 * their line-0 contract; GVDP_EXT_SPRITE_FORCE | line applies to any source
 * sprite palette. Plane fetches never honor this marker. Size bit 5 selects
 * only the bank's palette map, retaining native VRAM patterns. Bit 6 still
 * chooses the bank; bit 7 also replaces patterns as documented above. */
#define GVDP_EXT_SPRITE_FORCE 0x80u
#define GVDP_SPRITE_PALETTE_ONLY 0x20u
int gvdp_sprite_palette_line(unsigned size_flags, unsigned tile, unsigned source_line);
/* Read-only color table for index-to-ARGB sinks; NULL when disabled. */
const uint32_t *gvdp_host_palette(void);

/* ---- 68K port interface ($C00000 data, $C00004 control) ------------------ */
void     gvdp_write_data   (GVDP *v, uint16_t value);
void     gvdp_write_control(GVDP *v, uint16_t value);
uint16_t gvdp_read_data    (GVDP *v);
uint16_t gvdp_read_control (GVDP *v);          /* status register             */
/* Local change: status read with the H-blank flag given by the caller (timed
 * from the 68K's scanline position); no phantom toggle. See genesis_vdp.c. */
uint16_t gvdp_read_control_hblank(GVDP *v, int in_hblank);

/* H/V counter read ($C00008). */
uint16_t gvdp_read_hv_counter(const GVDP *v);

/* Side-effect-free views of the two stateful ports, for HOST inspection
 * (debuggers, scripts, rollback digests) only — never for emulated 68K
 * accesses. peek_data returns the word the next data-port read would return
 * without advancing the address or resetting the control FSM; peek_status
 * returns the status word without clearing the V-int flag or advancing the
 * phantom H-blank toggle that gvdp_read_control performs. */
uint16_t gvdp_peek_data  (const GVDP *v);
uint16_t gvdp_peek_status(const GVDP *v);

/* Fetch-and-clear the 68K freeze cycles owed by the last 68K->VDP DMA
 * (hardware freezes the 68K for the whole transfer; fill/copy run in
 * background and don't stall). Kept OUTSIDE the GVDP struct: it is transient
 * (consumed right after the triggering port write) and the save states
 * snapshot GVDP as a raw struct image — a new field would break existing
 * save files. */
uint32_t gvdp_rb_pending_stall(void);
void     gvdp_rb_set_pending_stall(uint32_t v);
uint32_t gvdp_consume_68k_stall(GVDP *v);
/* Local change: charge a 68K data-port write's wait for the VDP write FIFO
 * (see genesis_vdp.c). Call before gvdp_write_data with the 68K cycle
 * counter; the wait is added to the stall gvdp_consume_68k_stall returns. */
void     gvdp_cpu_data_write_timing(GVDP *v, uint32_t now_68k_cycles);
void     gvdp_rb_fifo(uint32_t *backlog, uint32_t *time);
void     gvdp_rb_set_fifo(uint32_t backlog, uint32_t time);

/* ---- Always-on VDP event ring ---------------------------------------------
 * Port-level flight recorder: every register write, completed control
 * command, DMA execution/decline, and direct data-port write. Always
 * compiled in (Release too); probes query backward via the debug server
 * (cmd `vdp_events`) — never arm-then-record. Ring storage is file-static
 * in genesis_vdp.c (exposed via these globals) so the GVDP struct and the
 * raw save-state image keep their layout. */
enum {
    GVDP_EVT_REG          = 1,   /* code=reg index, value=reg value           */
    GVDP_EVT_CMD          = 2,   /* completed control pair: code/addr/inc     */
    GVDP_EVT_DATA         = 3,   /* data-port write: code/addr/value/inc      */
    GVDP_EVT_DMA_68K      = 4,   /* executed 68k->VDP DMA: addr/inc/len/src   */
    GVDP_EVT_DMA_FILL_ARM = 5,   /* VRAM fill armed                           */
    GVDP_EVT_DMA_COPY     = 6,   /* executed VRAM copy                        */
    GVDP_EVT_DMA_SKIP     = 7    /* DMA-bit command declined (see reason)     */
};
enum {
    GVDP_SKIP_DMA_OFF      = 1,  /* reg1 M1 (DMA enable) clear                */
    GVDP_SKIP_NO_BUSREAD   = 2,  /* no bus_read hook wired                    */
    GVDP_SKIP_FILL_TRIGGER = 3   /* DATA event doubled as a fill trigger      */
};
typedef struct {
    uint32_t seq;
    uint8_t  kind;               /* GVDP_EVT_*                                */
    uint8_t  code;               /* VDP code bits (or reg index for REG)      */
    uint8_t  reason;             /* GVDP_SKIP_* where applicable              */
    uint8_t  in_vblank;
    uint16_t scanline;
    uint16_t addr;               /* VDP address at the event                  */
    uint16_t value;              /* data word / reg value / cmd second half   */
    uint16_t inc;                /* auto-increment (reg 15) at the event      */
    uint16_t len;                /* DMA length in words                       */
    uint32_t src;                /* DMA source (68K byte address)             */
} GVdpEvent;
#define GVDP_EVENT_CAP 16384
extern GVdpEvent g_gvdp_events[GVDP_EVENT_CAP];
extern uint32_t  g_gvdp_event_seq;

/* ---- Geometry / mode queries (from registers) ----------------------------- */
int gvdp_screen_width (const GVDP *v);          /* 256 (H32) or 320 (H40)      */
int gvdp_screen_height(const GVDP *v);          /* 224 (V28) or 240 (V30) — RASTER lines */

/* ---- Widescreen (16:9) opt-in --------------------------------------------- */
/* Set the per-side extra pixels rendered around the authentic active window.
 * 0 (default) = authentic 4:3; the value is clamped to the output buffer.
 * NOT part of VDP state (excluded from raw-struct save images). */
void gvdp_set_ws_extra(int extra_px);
/* Arm a FIXED 16:9 output canvas (in pixels) used for EVERY frame while
 * widescreen is on, decoupled from the per-frame content margin set by
 * gvdp_set_ws_extra(). Gameplay frames fill the canvas with widened content;
 * non-gameplay frames (menus/title/intro) center the authentic 320/256 view
 * and pillarbox the sides, so the output width — and thus the window — never
 * changes. 0 (default) disarms: output reverts to screen_width + 2*extra.
 * NOT part of VDP state (excluded from raw-struct save images). */
void gvdp_set_ws_canvas(int canvas_w);
/* Pillarbox bar colour: 0 = per-scanline backdrop colour (seamless, looks like
 * one wider background); 1 = opaque black (classic letterbox). The host picks
 * the user-facing default (see GENESIS_WS_BARS in main.c). */
void gvdp_set_ws_bar_black(int black);
/* Active output width including widescreen margins (the armed canvas when set,
 * else screen_width + 2*extra). */
int  gvdp_active_width(const GVDP *v);
/* Diagnostic: force Plane B hscroll constant (line 0) + mark its wrap column. */
void gvdp_set_bgdiag(int on);
int gvdp_display_enabled(const GVDP *v);
int gvdp_interlace_double(const GVDP *v);       /* 1 = interlace mode 2        */
int gvdp_output_height(const GVDP *v);          /* raster height x2 in IM2     */

/* ---- Rendering ------------------------------------------------------------ */
/* Render one active scanline into `out` as palette indices (see GVDP_PALETTE_*
 * for shadow/highlight offsets). `out` must hold at least gvdp_screen_width()
 * entries. Returns the number of pixels written. */
int gvdp_render_scanline(GVDP *v, int line, uint8_t *out);
/* Owned raster input, independent of live VRAM, palettes and global sprite
 * scratch after capture. Device-visible sprite evaluation occurs at capture;
 * image composition can be deferred or omitted. This is presentation data,
 * not serialized hardware state. Unsupported presentation extensions return
 * zero BEFORE device mutation and retain the ordinary renderer. */
typedef struct GVDPRasterRow {
    unsigned width, start, count, diag_offset, diag_mask;
    uint8_t backdrop, bar, display, shadow_mode, diagnostic, private_planes;
    uint8_t plane_a[GVDP_MAX_WIDTH], plane_b[GVDP_MAX_WIDTH];
    /* Packed plane metadata stays native. Optional nonzero private indices
     * carry the existing source-palette-0 remap without losing priority. */
    uint8_t plane_a_private[GVDP_MAX_WIDTH], plane_b_private[GVDP_MAX_WIDTH];
    uint8_t sprite[GVDP_MAX_WIDTH], opaque[GVDP_MAX_WIDTH], high[GVDP_MAX_WIDTH];
    uint8_t shadow_op[GVDP_MAX_WIDTH], hilite_op[GVDP_MAX_WIDTH];
    uint32_t host_palette[GVDP_HOST_PALETTE_SIZE];
} GVDPRasterRow;
int gvdp_capture_scanline(GVDP *v, int line, GVDPRasterRow *row);
void gvdp_remix_capture_scanline(GVDP *v, int line);
/* Supply name-table entries for the horizontal extension of each scrolling
 * plane. Coordinates are in pixels before the hardware name-table wrap.
 * Returning false leaves that tile transparent. The original view, live
 * pattern art and palette, and sprite/status evaluation stay native. */
typedef bool (*GVDPMarginTileSource)(void *user, unsigned plane, int screen_x, int screen_y,
                                     int plane_x, int plane_y, uint16_t *tile);
typedef bool (*GVDPSpriteAnchor)(void *user, int x, int y, uint8_t size, uint16_t attributes);
typedef struct {
    GVDPMarginTileSource tiles;
    void *tile_user;
    GVDPSpriteAnchor sprite_anchor;
    void *sprite_user;
    int anchor_shift;
} GVDPExpandedView;
int gvdp_capture_wide_scanline(GVDP *v, int line, GVDPRasterRow *row,
                               GVDPMarginTileSource tiles, void *user);
/* Capture a host-view slice, with x relative to the original raster. Call the
 * native path once for guest flags. The slice uses full signed sprite X, and
 * may be repeated at adjacent x positions without a total-width limit. */
int gvdp_capture_scanline_slice(GVDP *v, int line, GVDPRasterRow *row, int x, unsigned width,
                                const GVDPExpandedView *view);
/* Explicit synchronous presentation capture: private sprite patterns, extra
 * palettes and the presentation-only host callback are consumed exactly once.
 * The row owns their resulting pixels/masks and final host colors; it retains
 * no provider pointers. Strict gvdp_capture_scanline keeps rejecting providers
 * before mutation. Both APIs perform the native sprite/status evaluation. */
int gvdp_capture_presented_scanline(GVDP *v, int line, GVDPRasterRow *row);
int gvdp_compose_captured(const GVDPRasterRow *row, uint8_t *out);
/* Run the guest-visible sprite evaluation for a discarded output row. Uses
 * exactly the renderer's sprite limits, pattern reads and collision rules;
 * background fetch/composition and host drawing have no device side effects.
 * `line` is an output row, including both rows of interlace mode 2. */
void gvdp_evaluate_scanline(GVDP *v, int line);
const char *gvdp_plane_implementation(void);

/* ---- Per-frame raster timing ---------------------------------------------- */
/* Called by the scheduler at the start of each scanline; advances the H-int
 * counter and sets/clears V-int pending at the vblank boundary. Returns a mask
 * of interrupts that should fire this line. */
/* Local change: GVDP_IRQ_Z80 is the Z80's vblank INT, raised at every vblank
 * whatever reg 1's V-int enable says (that bit gates the 68K's level 6 only). */
/* Local change: GVDP_IRQ_HBLANK_PENDING is an H-int counter expiry while
 * reg 0's IE1 is off. The VDP keeps that request pending and the 68K takes it
 * as soon as IE1 is set again (Genesis Plus GX's hint_pending works the same
 * way). Panorama Cotton depends on it: its last per-line H-int turns IE1 off
 * with reg 10 = 0, the counter keeps expiring, and the V-int's $8014 write
 * takes one H-int during vblank. Without it the H-int chain starts one H-int
 * late and its per-line scroll table is applied 11 lines low (streaks and
 * stray tiles over the stage 1 sky). Callers that do not latch requests may
 * ignore it. */
enum { GVDP_IRQ_HBLANK = 1, GVDP_IRQ_VBLANK = 2, GVDP_IRQ_Z80 = 4,
       GVDP_IRQ_HBLANK_PENDING = 8 };
unsigned gvdp_begin_scanline(GVDP *v, int line);

#endif /* GENESIS_VDP_H */
