/* Visual Remix adapter against the real VDP renderer, with a recording core
 * defined here. Checks what the adapter submits and that it only reads. */
#include "genesis_remix.h"

#include "genesis_dac.h"
#include "genesis_raster_jobs.h"
#include "genesis_vdp.h"
#include "recomp_remix_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;
#define CHECK(c) do { if (!(c)) { ++g_failures; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

/* ---- recording core ------------------------------------------------------ */
struct RrmxContext { int alive; };
static struct RrmxContext spy_context;
static struct {
    int creates, destroys, frames, sprite_calls, layer_calls;
    RrmxCreateDesc desc;
    char game_id[64], engine[64], platform[64], root[256], entry[64];
    size_t sprite_count, layer_count;
    int sprites_null, layers_null;
    RrmxSprite2D sprites[RECOMP_REMIX_MAX_SPRITES];
    uint32_t sprite_pixels[RECOMP_REMIX_MAX_SPRITES][32 * 32];
    RrmxLayer2D layers[RECOMP_REMIX_MAX_LAYERS];
    uint32_t layer_pixels[RECOMP_REMIX_MAX_LAYERS][320 * 240];
    /* Borrowed host buffers, read again when the context is destroyed. */
    const uint32_t *last_layer; size_t last_layer_pixels;
    int frame_result;            /* what on_frame_argb returns */
    const char *backend;
    int upscale;                 /* 0: change the input in place */
    uint32_t output[640 * 480];
    int out_w, out_h;
    unsigned long long borrowed_sum;
} spy;

uint32_t rrmx_api_version(void) { return RECOMP_REMIX_API_VERSION; }
void rrmx_api_get_build_info(RrmxBuildInfo *out)
{
    memset(out, 0, sizeof *out);
    out->api_version = RECOMP_REMIX_API_VERSION;
    out->core_present = true;
    out->platform_supported = true;
    out->core_version = "spy";
    out->version_tag = "spy-1";
    out->default_backend = "spy";
}
bool rrmx_api_core_present(void) { return true; }
bool rrmx_api_platform_supported(char *notice, size_t cap) { if (notice && cap) notice[0] = 0; return true; }
RrmxStatus rrmx_api_create(const RrmxCreateDesc *desc, RrmxContext **out, char *err, size_t cap)
{
    (void)err; (void)cap;
    ++spy.creates;
    spy.desc = *desc;
    snprintf(spy.game_id, sizeof spy.game_id, "%s", desc->game_id);
    snprintf(spy.engine, sizeof spy.engine, "%s", desc->engine);
    snprintf(spy.platform, sizeof spy.platform, "%s", desc->platform);
    snprintf(spy.root, sizeof spy.root, "%s", desc->package_root);
    snprintf(spy.entry, sizeof spy.entry, "%s", desc->entry_file);
    spy_context.alive = 1;
    *out = &spy_context;
    return RRMX_STATUS_OK;
}
void rrmx_api_destroy(RrmxContext *ctx)
{
    ++spy.destroys;
    /* The host must still own what it lent: a sanitizer run faults here if a
     * host buffer was released before the context. */
    for (size_t i = 0; i < spy.last_layer_pixels; ++i) spy.borrowed_sum += spy.last_layer[i];
    spy.last_layer = NULL;
    spy.last_layer_pixels = 0;
    if (ctx) ctx->alive = 0;
}
void rrmx_api_submit_layers_2d(RrmxContext *ctx, const RrmxLayer2D *layers, size_t count)
{
    (void)ctx;
    ++spy.layer_calls;
    spy.layers_null = layers == NULL;
    spy.layer_count = count;
    spy.last_layer = NULL;
    spy.last_layer_pixels = 0;
    for (size_t i = 0; i < count && i < RECOMP_REMIX_MAX_LAYERS; ++i) {
        spy.layers[i] = layers[i];
        for (int y = 0; y < layers[i].height; ++y)
            memcpy(spy.layer_pixels[i] + (size_t)y * (size_t)layers[i].width,
                   layers[i].pixels_argb + (size_t)y * layers[i].stride_pixels,
                   (size_t)layers[i].width * 4u);
        spy.last_layer = layers[i].pixels_argb;
        spy.last_layer_pixels = (size_t)layers[i].width * (size_t)layers[i].height;
    }
}
void rrmx_api_submit_sprites_2d(RrmxContext *ctx, const RrmxSprite2D *sprites, size_t count)
{
    (void)ctx;
    ++spy.sprite_calls;
    spy.sprites_null = sprites == NULL;
    spy.sprite_count = count;
    for (size_t i = 0; i < count && i < RECOMP_REMIX_MAX_SPRITES; ++i) {
        spy.sprites[i] = sprites[i];
        memcpy(spy.sprite_pixels[i], sprites[i].pixels_argb, (size_t)sprites[i].w * sprites[i].h * 4u);
    }
}
void rrmx_api_submit_frame_3d(RrmxContext *ctx, const RrmxFrame3D *frame) { (void)ctx; (void)frame; }
bool rrmx_api_on_frame_argb(RrmxContext *ctx, uint32_t *pixels, size_t stride, int width, int height)
{
    (void)ctx;
    ++spy.frames;
    if (!spy.frame_result) return false;
    if (spy.upscale) {
        spy.out_w = width * 2; spy.out_h = height * 2;
        for (int y = 0; y < spy.out_h; ++y)
            for (int x = 0; x < spy.out_w; ++x)
                spy.output[y * spy.out_w + x] = pixels[(size_t)(y / 2) * stride + (size_t)(x / 2)];
    } else {
        spy.out_w = spy.out_h = 0;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) pixels[(size_t)y * stride + (size_t)x] ^= 0x00FFFFFFu;
    }
    return true;
}
bool rrmx_api_get_output_frame_argb(const RrmxContext *ctx, const uint32_t **pixels, int *w, int *h, int *scale)
{
    (void)ctx;
    if (!spy.out_w) return false;
    *pixels = spy.output; *w = spy.out_w; *h = spy.out_h;
    if (scale) *scale = 2;
    return true;
}
bool rrmx_api_has_active_overrides(const RrmxContext *ctx) { (void)ctx; return true; }
const char *rrmx_api_active_backend_name(const RrmxContext *ctx) { (void)ctx; return spy.backend; }
const char *rrmx_api_status_message(RrmxStatus status) { (void)status; return "spy"; }

/* ---- log capture ---------------------------------------------------------- */
static const char *kLog = "visual_remix_capture_stderr.txt";
static char log_text[8192];
static const char *read_log(void)
{
    fflush(stderr);
    FILE *f = fopen(kLog, "rb");
    size_t n = f ? fread(log_text, 1, sizeof log_text - 1, f) : 0;
    if (f) fclose(f);
    log_text[n] = 0;
    return log_text;
}
static int count_of(const char *text, const char *what)
{
    int n = 0;
    for (const char *at = strstr(text, what); at; at = strstr(at + 1, what)) ++n;
    return n;
}

/* ---- a small machine: the real renderer, row by row ----------------------- */
static GVDP v;
static uint32_t frame[512 * 480], frame_before[512 * 480];
static int frame_w, frame_h;
static int host_rows;
static GVDP before_row;

static void word(unsigned a, unsigned n) { v.vram[a & 0xFFFF] = (uint8_t)(n >> 8); v.vram[(a + 1) & 0xFFFF] = (uint8_t)n; }
static void texel(unsigned tile, int fx, int fy, unsigned nib)
{
    uint8_t *b = &v.vram[(tile * 32u + (unsigned)fy * 4u + (unsigned)(fx >> 1)) & 0xFFFF];
    *b = (fx & 1) ? (uint8_t)((*b & 0xF0u) | nib) : (uint8_t)((*b & 0x0Fu) | (nib << 4));
}
/* Art of an unflipped sprite of `hc` x `vc` cells whose first tile is `tile`. */
static unsigned art(unsigned seed, int ix, int iy)
{
    return ((ix + iy * 3 + (int)seed) % 5 == 0) ? 0u : (unsigned)((ix * 3 + iy * 5 + (int)seed) % 13) + 1u;
}
static void sprite_art(unsigned tile, int hc, int vc, unsigned seed)
{
    for (int iy = 0; iy < vc * 8; ++iy)
        for (int ix = 0; ix < hc * 8; ++ix)
            texel(tile + (unsigned)(ix >> 3) * (unsigned)vc + (unsigned)(iy >> 3), ix & 7, iy & 7, art(seed, ix, iy));
}
static uint64_t art_hash(int hc, int vc, unsigned seed)
{
    uint64_t hash = 14695981039346656037ull;
    hash = (hash ^ (uint64_t)(hc * 8)) * 1099511628211ull;
    hash = (hash ^ (uint64_t)(vc * 8)) * 1099511628211ull;
    for (int iy = 0; iy < vc * 8; ++iy)
        for (int ix = 0; ix < hc * 8; ++ix)
            hash = (hash ^ (uint64_t)(art(seed, ix, iy) + 1u)) * 1099511628211ull;
    return hash;
}
static void sat(unsigned slot, unsigned next, int x, int y, int hc, int vc, unsigned attr)
{
    unsigned a = 0xF800u + slot * 8u;
    word(a, (unsigned)(y + 128));
    v.vram[a + 2] = (uint8_t)(((hc - 1) << 2) | (vc - 1));
    v.vram[a + 3] = (uint8_t)next;
    word(a + 4, attr);
    word(a + 6, (unsigned)(x + 128));
}
static void base_scene(int h40)
{
    gvdp_init(&v);
    gvdp_set_unlimited_sprites(0);
    gvdp_set_ws_extra(0);
    v.reg[0x01] = 0x44;                  /* display on */
    v.reg[0x02] = 0x30;                  /* plane A names at $C000 */
    v.reg[0x03] = 0x34;                  /* window names at $D000 */
    v.reg[0x04] = 0x07;                  /* plane B names at $E000 */
    v.reg[0x05] = 0x7C;                  /* sprite table at $F800 */
    v.reg[0x07] = 0x05;                  /* backdrop color */
    v.reg[0x0C] = h40 ? 0x81 : 0x00;
    v.reg[0x0D] = 0x3F;                  /* scroll table at $FC00 */
    v.reg[0x10] = 0x01;                  /* 64 x 32 cell planes */
    for (unsigned i = 0; i < 64; ++i)
        v.cram[i] = (uint16_t)((((i * 5u) & 7u) << 1) | (((i * 3u + 1u) & 7u) << 5) | (((i + 2u) & 7u) << 9));
}
static uint32_t color(unsigned index) { return genesis_dac_cram_to_argb(v.cram[index & 63u], GENESIS_DAC_NORMAL); }

static void host_sprites(void *user, const struct GVDP *vdp, const GVDPSpriteLayer *layer)
{ (void)user; (void)vdp; (void)layer; ++host_rows; }

/* Run one picture the way the frontend does: draw a row, convert it, then let
 * the adapter look. `observe`: 0 no, 1 with planes, 2 without planes. `stop`
 * ends the picture early; `edit` runs before a chosen row is drawn. */
static void (*g_edit)(void);
static int g_edit_row = -1;
/* A title's own hooks: 0 none, 1 rows left alone, 2 one pixel recolored,
 * 3 rows with no native counterpart, 4 a row of another width. */
static int g_title, g_title_x, g_title_y;
static void run_picture(int observe, int stop)
{
    uint8_t row[GVDP_MAX_WIDTH];
    uint32_t palette[GVDP_OUTPUT_PALETTE_SIZE];
    int height = gvdp_output_height(&v);
    genesis_remix_begin_frame();
    memset(frame, 0, sizeof frame);
    for (int line = 0; line < height && line < stop; ++line) {
        if (line == g_edit_row && g_edit) g_edit();
        int width = gvdp_render_scanline(&v, line, row);
        for (unsigned i = 0; i < 64; ++i) {
            palette[i] = genesis_dac_cram_to_argb(v.cram[i], GENESIS_DAC_NORMAL);
            palette[i + 64] = genesis_dac_cram_to_argb(v.cram[i], GENESIS_DAC_SHADOW);
            palette[i + 128] = genesis_dac_cram_to_argb(v.cram[i], GENESIS_DAC_HIGHLIGHT);
        }
        palette[GVDP_WS_BAR_INDEX] = 0xFF000000u;
        for (int x = 0; x < width; ++x) frame[line * 512 + x] = palette[row[x]];
        gvdp_hd_bind_palette((unsigned)line, palette, GVDP_OUTPUT_PALETTE_SIZE);
        frame_w = width;
        if (observe) {
            /* As if the game had read the status port: a capture that ran on
             * the real VDP would raise these flags again. */
            v.sprite_overflow = 0;
            v.sprite_collision = 0;
            before_row = v;
            if (g_title) {
                static uint32_t native[GVDP_MAX_WIDTH];
                memcpy(native, frame + line * 512, (size_t)width * sizeof *native);
                if (g_title == 2 && line == g_title_y) frame[line * 512 + g_title_x] ^= 0x00010101u;
                genesis_remix_observe_title_line(&v, line, observe == 1,
                    g_title == 3 && line == g_title_y ? NULL : native, frame + line * 512,
                    g_title == 4 && line == g_title_y ? width - 8 : width);
            } else {
                genesis_remix_observe_line(&v, line, observe == 1);
            }
            CHECK(!memcmp(&before_row, &v, sizeof v));   /* the VDP is only read */
        }
    }
    frame_h = height;
}
static const uint32_t *present(int *w, int *h)
{
    memcpy(frame_before, frame, sizeof frame);
    const uint32_t *out = genesis_remix_process(frame, 512, frame_w, frame_h, w, h);
    CHECK(!memcmp(frame_before, frame, sizeof frame));   /* the input picture is only read */
    return out;
}

/* The submitted sprites, drawn in list order with the first one on top. */
static uint32_t canvas[320 * 240];
static void draw_sprite_list(int w, int h)
{
    memset(canvas, 0, sizeof canvas);
    for (size_t i = 0; i < spy.sprite_count; ++i) {
        const RrmxSprite2D *s = &spy.sprites[i];
        for (int y = 0; y < s->h; ++y)
            for (int x = 0; x < s->w; ++x) {
                int px = s->x + x, py = s->y + y;
                uint32_t c = spy.sprite_pixels[i][y * s->w + x];
                if (!c || px < 0 || px >= w || py < 0 || py >= h || canvas[py * w + px]) continue;
                canvas[py * w + px] = c;
            }
    }
}
static const RrmxSprite2D *sprite_at(int x, int y)
{
    for (size_t i = 0; i < spy.sprite_count; ++i)
        if (spy.sprites[i].x == x && spy.sprites[i].y == y) return &spy.sprites[i];
    return NULL;
}

static void activate(void)
{
    char error[64] = "x";
    CHECK(genesis_remix_activate_package("test-game", "Test Game", "/package", error, sizeof error) == RRMX_STATUS_OK);
    CHECK(genesis_remix_active() && error[0] == 0);
    spy.frame_result = 1;
    spy.backend = "spy";
    spy.upscale = 0;
}

static void sprites_scene(int h40)
{
    base_scene(h40);
    sprite_art(0x100, 4, 4, 1);          /* 32 x 32 */
    sprite_art(0x120, 2, 3, 7);          /* 16 x 24 */
    sprite_art(0x130, 1, 1, 3);
    sprite_art(0x140, 4, 4, 1);          /* the 32 x 32 art again, other tiles */
    sprite_art(0x160, 3, 1, 9);
    /* Link order 0 -> 1 -> 2 -> 5 -> 3 -> 4 -> 6 -> 7 -> end. */
    sat(0, 1, 20, 30, 4, 4, 0x0100);                       /* plain */
    sat(1, 2, 80, 30, 4, 4, 0x0100 | 0x0800 | 0x2000);     /* H flip, palette 1 */
    sat(2, 5, 140, 30, 4, 4, 0x0140 | 0x1000 | 0x4000);    /* V flip, palette 2, copy of the art */
    sat(5, 3, 200, 30, 2, 3, 0x0120 | 0x1800 | 0x8000);    /* both flips, high priority */
    sat(3, 4, -10, 100, 4, 4, 0x0100);                     /* off the left edge */
    sat(4, 6, 30, 110, 3, 1, 0x0160 | 0x6000);             /* overlaps slot 0? no: below */
    sat(6, 7, 36, 44, 1, 1, 0x0130 | 0x6000);              /* on top of slot 0's area, later in the list */
    sat(7, 0, 100, -20, 2, 3, 0x0120);                     /* off the top edge */
    /* Not in the list: the chain ended at slot 7. */
    sat(8, 0, 250, 150, 1, 1, 0x0130);
}

static void test_sprites(int h40)
{
    int w = 0, h = 0;
    const int width = h40 ? 320 : 256;
    sprites_scene(h40);
    run_picture(1, 1000);
    CHECK(frame_w == width && frame_h == 224);
    CHECK(present(&w, &h) != NULL);
    CHECK(!spy.sprites_null && spy.sprite_count == 8);
    /* Against the real picture: the planes are empty, so every dot is either a
     * listed sprite or the backdrop. */
    draw_sprite_list(width, 224);
    int wrong = 0;
    for (int y = 0; y < 224; ++y)
        for (int x = 0; x < width; ++x)
            wrong += frame[y * 512 + x] != (canvas[y * width + x] ? canvas[y * width + x] : color(5));
    CHECK(wrong == 0);
    /* Link order, which is the hardware's sprite priority. */
    static const int xs[8] = { 20, 80, 140, 200, -10, 30, 36, 100 };
    for (int i = 0; i < 8; ++i) CHECK(spy.sprites[i].x == xs[i]);
    const RrmxSprite2D *plain = sprite_at(20, 30), *flipped = sprite_at(80, 30);
    const RrmxSprite2D *copy = sprite_at(140, 30), *both = sprite_at(200, 30);
    CHECK(plain && flipped && copy && both);
    if (plain && flipped && copy && both) {
        CHECK(plain->w == 32 && plain->h == 32 && plain->tile_id == 0x100 && plain->palette_id == 0);
        CHECK(!plain->hflip && !plain->vflip && plain->priority == 0 && !plain->is_hud);
        CHECK(flipped->hflip && !flipped->vflip && flipped->palette_id == 1 && flipped->tile_id == 0x100);
        CHECK(copy->vflip && !copy->hflip && copy->palette_id == 2 && copy->tile_id == 0x140);
        CHECK(both->hflip && both->vflip && both->priority == 1 && both->w == 16 && both->h == 24);
        /* Pixel-only hash of the unflipped art: flips, palette and tile slot do not change it. */
        CHECK(plain->hash64 == art_hash(4, 4, 1));
        CHECK(flipped->hash64 == plain->hash64 && copy->hash64 == plain->hash64);
        CHECK(both->hash64 == art_hash(2, 3, 7) && both->hash64 != plain->hash64);
    }
    for (size_t i = 0; i < spy.sprite_count; ++i) CHECK(!spy.sprites[i].is_hud);
    /* With planes requested the sprite plane is the renderer's own. */
    CHECK(!spy.layers_null && spy.layer_count == 3);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], (size_t)width * 224 * 4));
}

static void test_layers(void)
{
    int w = 0, h = 0;
    sprites_scene(1);
    /* Plane B: a pattern everywhere. Plane A: a band with holes. Window: the
     * top two cell rows. All low priority, so the picture is S over A over B. */
    for (int fy = 0; fy < 8; ++fy)
        for (int fx = 0; fx < 8; ++fx) {
            texel(1, fx, fy, (unsigned)((fx + fy) % 14) + 1u);
            texel(2, fx, fy, (fx ^ fy) & 1 ? 9u : 0u);
            texel(3, fx, fy, fx == fy ? 0u : 12u);
        }
    for (unsigned cell = 0; cell < 64 * 32; ++cell) {
        word(0xE000 + cell * 2, 0x2001 | ((cell & 3) << 11));           /* B, palette 1, flips */
        word(0xC000 + cell * 2, (cell / 64) % 3 ? 0x4002 : 0x0000);     /* A, palette 2 or empty */
        word(0xD000 + cell * 2, 0x6003);                                /* window, palette 3 */
    }
    v.reg[0x12] = 0x02;                  /* window covers rows 0 to 15 */
    word(0xFC00, 0x0013);                /* plane A scroll x */
    word(0xFC02, 0x03F1);                /* plane B scroll x */
    v.vsram[0] = 0x0007;
    v.vsram[1] = 0x0021;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(!spy.layers_null && spy.layer_count == 3);
    static const uint8_t depth[3] = { 1, 0, 3 };
    for (int i = 0; i < 3; ++i) {
        CHECK(spy.layers[i].layer_id == i && spy.layers[i].z_plane == depth[i]);
        CHECK(spy.layers[i].width == 320 && spy.layers[i].height == 224);
        CHECK(spy.layers[i].stride_pixels == 320 && spy.layers[i].tile_grid == NULL);
    }
    CHECK(spy.layers[0].scroll_x == 0x13 && spy.layers[0].scroll_y == 7);
    CHECK(spy.layers[1].scroll_x == 0x3F1 && spy.layers[1].scroll_y == 0x21);
    CHECK(spy.layers[2].scroll_x == 0 && spy.layers[2].scroll_y == 0);
    int wrong = 0, a_dots = 0, b_dots = 0, s_dots = 0;
    for (int y = 0; y < 224; ++y)
        for (int x = 0; x < 320; ++x) {
            uint32_t a = spy.layer_pixels[0][y * 320 + x], b = spy.layer_pixels[1][y * 320 + x];
            uint32_t s = spy.layer_pixels[2][y * 320 + x];
            a_dots += a != 0; b_dots += b != 0; s_dots += s != 0;
            wrong += frame[y * 512 + x] != (s ? s : a ? a : b ? b : color(5));
        }
    CHECK(wrong == 0);
    CHECK(a_dots > 1000 && b_dots > 1000 && s_dots > 100);
    CHECK(spy.layer_pixels[0][1] == color(0x3C));          /* the window replaces plane A */
    draw_sprite_list(320, 224);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], 320 * 224 * 4));

    /* The caller's raster job capture is on: sprites, no planes. */
    run_picture(2, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(spy.layers_null && spy.layer_count == 0 && spy.sprite_count == 8);
}

static void test_limits(void)
{
    int w = 0, h = 0;
    base_scene(1);
    sprite_art(0x130, 1, 1, 3);
    for (unsigned i = 0; i < 22; ++i) sat(i, i + 1 < 22 ? i + 1 : 0, (int)i * 10, 50, 1, 1, 0x0130);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(spy.sprite_count == 20);       /* the row limit dropped two, as in the picture */
    draw_sprite_list(320, 224);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], 320 * 224 * 4));
    gvdp_set_unlimited_sprites(1);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(spy.sprite_count == 22);
    draw_sprite_list(320, 224);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], 320 * 224 * 4));
    gvdp_set_unlimited_sprites(0);

    /* An X = 0 sprite after another on its row hides the rest of that row. */
    base_scene(1);
    sprite_art(0x130, 1, 1, 3);
    sat(0, 1, 40, 60, 1, 1, 0x0130);
    sat(1, 2, -128, 60, 1, 1, 0x0130);   /* X word 0 */
    sat(2, 3, 80, 60, 1, 1, 0x0130);     /* hidden */
    sat(3, 0, 120, 90, 1, 1, 0x0130);    /* another row: drawn */
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(spy.sprite_count == 2 && sprite_at(40, 60) && sprite_at(120, 90) && !sprite_at(80, 60));
    draw_sprite_list(320, 224);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], 320 * 224 * 4));

    /* Shadow/highlight: colors 14 and 15 of line 3 shade, they are not drawn. */
    base_scene(1);
    v.reg[0x0C] = 0x89;
    for (int fy = 0; fy < 8; ++fy)
        for (int fx = 0; fx < 8; ++fx) texel(0x130, fx, fy, fx < 4 ? 14u : 7u);
    sat(0, 0, 40, 60, 1, 1, 0x0130 | 0x6000);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL);
    CHECK(spy.sprite_count == 1);
    CHECK(spy.sprite_pixels[0][0] == 0 && spy.sprite_pixels[0][7] == color(0x37));
    CHECK(spy.layer_pixels[2][60 * 320 + 40] == 0 && spy.layer_pixels[2][60 * 320 + 47] == color(0x37));
}

static void edit_table(void) { word(0xF800 + 6, 60 + 128); }
static void edit_pattern(void) { texel(0x100 + 2, 3, 3, 15); }
static void edit_mode(void) { v.reg[0x0C] = 0x00; }

static void test_no_stale_list(void)
{
    int w = 0, h = 0, calls;
    sprites_scene(1);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);

    /* Widened picture: a plain frame, and explicitly empty lists. */
    gvdp_set_ws_extra(16);
    run_picture(1, 1000);
    CHECK(frame_w == 352);
    calls = spy.sprite_calls;
    CHECK(present(&w, &h) != NULL && w == 352 && h == 224);
    CHECK(spy.sprite_calls == calls + 1 && spy.sprites_null && spy.sprite_count == 0);
    CHECK(spy.layers_null && spy.layer_count == 0);
    gvdp_set_ws_extra(0);

    /* Back to native: described again. */
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);

    /* Interlace mode 2 (448 rows). */
    v.reg[0x0C] = 0x87;
    run_picture(1, 1000);
    CHECK(frame_h == 448);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);
    v.reg[0x0C] = 0x81;

    /* A picture the adapter did not see drawn (a title's own row producer). */
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8);
    run_picture(0, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);

    /* A picture that stopped half way. */
    run_picture(1, 100);
    frame_h = 224;
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);

    /* A picture of another size than the one seen drawn. */
    run_picture(1, 1000);
    frame_w = 300;
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);
    frame_w = 320;
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);

    /* The sprite table changed while the picture was drawn: planes only. */
    g_edit = edit_table; g_edit_row = 40;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layer_count == 3);
    sprites_scene(1);
    g_edit = edit_pattern; g_edit_row = 40;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layer_count == 3);
    /* The picture width changed on the way down: nothing is described. */
    sprites_scene(1);
    g_edit = edit_mode; g_edit_row = 40;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);
    g_edit = NULL; g_edit_row = -1;

    /* A title's own sprite art or palette lines: not described. */
    static uint8_t bank[64], lines[2048];
    sprites_scene(1);
    v.vram[0xF802] |= 0x80;
    CHECK(gvdp_set_sprite_patterns(bank, sizeof bank, NULL));
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);
    CHECK(gvdp_set_sprite_patterns(NULL, 0, NULL));
    sprites_scene(1);
    gvdp_set_ext_tiles(lines);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprites_null && spy.layers_null);
    gvdp_set_ext_tiles(NULL);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);
}

/* Hooks the frontend already has keep working exactly as before. */
static void test_existing_hooks(void)
{
    int w = 0, h = 0;
    sprites_scene(1);
    gvdp_set_host_sprites(host_sprites, NULL);
    host_rows = 0;
    run_picture(0, 1000);
    const int plain_rows = host_rows;
    memcpy(frame_before, frame, sizeof frame);
    host_rows = 0;
    run_picture(1, 1000);
    CHECK(plain_rows == 224 && host_rows == plain_rows);   /* never called a second time */
    CHECK(!memcmp(frame, frame_before, sizeof frame));     /* and the picture is the same */
    /* The host callback's dots are not in a strict capture: sprites only. */
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layers_null);
    gvdp_set_host_sprites(NULL, NULL);

    /* Raster job capture: a picture observed without planes still publishes. */
    gvdp_hd_enable(1);
    sprites_scene(1);
    run_picture(2, 1000);
    const GVDPRasterFrame *job = gvdp_hd_acquire();
    CHECK(job != NULL);
    if (job) {
        CHECK(job->valid && job->width == 320 && job->height == 224 && job->row_count == 224);
        gvdp_hd_release(job);
    }
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layers_null);
    gvdp_hd_enable(0);
}

static void test_output(void)
{
    int w = 0, h = 0;
    sprites_scene(1);
    run_picture(1, 1000);
    /* In place: the core changed its own copy, never the caller's picture. */
    const uint32_t *out = present(&w, &h);
    CHECK(out && w == 320 && h == 224);
    int wrong = 0;
    for (int y = 0; out && y < 224; ++y)
        for (int x = 0; x < 320; ++x) wrong += out[y * 320 + x] != (frame[y * 512 + x] ^ 0x00FFFFFFu);
    CHECK(wrong == 0);
    /* A larger picture from the core is returned with its own size. */
    spy.upscale = 1;
    out = present(&w, &h);
    CHECK(out == spy.output && w == 640 && h == 448);
    spy.upscale = 0;
    /* Refused input never reaches the core. */
    const int frames = spy.frames;
    CHECK(genesis_remix_process(NULL, 512, 320, 224, &w, &h) == NULL);
    CHECK(genesis_remix_process(frame, 512, 0, 224, &w, &h) == NULL);
    CHECK(genesis_remix_process(frame, 100, 320, 224, &w, &h) == NULL);
    CHECK(genesis_remix_process(frame, 512, 320, 224, NULL, &h) == NULL);
    CHECK(spy.frames == frames);
}

/* Titles with their own scanline hooks (Sonic the Hedgehog has them) draw
 * every row themselves, often without changing it. */
static void test_title_rows(void)
{
    int w = 0, h = 0;
    sprites_scene(1);
    g_title = 1;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);
    draw_sprite_list(320, 224);
    CHECK(!memcmp(canvas, spy.layer_pixels[2], 320 * 224 * 4));

    /* A pixel no sprite touches: every sprite stays, the planes go. */
    g_title = 2;
    g_title_x = 319;
    g_title_y = 0;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 0);

    /* A pixel under one sprite: that sprite goes, the others stay. */
    const int x = spy.sprites[0].x, y = spy.sprites[0].y;
    CHECK(x >= 0 && y >= 0);
    g_title_x = x;
    g_title_y = y;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count > 0 && spy.sprite_count < 8 && spy.layer_count == 0);
    for (size_t i = 0; i < spy.sprite_count; ++i) {
        const RrmxSprite2D *s = &spy.sprites[i];
        CHECK(x < s->x || x >= s->x + s->w || y < s->y || y >= s->y + s->h);
    }

    /* The next untouched picture has everything again. */
    g_title = 1;
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.sprite_count == 8 && spy.layer_count == 3);

    /* No native row, or another width: a plain frame with empty lists. */
    for (g_title = 3; g_title <= 4; ++g_title) {
        run_picture(1, 1000);
        CHECK(present(&w, &h) != NULL && spy.sprite_count == 0 && spy.layer_count == 0);
    }
    g_title = 0;
}

int main(void)
{
    int w = 7, h = 7;
    char version[64] = "untouched";
    if (!freopen(kLog, "w", stderr)) return 2;

    /* Nothing enabled: nothing is created, observed, logged or returned. */
    sprites_scene(1);
    CHECK(!genesis_remix_active());
    run_picture(1, 1000);
    CHECK(genesis_remix_process(frame, 512, frame_w, frame_h, &w, &h) == NULL && w == 7 && h == 7);
    genesis_remix_shutdown();
    CHECK(spy.creates == 0 && spy.destroys == 0 && spy.frames == 0);
    CHECK(spy.sprite_calls == 0 && spy.layer_calls == 0);
    CHECK(read_log()[0] == 0);

    activate();
    CHECK(spy.creates == 1 && spy.desc.api_version == RECOMP_REMIX_API_VERSION);
    CHECK(spy.desc.mode == RECOMP_REMIX_MODE_2D && spy.desc.preferred_backend == RRMX_BACKEND_AUTO);
    CHECK(!strcmp(spy.engine, "segagenesisrecomp") && !strcmp(spy.platform, "genesis"));
    CHECK(!strcmp(spy.game_id, "test-game") && !strcmp(spy.root, "/package") && !strcmp(spy.entry, "remix.json"));
    CHECK(!strcmp(genesis_remix_format_build_version("1.2.3", version, sizeof version), "1.2.3+spy-1"));
    CHECK(!strcmp(genesis_remix_format_build_version(NULL, version, sizeof version), "dev+spy-1"));

    test_sprites(1);
    test_sprites(0);
    test_layers();
    test_limits();
    test_no_stale_list();
    test_title_rows();
    test_existing_hooks();
    test_output();
    CHECK(read_log()[0] == 0);

    /* The core failed a frame but still has its device: nothing changes. */
    sprites_scene(1);
    run_picture(1, 1000);
    spy.frame_result = 0;
    spy.backend = "metal";
    CHECK(present(&w, &h) == NULL && genesis_remix_active() && spy.destroys == 0);
    CHECK(read_log()[0] == 0);

    /* Device loss: one line, the context is destroyed, play continues. */
    spy.backend = "none";
    const int frames = spy.frames;
    CHECK(present(&w, &h) == NULL);
    CHECK(!genesis_remix_active() && spy.destroys == 1 && spy.frames == frames + 1);
    CHECK(!strcmp(read_log(), "[genesis_remix] Visual Remix disabled after GPU device loss. Running normally.\n"));
    run_picture(1, 1000);                /* observing is a no-op again */
    CHECK(present(&w, &h) == NULL && spy.frames == frames + 1 && spy.destroys == 1);
    CHECK(count_of(read_log(), "\n") == 1);

    /* A new start works, and shutdown destroys the context exactly once. */
    activate();
    sprites_scene(1);
    run_picture(1, 1000);
    CHECK(present(&w, &h) != NULL && spy.layer_count == 3);
    genesis_remix_shutdown();
    genesis_remix_shutdown();
    CHECK(!genesis_remix_active() && spy.creates == 2 && spy.destroys == 2);
    CHECK(count_of(read_log(), "\n") == 1);

    fflush(stderr);
    if (g_failures) { printf("%d check(s) failed\n", g_failures); return 1; }
    printf("visual_remix_capture (%s planes): OK\n", gvdp_plane_implementation());
    return 0;
}
