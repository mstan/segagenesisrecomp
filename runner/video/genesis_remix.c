/* SPDX-License-Identifier: MIT
 * segagenesisrecomp host adapter for the versioned 2D remix plugin ABI (recomp_remix_abi.h).
 *
 * Separates Genesis VDP Plane A (BG1), Plane B (BG2), Window (BG3 HUD), and
 * Sprites (OBJ) per scanline, plus decodes the Genesis Sprite Attribute Table
 * (SAT) with canonical unflipped sprite hashes and ARGB thumbnails.
 * Zero overhead when inactive.
 */
#include "genesis_remix.h"

#include "genesis_dac.h"
#include "recomp_remix_abi.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define GENESIS_REMIX_MAX_TAP_H 480
#define GENESIS_REMIX_MAX_SPRITE_DIM 32u

bool g_genesis_remix_tap_enabled = false;

static void *g_remix_dl = NULL;
static RrmxPluginV1 g_remix_plugin;
static uint32_t g_remix_plugin_size = 0;
static bool g_remix_plugin_loaded = false;
static RrmxAbiContext *g_remix_ctx = NULL;
static bool g_remix_netplay_active = false;
static char g_remix_game_id[128];
static char g_remix_display_name[128];

static uint32_t *g_tap_plane_a = NULL;
static uint32_t *g_tap_plane_b = NULL;
static uint32_t *g_tap_window = NULL;
static uint32_t *g_tap_obj = NULL;
static int g_tap_stride = 0;
static int g_tap_width = 0;
static int g_tap_height = 0;
static bool g_tap_has_window = false;
static int16_t g_scroll_ax = 0, g_scroll_ay = 0;
static int16_t g_scroll_bx = 0, g_scroll_by = 0;

static uint32_t *g_work_argb = NULL;
static uint32_t *g_pad_layers[4] = {NULL, NULL, NULL, NULL};
static size_t g_work_cap = 0;
static uint32_t *g_sprite_pix_pool = NULL;

static inline uint16_t genesis_vram_word(const GVDP *v, uint16_t addr) {
    return (uint16_t)(((uint16_t)v->vram[addr] << 8) | v->vram[(uint16_t)(addr + 1u)]);
}

static bool genesis_remix_file_exists(const char *path) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool genesis_remix_resolve_lib(char *out_path, size_t cap) {
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    if (env_lib && env_lib[0]) {
        snprintf(out_path, cap, "%s", env_lib);
        return true;
    }
#if defined(_WIN32)
    static const char *kDefaults[] = {"recomp_remix_plugin.dll", "plugins\\recomp_remix_plugin.dll"};
#elif defined(__APPLE__)
    static const char *kDefaults[] = {"librecomp_remix_plugin.dylib", "plugins/librecomp_remix_plugin.dylib"};
#else
    static const char *kDefaults[] = {"librecomp_remix_plugin.so", "plugins/librecomp_remix_plugin.so"};
#endif
    for (size_t i = 0; i < sizeof(kDefaults) / sizeof(kDefaults[0]); ++i) {
        if (genesis_remix_file_exists(kDefaults[i])) {
            snprintf(out_path, cap, "%s", kDefaults[i]);
            return true;
        }
    }
    return false;
}

static bool genesis_remix_resolve_config(char *out_path, size_t cap) {
    const char *env_cfg = getenv("RECOMP_REMIX_CONFIG");
    if (env_cfg && env_cfg[0]) {
        snprintf(out_path, cap, "%s", env_cfg);
        return true;
    }
    if (!g_remix_game_id[0]) return false;
    static const char *kPrefixes[] = {"mods/visual-remix/", "plugins/", ""};
    static const char *kExts[] = {".remix.json"};
    char candidate[512];
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++i) {
        for (size_t j = 0; j < sizeof(kExts) / sizeof(kExts[0]); ++j) {
            int n = snprintf(candidate, sizeof(candidate), "%s%s%s", kPrefixes[i], g_remix_game_id, kExts[j]);
            if (n > 0 && (size_t)n < sizeof(candidate) && genesis_remix_file_exists(candidate)) {
                snprintf(out_path, cap, "%s", candidate);
                return true;
            }
        }
    }
    return false;
}

static bool genesis_remix_should_enable(void) {
    const char *en = getenv("RECOMP_REMIX_ENABLED");
    if (en && en[0]) return en[0] != '0';
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    return (env_lib && env_lib[0]);
}

static bool genesis_remix_load_plugin(void) {
    if (g_remix_plugin_loaded) return true;
    char lib_path[1024];
    if (!genesis_remix_resolve_lib(lib_path, sizeof(lib_path))) return false;

    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    g_remix_plugin.struct_size = (uint32_t)sizeof(g_remix_plugin);
    RrmxAbiGetV1Fn get_fn = NULL;
#if defined(_WIN32)
    HMODULE mod = LoadLibraryA(lib_path);
    if (!mod) {
        fprintf(stderr, "[genesis_remix] LoadLibraryA failed for '%s'\n", lib_path);
        return false;
    }
    get_fn = (RrmxAbiGetV1Fn)(void *)GetProcAddress(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = (void *)mod;
#else
    void *mod = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!mod) {
        fprintf(stderr, "[genesis_remix] dlopen failed for '%s': %s\n", lib_path, dlerror());
        return false;
    }
    *(void **)(&get_fn) = dlsym(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = mod;
#endif
    if (!get_fn || !get_fn(&g_remix_plugin) ||
        g_remix_plugin.struct_size < RRMX_PLUGIN_V1_MIN_SIZE ||
        g_remix_plugin.abi_version != RRMX_ABI_VERSION ||
        (g_remix_plugin.supported_modes & RRMX_ABI_MODE_2D) == 0) {
        fprintf(stderr, "[genesis_remix] invalid or incompatible remix plugin '%s'\n", lib_path);
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
        memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
        g_remix_plugin_size = 0;
        return false;
    }
    g_remix_plugin_size = g_remix_plugin.struct_size;
    g_remix_plugin_loaded = true;
    return true;
}

static bool genesis_remix_ensure_tap(int total) {
    if (total <= 0) return false;
    if (total > GVDP_MAX_WIDTH) total = GVDP_MAX_WIDTH;
    if (g_tap_stride >= total && g_tap_plane_a && g_tap_plane_b && g_tap_window && g_tap_obj) {
        return true;
    }
    int new_stride = GVDP_MAX_WIDTH;
    size_t count = (size_t)new_stride * (size_t)GENESIS_REMIX_MAX_TAP_H;
    free(g_tap_plane_a);
    free(g_tap_plane_b);
    free(g_tap_window);
    free(g_tap_obj);
    g_tap_plane_a = (uint32_t *)calloc(count, sizeof(uint32_t));
    g_tap_plane_b = (uint32_t *)calloc(count, sizeof(uint32_t));
    g_tap_window  = (uint32_t *)calloc(count, sizeof(uint32_t));
    g_tap_obj     = (uint32_t *)calloc(count, sizeof(uint32_t));
    if (!g_tap_plane_a || !g_tap_plane_b || !g_tap_window || !g_tap_obj) {
        free(g_tap_plane_a); free(g_tap_plane_b); free(g_tap_window); free(g_tap_obj);
        g_tap_plane_a = g_tap_plane_b = g_tap_window = g_tap_obj = NULL;
        g_tap_stride = 0;
        return false;
    }
    g_tap_stride = new_stride;
    return true;
}

static bool genesis_remix_ensure_work(size_t pixels) {
    if (pixels <= g_work_cap && g_work_argb && g_pad_layers[0]) return true;
    uint32_t *w = (uint32_t *)realloc(g_work_argb, pixels * sizeof(uint32_t));
    if (!w) return false;
    g_work_argb = w;
    for (int i = 0; i < 4; ++i) {
        uint32_t *p = (uint32_t *)realloc(g_pad_layers[i], pixels * sizeof(uint32_t));
        if (!p) return false;
        g_pad_layers[i] = p;
    }
    g_work_cap = pixels;
    return true;
}

void genesis_remix_tap_clear_line(int line, int total) {
    if (!g_genesis_remix_tap_enabled || line < 0 || line >= GENESIS_REMIX_MAX_TAP_H) return;
    if (!genesis_remix_ensure_tap(total)) return;
    if (total > g_tap_stride) total = g_tap_stride;
    size_t row = (size_t)line * (size_t)g_tap_stride;
    memset(g_tap_plane_a + row, 0, (size_t)total * sizeof(uint32_t));
    memset(g_tap_plane_b + row, 0, (size_t)total * sizeof(uint32_t));
    memset(g_tap_window  + row, 0, (size_t)total * sizeof(uint32_t));
    memset(g_tap_obj     + row, 0, (size_t)total * sizeof(uint32_t));
    g_tap_width = total;
    if (line + 1 > g_tap_height) g_tap_height = line + 1;
}

void genesis_remix_tap_scanline(const GVDP *v, int line, int total, int content_start,
                                int content_end, int native_w, int offset,
                                int hs_a, int vs_a, int hs_b, int vs_b,
                                int window_x, int window_h_right, int window_v_in,
                                const uint8_t *plane_a, const uint8_t *plane_b,
                                const uint8_t *spr_idx, const uint8_t *spr_op) {
    if (!g_genesis_remix_tap_enabled || !v || line < 0 || line >= GENESIS_REMIX_MAX_TAP_H) return;
    if (!genesis_remix_ensure_tap(total)) return;
    if (total > g_tap_stride) total = g_tap_stride;
    if (content_end > total) content_end = total;

    size_t row = (size_t)line * (size_t)g_tap_stride;
    uint32_t *dst_a = g_tap_plane_a + row;
    uint32_t *dst_b = g_tap_plane_b + row;
    uint32_t *dst_w = g_tap_window  + row;
    uint32_t *dst_o = g_tap_obj     + row;
    memset(dst_a, 0, (size_t)total * sizeof(uint32_t));
    memset(dst_b, 0, (size_t)total * sizeof(uint32_t));
    memset(dst_w, 0, (size_t)total * sizeof(uint32_t));
    memset(dst_o, 0, (size_t)total * sizeof(uint32_t));

    uint32_t pal[64];
    for (int i = 0; i < 64; ++i) {
        pal[i] = genesis_dac_cram_to_argb(v->cram[i], GENESIS_DAC_NORMAL);
    }

    for (int xo = content_start; xo < content_end; ++xo) {
        int x = xo - offset;
        bool in_win = (x >= 0 && x < native_w) &&
                      (window_v_in || (window_h_right ? (x >= window_x) : (x < window_x)));
        uint8_t pa = plane_a[xo];
        if ((pa & 0x40u) != 0u) {
            uint32_t c = pal[pa & 0x3Fu];
            if (in_win) {
                dst_w[xo] = c;
                g_tap_has_window = true;
            } else {
                dst_a[xo] = c;
            }
        }
        uint8_t pb = plane_b[xo];
        if ((pb & 0x40u) != 0u) {
            dst_b[xo] = pal[pb & 0x3Fu];
        }
        if (spr_op[xo] != 0u) {
            dst_o[xo] = pal[spr_idx[xo] & 0x3Fu];
        }
    }

    if (line == 112) {
        g_scroll_ax = (int16_t)(-hs_a);
        g_scroll_ay = (int16_t)vs_a;
        g_scroll_bx = (int16_t)(-hs_b);
        g_scroll_by = (int16_t)vs_b;
    }
    g_tap_width = total;
    if (line + 1 > g_tap_height) g_tap_height = line + 1;
}

static void genesis_remix_submit_sprites(const GVDP *v, int fb_w, int fb_h) {
    if (!g_remix_ctx || !g_remix_plugin.submit_sprites_2d || !v) return;

    const size_t sprite_stride = (size_t)GENESIS_REMIX_MAX_SPRITE_DIM * GENESIS_REMIX_MAX_SPRITE_DIM;
    if (!g_sprite_pix_pool) {
        g_sprite_pix_pool =
            (uint32_t *)calloc((size_t)RRMX_ABI_MAX_SPRITES * sprite_stride, sizeof(uint32_t));
        if (!g_sprite_pix_pool) return;
    }

    int h40 = (v->reg[0x0C] & 0x01u) != 0u;
    int im2 = ((v->reg[0x0C] >> 1) & 0x03u) == 0x03u;
    int max_sprites = h40 ? 80 : 64;
    int native_w = h40 ? 320 : 256;
    int x_offset = fb_w > native_w ? (fb_w - native_w) / 2 : 0;
    uint16_t sat = (uint16_t)((v->reg[0x05] & (h40 ? 0x7Eu : 0x7Fu)) << 9);

    uint32_t pal_argb[64];
    for (int i = 0; i < 64; ++i) {
        pal_argb[i] = genesis_dac_cram_to_argb(v->cram[i], GENESIS_DAC_NORMAL);
    }

    RrmxAbiSprite2D out_sprites[RRMX_ABI_MAX_SPRITES];
    size_t out_count = 0;
    int link = 0;

    for (int n = 0; n < max_sprites && out_count < RRMX_ABI_MAX_SPRITES; ++n) {
        uint16_t e = (uint16_t)(sat + (uint16_t)link * 8u);
        int sy = (int)(genesis_vram_word(v, e) & (im2 ? 0x3FFu : 0x1FFu)) - (im2 ? 256 : 128);
        uint8_t sz = v->vram[(uint16_t)(e + 2u)];
        int hsz = ((sz >> 2) & 3) + 1;
        int vsz = (sz & 3) + 1;
        int next = v->vram[(uint16_t)(e + 3u)] & 0x7F;

        uint16_t attr = genesis_vram_word(v, (uint16_t)(e + 4u));
        uint16_t raw_x = genesis_vram_word(v, (uint16_t)(e + 6u));
        int sx = (int)(raw_x & 0x3FFu) - 128;

        uint8_t sw = (uint8_t)(hsz * 8);
        uint8_t sh = (uint8_t)(vsz * (im2 ? 16 : 8));
        if (sh > GENESIS_REMIX_MAX_SPRITE_DIM) sh = (uint8_t)GENESIS_REMIX_MAX_SPRITE_DIM;

        int draw_x = sx + x_offset;
        int draw_y = sy;
        if (draw_x + (int)sw > 0 && draw_x < fb_w && draw_y + (int)sh > 0 && draw_y < fb_h) {
            uint16_t tile_base = (uint16_t)(attr & 0x07FFu);
            uint8_t pal = (uint8_t)((attr >> 13) & 3u);
            uint8_t prio = (attr & 0x8000u) ? 1u : 0u;
            bool hflip = (attr & 0x0800u) != 0u;
            bool vflip = (attr & 0x1000u) != 0u;

            uint32_t *dst_px = g_sprite_pix_pool + out_count * sprite_stride;

            /* Canonical unflipped FNV-1a hash over tile pixels so mirrored
             * instances share an identical hash64. */
            uint64_t hash = 14695981039346656037ULL;
            hash ^= (uint64_t)tile_base;
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)pal;
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)sw;
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)sh;
            hash *= 1099511628211ULL;

            int opaque_count = 0;
            int cell_h_shift = im2 ? 4 : 3;
            int cell_h_mask = (1 << cell_h_shift) - 1;
            int tile_bytes = im2 ? 64 : 32;

            for (int src_y = 0; src_y < (int)sh; ++src_y) {
                int dst_y = vflip ? ((int)sh - 1 - src_y) : src_y;
                int cy = src_y >> cell_h_shift;
                int fy = src_y & cell_h_mask;
                for (int src_x = 0; src_x < (int)sw; ++src_x) {
                    int dst_x = hflip ? ((int)sw - 1 - src_x) : src_x;
                    int cx = src_x >> 3;
                    int fx = src_x & 7;
                    uint16_t tnum = (uint16_t)((tile_base + (uint16_t)(cx * vsz + cy)) & 0x07FFu);
                    uint16_t addr = (uint16_t)((tnum * (uint32_t)tile_bytes + (uint32_t)fy * 4u +
                                                (uint32_t)(fx >> 1)) & 0xFFFFu);
                    uint8_t byte = v->vram[addr];
                    uint8_t ci = (fx & 1) ? (byte & 0x0Fu) : (byte >> 4);
                    uint32_t argb = ci ? pal_argb[(uint32_t)pal * 16u + (uint32_t)ci] : 0u;
                    if (ci) opaque_count++;
                    dst_px[(size_t)dst_y * (size_t)sw + (size_t)dst_x] = argb;
                    hash ^= (uint64_t)(ci + 1u);
                    hash *= 1099511628211ULL;
                }
            }

            if (opaque_count > 0) {
                RrmxAbiSprite2D *sp = &out_sprites[out_count++];
                memset(sp, 0, sizeof(*sp));
                sp->struct_size = (uint32_t)sizeof(*sp);
                sp->tile_id = tile_base;
                sp->palette_id = pal;
                sp->priority = prio;
                sp->x = (int16_t)draw_x;
                sp->y = (int16_t)draw_y;
                sp->w = sw;
                sp->h = sh;
                sp->hflip = hflip;
                sp->vflip = vflip;
                sp->is_hud = false;
                sp->hash64 = hash;
                sp->pixels_argb = dst_px;
            }
        }

        if (next == 0) break;
        link = next;
    }

    g_remix_plugin.submit_sprites_2d(g_remix_ctx, out_sprites, out_count);
}

static void genesis_remix_submit_layers(int fb_w, int fb_h) {
    if (!g_remix_ctx || !g_remix_plugin.submit_layers_2d) return;
    if (!g_tap_plane_a || g_tap_width <= 0 || g_tap_height <= 0) return;

    int copy_h = fb_h < g_tap_height ? fb_h : g_tap_height;
    int copy_w = fb_w < g_tap_width ? fb_w : g_tap_width;
    int dst_x0 = fb_w > g_tap_width ? (fb_w - g_tap_width) / 2 : 0;
    int src_x0 = g_tap_width > fb_w ? (g_tap_width - fb_w) / 2 : 0;

    const uint32_t *tap_srcs[4] = {g_tap_plane_a, g_tap_plane_b, g_tap_window, g_tap_obj};
    size_t n = (size_t)fb_w * (size_t)fb_h;
    for (int li = 0; li < 4; ++li) {
        if (li == 2 && !g_tap_has_window) continue;
        memset(g_pad_layers[li], 0, n * sizeof(uint32_t));
        for (int y = 0; y < copy_h; ++y) {
            memcpy(g_pad_layers[li] + (size_t)y * (size_t)fb_w + (size_t)dst_x0,
                   tap_srcs[li] + (size_t)y * (size_t)g_tap_stride + (size_t)src_x0,
                   (size_t)copy_w * sizeof(uint32_t));
        }
    }

    RrmxAbiLayer2D layers[4];
    size_t count = 0;
    memset(layers, 0, sizeof(layers));

    /* Plane A -> BG1 (near foreground) */
    RrmxAbiLayer2D *la = &layers[count++];
    la->struct_size = (uint32_t)sizeof(*la);
    la->layer_id = 0u;
    la->z_plane = 2u;
    la->scroll_x = g_scroll_ax;
    la->scroll_y = g_scroll_ay;
    la->width = fb_w;
    la->height = fb_h;
    la->stride_pixels = (size_t)fb_w;
    la->pixels_argb = g_pad_layers[0];

    /* Plane B -> BG2 (far parallax backdrop) */
    RrmxAbiLayer2D *lb = &layers[count++];
    lb->struct_size = (uint32_t)sizeof(*lb);
    lb->layer_id = 1u;
    lb->z_plane = 0u;
    lb->scroll_x = g_scroll_bx;
    lb->scroll_y = g_scroll_by;
    lb->width = fb_w;
    lb->height = fb_h;
    lb->stride_pixels = (size_t)fb_w;
    lb->pixels_argb = g_pad_layers[1];

    /* Window -> BG3 (HUD) when active */
    if (g_tap_has_window) {
        RrmxAbiLayer2D *lw = &layers[count++];
        lw->struct_size = (uint32_t)sizeof(*lw);
        lw->layer_id = 2u;
        lw->z_plane = 4u;
        lw->width = fb_w;
        lw->height = fb_h;
        lw->stride_pixels = (size_t)fb_w;
        lw->pixels_argb = g_pad_layers[2];
    }

    /* Sprites -> OBJ */
    RrmxAbiLayer2D *lo = &layers[count++];
    lo->struct_size = (uint32_t)sizeof(*lo);
    lo->layer_id = 4u;
    lo->z_plane = 3u;
    lo->width = fb_w;
    lo->height = fb_h;
    lo->stride_pixels = (size_t)fb_w;
    lo->pixels_argb = g_pad_layers[3];

    g_remix_plugin.submit_layers_2d(g_remix_ctx, layers, count);
}

void genesis_remix_init(const char *game_id, const char *display_name) {
    if (game_id && game_id[0]) {
        snprintf(g_remix_game_id, sizeof(g_remix_game_id), "%s", game_id);
    } else {
        g_remix_game_id[0] = 0;
    }
    if (display_name && display_name[0]) {
        snprintf(g_remix_display_name, sizeof(g_remix_display_name), "%s", display_name);
    } else {
        g_remix_display_name[0] = 0;
    }

    if (g_remix_ctx) return;
    if (!genesis_remix_should_enable()) return;
    if (!genesis_remix_load_plugin() || !g_remix_plugin.create_from_env) return;

    RrmxAbiConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = (uint32_t)sizeof(cfg);
    cfg.abi_version = RRMX_ABI_VERSION;
    cfg.mode = RRMX_ABI_MODE_2D;
    cfg.engine = "segagenesisrecomp";
    cfg.platform = "genesis";
    cfg.game_id = g_remix_game_id[0] ? g_remix_game_id : NULL;
    cfg.display_name = g_remix_display_name[0] ? g_remix_display_name : NULL;
    char resolved_cfg[1024];
    cfg.config_path = genesis_remix_resolve_config(resolved_cfg, sizeof(resolved_cfg)) ? resolved_cfg : NULL;
    cfg.allow_dev_control = false;

    g_remix_ctx = g_remix_plugin.create_from_env(&cfg);
    if (!g_remix_ctx) return;

    if (g_remix_netplay_active &&
        g_remix_plugin_size >=
            offsetof(RrmxPluginV1, set_netplay_active) + sizeof(g_remix_plugin.set_netplay_active) &&
        g_remix_plugin.set_netplay_active) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, true);
    }

    g_genesis_remix_tap_enabled = true;
    g_tap_has_window = false;
    g_tap_height = 0;
}

void genesis_remix_shutdown(void) {
    g_genesis_remix_tap_enabled = false;
    if (g_remix_ctx) {
        if (g_remix_plugin.destroy) {
            g_remix_plugin.destroy(g_remix_ctx);
        }
        g_remix_ctx = NULL;
    }
    if (g_remix_dl) {
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
    }
    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    g_remix_plugin_size = 0;
    g_remix_plugin_loaded = false;

    free(g_tap_plane_a); free(g_tap_plane_b); free(g_tap_window); free(g_tap_obj);
    g_tap_plane_a = g_tap_plane_b = g_tap_window = g_tap_obj = NULL;
    g_tap_stride = 0; g_tap_width = 0; g_tap_height = 0; g_tap_has_window = false;

    free(g_work_argb); g_work_argb = NULL;
    for (int i = 0; i < 4; ++i) { free(g_pad_layers[i]); g_pad_layers[i] = NULL; }
    free(g_sprite_pix_pool); g_sprite_pix_pool = NULL;
    g_work_cap = 0;
}

void genesis_remix_set_netplay_active(bool active) {
    g_remix_netplay_active = active;
    if (g_remix_ctx &&
        g_remix_plugin_size >=
            offsetof(RrmxPluginV1, set_netplay_active) + sizeof(g_remix_plugin.set_netplay_active) &&
        g_remix_plugin.set_netplay_active) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, active);
    }
}

bool genesis_remix_is_active(void) {
    return g_remix_ctx != NULL;
}

bool genesis_remix_present(const uint32_t *base_argb, int width, int height, int src_stride,
                           const GVDP *vdp, const uint32_t **out_pixels,
                           int *out_width, int *out_height) {
    if (!g_remix_ctx || !base_argb || width <= 0 || height <= 0 || src_stride < width) {
        return false;
    }
    size_t n = (size_t)width * (size_t)height;
    if (!genesis_remix_ensure_work(n)) return false;

    for (int y = 0; y < height; ++y) {
        memcpy(g_work_argb + (size_t)y * (size_t)width,
               base_argb + (size_t)y * (size_t)src_stride,
               (size_t)width * sizeof(uint32_t));
    }

    genesis_remix_submit_sprites(vdp, width, height);
    genesis_remix_submit_layers(width, height);

    /* Reset per-frame window/height latches for the next VDP frame. */
    g_tap_has_window = false;
    g_tap_height = 0;

    if (g_remix_plugin.on_frame_argb) {
        g_remix_plugin.on_frame_argb(g_remix_ctx, g_work_argb, (size_t)width, width, height);
    }

    const uint32_t *result = g_work_argb;
    int res_w = width;
    int res_h = height;

    if (g_remix_plugin.get_hd_frame_argb) {
        const uint32_t *hd_px = NULL;
        int hd_w = 0, hd_h = 0, hd_scale = 1;
        if (g_remix_plugin.get_hd_frame_argb(g_remix_ctx, &hd_px, &hd_w, &hd_h, &hd_scale) &&
            hd_px && hd_w > 0 && hd_h > 0) {
            result = hd_px;
            res_w = hd_w;
            res_h = hd_h;
        }
    }

    *out_pixels = result;
    *out_width = res_w;
    *out_height = res_h;
    return true;
}
