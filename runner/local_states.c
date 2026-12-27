/* Whole-machine local rewind and a visual browser for native_save_N.bin.
 * rbengine owns each snapshot blob; the runner owns presentation metadata. */
#include "local_states.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "rb_state.h"
#include "game_spec.h"
#include "overlay_draw.h"
#include "retcomm_rbengine/snap_ring.h"

int runner_save_state_file(const char *path);
int runner_load_state_file(const char *path);

#define THUMB_W 128
#define THUMB_H 90
#define PANEL_W 640
#define PANEL_H 448
#define SLOT_COUNT 9

/* Local change: the browser's parts under the mouse, and what it is over now (local_states_mouse) */
enum { HIT_NONE, HIT_PICTURE, HIT_LOAD, HIT_SAVE, HIT_BACK };
static int s_hover_slot = -1, s_hover_part = HIT_NONE;   /* the browser: what the mouse is over */
#ifndef stv_LOCAL_HISTORY_LIMIT
#define stv_LOCAL_HISTORY_LIMIT (128u * 1024u * 1024u)
#endif
#ifndef GENESIS_LOCAL_HISTORY_LIMIT
#define GENESIS_LOCAL_HISTORY_LIMIT (128u * 1024u * 1024u)
#endif
#define PRESENTATION_LIMIT (8u * 1024u * 1024u)

typedef struct LocalSnap {
    uint32_t tick;
    uint32_t thumb[THUMB_W * THUMB_H];
    void *presentation;
    size_t presentation_size,guest_size;
    unsigned torn;   /* genesis_rb_load_torn() when captured */
} LocalSnap;

static RbeSnapRing *s_ring;
static LocalSnap *s_meta;
static int s_depth, s_interval, s_count, s_head, s_cadence, s_mode, s_selected;
static uint32_t s_tick;
static uint64_t s_captures;
uint64_t genesis_local_states_captures(void) { return s_captures; }
static char s_dir[512];
static uint32_t s_live_thumb[THUMB_W * THUMB_H];
static uint32_t s_panel[PANEL_W * PANEL_H];
static uint32_t s_slot_thumb[SLOT_COUNT][THUMB_W * THUMB_H];
static int s_slot_has_thumb[SLOT_COUNT], s_slot_exists[SLOT_COUNT];
static char s_status[64];
static int s_pending_slot;
static char s_pending_path[640];
static uint32_t s_pending_thumb[THUMB_W * THUMB_H];
static size_t s_history_bytes;

static void release_snap(LocalSnap *snap)
{
    s_history_bytes-=snap->presentation_size+snap->guest_size;
    free(snap->presentation);snap->presentation=NULL;
    snap->presentation_size=snap->guest_size=0;
}
size_t genesis_local_states_history_bytes(void)
{ return s_history_bytes+(s_meta?(size_t)s_depth*sizeof *s_meta:0); }

static int clamp(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }

static void path_for_slot(int slot, int thumb, char *out, size_t cap)
{
    snprintf(out, cap, "%snative_save_%d.bin%s", s_dir, slot,
             thumb ? ".thumb" : "");
}

void genesis_local_states_clear(void)
{
    if (s_ring) rbe_snap_ring_clear(s_ring);
    for(int i=0;s_meta && i<s_depth;++i)release_snap(&s_meta[i]);
    s_count = s_head = s_cadence = 0;
    s_tick = 0;
}

void genesis_local_states_shutdown(void)
{
    if (s_ring) fprintf(stderr, "[rewind] shutdown: %d snapshots retained, %zu guest/presentation/thumbnail bytes\n",
        s_count,genesis_local_states_history_bytes());
    rbe_snap_ring_destroy(s_ring);
    s_ring = NULL;
    for(int i=0;s_meta && i<s_depth;++i)release_snap(&s_meta[i]);
    free(s_meta);
    s_meta = NULL;
    s_depth = s_count = s_head = s_mode = 0;
    s_pending_slot=0;
}

void genesis_local_states_configure(const char *save_dir, int enabled,
                                    int depth, int interval)
{
    const char *env;
    genesis_local_states_shutdown();
    snprintf(s_dir, sizeof s_dir, "%s", save_dir ? save_dir : "");
    env = getenv("GENESISRECOMP_REWIND");
    if (env && *env == '0') enabled = 0;
    env = getenv("GENESISRECOMP_REWIND_DEPTH");
    if (env && *env) depth = atoi(env);
    env = getenv("GENESISRECOMP_REWIND_INTERVAL");
    if (env && *env) interval = atoi(env);
    s_depth = clamp(depth, 4, 240);
    s_interval = clamp(interval, 1, 60);
    if (!enabled) return;
    s_ring = rbe_snap_ring_create((uint32_t)s_depth);
    s_meta = (LocalSnap *)calloc((size_t)s_depth, sizeof *s_meta);
    if (!s_ring || !s_meta) {
        fprintf(stderr, "[rewind] allocation failed; disabled\n");
        genesis_local_states_shutdown();
        return;
    }
    fprintf(stderr, "[rewind] %d snapshots, interval %d (%.1f seconds)\n",
            s_depth, s_interval, (double)s_depth * s_interval / 60.0);
}

static LocalSnap *snap_at(int selected)
{
    if (!s_meta || selected < 0 || selected >= s_count) return NULL;
    return &s_meta[(s_head - 1 - selected + s_depth) % s_depth];
}

static void refresh_slots(void)
{
    for (int i = 0; i < SLOT_COUNT; ++i) {
        char path[640];
        FILE *f;
        path_for_slot(i + 1, 0, path, sizeof path);
        f = fopen(path, "rb");
        s_slot_exists[i] = f != NULL;
        if (f) fclose(f);
        path_for_slot(i + 1, 1, path, sizeof path);
        f = fopen(path, "rb");
        s_slot_has_thumb[i] = 0;
        if (f) {
            char magic[8];
            if (fread(magic, 1, 8, f) == 8 &&
                !memcmp(magic, "GTHUMB1", 8) &&
                fread(s_slot_thumb[i], sizeof(uint32_t), THUMB_W * THUMB_H, f)
                    == THUMB_W * THUMB_H)
                s_slot_has_thumb[i] = 1;
            fclose(f);
        }
    }
}

static void save_slot_thumb(int slot,const uint32_t *pixels)
{
    if (slot < 1 || slot > SLOT_COUNT) return;
    char path[640];
    path_for_slot(slot, 1, path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (f) {
        (void)fwrite("GTHUMB1", 1, 8, f);
        (void)fwrite(pixels, sizeof(uint32_t), THUMB_W * THUMB_H, f);
        fclose(f);
    }
    refresh_slots();
}
void genesis_local_states_slot_saved(int slot) { save_slot_thumb(slot,s_live_thumb); }
static int same_path(const char *a,const char *b)
{
    while(*a && *b) {
        unsigned char x=(unsigned char)*a++,y=(unsigned char)*b++;
#ifdef _WIN32
        if(x=='\\')x='/';if(y=='\\')y='/';
        x=(unsigned char)tolower(x);y=(unsigned char)tolower(y);
#endif
        if(x!=y)return 0;
    }
    return *a==*b;
}
void genesis_local_states_save_started(const char *path)
{
    for(int slot=1;slot<=SLOT_COUNT;++slot) {
        char expected[640];path_for_slot(slot,0,expected,sizeof expected);
        if(same_path(expected,path)) {
            s_pending_slot=slot;snprintf(s_pending_path,sizeof s_pending_path,"%s",path);
            memcpy(s_pending_thumb,s_live_thumb,sizeof s_pending_thumb);return;
        }
    }
}
void genesis_local_states_save_finished(const char *path,int ok)
{
    if(!s_pending_slot || !same_path(path,s_pending_path))return;
    if(ok)save_slot_thumb(s_pending_slot,s_pending_thumb);
    s_pending_slot=0;
}

static uint32_t thumbnail_pixel(const uint32_t *pixels, int stride,
                                int x0, int y0, int x1, int y1)
{
    uint32_t red=0,green=0,blue=0;
    unsigned count=(unsigned)(x1-x0)*(unsigned)(y1-y0);
    for(int y=y0;y<y1;++y) {
        const uint32_t *row=pixels+(size_t)y*(size_t)stride;
        for(int x=x0;x<x1;++x) {
            uint32_t color=row[x];
            red+=(color>>16)&255u;
            green+=(color>>8)&255u;
            blue+=color&255u;
        }
    }
    /* Sample all the contributing pixels so sub-thumbnail stripes keep their
     * color instead of turning into unrelated larger stripes. */
    unsigned rounded=count/2;
    return 0xFF000000u|((red+rounded)/count<<16)|
        ((green+rounded)/count<<8)|(blue+rounded)/count;
}

void genesis_local_states_note_frame(const uint32_t *pixels, int stride,
                                     int width, int height)
{
    if (!pixels || stride < width || width <= 0 || height <= 0 || s_mode)
        return;
    int capture_history=s_ring && ++s_cadence>=s_interval;
    int tw=THUMB_W,th=(int)((int64_t)height*tw/width);
    if(th>THUMB_H){th=THUMB_H;tw=(int)((int64_t)width*th/height);}
    if(tw<1)tw=1;if(th<1)th=1;
    for(int i=0;i<THUMB_W*THUMB_H;++i)s_live_thumb[i]=0xFF000000u;
    for(int y=0;y<th;++y) {
        int y0=y*height/th,y1=(y+1)*height/th;
        if(y1==y0)++y1;
        for(int x=0;x<tw;++x) {
            int x0=x*width/tw,x1=(x+1)*width/tw;
            if(x1==x0)++x1;
            s_live_thumb[(y+(THUMB_H-th)/2)*THUMB_W+x+(THUMB_W-tw)/2]=
                capture_history?thumbnail_pixel(pixels,stride,x0,y0,x1,y1):
                    pixels[(size_t)y0*(size_t)stride+x0]|0xFF000000u;
        }
    }
    if(!capture_history)return;
    s_cadence = 0;
    const GameVideo *video=g_game_spec.video;
    size_t presentation_size=video && video->presentation_state_save?
        video->presentation_state_save(NULL,0):0;
    void *presentation=NULL;
    if(video && video->presentation_state_save && !presentation_size)return;
    if(presentation_size) {
        if(!video->presentation_state_load || presentation_size>PRESENTATION_LIMIT)return;
        presentation=malloc(presentation_size);
        if(!presentation || video->presentation_state_save(presentation,presentation_size)!=presentation_size){free(presentation);return;}
    }
    uint32_t tick = s_tick + 1u;
    unsigned torn = genesis_rb_load_torn();
    if (!rbe_snap_ring_capture(s_ring, tick, genesis_rb_capture, NULL)){free(presentation);return;}
    s_tick = tick;
    ++s_captures;
    size_t guest_size=0;(void)rbe_snap_ring_peek(s_ring,tick,&guest_size);
    if (!s_count) {
        size_t n = 0;
        (void)rbe_snap_ring_peek(s_ring, tick, &n);
        fprintf(stderr, "[rewind] snapshot size %zu bytes; full ring about %.1f MiB\n",
                n, (double)n * s_depth / (1024.0 * 1024.0));
    }
    LocalSnap *snap = &s_meta[s_head];
    release_snap(snap);
    snap->tick = s_tick;
    snap->torn = torn;
    snap->presentation=presentation;snap->presentation_size=presentation_size;snap->guest_size=guest_size;
    s_history_bytes+=presentation_size+guest_size;
    memcpy(snap->thumb, s_live_thumb, sizeof snap->thumb);
    s_head = (s_head + 1) % s_depth;
    if (s_count < s_depth) ++s_count;
    while(s_count>1 && genesis_local_states_history_bytes()>GENESIS_LOCAL_HISTORY_LIMIT) {
        LocalSnap *old=&s_meta[(s_head-s_count+s_depth)%s_depth];
        rbe_snap_ring_drop_tick(s_ring,old->tick);release_snap(old);--s_count;
    }
    if(s_tick==1)fprintf(stderr,"[rewind] local presentation %zu bytes; retained history %zu bytes; budget %u MiB (plus one capture spare)\n",
        presentation_size,genesis_local_states_history_bytes(),(unsigned)(GENESIS_LOCAL_HISTORY_LIMIT/(1024u*1024u)));
}

int genesis_local_states_open_rewind(void)
{
    if (!s_ring || s_count < 2 || s_mode) return 0;
    s_selected = 0;
    s_mode = 1;
    return 1;
}

int genesis_local_states_open_menu(void)
{
    if (s_mode) return 0;
    refresh_slots();
    s_selected = 0;
    s_status[0] = 0;
    s_mode = 2;
    return 1;
}

static int s_menu_slot;   /* Local change: the slot last chosen in the browser, for the STATE SLOT */
void genesis_local_states_select(int slot)
{
    if (s_mode != 2) return;
    s_selected = clamp(slot, 1, SLOT_COUNT) - 1;
    s_menu_slot = 0;
}
int genesis_local_states_menu_slot(void) { return s_menu_slot; }

int genesis_local_states_is_open(void) { return s_mode; }
int genesis_local_states_selected_slot(void) { return s_selected + 1; }

void genesis_local_states_move(int direction)
{
    if (!s_mode) return;
    int max = s_mode == 1 ? s_count : SLOT_COUNT;
    int delta = s_mode == 1 ? -direction : direction;
    s_selected = clamp(s_selected + delta, 0, max - 1);
    if (s_mode == 2) s_menu_slot = s_selected + 1;   /* Local change */
}

void genesis_local_states_cancel(void) { s_mode = 0; s_selected = 0; s_hover_slot = -1; s_hover_part = HIT_NONE; }   /* Local change: hover */

int genesis_local_states_accept(void)
{
    if (s_mode == 1) {
        LocalSnap *snap = snap_at(s_selected);
        if (!snap) return 0;
        size_t len = 0;
        const uint8_t *blob = rbe_snap_ring_peek(s_ring, snap->tick, &len);
        const GameVideo *video=g_game_spec.video;
        if(snap->presentation_size && (!video || !video->presentation_state_load ||
            !video->presentation_state_load(snap->presentation,snap->presentation_size,0)))return 0;
        if (!blob || !genesis_rb_load_tagged(blob, len, snap->torn)) return 0;
        if(g_game_spec.on_state_loaded)g_game_spec.on_state_loaded();
        if(video && video->presentation_reset)video->presentation_reset();
        if(snap->presentation_size && !video->presentation_state_load(snap->presentation,snap->presentation_size,1))abort();
        rbe_snap_ring_drop_after(s_ring, snap->tick);
        for(int i=0;i<s_selected;++i)release_snap(&s_meta[(s_head-1-i+s_depth)%s_depth]);
        s_tick = snap->tick;
        s_head = (s_head - s_selected + s_depth) % s_depth;
        s_count -= s_selected;
        s_cadence = 0;
        genesis_local_states_cancel();
        return 1;
    }
    if (s_mode == 2 && s_slot_exists[s_selected]) {
        char path[640];
        path_for_slot(s_selected + 1, 0, path, sizeof path);
        if (runner_load_state_file(path)) {
            genesis_local_states_cancel();
            return 1;
        }
        snprintf(s_status, sizeof s_status, "LOAD FAILED");
    }
    return 0;
}

int genesis_local_states_save(void)
{
    if (s_mode != 2) return 0;
    char path[640];
    path_for_slot(s_selected + 1, 0, path, sizeof path);
    if (!runner_save_state_file(path)) {
        snprintf(s_status, sizeof s_status, "SAVE FAILED");
        return 0;
    }
    /* Resume the guest so its requested native boundary can be reached.
     * Completion publishes the stored preview and the runner's notice. */
    if(s_pending_slot) { s_mode=0;return 1; }
    genesis_local_states_slot_saved(s_selected + 1);
    snprintf(s_status, sizeof s_status, "SLOT %d SAVED", s_selected + 1);
    return 1;
}

/* ---- Local change: the panel's layout (shared by drawing and the mouse) ----
 * The family's browser (C:\agent\RUNNER_MENUS.md section 3): a 576x404 box in the middle of the 640x448 panel with
 * the 8-pixel orange bar, nine cells 177x98 (a 108x81 picture, the slot's name, LOAD and SAVE), BACK at its top right;
 * outside the box the game shows. The rewind band starts at 276 with the same bar. */

#define BOX_W 576
#define BOX_H 404
#define BOX_X ((PANEL_W - BOX_W) / 2)
#define BOX_Y ((PANEL_H - BOX_H) / 2)
#define BAR_H 8
#define CELL_W 177
#define CELL_H 98
static int cell_x(int i) { return BOX_X + 14 + (i % 3) * 185; }
static int cell_y(int i) { return BOX_Y + 58 + (i / 3) * 104; }
#define PIC_X 5     /* (the picture, inside a slot's box) */
#define PIC_Y 5
#define PIC_W 108
#define PIC_H 81
#define NAME_X 120
#define NAME_Y 9
#define BTN_X 120   /* (LOAD and SAVE, inside a slot's box) */
#define BTN_W 50
#define BTN_H 18
#define LOAD_Y 28
#define SAVE_Y 52
#define NOTE_Y 88   /* ("SELECTED") */
#define BACK_W 60   /* (the browser's BACK, top right) */
#define BACK_H 20
#define BACK_X (BOX_X + BOX_W - 14 - BACK_W)
#define BACK_Y (BOX_Y + 14)
#define BAND_Y 276
#define REWIND_X(i) (20 + (i) * 153)
#define REWIND_Y 334
#define REWIND_W 141
#define REWIND_H 99

static int inside(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && y >= ry && x < rx + rw && y < ry + rh; }

/* The browser: what is at x, y (the slot in *slot, -1 for none) */
static int browser_hit(int x, int y, int *slot)
{
    *slot = -1;
    if (inside(x, y, BACK_X, BACK_Y, BACK_W, BACK_H)) return HIT_BACK;
    for (int i = 0; i < SLOT_COUNT; ++i) {
        const int cx = cell_x(i), cy = cell_y(i);
        if (!inside(x, y, cx, cy, CELL_W, CELL_H)) continue;
        *slot = i;
        if (inside(x, y, cx + BTN_X, cy + LOAD_Y, BTN_W, BTN_H)) return HIT_LOAD;
        if (inside(x, y, cx + BTN_X, cy + SAVE_Y, BTN_W, BTN_H)) return HIT_SAVE;
        if (inside(x, y, cx + PIC_X, cy + PIC_Y, PIC_W, PIC_H)) return HIT_PICTURE;
        return HIT_NONE;
    }
    return HIT_NONE;
}

static void select_slot(int i)
{
    if (i == s_selected) return;
    s_selected = i;
    s_menu_slot = i + 1;   /* (the slot chosen is the STATE SLOT from now on) */
    s_status[0] = 0;
}

int genesis_local_states_mouse(int what, int x, int y)
{
    if (s_mode == 2) {
        int slot, part = browser_hit(x, y, &slot);
        s_hover_slot = slot;
        s_hover_part = part;
        switch (what) {
        case LS_MOUSE_BACK: genesis_local_states_cancel(); return 0;
        case LS_MOUSE_WHEEL_UP: genesis_local_states_move(-1); return 0;
        case LS_MOUSE_WHEEL_DOWN: genesis_local_states_move(1); return 0;
        case LS_MOUSE_MOVE:
            if (slot >= 0) select_slot(slot);
            return 0;
        case LS_MOUSE_CLICK:
            if (part == HIT_BACK) { genesis_local_states_cancel(); return 0; }
            if (slot < 0) return 0;
            select_slot(slot);
            if (part == HIT_SAVE) { genesis_local_states_save(); return 0; }
            if (part == HIT_LOAD || part == HIT_PICTURE) return genesis_local_states_accept();
            return 0;
        default: return 0;
        }
    }
    if (s_mode == 1) {
        if (what == LS_MOUSE_BACK) { genesis_local_states_cancel(); return 0; }
        if (what == LS_MOUSE_WHEEL_UP) { genesis_local_states_move(-1); return 0; }   /* (older) */
        if (what == LS_MOUSE_WHEEL_DOWN) { genesis_local_states_move(1); return 0; }
        if (what != LS_MOUSE_CLICK) return 0;
        const int shown = s_count < 4 ? s_count : 4;
        for (int i = 0; i < shown; ++i) {
            if (!inside(x, y, REWIND_X(i), REWIND_Y, REWIND_W, REWIND_H)) continue;
            const int index = clamp(s_selected + (shown - 1 - i), 0, s_count - 1);
            if (index == s_selected) return genesis_local_states_accept();
            s_selected = index;
            return 0;
        }
    }
    return 0;
}

static void rect(int x, int y, int w, int h, uint32_t c)
{ gen_ovl_fill_rect(s_panel, PANEL_W, PANEL_H, x, y, w, h, c); }
static void border(int x, int y, int w, int h, uint32_t c)
{ gen_ovl_stroke_rect(s_panel, PANEL_W, PANEL_H, x, y, w, h, c); }
static void label(int x, int y, const char *s, uint32_t c, int scale)
{ gen_ovl_draw_text(s_panel, PANEL_W, PANEL_H, x, y, s, c, scale); }
static void thumb(int x, int y, int w, int h, const uint32_t *src)
{
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx)
            s_panel[(y + yy) * PANEL_W + x + xx] =
                src[(yy * THUMB_H / h) * THUMB_W + xx * THUMB_W / w];
}

int genesis_local_states_overlay(const uint32_t **pixels, int *width, int *height)
{
    if (!s_mode) return 0;
    memset(s_panel, 0, sizeof s_panel);   /* (transparent: the game shows around the box, and above the rewind band) */
    const uint32_t gold = 0xFFF6C66Bu, white = 0xFFF2F1EAu, navy = 0xFF101A31u, orange = 0xFFB66937u,
                   cell = 0xFF23324Cu, edge = 0xFF556481u, hot_fill = 0xFF3E5A88u, button = 0xFF2C3D5Cu,
                   no_picture = 0xFF17243Cu, dim = 0xFF6F7C96u, strip_edge = 0xFF7483A0u;
    if (s_mode == 2) {
        rect(BOX_X, BOX_Y, BOX_W, BOX_H, navy);
        rect(BOX_X, BOX_Y, BOX_W, BAR_H, orange);
        label(BOX_X + 14, BOX_Y + 16, "SAVE STATES", gold, 2);
        label(BOX_X + 14, BOX_Y + 38, "CHOOSE A SLOT | ENTER/A/CLICK LOADS | S/X SAVES | ESC/B BACK", white, 1);
        {
            const int hot = s_hover_part == HIT_BACK;
            rect(BACK_X, BACK_Y, BACK_W, BACK_H, hot ? hot_fill : cell);
            border(BACK_X, BACK_Y, BACK_W, BACK_H, hot ? gold : edge);
            label(BACK_X + (BACK_W - 32) / 2, BACK_Y + 6, "BACK", hot ? gold : white, 1);
        }
        for (int i = 0; i < SLOT_COUNT; ++i) {
            int x = cell_x(i), y = cell_y(i);
            rect(x, y, CELL_W, CELL_H, cell);
            border(x, y, CELL_W, CELL_H, i == s_selected ? gold : edge);
            if (s_slot_exists[i] && s_slot_has_thumb[i])
                thumb(x + PIC_X, y + PIC_Y, PIC_W, PIC_H, s_slot_thumb[i]);
            else {
                const char *what = s_slot_exists[i] ? "SAVED" : "EMPTY";
                rect(x + PIC_X, y + PIC_Y, PIC_W, PIC_H, no_picture);
                label(x + PIC_X + (PIC_W - 40) / 2, y + PIC_Y + PIC_H / 2 - 4, what, white, 1);
            }
            char name[20];
            snprintf(name, sizeof name, "SLOT %d", i + 1);
            label(x + NAME_X, y + NAME_Y, name, gold, 1);
            for (int b = 0; b < 2; ++b) {   /* LOAD (dim on an empty slot), SAVE */
                const int by = y + (b ? SAVE_Y : LOAD_Y), hot = s_hover_slot == i && s_hover_part == (b ? HIT_SAVE : HIT_LOAD);
                const int live = b || s_slot_exists[i];
                rect(x + BTN_X, by, BTN_W, BTN_H, hot && live ? hot_fill : button);
                border(x + BTN_X, by, BTN_W, BTN_H, hot && live ? gold : edge);
                label(x + BTN_X + (BTN_W - 32) / 2, by + (BTN_H - 8) / 2 + 1, b ? "SAVE" : "LOAD",
                      !live ? dim : hot ? gold : white, 1);
            }
            if (i == s_selected) label(x + PIC_X, y + NOTE_Y, "SELECTED", gold, 1);
        }
        if (s_status[0]) label(BOX_X + 14, BOX_Y + BOX_H - 16, s_status, gold, 1);
    } else {
        rect(0, BAND_Y, PANEL_W, PANEL_H - BAND_Y, 0xEC101A31u);
        rect(0, BAND_Y, PANEL_W, BAR_H, orange);   /* the pause menu's top bar (RUNNER_MENUS.md: one header everywhere) */
        label(20, 288, "REWIND", gold, 2);
        char info[64];
        snprintf(info, sizeof info, "%.1F SECONDS BACK  |  LEFT OLDER  RIGHT NEWER",
                 (double)s_selected * s_interval / 60.0);
        label(20, 313, info, white, 1);
        int shown = s_count < 4 ? s_count : 4;
        for (int i = 0; i < shown; ++i) {
            int index = clamp(s_selected + (shown - 1 - i), 0, s_count - 1);
            LocalSnap *snap = snap_at(index);
            int x = REWIND_X(i);
            if (snap) thumb(x, REWIND_Y, REWIND_W, REWIND_H, snap->thumb);
            border(x, REWIND_Y, REWIND_W, REWIND_H, index == s_selected ? gold : strip_edge);
        }
        label(20, 436, "ENTER/A/CLICK GOES BACK  |  WHEEL MOVES  |  ESC/B/RIGHT CLICK CANCELS", white, 1);
    }
    *pixels = s_panel;
    *width = PANEL_W;
    *height = PANEL_H;
    return 1;
}
