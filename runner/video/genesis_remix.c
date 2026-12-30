/* genesis_remix.c -- optional Visual Remix presentation adapter.
 *
 * Hard rules enforced here:
 *   - No dlopen / LoadLibrary, no plugin search path, no environment variable.
 *   - Activated strictly by an enabled data-only preloaded mod package through
 *     the mod runtime (genesis_preloaded_mod_plugin_package).
 *   - Presentation only, read-only inputs. The VDP is read through a const
 *     pointer; plane layers are drawn by the renderer's own capture function
 *     on a private copy. Nothing here writes guest memory, advances a device,
 *     or is serialized.
 *   - With no remix package enabled: no probe, no log line, no allocation, and
 *     every entry point returns on one null check.
 */
#include "genesis_remix.h"

#include "genesis_dac.h"
#include "recomp_remix_api.h"
#include "../preloaded_mods.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(RECOMP_REMIX_API_VERSION_MAJOR == 1u && RECOMP_REMIX_API_VERSION_MINOR == 0u,
               "genesis_remix.c requires recomp-remix-api v1.0.x");

#define REMIX_SLOTS       128            /* the sprite link field is 7 bits      */
#define REMIX_SPRITE_DIM  32             /* 4 cells of 8 pixels                  */
#define REMIX_MAX_W       320
#define REMIX_MAX_H       GVDP_MAX_HEIGHT
#define REMIX_LAYERS      3
#define REMIX_LAYER_A     0              /* plane A, and the window where it replaces A */
#define REMIX_LAYER_B     1
#define REMIX_LAYER_SPR   2
_Static_assert(REMIX_SLOTS <= RECOMP_REMIX_MAX_SPRITES, "sprite list fits the interface");
_Static_assert(REMIX_LAYERS <= RECOMP_REMIX_MAX_LAYERS, "layer list fits the interface");

static const char kLossNotice[] = "Visual Remix disabled after GPU device loss.";

typedef struct RemixSprite {
    uint8_t  seen;
    uint8_t  redrawn;                    /* a title changed the picture where it is */
    uint8_t  size, next;                 /* raw table bytes, compared on every row */
    uint8_t  w, h;
    uint16_t ybits, attr, xword;
    uint16_t order;                      /* position in the link list              */
    int16_t  x, y;
    uint64_t hash;
    uint8_t  index[REMIX_SPRITE_DIM * REMIX_SPRITE_DIM];   /* unflipped color indices */
    uint32_t argb[REMIX_SPRITE_DIM * REMIX_SPRITE_DIM];    /* oriented picture        */
} RemixSprite;

/* What the picture drawn by the last simulation tick was made of. Only the
 * native 256/320 wide, 224/240 high, non-interlaced picture is described. */
typedef struct RemixCapture {
    int started, complete, next_line;
    int w, h;
    int sprites_ok, planes_ok;
    int16_t scroll_x[2], scroll_y[2];
    RemixSprite sprite[REMIX_SLOTS];
    uint32_t layer[REMIX_LAYERS][REMIX_MAX_W * REMIX_MAX_H];
    GVDP mirror;                         /* private copy the plane capture draws from */
    GVDPRasterRow row;
} RemixCapture;

struct RrmxContext *g_genesis_remix_context;

static char s_game_id[128], s_display_name[128];
static RemixCapture *s_capture;
static uint32_t *s_frame;
static size_t s_frame_pixels;

static uint16_t read_word(const GVDP *v, uint16_t address)
{
    uint16_t a = (uint16_t)(address & 0xFFFEu);
    return (uint16_t)((v->vram[a] << 8) | v->vram[(uint16_t)(a + 1)]);
}

/* Unflipped sprite texel. Cells run down a column, then across, and a pattern
 * row is four bytes: the same addressing as the renderer's sprite engine. */
static unsigned sprite_texel(const GVDP *v, unsigned tile, unsigned cells_high, int ix, int iy)
{
    unsigned tileno = (tile + (unsigned)(ix >> 3) * cells_high + (unsigned)(iy >> 3)) & 0x7FFu;
    uint16_t address = (uint16_t)(tileno * 32u + (unsigned)(iy & 7) * 4u + (unsigned)((ix & 7) >> 1));
    uint8_t byte = v->vram[address];
    return (ix & 1) ? (unsigned)(byte & 15u) : (unsigned)(byte >> 4);
}

/* A sprite the renderer processed on `line`. The first row seen decodes the
 * whole sprite; every later row checks that the table entry and that row's
 * pattern are still what was decoded. A picture whose sprites changed while
 * it was drawn gets no sprite list. */
static void note_sprite(RemixCapture *c, const GVDP *v, int line, unsigned slot, unsigned order,
                        uint16_t ybits, uint8_t size, uint8_t next, uint16_t attr, uint16_t xword)
{
    RemixSprite *s = &c->sprite[slot];
    const int w = (((size >> 2) & 3) + 1) * 8, h = ((size & 3) + 1) * 8;
    const unsigned cells_high = (unsigned)(size & 3) + 1u;
    const unsigned tile = attr & 0x7FFu, palette = (attr >> 13) & 3u;
    const int hflip = (attr & 0x0800u) != 0, vflip = (attr & 0x1000u) != 0;
    const int y = (int)ybits - 128;

    if (s->seen) {
        if (s->ybits != ybits || s->size != size || s->next != next ||
            s->attr != attr || s->xword != xword) {
            c->sprites_ok = 0;
            return;
        }
        const int iy = vflip ? h - 1 - (line - y) : line - y;
        for (int ix = 0; ix < w; ++ix)
            if (s->index[iy * w + ix] != sprite_texel(v, tile, cells_high, ix, iy)) {
                c->sprites_ok = 0;
                return;
            }
        return;
    }

    /* Private pattern banks and extra palette lines belong to a title's own
     * presentation. Their pictures are not described. */
    if (gvdp_sprite_patterns(size, NULL)) {
        c->sprites_ok = 0;
        return;
    }
    for (unsigned cell = 0; cell < (unsigned)(w / 8) * cells_high; ++cell)
        if (gvdp_sprite_palette_line(size, (tile + cell) & 0x7FFu, palette)) {
            c->sprites_ok = 0;
            return;
        }

    const int shadow_mode = (v->reg[0x0C] & 0x08u) != 0;
    /* Pixel-only FNV-1a over the unflipped picture, per recomp_remix_api.h. */
    uint64_t hash = 14695981039346656037ull;
    hash = (hash ^ (uint64_t)w) * 1099511628211ull;
    hash = (hash ^ (uint64_t)h) * 1099511628211ull;
    for (int iy = 0; iy < h; ++iy) {
        for (int ix = 0; ix < w; ++ix) {
            const unsigned color = sprite_texel(v, tile, cells_high, ix, iy);
            hash = (hash ^ (uint64_t)(color + 1u)) * 1099511628211ull;
            s->index[iy * w + ix] = (uint8_t)color;
            uint32_t argb = 0;
            /* In shadow/highlight mode, colors 14 and 15 of line 3 shade what
             * is below them and draw nothing themselves. */
            if (color && !(shadow_mode && palette == 3 && color >= 14))
                argb = genesis_dac_cram_to_argb(v->cram[palette * 16 + color], GENESIS_DAC_NORMAL);
            const int dx = hflip ? w - 1 - ix : ix, dy = vflip ? h - 1 - iy : iy;
            s->argb[dy * w + dx] = argb;
        }
    }
    s->seen = 1;
    s->size = size;
    s->next = next;
    s->w = (uint8_t)w;
    s->h = (uint8_t)h;
    s->ybits = ybits;
    s->attr = attr;
    s->xword = xword;
    s->order = (uint16_t)order;
    s->x = (int16_t)((int)xword - 128);
    s->y = (int16_t)y;
    s->hash = hash;
}

/* Walk the sprite table for one row with the renderer's rules: link order,
 * the table limit, the per-row sprite and pixel limits (unless the player
 * turned them off) and the X = 0 mask. */
static void observe_sprites(RemixCapture *c, const GVDP *v, int line,
                            const uint32_t *native, const uint32_t *shown)
{
    const int h40 = (v->reg[0x0C] & 0x01u) != 0;
    const int max_sprites = h40 ? 80 : 64, max_per_line = h40 ? 20 : 16;
    const int unlimited = gvdp_unlimited_sprites();
    const uint16_t table = (uint16_t)((v->reg[0x05] & 0x7Fu) << 9);
    unsigned link = 0;
    int on_line = 0, pixels_budget = c->w;

    for (int n = 0; n < max_sprites; ++n) {
        const uint16_t entry = (uint16_t)(table + link * 8u);
        const uint16_t ybits = (uint16_t)(read_word(v, entry) & 0x1FFu);
        const uint8_t size = v->vram[(uint16_t)(entry + 2)];
        const uint8_t next = (uint8_t)(v->vram[(uint16_t)(entry + 3)] & 0x7Fu);
        const int y = (int)ybits - 128, height = ((size & 3) + 1) * 8;

        if (line >= y && line < y + height) {
            if (++on_line > max_per_line && !unlimited) break;
            const uint16_t attr = read_word(v, (uint16_t)(entry + 4));
            const uint16_t xword = (uint16_t)(read_word(v, (uint16_t)(entry + 6)) & 0x3FFu);
            if (xword == 0 && on_line > 1) break;
            note_sprite(c, v, line, link, (unsigned)n, ybits, size, next, attr, xword);
            if (!c->sprites_ok) return;
            if (shown) {
                RemixSprite *s = &c->sprite[link];
                const int from = s->x < 0 ? 0 : s->x;
                const int to = s->x + s->w > c->w ? c->w : s->x + s->w;
                if (from < to && memcmp(native + from, shown + from, (size_t)(to - from) * sizeof *native))
                    s->redrawn = 1;
            }
            pixels_budget -= (((size >> 2) & 3) + 1) * 8;
            if (pixels_budget <= 0 && !unlimited) break;
        }
        if (!next) break;
        link = next;
    }
}

/* Draw this row's three planes with the renderer's own capture function, on a
 * private copy of the VDP so the device and its status flags stay untouched. */
static void observe_planes(RemixCapture *c, const GVDP *v, int line)
{
    uint32_t color[64];
    c->mirror = *v;
    c->mirror.bus_read = NULL;
    c->mirror.bus_read_user = NULL;
    c->mirror.colour_updated = NULL;
    c->mirror.colour_updated_user = NULL;
    if (gvdp_capture_scanline(&c->mirror, line, &c->row) != c->w ||
        c->row.start != 0 || c->row.count != (unsigned)c->w) {
        c->planes_ok = 0;                /* a title's own presentation owns this picture */
        return;
    }
    uint32_t *a = c->layer[REMIX_LAYER_A] + (size_t)line * (size_t)c->w;
    uint32_t *b = c->layer[REMIX_LAYER_B] + (size_t)line * (size_t)c->w;
    uint32_t *s = c->layer[REMIX_LAYER_SPR] + (size_t)line * (size_t)c->w;
    if (!c->row.display) {
        memset(a, 0, (size_t)c->w * sizeof *a);
        memset(b, 0, (size_t)c->w * sizeof *b);
        memset(s, 0, (size_t)c->w * sizeof *s);
        return;
    }
    for (unsigned i = 0; i < 64; ++i)
        color[i] = genesis_dac_cram_to_argb(v->cram[i], GENESIS_DAC_NORMAL);
    for (int x = 0; x < c->w; ++x) {
        /* Plane bytes: color index in bits 0 to 5, opaque in bit 6. */
        a[x] = (c->row.plane_a[x] & 0x40u) ? color[c->row.plane_a[x] & 0x3Fu] : 0u;
        b[x] = (c->row.plane_b[x] & 0x40u) ? color[c->row.plane_b[x] & 0x3Fu] : 0u;
        s[x] = c->row.opaque[x] ? color[c->row.sprite[x] & 0x3Fu] : 0u;
    }
}

void genesis_remix_begin_frame(void)
{
    RemixCapture *c = s_capture;
    if (!c) return;
    c->started = 0;
    c->complete = 0;
}

static void observe_line(const GVDP *vdp, int line, int planes,
                         const uint32_t *native, const uint32_t *shown)
{
    RemixCapture *c = s_capture;
    if (!c || !vdp) return;
    if (line == 0) {
        memset(c->sprite, 0, sizeof c->sprite);
        c->complete = 0;
        c->next_line = 0;
        c->w = gvdp_screen_width(vdp);
        c->h = gvdp_screen_height(vdp);
        /* Widened and interlaced pictures are presented as a plain frame. */
        c->started = gvdp_active_width(vdp) == c->w && !gvdp_interlace_double(vdp);
        c->sprites_ok = c->started && !gvdp_ext_active();
        c->planes_ok = c->started && planes;
        const uint16_t hscroll = (uint16_t)((vdp->reg[0x0D] & 0x3Fu) << 10);
        c->scroll_x[0] = (int16_t)(read_word(vdp, hscroll) & 0x3FFu);
        c->scroll_x[1] = (int16_t)(read_word(vdp, (uint16_t)(hscroll + 2)) & 0x3FFu);
        c->scroll_y[0] = (int16_t)(vdp->vsram[0] & 0x3FFu);
        c->scroll_y[1] = (int16_t)(vdp->vsram[1] & 0x3FFu);
    }
    if (!c->started) return;
    /* A row out of order, or a picture mode that changed on the way down,
     * ends the description of this picture. */
    if (line != c->next_line || line >= REMIX_MAX_H ||
        gvdp_screen_width(vdp) != c->w || gvdp_screen_height(vdp) != c->h ||
        gvdp_active_width(vdp) != c->w || gvdp_interlace_double(vdp)) {
        c->started = 0;
        c->complete = 0;
        return;
    }
    if (c->sprites_ok && gvdp_display_enabled(vdp)) observe_sprites(c, vdp, line, native, shown);
    if (c->planes_ok && !planes) c->planes_ok = 0;
    if (c->planes_ok) observe_planes(c, vdp, line);
    c->next_line = line + 1;
    if (c->next_line == c->h) c->complete = 1;
}

void genesis_remix_observe_line(const GVDP *vdp, int line, int planes)
{
    observe_line(vdp, line, planes, NULL, NULL);
}

void genesis_remix_observe_title_line(const GVDP *vdp, int line, int planes,
                                      const uint32_t *native, const uint32_t *shown, int width)
{
    RemixCapture *c = s_capture;
    if (!c || !vdp) return;
    /* Not the machine's row, or no way to tell: the picture has a gap here and
     * is presented as a plain frame. */
    if (!native || !shown || width != gvdp_screen_width(vdp)) return;
    if (!memcmp(native, shown, (size_t)width * sizeof *native)) {
        observe_line(vdp, line, planes, NULL, NULL);
        return;
    }
    observe_line(vdp, line, 0, native, shown);
}

/* Submit what the picture was made of, or empty lists so the core keeps
 * nothing from an earlier picture. */
static void submit_scene(struct RrmxContext *ctx, const RemixCapture *c, int width, int height)
{
    const int described = c && c->complete && width == c->w && height == c->h;
    if (!described || !c->sprites_ok) {
        rrmx_api_submit_sprites_2d(ctx, NULL, 0);
    } else {
        RrmxSprite2D list[REMIX_SLOTS];
        uint8_t slot_of[REMIX_SLOTS];
        size_t count = 0;
        memset(list, 0, sizeof list);
        for (unsigned slot = 0; slot < REMIX_SLOTS; ++slot) {
            const RemixSprite *s = &c->sprite[slot];
            if (!s->seen || s->redrawn || s->x + s->w <= 0 || s->x >= c->w) continue;
            int any = 0;
            for (int i = 0; i < s->w * s->h && !any; ++i) any = s->argb[i] != 0;
            if (!any) continue;
            /* Link order is the hardware's sprite priority: earlier is on top. */
            size_t at = count++;
            while (at > 0 && c->sprite[slot_of[at - 1]].order > s->order) {
                slot_of[at] = slot_of[at - 1];
                --at;
            }
            slot_of[at] = (uint8_t)slot;
        }
        for (size_t i = 0; i < count; ++i) {
            const RemixSprite *s = &c->sprite[slot_of[i]];
            RrmxSprite2D *out = &list[i];
            out->tile_id = (uint16_t)(s->attr & 0x7FFu);
            out->palette_id = (uint8_t)((s->attr >> 13) & 3u);
            out->priority = (uint8_t)((s->attr >> 15) & 1u);
            out->x = s->x;
            out->y = s->y;
            out->w = s->w;
            out->h = s->h;
            out->hflip = (s->attr & 0x0800u) != 0;
            out->vflip = (s->attr & 0x1000u) != 0;
            out->is_hud = false;         /* never guessed; a package decides */
            out->hash64 = s->hash;
            out->pixels_argb = s->argb;
        }
        rrmx_api_submit_sprites_2d(ctx, list, count);
    }
    if (!described || !c->planes_ok) {
        rrmx_api_submit_layers_2d(ctx, NULL, 0);
    } else {
        /* Depth is the hardware's fixed plane order: B behind A behind sprites. */
        static const uint8_t z_plane[REMIX_LAYERS] = { 1, 0, 3 };
        RrmxLayer2D layers[REMIX_LAYERS];
        memset(layers, 0, sizeof layers);
        for (unsigned i = 0; i < REMIX_LAYERS; ++i) {
            layers[i].layer_id = (uint8_t)i;
            layers[i].z_plane = z_plane[i];
            if (i < 2) {
                layers[i].scroll_x = c->scroll_x[i];
                layers[i].scroll_y = c->scroll_y[i];
            }
            layers[i].width = c->w;
            layers[i].height = c->h;
            layers[i].stride_pixels = (size_t)c->w;
            layers[i].pixels_argb = c->layer[i];
        }
        rrmx_api_submit_layers_2d(ctx, layers, REMIX_LAYERS);
    }
}

/* Destroy the context BEFORE any host buffer it may still borrow. */
static void drop_context(void)
{
    struct RrmxContext *ctx = g_genesis_remix_context;
    g_genesis_remix_context = NULL;
    if (ctx) rrmx_api_destroy(ctx);
    free(s_capture);
    s_capture = NULL;
    free(s_frame);
    s_frame = NULL;
    s_frame_pixels = 0;
}

void genesis_remix_register_mod_plugin(void)
{
    (void)genesis_preloaded_mod_register_plugin(GENESIS_REMIX_PLUGIN_ID);
}

static int activate(const char *game_id, const char *display_name, const char *package_root,
                    char *error, size_t error_capacity)
{
    char local[256] = {0};
    const char *message = NULL;
    struct RrmxContext *ctx = NULL;
    RrmxStatus status = RRMX_STATUS_INVALID_ARGUMENT;

    drop_context();
    if (error && error_capacity) error[0] = '\0';
    snprintf(s_game_id, sizeof s_game_id, "%s", game_id ? game_id : "");
    snprintf(s_display_name, sizeof s_display_name, "%s",
             display_name && *display_name ? display_name : s_game_id);
    if (!package_root || !*package_root) {
        message = "missing remix package directory";
    } else {
        RrmxCreateDesc desc;
        memset(&desc, 0, sizeof desc);
        desc.api_version = RECOMP_REMIX_API_VERSION;
        desc.mode = RECOMP_REMIX_MODE_2D;
        desc.preferred_backend = RRMX_BACKEND_AUTO;
        desc.engine = "segagenesisrecomp";
        desc.platform = "genesis";
        desc.game_id = s_game_id;
        desc.display_name = s_display_name;
        desc.package_root = package_root;
        desc.entry_file = "remix.json";
        status = rrmx_api_create(&desc, &ctx, local, sizeof local);
        if (status == RRMX_STATUS_OK && !ctx) status = RRMX_STATUS_INVALID_ARGUMENT;
        if (status == RRMX_STATUS_OK) {
            s_capture = (RemixCapture *)calloc(1, sizeof *s_capture);
            if (!s_capture) {
                rrmx_api_destroy(ctx);
                ctx = NULL;
                status = RRMX_STATUS_OUT_OF_MEMORY;
                local[0] = '\0';
            }
        }
        if (status != RRMX_STATUS_OK) message = local[0] ? local : rrmx_api_status_message(status);
    }
    if (message) {
        if (error && error_capacity) snprintf(error, error_capacity, "%s", message);
        /* Reached only with a remix package enabled. */
        if (status == RRMX_STATUS_PLATFORM_UNSUPPORTED || status == RRMX_STATUS_CORE_ABSENT)
            fprintf(stderr, "[genesis_remix] %s Running normally.\n", message);
        else
            fprintf(stderr, "[genesis_remix] package disabled: %s\n", message);
        return (int)status;
    }
    g_genesis_remix_context = ctx;
    return RRMX_STATUS_OK;
}

int genesis_remix_activate_package(const char *game_id, const char *display_name,
                                   const char *package_root, char *error, size_t error_capacity)
{
    return activate(game_id, display_name, package_root, error, error_capacity);
}

void genesis_remix_start(const char *game_id, const char *display_name)
{
    char package[128], feature[128], root[1024], error[256];
    /* Nothing enabled names this plugin: no file is read and nothing is logged. */
    if (!genesis_preloaded_mod_plugin_package(GENESIS_REMIX_PLUGIN_ID, package, sizeof package,
                                              feature, sizeof feature, root, sizeof root))
        return;
    if (activate(game_id, display_name, root, error, sizeof error) != RRMX_STATUS_OK)
        /* The Mods page shows why the feature is off; the game runs normally. */
        genesis_preloaded_mod_report_error(package, feature, error);
}

const uint32_t *genesis_remix_process(const uint32_t *argb, size_t stride_pixels,
                                      int width, int height,
                                      int *out_width, int *out_height)
{
    struct RrmxContext *ctx = g_genesis_remix_context;
    if (!ctx) return NULL;
    if (!argb || !out_width || !out_height || width <= 0 || height <= 0 ||
        width > RECOMP_REMIX_MAX_OUTPUT_DIM || height > RECOMP_REMIX_MAX_OUTPUT_DIM ||
        stride_pixels < (size_t)width)
        return NULL;
    const size_t pixels = (size_t)width * (size_t)height;
    if (pixels > s_frame_pixels) {
        uint32_t *grown = (uint32_t *)realloc(s_frame, pixels * sizeof *grown);
        if (!grown) return NULL;
        s_frame = grown;
        s_frame_pixels = pixels;
    }
    /* The core may change its input in place; it gets a copy. */
    for (int y = 0; y < height; ++y)
        memcpy(s_frame + (size_t)y * (size_t)width, argb + (size_t)y * stride_pixels,
               (size_t)width * sizeof *s_frame);
    submit_scene(ctx, s_capture, width, height);
    if (!rrmx_api_on_frame_argb(ctx, s_frame, (size_t)width, width, height)) {
        if (strcmp(rrmx_api_active_backend_name(ctx), "none") == 0) {
            drop_context();
            fprintf(stderr, "[genesis_remix] %s Running normally.\n", kLossNotice);
        }
        return NULL;
    }
    const uint32_t *out = NULL;
    int w = 0, h = 0;
    if (!rrmx_api_get_output_frame_argb(ctx, &out, &w, &h, NULL) || !out || w <= 0 || h <= 0 ||
        w > RECOMP_REMIX_MAX_OUTPUT_DIM || h > RECOMP_REMIX_MAX_OUTPUT_DIM) {
        /* The core changed the copy in place. */
        out = s_frame;
        w = width;
        h = height;
    }
    *out_width = w;
    *out_height = h;
    return out;
}

const char *genesis_remix_format_build_version(const char *base, char *out, size_t capacity)
{
    RrmxBuildInfo info;
    memset(&info, 0, sizeof info);
    rrmx_api_get_build_info(&info);
    if (!info.core_present || !info.version_tag || !info.version_tag[0] || !out || capacity == 0)
        return base;
    snprintf(out, capacity, "%s+%s", base && *base ? base : "dev", info.version_tag);
    return out;
}

void genesis_remix_shutdown(void)
{
    drop_context();
}
