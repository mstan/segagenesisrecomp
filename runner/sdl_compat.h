/*
 * The runner's one SDL include boundary.
 *
 * Runner and test sources include SDL through this header only, never
 * <SDL2/...> or <SDL3/...> directly. GENESIS_SDL3 selects the backend; the
 * build sets it with genesisrecomp_target_sdl() (cmake/GenesisSDL.cmake) and
 * it defaults to 0, SDL2.
 *
 * SDL3 builds turn on SDL3's old-name aliases (SDL_oldnames.h), which cover
 * renamed identifiers only. Calls whose signatures or return values changed
 * still need their own handling.
 *
 * Two optional SDL headers are requested by defining a macro before the
 * include. Each section has its own guard, so the request works even when this
 * header was already included:
 *   GENESIS_SDL_WANT_SYSWM   <SDL_syswm.h> (SDL2 only; SDL3 uses window properties)
 *   GENESIS_SDL_WANT_OPENGL  <SDL_opengl.h>
 */
#ifndef GENESIS_SDL_COMPAT_H
#define GENESIS_SDL_COMPAT_H

#ifndef GENESIS_SDL3
#define GENESIS_SDL3 0
#endif

#if GENESIS_SDL3
#ifndef SDL_ENABLE_OLD_NAMES
#define SDL_ENABLE_OLD_NAMES
#endif
#include <SDL3/SDL.h>
#else
#include <SDL2/SDL.h>
#endif

/*
 * Return codes. Many SDL2 calls return 0 on success and a negative code on
 * failure; their SDL3 versions return bool, and a few return nothing. The old
 * names do not change that, so a check such as `SDL_Init(f) != 0` still
 * compiles under SDL3 with the opposite meaning. Wrap a checked call so its
 * check keeps the SDL2 meaning on both backends. Under SDL2 each macro is the
 * call itself.
 *   GENESIS_SDL_RC(call)       SDL3 bool: 0 on success, -1 on failure
 *   GENESIS_SDL_RC_VOID(call)  SDL3 void: always 0
 *
 * Threads, environment and init: GENESIS_SDL_THREAD_ID() is the calling
 * thread's id, GENESIS_SDL_SETENV the SDL setenv, GENESIS_SDL_INIT_TIMER the
 * timer init flag (0 in SDL3, where timers need no init), and
 * GENESIS_SDL_SET_MAIN_READY() a no-op in SDL3, whose SDL_main.h only main.c
 * includes.
 *
 * Input events: SDL3 moves the keysym fields into the key event, renames the
 * gamepad event members (its `cdevice` is now a camera event) and the touch
 * ids, and returns the keyboard state as bool. GENESIS_SDL_KEY_SYM(ev.key),
 * GENESIS_SDL_KEY_SCANCODE() and GENESIS_SDL_KEY_MOD() read a key event;
 * GENESIS_SDL_CDEVICE, _CBUTTON and _CAXIS name the gamepad event members;
 * GENESIS_SDL_TOUCH_ID and _FINGER_ID name the touch event fields; and
 * GENESIS_SDL_KEY_STATE is the element type of SDL_GetKeyboardState().
 */
#if GENESIS_SDL3
#define GENESIS_SDL_RC(call) ((call) ? 0 : -1)
#define GENESIS_SDL_RC_VOID(call) ((call), 0)
#define GENESIS_SDL_THREAD_ID SDL_GetCurrentThreadID
#define GENESIS_SDL_SETENV SDL_setenv_unsafe
#define GENESIS_SDL_INIT_TIMER 0
#define GENESIS_SDL_SET_MAIN_READY() ((void)0)
#define GENESIS_SDL_KEY_SYM(k) k.key
#define GENESIS_SDL_KEY_SCANCODE(k) k.scancode
#define GENESIS_SDL_KEY_MOD(k) k.mod
#define GENESIS_SDL_CDEVICE gdevice
#define GENESIS_SDL_CBUTTON gbutton
#define GENESIS_SDL_CAXIS gaxis
#define GENESIS_SDL_TOUCH_ID touchID
#define GENESIS_SDL_FINGER_ID fingerID
#define GENESIS_SDL_KEY_STATE bool
#else
#define GENESIS_SDL_RC(call) call
#define GENESIS_SDL_RC_VOID(call) call
#define GENESIS_SDL_THREAD_ID SDL_ThreadID
#define GENESIS_SDL_SETENV SDL_setenv
#define GENESIS_SDL_INIT_TIMER SDL_INIT_TIMER
#define GENESIS_SDL_SET_MAIN_READY SDL_SetMainReady
#define GENESIS_SDL_KEY_SYM(k) k.keysym.sym
#define GENESIS_SDL_KEY_SCANCODE(k) k.keysym.scancode
#define GENESIS_SDL_KEY_MOD(k) k.keysym.mod
#define GENESIS_SDL_CDEVICE cdevice
#define GENESIS_SDL_CBUTTON cbutton
#define GENESIS_SDL_CAXIS caxis
#define GENESIS_SDL_TOUCH_ID touchId
#define GENESIS_SDL_FINGER_ID fingerId
#define GENESIS_SDL_KEY_STATE Uint8
#endif

/*
 * Video. Each GENESIS_SDL_* name below is the SDL2 call or constant itself
 * under SDL2. Under SDL3 it keeps the SDL2 behaviour the runner relies on:
 *   - textures start with no blending and with the scale mode named by
 *     GENESIS_SDL_HINT_RENDER_SCALE_QUALITY at creation ("0"/"nearest" or
 *     "1"/"linear"; SDL2's "2"/"best" is linear), where SDL3 would default
 *     to linear filtering and to blending for formats with alpha;
 *   - a logical size letterboxes, or scales by whole numbers once integer
 *     scaling is on, and reads back as 0x0 when none is set;
 *   - renderer flags pick a driver as SDL2 did: SOFTWARE asks for the
 *     software renderer, ACCELERATED refuses it unless SDL_HINT_RENDER_DRIVER
 *     names it, PRESENTVSYNC turns vsync on at creation, and a failed
 *     SDL_HINT_RENDER_DRIVER falls back to the other drivers. A driver index
 *     other than -1 takes that driver, whatever the hint and flags say;
 *   - FULLSCREEN is exclusive at the display mode closest to the window
 *     size (its windowed size, when it is already fullscreen). SDL3 picks
 *     the mode and prefers the window's aspect ratio, where SDL2 took the
 *     smallest mode that fits. FULLSCREEN_DESKTOP is borderless at the
 *     desktop mode, a change waits until the window system has applied it
 *     (or SDL's time limit), and GENESIS_SDL_GET_WINDOW_FLAGS() tells the
 *     two apart;
 *   - integer rectangles for copies, fills and reads, read-back into a
 *     caller buffer, and display refresh rates in whole Hz.
 */
#if GENESIS_SDL3
#define GENESIS_SDL3_INTEGER_SCALE_PROPERTY "genesis.render.integer_scale"
#define GENESIS_SDL3_WINDOWED_W_PROPERTY "genesis.window.windowed_w"
#define GENESIS_SDL3_WINDOWED_H_PROPERTY "genesis.window.windowed_h"
#define GENESIS_SDL3_WINDOW_DESKTOP_MODE SDL_UINT64_C(0x0000000008000000)
#define GENESIS_SDL_WINDOW_SHOWN 0
#define GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP (SDL_WINDOW_FULLSCREEN | GENESIS_SDL3_WINDOW_DESKTOP_MODE)
#define GENESIS_SDL_RENDERER_SOFTWARE 0x00000001u
#define GENESIS_SDL_RENDERER_ACCELERATED 0x00000002u
#define GENESIS_SDL_RENDERER_PRESENTVSYNC 0x00000004u
#define GENESIS_SDL_RENDERER_TARGETTEXTURE 0x00000008u
#define GENESIS_SDL_HINT_RENDER_SCALE_QUALITY "SDL_RENDER_SCALE_QUALITY"
#define GENESIS_SDL_RENDERER_INFO GenesisSdlRendererInfo
#define GENESIS_SDL_GET_RENDERER_INFO genesis_sdl3_get_renderer_info
#define GENESIS_SDL_GET_RENDER_DRIVER_INFO genesis_sdl3_get_render_driver_info
#define GENESIS_SDL_CREATE_WINDOW genesis_sdl3_create_window
#define GENESIS_SDL_GET_WINDOW_FLAGS genesis_sdl3_get_window_flags
#define GENESIS_SDL_SET_WINDOW_FULLSCREEN genesis_sdl3_set_window_fullscreen
#define GENESIS_SDL_GET_CURRENT_DISPLAY_MODE genesis_sdl3_get_current_display_mode
#define GENESIS_SDL_SHOW_CURSOR() SDL_ShowCursor()
#define GENESIS_SDL_HIDE_CURSOR() SDL_HideCursor()
#define GENESIS_SDL_CREATE_RENDERER genesis_sdl3_create_renderer
#define GENESIS_SDL_CREATE_TEXTURE genesis_sdl3_create_texture
#define GENESIS_SDL_QUERY_TEXTURE genesis_sdl3_query_texture
#define GENESIS_SDL_RENDER_COPY genesis_sdl3_render_copy
#define GENESIS_SDL_RENDER_FILL_RECT genesis_sdl3_render_fill_rect
#define GENESIS_SDL_RENDER_READ_PIXELS genesis_sdl3_render_read_pixels
#define GENESIS_SDL_RENDER_SET_LOGICAL_SIZE genesis_sdl3_render_set_logical_size
#define GENESIS_SDL_RENDER_GET_LOGICAL_SIZE genesis_sdl3_render_get_logical_size
#define GENESIS_SDL_RENDER_SET_INTEGER_SCALE genesis_sdl3_render_set_integer_scale
#define GENESIS_SDL_RENDER_GET_INTEGER_SCALE genesis_sdl3_render_get_integer_scale

typedef struct GenesisSdlRendererInfo {
    const char *name;
    Uint32 flags;
    int max_texture_width;
    int max_texture_height;
} GenesisSdlRendererInfo;

static inline int genesis_sdl3_get_renderer_info(SDL_Renderer *renderer, GenesisSdlRendererInfo *info)
{
    const char *name = SDL_GetRendererName(renderer);
    int vsync = 0;
    if (!name) return -1;
    SDL_zerop(info);
    info->name = name;
    info->flags = GENESIS_SDL_RENDERER_TARGETTEXTURE |
        (SDL_strcmp(name, SDL_SOFTWARE_RENDERER) ? GENESIS_SDL_RENDERER_ACCELERATED : GENESIS_SDL_RENDERER_SOFTWARE);
    if (SDL_GetRenderVSync(renderer, &vsync) && vsync) info->flags |= GENESIS_SDL_RENDERER_PRESENTVSYNC;
    info->max_texture_width = info->max_texture_height = (int)SDL_GetNumberProperty(
        SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 0);
    return 0;
}

/* SDL3 tells only the name of a driver that has no renderer yet. */
static inline int genesis_sdl3_get_render_driver_info(int index, GenesisSdlRendererInfo *info)
{
    const char *name = SDL_GetRenderDriver(index);
    if (!name) return -1;
    SDL_zerop(info);
    info->name = name;
    return 0;
}

static inline SDL_Renderer *genesis_sdl3_create_renderer_named(SDL_Window *window, const char *name, Uint32 flags)
{
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_Renderer *renderer;
    if (!props) return NULL;
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, window);
    if (name) SDL_SetStringProperty(props, SDL_PROP_RENDERER_CREATE_NAME_STRING, name);
    if (flags & GENESIS_SDL_RENDERER_PRESENTVSYNC)
        SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_PRESENT_VSYNC_NUMBER, 1);
    renderer = SDL_CreateRendererWithProperties(props);
    SDL_DestroyProperties(props);
    if (renderer && (flags & GENESIS_SDL_RENDERER_ACCELERATED) &&
        !SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER)) {
        SDL_DestroyRenderer(renderer);
        SDL_SetError("Couldn't find matching render driver");
        renderer = NULL;
    }
    return renderer;
}

static inline SDL_Renderer *genesis_sdl3_create_renderer(SDL_Window *window, int index, Uint32 flags)
{
    SDL_Renderer *renderer;
    const char *hint = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
    int i;
    if (index >= 0) {
        const char *name = SDL_GetRenderDriver(index);
        return name ? genesis_sdl3_create_renderer_named(window, name, flags & ~GENESIS_SDL_RENDERER_ACCELERATED) : NULL;
    }
    if (flags & GENESIS_SDL_RENDERER_SOFTWARE)
        return genesis_sdl3_create_renderer_named(window, SDL_SOFTWARE_RENDERER, flags);
    /* With the hint set, SDL3 tries only the drivers it names, and SDL2 took a
     * named driver whatever the flags said. */
    renderer = genesis_sdl3_create_renderer_named(window, NULL,
        hint && *hint ? flags & ~GENESIS_SDL_RENDERER_ACCELERATED : flags);
    for (i = 0; !renderer && hint && *hint && i < SDL_GetNumRenderDrivers(); ++i) {
        const char *name = SDL_GetRenderDriver(i);
        if (name && !((flags & GENESIS_SDL_RENDERER_ACCELERATED) && !SDL_strcmp(name, SDL_SOFTWARE_RENDERER)))
            renderer = genesis_sdl3_create_renderer_named(window, name, flags);
    }
    return renderer;
}

static inline SDL_Texture *genesis_sdl3_create_texture(SDL_Renderer *renderer, SDL_PixelFormat format,
                                                       SDL_TextureAccess access, int w, int h)
{
    SDL_Texture *texture = SDL_CreateTexture(renderer, format, access, w, h);
    const char *quality = SDL_GetHint(GENESIS_SDL_HINT_RENDER_SCALE_QUALITY);
    int linear = quality && (*quality == '1' || *quality == '2' ||
                             !SDL_strcasecmp(quality, "linear") || !SDL_strcasecmp(quality, "best"));
    if (texture) {
        SDL_SetTextureScaleMode(texture, linear ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
    }
    return texture;
}

static inline int genesis_sdl3_query_texture(SDL_Texture *texture, Uint32 *format, int *access, int *w, int *h)
{
    SDL_PropertiesID props = SDL_GetTextureProperties(texture);
    float fw = 0.0f, fh = 0.0f;
    if (!props || !SDL_GetTextureSize(texture, &fw, &fh)) return -1;
    if (format) *format = (Uint32)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_FORMAT_NUMBER, 0);
    if (access) *access = (int)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_ACCESS_NUMBER, 0);
    if (w) *w = (int)fw;
    if (h) *h = (int)fh;
    return 0;
}

static inline int genesis_sdl3_render_copy(SDL_Renderer *renderer, SDL_Texture *texture,
                                           const SDL_Rect *src, const SDL_Rect *dst)
{
    SDL_FRect fsrc, fdst;
    if (src) SDL_RectToFRect(src, &fsrc);
    if (dst) SDL_RectToFRect(dst, &fdst);
    return SDL_RenderTexture(renderer, texture, src ? &fsrc : NULL, dst ? &fdst : NULL) ? 0 : -1;
}

static inline int genesis_sdl3_render_fill_rect(SDL_Renderer *renderer, const SDL_Rect *rect)
{
    SDL_FRect frect;
    if (rect) SDL_RectToFRect(rect, &frect);
    return SDL_RenderFillRect(renderer, rect ? &frect : NULL) ? 0 : -1;
}

/* Reads the viewport (or rect within it) into pixels, as SDL2 did. */
static inline int genesis_sdl3_render_read_pixels(SDL_Renderer *renderer, const SDL_Rect *rect,
                                                  SDL_PixelFormat format, void *pixels, int pitch)
{
    SDL_Surface *surface = SDL_RenderReadPixels(renderer, rect);
    bool ok;
    if (!surface) return -1;
    ok = SDL_ConvertPixels(surface->w, surface->h, surface->format, surface->pixels, surface->pitch,
                           format, pixels, pitch);
    SDL_DestroySurface(surface);
    return ok ? 0 : -1;
}

static inline int genesis_sdl3_render_get_integer_scale(SDL_Renderer *renderer)
{
    return SDL_GetBooleanProperty(SDL_GetRendererProperties(renderer), GENESIS_SDL3_INTEGER_SCALE_PROPERTY, false);
}

static inline int genesis_sdl3_render_set_logical_size(SDL_Renderer *renderer, int w, int h)
{
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    if (w && h)
        mode = genesis_sdl3_render_get_integer_scale(renderer) ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE
                                                               : SDL_LOGICAL_PRESENTATION_LETTERBOX;
    return SDL_SetRenderLogicalPresentation(renderer, w, h, mode) ? 0 : -1;
}

static inline void genesis_sdl3_render_get_logical_size(SDL_Renderer *renderer, int *w, int *h)
{
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    int lw = 0, lh = 0;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode);
    if (mode == SDL_LOGICAL_PRESENTATION_DISABLED) lw = lh = 0;
    if (w) *w = lw;
    if (h) *h = lh;
}

static inline int genesis_sdl3_render_set_integer_scale(SDL_Renderer *renderer, bool enable)
{
    int w = 0, h = 0;
    if (!SDL_SetBooleanProperty(SDL_GetRendererProperties(renderer), GENESIS_SDL3_INTEGER_SCALE_PROPERTY, enable))
        return -1;
    genesis_sdl3_render_get_logical_size(renderer, &w, &h);
    return w && h ? genesis_sdl3_render_set_logical_size(renderer, w, h) : 0;
}

static inline SDL_WindowFlags genesis_sdl3_get_window_flags(SDL_Window *window)
{
    SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if ((flags & SDL_WINDOW_FULLSCREEN) && !SDL_GetWindowFullscreenMode(window))
        flags |= GENESIS_SDL3_WINDOW_DESKTOP_MODE;
    return flags;
}

static inline int genesis_sdl3_set_window_fullscreen(SDL_Window *window, SDL_WindowFlags flags)
{
    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    SDL_DisplayMode closest;
    const SDL_DisplayMode *mode = NULL;
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) {
        w = (int)SDL_GetNumberProperty(props, GENESIS_SDL3_WINDOWED_W_PROPERTY, w);
        h = (int)SDL_GetNumberProperty(props, GENESIS_SDL3_WINDOWED_H_PROPERTY, h);
    } else {
        SDL_SetNumberProperty(props, GENESIS_SDL3_WINDOWED_W_PROPERTY, w);
        SDL_SetNumberProperty(props, GENESIS_SDL3_WINDOWED_H_PROPERTY, h);
    }
    if (!(flags & SDL_WINDOW_FULLSCREEN)) {
        if (!SDL_SetWindowFullscreen(window, false)) return -1;
        /* SDL3 may still be leaving fullscreen here, and callers read the
         * window flags and set the window size next. */
        (void)SDL_SyncWindow(window);
        return 0;
    }
    if (!(flags & GENESIS_SDL3_WINDOW_DESKTOP_MODE)) {
        if (!SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(window), w, h, 0.0f, false, &closest))
            return -1;
        mode = &closest;
    }
    if (!SDL_SetWindowFullscreenMode(window, mode) || !SDL_SetWindowFullscreen(window, true)) return -1;
    (void)SDL_SyncWindow(window);
    return 0;
}

static inline SDL_Window *genesis_sdl3_create_window(const char *title, int x, int y, int w, int h,
                                                     SDL_WindowFlags flags)
{
    SDL_WindowFlags fullscreen = flags & GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_Window *window;
    if (!props) return NULL;
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
    /* Fullscreen is entered once the mode is chosen, then the window is shown. */
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                          (Sint64)((flags & ~fullscreen) | (fullscreen ? SDL_WINDOW_HIDDEN : 0)));
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (window && fullscreen) {
        /* As in SDL2, a window that cannot go fullscreen is still returned. */
        (void)genesis_sdl3_set_window_fullscreen(window, fullscreen);
        if (!(flags & SDL_WINDOW_HIDDEN)) {
            SDL_ShowWindow(window);
            (void)SDL_SyncWindow(window);
        }
    }
    return window;
}

/* SDL2 summed fractional scrolling (trackpads, high-resolution wheels) and
 * reported whole steps; SDL3 reports the fractions. Its integer_y needs 3.2.12. */
static inline float genesis_sdl3_wheel_steps(float y)
{
    static float rest;
    float steps;
    if ((y > 0.0f && rest < 0.0f) || (y < 0.0f && rest > 0.0f)) rest = 0.0f;
    rest += y;
    steps = SDL_truncf(rest);
    rest -= steps;
    return steps;
}

/*
 * Gives a pointer event its SDL2 form; call it once per event. Wheel events
 * get whole steps, and a cancelled touch is a finger up, as in SDL2.
 * While a logical size is set, SDL2 reported mouse positions in logical units
 * and touch positions normalised to the logical viewport (clamped to 0..1).
 * SDL3 leaves events in window coordinates. Returns ev, or its converted copy
 * in *copy.
 */
static inline const SDL_Event *genesis_sdl3_render_pointer_event(SDL_Renderer *renderer, const SDL_Event *ev,
                                                                 SDL_Event *copy)
{
    int w = 0, h = 0;
    if (ev->type == SDL_EVENT_MOUSE_WHEEL || ev->type == SDL_EVENT_FINGER_CANCELED) {
        *copy = *ev;
        if (ev->type == SDL_EVENT_MOUSE_WHEEL) copy->wheel.y = genesis_sdl3_wheel_steps(ev->wheel.y);
        else copy->type = SDL_EVENT_FINGER_UP;
        ev = copy;
    }
    genesis_sdl3_render_get_logical_size(renderer, &w, &h);
    if (!w || !h) return ev;
    switch (ev->type) {
    case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        *copy = *ev;
        SDL_ConvertEventToRenderCoordinates(renderer, copy);
        return copy;
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_MOTION:
        *copy = *ev;
        SDL_ConvertEventToRenderCoordinates(renderer, copy);
        copy->tfinger.x = SDL_clamp(copy->tfinger.x / (float)w, 0.0f, 1.0f);
        copy->tfinger.y = SDL_clamp(copy->tfinger.y / (float)h, 0.0f, 1.0f);
        copy->tfinger.dx = ev->tfinger.dx;
        copy->tfinger.dy = ev->tfinger.dy;
        return copy;
    default:
        return ev;
    }
}

static inline int genesis_sdl3_get_current_display_mode(SDL_DisplayID display, SDL_DisplayMode *mode)
{
    const SDL_DisplayMode *current = SDL_GetCurrentDisplayMode(display);
    if (!current) return -1;
    *mode = *current;
    mode->refresh_rate = SDL_floorf(current->refresh_rate + 0.5f);
    return 0;
}
#else
#define GENESIS_SDL_WINDOW_SHOWN SDL_WINDOW_SHOWN
#define GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP SDL_WINDOW_FULLSCREEN_DESKTOP
#define GENESIS_SDL_RENDERER_SOFTWARE SDL_RENDERER_SOFTWARE
#define GENESIS_SDL_RENDERER_ACCELERATED SDL_RENDERER_ACCELERATED
#define GENESIS_SDL_RENDERER_PRESENTVSYNC SDL_RENDERER_PRESENTVSYNC
#define GENESIS_SDL_RENDERER_TARGETTEXTURE SDL_RENDERER_TARGETTEXTURE
#define GENESIS_SDL_HINT_RENDER_SCALE_QUALITY SDL_HINT_RENDER_SCALE_QUALITY
#define GENESIS_SDL_RENDERER_INFO SDL_RendererInfo
#define GENESIS_SDL_GET_RENDERER_INFO SDL_GetRendererInfo
#define GENESIS_SDL_GET_RENDER_DRIVER_INFO SDL_GetRenderDriverInfo
#define GENESIS_SDL_CREATE_WINDOW SDL_CreateWindow
#define GENESIS_SDL_GET_WINDOW_FLAGS SDL_GetWindowFlags
#define GENESIS_SDL_SET_WINDOW_FULLSCREEN SDL_SetWindowFullscreen
#define GENESIS_SDL_GET_CURRENT_DISPLAY_MODE SDL_GetCurrentDisplayMode
#define GENESIS_SDL_SHOW_CURSOR() SDL_ShowCursor(SDL_ENABLE)
#define GENESIS_SDL_HIDE_CURSOR() SDL_ShowCursor(SDL_DISABLE)
#define GENESIS_SDL_CREATE_RENDERER SDL_CreateRenderer
#define GENESIS_SDL_CREATE_TEXTURE SDL_CreateTexture
#define GENESIS_SDL_QUERY_TEXTURE SDL_QueryTexture
#define GENESIS_SDL_RENDER_COPY SDL_RenderCopy
#define GENESIS_SDL_RENDER_FILL_RECT SDL_RenderFillRect
#define GENESIS_SDL_RENDER_READ_PIXELS SDL_RenderReadPixels
#define GENESIS_SDL_RENDER_SET_LOGICAL_SIZE SDL_RenderSetLogicalSize
#define GENESIS_SDL_RENDER_GET_LOGICAL_SIZE SDL_RenderGetLogicalSize
#define GENESIS_SDL_RENDER_SET_INTEGER_SCALE SDL_RenderSetIntegerScale
#define GENESIS_SDL_RENDER_GET_INTEGER_SCALE SDL_RenderGetIntegerScale
#endif

#endif /* GENESIS_SDL_COMPAT_H */

#if defined(GENESIS_SDL_WANT_SYSWM) && !defined(GENESIS_SDL_COMPAT_SYSWM_H)
#define GENESIS_SDL_COMPAT_SYSWM_H
#if !GENESIS_SDL3
#include <SDL2/SDL_syswm.h>
#endif
#endif

#if defined(GENESIS_SDL_WANT_OPENGL) && !defined(GENESIS_SDL_COMPAT_OPENGL_H)
#define GENESIS_SDL_COMPAT_OPENGL_H
#if GENESIS_SDL3
#include <SDL3/SDL_opengl.h>
#else
#include <SDL2/SDL_opengl.h>
#endif
#endif
