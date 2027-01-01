/* SDL side of the renderer choice rule (render_adapter.h). */
#ifndef GENESIS_RENDER_ADAPTER_SDL_H
#define GENESIS_RENDER_ADAPTER_SDL_H

#include "../sdl_compat.h"
#include "render_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fills `out` from the DXGI adapter behind a direct3d11 renderer. Returns 0
 * for any other renderer, on non-Windows hosts, or when the query fails. */
int genesis_render_query_d3d11_adapter(SDL_Renderer *renderer, GenesisRenderAdapter *out);

/* Applies genesis_render_auto_choice to a freshly created renderer and logs
 * the adapter once. Returns the renderer to use: `renderer` itself, or a
 * software renderer that replaced it (the original is then destroyed). Call it
 * before any texture is created on `renderer`. */
SDL_Renderer *genesis_render_select(SDL_Window *window, SDL_Renderer *renderer,
                                    Uint32 flags, int explicit_choice);

#ifdef __cplusplus
}
#endif

#endif
