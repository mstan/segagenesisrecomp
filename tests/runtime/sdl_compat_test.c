/* SDL2 behaviour that the runner relies on, checked through sdl_compat.h on
 * both backends. Uses the dummy video driver, so nothing appears on screen. */
#define SDL_MAIN_HANDLED
#if GENESIS_SDL3
/* Included first, so the two calls below can be watched inside sdl_compat.h. */
#include <SDL3/SDL.h>
static int closest_w, closest_h, syncs;
static bool test_closest_mode(SDL_DisplayID display, int w, int h, float rate, bool high_density,
                              SDL_DisplayMode *closest)
{
    (void)display; (void)rate; (void)high_density; (void)closest;
    closest_w = w; closest_h = h;
    return false;
}
static bool test_sync_window(SDL_Window *window) { ++syncs; return SDL_SyncWindow(window); }
#define SDL_GetClosestFullscreenDisplayMode test_closest_mode
#define SDL_SyncWindow test_sync_window
#endif
#include "../../runner/sdl_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do{if(!(c)){fprintf(stderr,"line %d: %s (%s)\n",__LINE__,#c,SDL_GetError());exit(1);}}while(0)

/* A driver named by the hint is used even when the flags ask for another kind. */
static SDL_Renderer *hinted_software_renderer(SDL_Window *window)
{
    GENESIS_SDL_RENDERER_INFO info;
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    SDL_Renderer *renderer = GENESIS_SDL_CREATE_RENDERER(window, -1, GENESIS_SDL_RENDERER_ACCELERATED);
    CHECK(renderer);
    CHECK(!GENESIS_SDL_GET_RENDERER_INFO(renderer, &info) && !strcmp(info.name, "software"));
    return renderer;
}

/* A driver taken by index is used whatever the hint and the flags say. */
static void indexed_software_renderer(SDL_Window *window)
{
    GENESIS_SDL_RENDERER_INFO info;
    int index = SDL_GetNumRenderDrivers() - 1;
    while (index >= 0 && (GENESIS_SDL_GET_RENDER_DRIVER_INFO(index, &info) || strcmp(info.name, "software"))) --index;
    CHECK(index >= 0);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
    SDL_Renderer *renderer = GENESIS_SDL_CREATE_RENDERER(window, index,
        GENESIS_SDL_RENDERER_ACCELERATED | GENESIS_SDL_RENDERER_PRESENTVSYNC);
    CHECK(renderer);
    CHECK(!GENESIS_SDL_GET_RENDERER_INFO(renderer, &info) && !strcmp(info.name, "software"));
    SDL_DestroyRenderer(renderer);
}

#if GENESIS_SDL3
static float wheel(SDL_Renderer *renderer, float y)
{
    SDL_Event ev = {0}, copy;
    ev.type = SDL_EVENT_MOUSE_WHEEL;
    ev.wheel.y = y;
    return genesis_sdl3_render_pointer_event(renderer, &ev, &copy)->wheel.y;
}

static void pointer_events(SDL_Window *window, SDL_Renderer *renderer)
{
    /* Fractions add up to whole steps; turning round drops the remainder. */
    for (int logical = 0; logical < 2; ++logical) {
        CHECK(!GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, logical ? 320 : 0, logical ? 240 : 0));
        CHECK(wheel(renderer, 1.0f) == 1.0f && wheel(renderer, -2.0f) == -2.0f);
        CHECK(wheel(renderer, 0.25f) == 0.0f && wheel(renderer, 0.5f) == 0.0f);
        CHECK(wheel(renderer, 0.5f) == 1.0f && wheel(renderer, -0.75f) == 0.0f);
        CHECK(wheel(renderer, -0.25f) == -1.0f);
    }

    SDL_Event ev = {0}, copy;
    const SDL_Event *out;
    ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    ev.button.windowID = SDL_GetWindowID(window);
    ev.button.x = 320.0f; ev.button.y = 120.0f;
    out = genesis_sdl3_render_pointer_event(renderer, &ev, &copy);
    CHECK(out->button.x == 160.0f && out->button.y == 60.0f);

    /* SDL2 had no cancelled touch: it sent a finger up. */
    memset(&ev, 0, sizeof ev);
    ev.type = SDL_EVENT_FINGER_CANCELED;
    ev.tfinger.windowID = SDL_GetWindowID(window);
    ev.tfinger.x = 0.5f; ev.tfinger.y = 2.0f;
    out = genesis_sdl3_render_pointer_event(renderer, &ev, &copy);
    CHECK(out->type == SDL_EVENT_FINGER_UP && out->tfinger.x == 0.5f && out->tfinger.y == 1.0f);
}

static void fullscreen(SDL_Window *window)
{
    /* Going from borderless to exclusive picks the mode from the windowed
     * size, and a change is complete when the call returns. */
    CHECK(!GENESIS_SDL_SET_WINDOW_FULLSCREEN(window, GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP));
    CHECK(syncs == 1 && (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    CHECK(w != 640);
    CHECK(GENESIS_SDL_SET_WINDOW_FULLSCREEN(window, SDL_WINDOW_FULLSCREEN) == -1);
    CHECK(closest_w == 640 && closest_h == 480);
    CHECK(!GENESIS_SDL_SET_WINDOW_FULLSCREEN(window, 0) && syncs == 2);
    CHECK(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
}
#endif

int main(void)
{
    GENESIS_SDL_SET_MAIN_READY();
    GENESIS_SDL_SETENV("SDL_VIDEODRIVER", "dummy", 1);
    CHECK(!GENESIS_SDL_RC(SDL_Init(SDL_INIT_VIDEO)));
    SDL_Window *window = GENESIS_SDL_CREATE_WINDOW("SDL compat test", 0, 0, 640, 480, GENESIS_SDL_WINDOW_SHOWN);
    CHECK(window);
    indexed_software_renderer(window);
    SDL_Renderer *renderer = hinted_software_renderer(window);
#if GENESIS_SDL3
    pointer_events(window, renderer);
    fullscreen(window);
#endif
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    puts("sdl_compat: renderer hint and index, pointer events and fullscreen changes keep the SDL2 behaviour");
    return 0;
}
