/* SDL side of the renderer choice rule; see render_adapter_sdl.h. */
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#endif
#include "render_adapter_sdl.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
/* Local copies so the runner needs no dxguid import library. */
static const GUID k_iid_dxgi_device =
    {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
static const GUID k_iid_dxgi_adapter1 =
    {0x29038f61, 0x3839, 0x4626, {0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05}};

#if GENESIS_SDL3
/* SDL3 lends its device; SDL2 returns it with a reference for the caller. */
static ID3D11Device *d3d11_device(SDL_Renderer *renderer)
{
    ID3D11Device *device = (ID3D11Device *)SDL_GetPointerProperty(
        SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_D3D11_DEVICE_POINTER, NULL);
    if (device) ID3D11Device_AddRef(device);
    return device;
}
#else
#define d3d11_device SDL_RenderGetD3D11Device
#endif

static void fill_description(GenesisRenderAdapter *out, const WCHAR *desc)
{
    out->description[0] = '\0';
    if (WideCharToMultiByte(CP_UTF8, 0, desc, -1, out->description,
                            (int)sizeof out->description, NULL, NULL) <= 0)
        out->description[0] = '\0';
    out->description[sizeof out->description - 1] = '\0';
}
#endif

int genesis_render_query_d3d11_adapter(SDL_Renderer *renderer, GenesisRenderAdapter *out)
{
    memset(out, 0, sizeof *out);
#ifdef _WIN32
    GENESIS_SDL_RENDERER_INFO info;
    memset(&info, 0, sizeof info);
    if (!renderer || GENESIS_SDL_GET_RENDERER_INFO(renderer, &info) != 0 || !info.name ||
        strcmp(info.name, "direct3d11") != 0)
        return 0;
    ID3D11Device *device = d3d11_device(renderer);   /* AddRef'd */
    if (!device) return 0;
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter1 *adapter1 = NULL;
    int ok = 0;
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &k_iid_dxgi_device, (void **)&dxgi)) &&
        SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter))) {
        if (SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &k_iid_dxgi_adapter1, (void **)&adapter1))) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter1, &d))) {
                out->vendor_id = d.VendorId; out->device_id = d.DeviceId; out->flags = d.Flags;
                fill_description(out, d.Description);
                ok = 1;
            }
        } else {
            DXGI_ADAPTER_DESC d;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &d))) {
                out->vendor_id = d.VendorId; out->device_id = d.DeviceId;
                fill_description(out, d.Description);
                ok = 1;
            }
        }
    }
    if (adapter1) IDXGIAdapter1_Release(adapter1);
    if (adapter) IDXGIAdapter_Release(adapter);
    if (dxgi) IDXGIDevice_Release(dxgi);
    ID3D11Device_Release(device);
    return ok;
#else
    (void)renderer;
    return 0;
#endif
}

static int driver_index(const char *name)
{
    int n = SDL_GetNumRenderDrivers();
    for (int i = 0; i < n; ++i) {
        GENESIS_SDL_RENDERER_INFO info;
        if (GENESIS_SDL_GET_RENDER_DRIVER_INFO(i, &info) == 0 && info.name && !strcmp(info.name, name)) return i;
    }
    return -1;
}

SDL_Renderer *genesis_render_select(SDL_Window *window, SDL_Renderer *renderer,
                                    Uint32 flags, int explicit_choice)
{
    GenesisRenderAdapter adapter;
    if (!renderer || !genesis_render_query_d3d11_adapter(renderer, &adapter)) return renderer;
    int software = genesis_render_adapter_is_software(&adapter);
    const char *choice = genesis_render_auto_choice(explicit_choice, "direct3d11", &adapter);
    int index = choice ? driver_index(choice) : -1;
    fprintf(stderr, "[VIDEO] d3d11 adapter \"%s\" vendor=0x%04x device=0x%04x flags=0x%x software=%d -> %s\n",
            adapter.description, adapter.vendor_id, adapter.device_id, adapter.flags, software,
            index >= 0 ? "software renderer (auto: software adapter; set renderer in settings.ini or SDL_RENDER_DRIVER to override)"
            : choice ? "direct3d11 (no software render driver)"
            : explicit_choice && software ? "direct3d11 (explicit renderer setting)"
            : "direct3d11");
    if (index < 0) return renderer;
    SDL_DestroyRenderer(renderer);
    SDL_Renderer *replacement = GENESIS_SDL_CREATE_RENDERER(window, index, flags);
    if (replacement) return replacement;
    fprintf(stderr, "[VIDEO] software renderer failed (%s); recreating the default renderer\n", SDL_GetError());
    return GENESIS_SDL_CREATE_RENDERER(window, -1, flags);
}
