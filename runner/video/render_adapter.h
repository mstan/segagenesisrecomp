/* Renderer choice when an accelerated SDL driver runs on a software adapter.
 *
 * On a Windows host whose GPU has no 3D driver (a display-only VM GPU, a
 * Basic Display fallback), Direct3D 11 still initializes, on WARP: the
 * "Microsoft Basic Render Driver" software rasteriser. Presenting our 2D
 * frame through WARP costs more than SDL's own software renderer, enough to
 * drop below real time. The rule here is pure (no SDL, no Windows headers) so
 * it can be unit tested on any host; render_adapter_sdl.c queries the adapter
 * and swaps the renderer. */
#ifndef GENESIS_RENDER_ADAPTER_H
#define GENESIS_RENDER_ADAPTER_H

#ifdef __cplusplus
extern "C" {
#endif

/* DXGI_ADAPTER_FLAG_SOFTWARE (dxgi.h), repeated so the rule needs no header. */
#define GENESIS_ADAPTER_FLAG_SOFTWARE 0x2u
/* Microsoft Basic Render Driver (WARP): PCI vendor and device ids. */
#define GENESIS_ADAPTER_WARP_VENDOR 0x1414u
#define GENESIS_ADAPTER_WARP_DEVICE 0x008Cu

typedef struct GenesisRenderAdapter {
    unsigned vendor_id;
    unsigned device_id;
    unsigned flags;            /* DXGI_ADAPTER_DESC1.Flags (0 when only DESC is available) */
    char description[128];     /* UTF-8 */
} GenesisRenderAdapter;

/* 1 when the adapter is a software rasteriser: the DXGI software flag, the
 * WARP vendor/device pair, or a "Basic Render Driver" description. */
int genesis_render_adapter_is_software(const GenesisRenderAdapter *adapter);

/* 1 when the player chose a renderer: a non-empty SDL_RENDER_DRIVER
 * environment value, or a settings value other than "" or "auto". */
int genesis_render_explicit(const char *env_driver, const char *setting);

/* The settings.ini `renderer` value is "auto" or an SDL driver name:
 * 1..31 characters of [a-z0-9_]. Inline, so app_config.c links alone. */
static inline int genesis_render_setting_valid(const char *value)
{
    int n = 0;
    if (!value) return 0;
    for (; value[n]; ++n) {
        char c = value[n];
        if (n >= 31 || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return n > 0;
}

/* The SDL driver to switch to after `created` was made on `adapter`, or NULL
 * to keep it. Only an automatic direct3d11 choice on a software adapter
 * changes, to "software"; an explicit choice is always kept. */
const char *genesis_render_auto_choice(int explicit_choice, const char *created,
                                       const GenesisRenderAdapter *adapter);

#ifdef __cplusplus
}
#endif

#endif
