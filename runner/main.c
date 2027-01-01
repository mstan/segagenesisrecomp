#include "mod_transaction.h"
#include "preloaded_mods.h"
#include "android_host.h"
#include "video/genesis_frame_pixels.h"
#include "video/genesis_hd_gpu.h"
#include "video/render_adapter_sdl.h"
#include "video/genesis_raster_jobs.h"
/*
 * main.c â€” shared SDL frontend (SDL2 or SDL3) for native Genesis recompilation targets.
 *
 * A game repository supplies g_game_spec, generated 68000 code, ROM identity,
 * and launcher metadata. This frontend owns the clean-room machine runtime,
 * presentation, input, audio delivery, saves, and developer instrumentation.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include <errno.h>      /* ENOENT is the only "no save file yet" */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <direct.h>  /* _mkdir, for the title screen's .titlescreen folder */
#endif
#ifndef _WIN32
#include <sys/stat.h> /* mkdir, for the title screen's .titlescreen folder */
#include <unistd.h>   /* readlink, ssize_t â€” exe-dir resolution + popen picker */
#ifdef __ANDROID__
#include <dirent.h>   /* ROM scan of the app files dir (no file dialogs) */
#include <strings.h>  /* strcasecmp */
#endif
#endif

#include "sdl_compat.h"
#if GENESIS_SDL3
#include <SDL3/SDL_main.h>
#endif
#include "host_window_events.h"
#ifdef __SWITCH__
#include <recomp_platform.h>

static void switch_display(void *context, RpDisplay mode)
{
    SDL_Window *window = context;
    if (window) SDL_SetWindowSize(window, mode == RP_DOCKED ? 1920 : 1280,
                                  mode == RP_DOCKED ? 1080 : 720);
}
#endif

#include "backend_decls.h"   /* own decls â€” native builds have no clownmdemu paths */
#include "genesis_clocks.h"
#include "frame_pacer.h"
#include "audio/mixer.h"
#include "host_wait.h"
#include "host_stream.h"
#include "persist_writer.h"
#include "host_atomic_file.h"
#include "host_link.h"        /* a linked save file or state slot */
#include "audio.h"
#include "host_timing.h"
#include "cosim.h"
#include "png_write.h"
#include "runtime_evidence.h"
#include "local_states.h"
#include "load_hold.h"
#include "overlay_draw.h"     /* Local change: draw_notice */
#include "gamepad.h"
#include "pause_menu.h"   /* Local change: in-game ESC menu */
#include "perf_overlay.h" /* Local change: performance overlay (F10) */
#include "cheats.h"       /* Local change: cheats/<game>.cht */
#include "diagnostic_replay.h"
#include "console_capture.h"
#include "online_diagnostics.h"
#if GENESIS_STANDARD_REVIEW
#include "recomp_diagnostics/review_server.h"
#include "genesis_build_info.h"
#endif

static GenesisLoadHold s_load_hold;
static SDL_Keycode s_load_key;
static int s_load_hold_focused;
static SDL_Texture *s_load_hold_texture;

static void cancel_load_hold(void)
{
    genesis_load_hold_cancel(&s_load_hold);
    s_load_key = 0;
}

static void load_hold_event(const SDL_Event *event, SDL_Window *window)
{
    if ((event->type == SDL_KEYUP && s_load_hold.source == GENESIS_LOAD_HOLD_KEYBOARD &&
         GENESIS_SDL_KEY_SYM(event->key) == s_load_key) ||
        (s_load_hold.source == GENESIS_LOAD_HOLD_PAD && gamepad_cancels_quickload(event)))
        cancel_load_hold();
#if GENESIS_SDL3
    if (event->type >= SDL_EVENT_WINDOW_FIRST && event->type <= SDL_EVENT_WINDOW_LAST &&
        event->window.windowID == SDL_GetWindowID(window)) {
        if (event->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            s_load_hold_focused = 1;
        else if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST ||
                 event->type == SDL_EVENT_WINDOW_HIDDEN ||
                 event->type == SDL_EVENT_WINDOW_MINIMIZED) {
#else
    if (event->type == SDL_WINDOWEVENT && event->window.windowID == SDL_GetWindowID(window)) {
        if (event->window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
            s_load_hold_focused = 1;
        else if (event->window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                 event->window.event == SDL_WINDOWEVENT_HIDDEN ||
                 event->window.event == SDL_WINDOWEVENT_MINIMIZED) {
#endif
            s_load_hold_focused = 0;
            cancel_load_hold();
        }
    }
    gamepad_handle_event(event);
    /* A press made in another window must not arm on focus gain later in
     * this event batch. Consume it while its original context is known. */
    if (!s_load_hold_focused) (void)gamepad_consume_quickload();
}

static void draw_load_hold(SDL_Renderer *renderer)
{
    if (!genesis_load_hold_visible(&s_load_hold)) return;
    if (!s_load_hold_texture) {
        s_load_hold_texture = GENESIS_SDL_CREATE_TEXTURE(renderer, SDL_PIXELFORMAT_ARGB8888,
            SDL_TEXTUREACCESS_STREAMING, GENESIS_LOAD_HOLD_WIDTH, GENESIS_LOAD_HOLD_HEIGHT);
        if (!s_load_hold_texture) return;
        SDL_SetTextureBlendMode(s_load_hold_texture, SDL_BLENDMODE_BLEND);
    }
    uint32_t pixels[GENESIS_LOAD_HOLD_WIDTH * GENESIS_LOAD_HOLD_HEIGHT];
    genesis_load_hold_draw(&s_load_hold, SDL_GetTicks64(), pixels);
    SDL_UpdateTexture(s_load_hold_texture, NULL, pixels, GENESIS_LOAD_HOLD_WIDTH * 4);
    int w, h;
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer, &w, &h);
    if (w <= 0 || h <= 0) SDL_GetRendererOutputSize(renderer, &w, &h);
    int width = w - 16;
    if (width > GENESIS_LOAD_HOLD_WIDTH) width = GENESIS_LOAD_HOLD_WIDTH;
    if (width <= 0 || h <= 16) return;
    int height = width * GENESIS_LOAD_HOLD_HEIGHT / GENESIS_LOAD_HOLD_WIDTH;
    SDL_Rect dst = {(w - width) / 2, h - height - 8, width, height};
    GENESIS_SDL_RENDER_COPY(renderer, s_load_hold_texture, NULL, &dst);
}

/* ---- Local change: a message in the bottom left corner -------------------
 * Saved and loaded states, for two seconds, in the output's own pixels. */
static char s_notice[96];
static Uint32 s_notice_until;
static SDL_Texture *s_notice_texture;
static SDL_Renderer *s_notice_renderer;
static int s_notice_w, s_notice_h, s_notice_stale;

static void runner_notice(const char *text)
{
    snprintf(s_notice, sizeof s_notice, "%s", text);
    s_notice_until = SDL_GetTicks() + 2000;
    s_notice_stale = 1;
}

/* "<done> <slot>", from the number in a native_save_N.bin path. */
static void runner_state_notice(const char *done, const char *path)
{
    char text[96];
    const char *name = strstr(path, "native_save_");
    int slot = name ? atoi(name + 12) : 0;
    if (slot > 0) snprintf(text, sizeof text, "%s slot %d", done, slot);
    else snprintf(text, sizeof text, "%s state", done);
    runner_notice(text);
}

static void draw_notice(SDL_Renderer *renderer)
{
    if (!s_notice[0]) return;
    /* A texture goes with its renderer. */
    if (s_notice_renderer != renderer) {
        s_notice_texture = NULL; s_notice_renderer = renderer; s_notice_stale = 1;
    }
    int expired = (Sint32)(SDL_GetTicks() - s_notice_until) >= 0;
    if ((expired || s_notice_stale) && s_notice_texture) {
        SDL_DestroyTexture(s_notice_texture);
        s_notice_texture = NULL;
    }
    if (expired) { s_notice[0] = 0; return; }
    int lw = 0, lh = 0, ow = 0, oh = 0;
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer, &lw, &lh);
    if (lw > 0 && lh > 0) GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, 0, 0);
    SDL_GetRendererOutputSize(renderer, &ow, &oh);
    if (s_notice_stale) {
        s_notice_stale = 0;
        int scale = (oh + 270) / 540;
        if (scale < 1) scale = 1;
        gen_ovl_notice_size(s_notice, scale, &s_notice_w, &s_notice_h);
        while (scale > 1 && s_notice_w > ow)
            gen_ovl_notice_size(s_notice, --scale, &s_notice_w, &s_notice_h);
        uint32_t *pixels = (uint32_t *)malloc((size_t)s_notice_w * s_notice_h * 4);
        if (pixels) {
            gen_ovl_draw_notice(pixels, s_notice_w, s_notice_h, s_notice, scale);
            s_notice_texture = GENESIS_SDL_CREATE_TEXTURE(renderer, SDL_PIXELFORMAT_ARGB8888,
                                                 SDL_TEXTUREACCESS_STATIC, s_notice_w, s_notice_h);
            if (s_notice_texture) {
                SDL_UpdateTexture(s_notice_texture, NULL, pixels, s_notice_w * 4);
                SDL_SetTextureBlendMode(s_notice_texture, SDL_BLENDMODE_BLEND);
            }
            free(pixels);
        }
    }
    if (s_notice_texture) {
        SDL_Rect dst = {oh / 60, oh - s_notice_h - oh / 60, s_notice_w, s_notice_h};
        GENESIS_SDL_RENDER_COPY(renderer, s_notice_texture, NULL, &dst);
    }
    if (lw > 0 && lh > 0) GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, lw, lh);
}

/* =========================================================================
 * Path helper: resolve filenames relative to the exe directory.
 * This ensures savestate.bin, dispatch_misses.toml, etc. always land
 * next to the exe regardless of the user's working directory.
 * ========================================================================= */

static char s_exe_dir[512] = "";
static char s_data_dir[512] = "";
#ifdef __SWITCH__
static char s_nro_path[sizeof s_exe_dir];
const char *genesis_switch_nro_path(void) { return s_nro_path; }
#endif

static double benchmark_process_cpu_seconds(void)
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    ULARGE_INTEGER k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return 0.0;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;   u.HighPart = user.dwHighDateTime;
    return (double)(k.QuadPart + u.QuadPart) / 10000000.0;
#elif defined(CLOCK_PROCESS_CPUTIME_ID)
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
        return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
#else
    return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

static uint64_t benchmark_process_cpu_cycles(void)
{
#ifdef _WIN32
    ULONG64 cycles = 0;
    return QueryProcessCycleTime(GetCurrentProcess(), &cycles)
         ? (uint64_t)cycles : 0;
#else
    return 0;
#endif
}

static void init_exe_dir(const char *argv0)
{
    /* Try platform API first */
#ifdef _WIN32
    GetModuleFileNameA(NULL, s_exe_dir, sizeof(s_exe_dir) - 1);
#elif defined(__SWITCH__)
    /* hbmenu supplies the SD path of the running NRO. */
    snprintf(s_exe_dir, sizeof s_exe_dir, "%s", argv0 ? argv0 : "");
    snprintf(s_nro_path, sizeof s_nro_path, "%s", s_exe_dir);
#else
    /* Inside an AppImage /proc/self/exe is the read-only squashfs mount and
     * argv0 may be relative; $APPIMAGE (exported by the AppImage runtime) is
     * the .AppImage's path, so config/saves anchor next to it. Order:
     * $APPIMAGE, then /proc/self/exe, then argv0. */
    s_exe_dir[0] = '\0';
#ifdef __ANDROID__
    /* Android: the process image is the system app_process and its directory
     * is read-only. Anchor config/saves in the app's external files dir
     * (/sdcard/Android/data/<pkg>/files â€” user- and adb-visible), and chdir
     * there so cwd-relative outputs (dispatch_misses.toml) land with them. */
    {
        const char *ext = SDL_AndroidGetExternalStoragePath();
        if (ext && ext[0]) {
            snprintf(s_exe_dir, sizeof(s_exe_dir), "%s/", ext);
            if (chdir(ext) != 0)
                fprintf(stderr, "chdir(%s) failed\n", ext);
            (void)argv0;
            return;
        }
    }
#endif
    {
        const char *appimg = getenv("APPIMAGE");
        if (appimg && appimg[0]) {
            strncpy(s_exe_dir, appimg, sizeof(s_exe_dir) - 1);
        } else {
            ssize_t r = readlink("/proc/self/exe", s_exe_dir, sizeof(s_exe_dir) - 1);
            if (r > 0) s_exe_dir[r] = '\0';
            else if (argv0) strncpy(s_exe_dir, argv0, sizeof(s_exe_dir) - 1);
        }
    }
#endif
    s_exe_dir[sizeof(s_exe_dir) - 1] = '\0';
    /* Strip exe filename, keep directory with trailing slash */
    char *last_sep = strrchr(s_exe_dir, '/');
    char *last_bsep = strrchr(s_exe_dir, '\\');
    if (last_bsep > last_sep) last_sep = last_bsep;
    if (last_sep) last_sep[1] = '\0';
    else strcpy(s_exe_dir, "./");
#ifdef __SWITCH__
    if (strncmp(s_exe_dir, "sdmc:/", 6) == 0 && chdir(s_exe_dir) != 0)
        fprintf(stderr, "Cannot enter the NRO directory: %s\n", s_exe_dir);
#endif
}

/* Build a full path: exe_dir + filename */
const char *exe_relative(const char *filename)
{
    static char buf[512];
    snprintf(buf, sizeof(buf), "%s%s", *s_data_dir?s_data_dir:s_exe_dir, filename);
    return buf;
}

#ifdef __ANDROID__
/* The app files dir also holds savestates and RAM dumps with ROM-ish
 * extensions (native_save_N.bin, ramdump_native.bin) â€” a bare extension
 * scan can boot one as a "ROM" and abort. Genesis carts carry "SEGA" at
 * 0x100; require it for .bin/.md/.gen (interleaved .smd is exempt). */
static int rom_has_sega_header(const char *path)
{
    FILE *f = fopen(path, "rb");
    char hdr[4];
    int ok = 0;
    if (!f) return 0;
    if (fseek(f, 0x100, SEEK_SET) == 0 && fread(hdr, 1, 4, f) == 4)
        ok = memcmp(hdr, "SEGA", 4) == 0;
    fclose(f);
    return ok;
}
#endif

#if !defined(_WIN32) && !defined(__ANDROID__) && !defined(__SWITCH__)
/* Run one shell-wrapped native file chooser; read the selected path from its
 * stdout. Each command is gated on `command -v <tool>` so an absent tool
 * prints nothing and we fall through. Returns 1 and fills `out` only on a
 * real selection (the tool printed a path and exited 0). */
static int run_picker_cmd(const char *cmd, char *out, size_t max_len)
{
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    char buf[1024];
    buf[0] = '\0';
    char *got = fgets(buf, sizeof(buf), p);
    int rc = pclose(p);
    if (!got) return 0;
    size_t n = strlen(buf);
    while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r')) buf[--n] = '\0';
    if (rc != 0 || n == 0 || n >= max_len) return 0;
    memcpy(out, buf, n + 1);
    return 1;
}
#endif

#include "glue.h"
#include "sim_step.h"
#include "rb_probe.h"
#include "rb_state.h"


#include "cmd_server.h"
#include "game_spec.h"
#include "game_layout.h"
#include "gamepad.h"
#include "input_map.h"
#include "app_config.h"
#if RECOMP_LAUNCHER
#include "app_launcher.h"
/* Shared recomp-ui launcher C ABI. The header is supplied through the game
 * target's include dirs (recomp-ui/src) via recomp_ui.cmake â€” the engine repo
 * itself does NOT vendor recomp-ui, so this is only reachable when a game opts
 * in by defining RECOMP_LAUNCHER. */
#include "recomp_launcher.h"
#include "recomp_runtime_ui.h"
#endif
#if GENESIS_HAS_RECOMP_NET
#include "genesis_netplay.h"
#include "genesis_netplay_identity.h"
#include "genesis_netplay_rb.h"
#include "genesis_host_lobby.h"
#ifndef GENESIS_GAME_VERSION
#define GENESIS_GAME_VERSION "dev"
#endif
#endif
#if SONIC_REVERSE_DEBUG
#include "reverse_debug.h"
#endif

/* =========================================================================
 * Framebuffer and palette
 * ========================================================================= */

/* Native storage includes the hardware renderer's bounded margins and
 * interlace height. Custom presentation grows the stride/texture dynamically;
 * it is not limited by the VDP's 512px plane or a fixed aspect-ratio preset. */
#define NATIVE_SCREEN_STRIDE 512
#define MAX_SCREEN_HEIGHT 480
static int s_frame_stride = NATIVE_SCREEN_STRIDE;
#define MAX_SCREEN_WIDTH s_frame_stride

static uint32_t s_native_storage[NATIVE_SCREEN_STRIDE * MAX_SCREEN_HEIGHT];
static uint32_t *s_framebuf = s_native_storage; /* ARGB8888 */
static GameVideoFrame s_video_frame;
static SDL_Renderer *s_video_renderer;
static SDL_Texture **s_video_texture;

/* â”€â”€ Present-time screen-color LUT (verified-enhancement video) â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
 * Opt-in via GENESIS_SCREEN={raw,crt,trinitron,composite,linear}; default
 * raw=passthrough. Applied to a COPY of s_framebuf at SDL-upload time only â€”
 * NEVER to s_framebuf itself, so [FBHASH], PNG dumps, and any verify path stay
 * defined on the raw VDP output and remain byte-identical with the screen off.
 * See video/color_lut.h. */
#include "video/color_lut.h"
#include "video/genesis_dac.h"  /* authentic Genesis output-DAC color ladder */
static uint32_t s_present_storage[NATIVE_SCREEN_STRIDE * MAX_SCREEN_HEIGHT];
static uint32_t *s_present_buf = s_present_storage;
static ColorLut s_color_lut;
static int      s_color_lut_on = 0;   /* 0 = raw passthrough (default) */
#if GENESIS_FINAL_PIXEL_PIPELINE
static void present_color_row(void *context,const void *source,void *destination,int count)
{
    const ColorLut *lut=(const ColorLut *)context;
    const uint32_t *src=(const uint32_t *)source;
    uint32_t *dst=(uint32_t *)destination;
    for(int x=0;x<count;++x)dst[x]=color_lut_map_argb(lut,src[x]);
}
#endif


static void color_lut_setup(void)
{
    ScreenKind k = SCREEN_RAW;
    const char *env = getenv("GENESIS_SCREEN");
    if (env && env[0] && screen_kind_from_name(env, &k) && k != SCREEN_RAW) {
        color_lut_build(&s_color_lut, k, -1.0);
        s_color_lut_on = 1;
        fprintf(stderr, "[VIDEO-SCREEN] present-time color model '%s' ENABLED "
                "(present-only; raw VDP output unchanged + still the oracle)\n",
                env);
    } else {
        color_lut_build(&s_color_lut, SCREEN_RAW, -1.0);  /* passthrough */
        s_color_lut_on = 0;
    }
}

/* â”€â”€ Widescreen (16:9) opt-in â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
 * User toggle via GENESIS_WIDESCREEN={1,on,yes,true} (default off) and
 * GENESIS_WIDESCREEN_COLUMNS=<cells/side> (default 8). The toggle only
 * ARMS widescreen; whether a given frame actually renders wide is decided
 * per frame in widescreen_update_for_frame() â€” it requires the game to be
 * ws_capable (per-game [widescreen] config) AND in an eligible game mode,
 * otherwise the authentic 4:3 view is pillarboxed inside the wider buffer.
 * With the toggle off, ws_extra stays 0 and output is byte-identical 4:3. */
static int s_ws_user_on    = 0;   /* user requested widescreen */
static int s_ws_user_cells = 8;   /* requested extra 8px cells per side */
static int s_ws_bgdiag_on  = 0;   /* GENESIS_WS_BGDIAG: Plane B parallax diagnostic */
static int s_ws_bar_black  = 1;   /* pillarbox bars: black (default); GENESIS_WS_BARS=backdrop for seamless */
static int s_frame_texture_filtered = 0; /* actual SDL texture scale mode */
static unsigned s_hd_scale=1;
static int s_hd_requested;
#if RECOMP_LAUNCHER
typedef struct RuntimeUiContext {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    RecompRuntimeUi *ui;
    int view_mode;
} RuntimeUiContext;
static RuntimeUiContext s_runtime_ui;
#ifdef __SWITCH__
#include "runtime_ui_gamepad.h"
static RuntimeUiPad s_runtime_ui_pad;
#endif
int runner_save_state_file(const char *path);
int runner_load_state_file(const char *path);
static const char *const s_presentation_rates[]={"Off (original rate)","120 Hz","144 Hz","Display refresh rate"};
static const RecompRuntimeUiItem s_presentation_item={"video.presentation_rate","Mods","High refresh rate","Smooth camera and actors between original ticks; one tick of visual latency. Game and audio speed stay unchanged.",RECOMP_RUNTIME_UI_CHOICE,0,3,1,s_presentation_rates,4};
static const RecompRuntimeUiItem s_audio_filter_item={"audio.bypass_filter","Audio","Unfiltered audio","Bypass native hardware low-pass filters. A separate enhanced FM path retains its own sound.",RECOMP_RUNTIME_UI_BOOL,0,1,1};
static const char *const s_mod_aspects[]={"Adaptive","16:9","21:9","32:9"};
static const int s_hd_scales[]={1,2,4,8,16,32,64};
static const char *const s_hd_labels[]={"Native","2x","4x","8x","16x","32x","64x"};
static const RecompRuntimeUiItem s_hd_items[]={
    {"video.internal_resolution","Video","Internal resolution (restart)","Applies next launch. Unsupported hardware keeps native presentation.",RECOMP_RUNTIME_UI_CHOICE,0,6,1,s_hd_labels,7,NULL}
};
static const RecompRuntimeUiItem s_video_mod_items[]={
    {"mods.widescreen.enabled","Mods","Widescreen","Opt-in custom scene renderer with expanded objects and screen-anchored HUD.",RECOMP_RUNTIME_UI_BOOL,0,1,1},
    {"mods.widescreen.aspect","Mods","Aspect ratio","Adaptive follows the whole window without a 32:9 cap.",RECOMP_RUNTIME_UI_CHOICE,0,3,1,s_mod_aspects,4}
};
static const RecompRuntimeUiItem s_quickstate_items[]={
    {"states.slot","Save states","Slot","Separate from campaign files. Shift+F1..F9 saves; F1..F9 loads.",RECOMP_RUNTIME_UI_INT,1,9,1},
    {"states.save","Save states","Save state","Capture the next completed gameplay tick in this slot (overwrites its previous quickstate).",RECOMP_RUNTIME_UI_ACTION},
    {"states.load","Save states","Load state","Restore this build's quickstate. Character/mod/video setup must match. Unsaved gameplay is replaced.",RECOMP_RUNTIME_UI_ACTION}
};
static int runtime_ui_get(void *p, const RecompRuntimeUiItem *i, int *out) {
    RuntimeUiContext *c = (RuntimeUiContext *)p;
    if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_FULLSCREEN)) *out = g_app_config.fullscreen;
    else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_WINDOW_SCALE)) *out = g_app_config.window_scale;
    else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_VIEW_MODE)) *out = c->view_mode;
    else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_LINEAR_FILTER)) *out = g_app_config.linear_filter;
    else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_VOLUME)) *out = g_app_config.volume;
    else if (!strcmp(i->key,"mods.widescreen.enabled")) *out = game_video_viewport_enabled(g_game_spec.video);
    else if (!strcmp(i->key,"mods.widescreen.aspect")) *out = g_app_config.custom_aspect;
    else if (!strcmp(i->key,"video.presentation_rate")) *out=app_config_presentation_index(g_app_config.presentation_rate);
    else if (!strcmp(i->key,"audio.bypass_filter")) *out=g_app_config.audio_filter_bypass;
    else if (!strcmp(i->key,"states.slot")) *out = g_app_config.state_slot;
    else if (!strcmp(i->key,"video.internal_resolution")) {
        *out=0;for(int n=0;n<7;++n)if(s_hd_scales[n]==g_app_config.internal_scale)*out=n;
    }
    else return 0; return 1;
}
static int runtime_ui_set(void *p, const RecompRuntimeUiItem *i, int v) {
    RuntimeUiContext *c = (RuntimeUiContext *)p;
    if(!strcmp(i->key,"video.internal_resolution")) {
        if(v<0||v>6)return 0;
        g_app_config.internal_scale=s_hd_scales[v];return 1;
    }
    if (!strcmp(i->key,"states.slot")) { if (v<1 || v>9) return 0; g_app_config.state_slot=v; return 1; }
    if(!strcmp(i->key,"audio.bypass_filter")) {
        g_app_config.audio_filter_bypass=v!=0;audio_mixer_set_filter_bypass(v);return 1;
    }
    if(!strcmp(i->key,"video.presentation_rate")) {
        if(v<0 || v>3 || !g_game_spec.video || !g_game_spec.video->interpolate)return 0;
        g_app_config.presentation_rate=app_config_presentation_rate(v);
        g_game_spec.video->presentation_configure(v!=0);return 1;
    }
    if (!strncmp(i->key,"mods.widescreen.",16)) {
#if GENESIS_HAS_RECOMP_NET
        if(genesis_netplay_active())return 0;
#endif
        if(!game_video_has_viewport(g_game_spec.video))return 0;
        if(!strcmp(i->key,"mods.widescreen.enabled"))g_app_config.custom_widescreen=v!=0;
        else if(!strcmp(i->key,"mods.widescreen.aspect") && v>=0 && v<4)g_app_config.custom_aspect=v;
        else return 0;
        app_config_apply_video(g_game_spec.video);s_ws_user_on=0;
    } else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_FULLSCREEN)) {
        g_app_config.fullscreen = v;
        GENESIS_SDL_SET_WINDOW_FULLSCREEN(c->window, genesis_android_fullscreen_flags(v == 2 ? SDL_WINDOW_FULLSCREEN : v == 1 ? GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    } else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_WINDOW_SCALE)) {
        g_app_config.window_scale = v;
        if (!(SDL_GetWindowFlags(c->window) & SDL_WINDOW_FULLSCREEN)) SDL_SetWindowSize(c->window, 320*v, 224*v);
    } else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_VIEW_MODE)) {
#if GENESIS_HAS_RECOMP_NET
        /* The view mode changes the simulated width (widescreen margin and its
         * RAM word): session-pinned online (config seal). */
        if (genesis_netplay_active()) return 0;
#endif
        c->view_mode = v; s_ws_user_on = v != RECOMP_RUNTIME_UI_VIEW_NATIVE;
        if (game_video_has_viewport(g_game_spec.video))
            g_game_spec.video->configure(v == RECOMP_RUNTIME_UI_VIEW_ADAPTIVE ? "fit" : "off");
        if (v == RECOMP_RUNTIME_UI_VIEW_FIXED_16_9) s_ws_user_cells = 8;
    } else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_LINEAR_FILTER)) {
        SDL_ScaleMode mode = v ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
        g_app_config.linear_filter = v;
        if (GENESIS_SDL_RC(SDL_SetTextureScaleMode(c->texture, mode)) == 0)
            s_frame_texture_filtered = mode != SDL_ScaleModeNearest;
    } else if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_VOLUME)) {
        g_app_config.volume = v; audio_set_master_volume(v);
    } else return 0; return 1;
}
static void runtime_ui_save(void *p) {
    (void)p;
    if(!app_config_save(exe_relative("settings.ini")))
        fprintf(stderr,"[NOTE] Could not save runtime settings.ini\n");
}
static int runtime_ui_action(void *p, const RecompRuntimeUiItem *i) {
    RuntimeUiContext *c = (RuntimeUiContext *)p;
    if (!strcmp(i->key, RECOMP_RUNTIME_UI_KEY_RESUME)) { recomp_runtime_ui_close(c->ui); return 1; }
    if (g_game_spec.state_size && (!strcmp(i->key,"states.save") || !strcmp(i->key,"states.load"))) {
        char path[32]; snprintf(path,sizeof path,"native_save_%d.bin",g_app_config.state_slot);
        int ok=!strcmp(i->key,"states.save")?runner_save_state_file(path):runner_load_state_file(path);
        if (ok) recomp_runtime_ui_close(c->ui);
        return ok;
    }
    return 0;
}
static int runtime_ui_key(SDL_Keycode k) {
    switch (k) { case SDLK_UP:return RECOMP_RUNTIME_UI_INPUT_UP; case SDLK_DOWN:return RECOMP_RUNTIME_UI_INPUT_DOWN;
    case SDLK_LEFT:return RECOMP_RUNTIME_UI_INPUT_LEFT; case SDLK_RIGHT:return RECOMP_RUNTIME_UI_INPUT_RIGHT;
    case SDLK_RETURN:case SDLK_SPACE:return RECOMP_RUNTIME_UI_INPUT_ACCEPT; case SDLK_ESCAPE:case SDLK_AC_BACK:return RECOMP_RUNTIME_UI_INPUT_BACK; default:return -1; }
}
#endif

#if defined(RECOMP_RUNTIME_UI_HAS_POINTER)
static int runtime_ui_pointer_event(SDL_Renderer *renderer,const SDL_Event *ev,int width,int height) {
    static int owner; /* 1: primary finger, 2: physical left mouse button. */
    static SDL_TouchID touch;
    static SDL_FingerID finger;
    RecompRuntimeUi *ui=s_runtime_ui.ui;
#if GENESIS_SDL3
    if(!recomp_runtime_ui_is_open(ui) ||
       ev->type==SDL_EVENT_WINDOW_FOCUS_LOST || ev->type==SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
       ev->type==SDL_APP_WILLENTERBACKGROUND) {
#else
    if(!recomp_runtime_ui_is_open(ui) ||
       (ev->type==SDL_WINDOWEVENT && (ev->window.event==SDL_WINDOWEVENT_FOCUS_LOST ||
        ev->window.event==SDL_WINDOWEVENT_SIZE_CHANGED)) || ev->type==SDL_APP_WILLENTERBACKGROUND) {
#endif
        owner=0;recomp_runtime_ui_handle_pointer(ui,width,height,0,0,-1);
        return 0;
    }
    /* SDL2's renderer event watch already removes the letterbox: finger x/y
     * are normalized to the rendered viewport; mouse x/y are logical units.
     * Convert those once into the ARGB frame used by the software menu. */
#if GENESIS_SDL3
    SDL_Event render_event;
    ev = genesis_sdl3_render_pointer_event(renderer, ev, &render_event);
#endif
    if(ev->type==SDL_FINGERDOWN || ev->type==SDL_FINGERUP || ev->type==SDL_FINGERMOTION) {
        if(ev->tfinger.GENESIS_SDL_TOUCH_ID==SDL_MOUSE_TOUCHID)return 1;
        if(ev->type==SDL_FINGERDOWN) {
            if(owner)return 1;
            owner=1;touch=ev->tfinger.GENESIS_SDL_TOUCH_ID;finger=ev->tfinger.GENESIS_SDL_FINGER_ID;
        } else if(owner!=1 || touch!=ev->tfinger.GENESIS_SDL_TOUCH_ID || finger!=ev->tfinger.GENESIS_SDL_FINGER_ID)return 1;
        if(ev->type!=SDL_FINGERMOTION) {
            if(ev->type==SDL_FINGERUP)owner=0;
            recomp_runtime_ui_handle_pointer(ui,width,height,(int)(ev->tfinger.x*width),
                (int)(ev->tfinger.y*height),ev->type==SDL_FINGERDOWN);
        }
        return 1;
    }
    if(ev->type==SDL_MOUSEBUTTONDOWN || ev->type==SDL_MOUSEBUTTONUP || ev->type==SDL_MOUSEMOTION) {
        /* One Android tap can generate both streams. Only its finger owns it. */
        Uint32 which=ev->type==SDL_MOUSEMOTION?ev->motion.which:ev->button.which;
        if(which==SDL_TOUCH_MOUSEID || ev->type==SDL_MOUSEMOTION || ev->button.button!=SDL_BUTTON_LEFT)return 1;
        if(ev->type==SDL_MOUSEBUTTONDOWN) {if(owner)return 1;owner=2;}
        else {if(owner!=2)return 1;owner=0;}
        int logical_w=0,logical_h=0;GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer,&logical_w,&logical_h);
        if(logical_w<=0)logical_w=width;if(logical_h<=0)logical_h=height;
        recomp_runtime_ui_handle_pointer(ui,width,height,
            (int)((double)ev->button.x*width/logical_w),(int)((double)ev->button.y*height/logical_h),
            ev->type==SDL_MOUSEBUTTONDOWN);
        return 1;
    }
    return 0;
}
#endif

static void widescreen_setup(void)
{
    /* Seed from persisted settings (launcher / settings.ini). The env vars
     * below still override, so dev/CI can force widescreen without a config. */
    if (g_app_config.widescreen) s_ws_user_on = 1;
    if (g_app_config.widescreen_cells > 0) s_ws_user_cells = g_app_config.widescreen_cells;

    const char *env = getenv("GENESIS_WIDESCREEN");
    if (env && (env[0] == '1' || env[0] == 'y' || env[0] == 'Y' ||
                env[0] == 't' || env[0] == 'T' ||
                ((env[0] == 'o' || env[0] == 'O') &&
                 (env[1] == 'n' || env[1] == 'N'))))
        s_ws_user_on = 1;
    const char *cols = getenv("GENESIS_WIDESCREEN_COLUMNS");
    if (cols && cols[0]) { int c = atoi(cols); if (c > 0) s_ws_user_cells = c; }
    const char *bg = getenv("GENESIS_WS_BGDIAG");
    s_ws_bgdiag_on = (bg && bg[0] && bg[0] != '0');
    if (s_ws_bgdiag_on)
        fprintf(stderr, "[VIDEO-WIDESCREEN] Plane B diagnostic ON (constant hscroll + wrap marker)\n");
    /* Pillarbox bar colour for the always-16:9 window: black (default) or the
     * per-scanline backdrop (seamless). Only matters on non-gameplay
     * (pillarboxed) frames. */
    const char *bars = getenv("GENESIS_WS_BARS");
    if (bars && bars[0]) {
        if (strcmp(bars, "black") == 0)         s_ws_bar_black = 1;
        else if (strcmp(bars, "backdrop") == 0) s_ws_bar_black = 0;
        else fprintf(stderr, "[VIDEO-WIDESCREEN] unknown GENESIS_WS_BARS=%s "
                     "(use black|backdrop); using black\n", bars);
    }
    if (s_ws_user_on)
        fprintf(stderr, "[VIDEO-WIDESCREEN] requested ON (%d cells/side, %s bars); "
                "16:9 window always (gameplay widened, other screens pillarboxed); "
                "content widening active only for widescreen-capable games in "
                "gameplay modes\n",
                s_ws_user_cells, s_ws_bar_black ? "black" : "backdrop");
}

/* TCP debug hook (`ws_set` in cmd_server.c): arm/disarm the user widescreen
 * request at runtime, exactly like the runtime-overlay view toggle. Lets
 * probes script the mid-level 16:9 arm transition (margin 0 -> N) without a
 * relaunch. Engine-side state only â€” no game RAM is touched. Returns the new
 * value. The launcher overlay UI (if open) is not re-synced; cosmetic only. */
int runner_ws_set_user(int on)
{
    s_ws_user_on = on ? 1 : 0;
    return s_ws_user_on;
}

/* Widescreen window/output geometry (valid after widescreen_setup()). */
#define WS_ASPECT_W 16
#define WS_ASPECT_H 9
/* True while the 16:9 presentation is active: user asked for it AND the game
 * supports widescreen content. */
static int ws_armed(void) { return !s_video_frame.viewport && s_ws_user_on && g_game_layout.ws_capable; }
/* Width (px) of the fixed widescreen output canvas the VDP emits every frame. */
static int ws_canvas_w(void) { return 320 + 2 * s_ws_user_cells * 8; }
/* Height (px) that makes that canvas width a true 16:9 frame. The canvas is
 * physically wider (2:1 at 8 cells), so the present path scales the authentic
 * 224-line image into this height to fill the 16:9 window edge-to-edge â€”
 * gameplay full-bleed, menus pillarboxed inside it (see gvdp pillarbox). */
static int ws_canvas_h(void) { return ws_canvas_w() * WS_ASPECT_H / WS_ASPECT_W; }

/* Expanded palette: 192 entries (64 CRAM Ã— 3 brightness levels).
 * colour_updated_cb converts each entry from Genesis format to ARGB8888. */
static uint32_t s_cram[192];

static int s_screen_width  = 320;
static int s_screen_height = 224;

/* Some games render two local views as stacked halves of a double-height VDP
 * frame. Opted-in netplay targets may present only the local peer's half. The
 * raw framebuffer remains complete for hashing, screenshots, and state. */
static int netplay_peer_view_active(void)
{
#if GENESIS_HAS_RECOMP_NET && GENESIS_NETPLAY_PEER_VIEW
    return genesis_netplay_active() && s_screen_height > 240 &&
           (s_screen_height & 1) == 0;
#else
    return 0;
#endif
}

typedef enum InterlaceDisplayMode {
    INTERLACE_DISPLAY_TV,
    INTERLACE_DISPLAY_RAW,
} InterlaceDisplayMode;

static InterlaceDisplayMode s_interlace_display_mode = INTERLACE_DISPLAY_TV;

static void set_interlace_display_mode(const char *value)
{
    if (!value || !*value)
        return;

    if (strcmp(value, "tv") == 0 || strcmp(value, "original") == 0 ||
        strcmp(value, "squash") == 0) {
        s_interlace_display_mode = INTERLACE_DISPLAY_TV;
    } else if (strcmp(value, "raw") == 0 || strcmp(value, "full") == 0 ||
               strcmp(value, "expanded") == 0) {
        s_interlace_display_mode = INTERLACE_DISPLAY_RAW;
    } else {
        fprintf(stderr,
                "[display] unknown interlace_display=%s (use tv|raw); using tv\n",
                value);
        s_interlace_display_mode = INTERLACE_DISPLAY_TV;
    }
}

static int display_logical_height(void)
{
    if (s_video_frame.height)
        return s_screen_height;
    if (netplay_peer_view_active())
        return s_screen_height / 2;
    if (s_screen_height > 240 && s_interlace_display_mode == INTERLACE_DISPLAY_TV)
        return (s_screen_height + 1) / 2;
    return s_screen_height;
}

static int display_logical_width(void)
{
    /* H32 changes the VDP's horizontal sample count, not the display shape.
     * Keep screenshots/hashes at 256 pixels; presentation fills the same
     * logical screen as H40. Expanded game-owned canvases retain their width. */
    return s_screen_width == 256 ? 320 : s_screen_width;
}

/* Local change: in fullscreen, hide the mouse cursor after MOUSE HIDE seconds
 * (pause menu, Display; settings.ini [menu] mouse_hide, 1-10, default 8)
 * without mouse activity; moving the mouse, a button or the wheel shows it
 * again, as does leaving fullscreen. (The ESC menu and the state browser take the mouse.)
 * Call with each polled event, and once per frame with ev == NULL. */
#define CURSOR_AUTOHIDE_MS ((Uint32)(g_app_config.mouse_hide < 1 ? 1 : g_app_config.mouse_hide) * 1000u)
static void cursor_autohide_update(SDL_Window *window, const SDL_Event *ev)
{
    static Uint32 s_last_activity = 0;
    static int s_hidden = 0;
    Uint32 now = SDL_GetTicks();
    if (!s_last_activity) s_last_activity = now;
    if (ev) {
        if (ev->type == SDL_MOUSEMOTION || ev->type == SDL_MOUSEBUTTONDOWN ||
            ev->type == SDL_MOUSEBUTTONUP || ev->type == SDL_MOUSEWHEEL) {
            s_last_activity = now;
            if (s_hidden) { GENESIS_SDL_SHOW_CURSOR(); s_hidden = 0; }
        }
        return;
    }
    int fullscreen = window && (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!fullscreen) {
        if (s_hidden) { GENESIS_SDL_SHOW_CURSOR(); s_hidden = 0; }
        s_last_activity = now;   /* entering fullscreen starts a fresh timeout */
    } else if (!s_hidden && (Uint32)(now - s_last_activity) >= CURSOR_AUTOHIDE_MS) {
        GENESIS_SDL_HIDE_CURSOR();
        s_hidden = 1;
    }
}

static void update_render_logical_size(SDL_Renderer *renderer)
{
    static SDL_Renderer *s_last_renderer = NULL;
    static int s_last_w = 0;
    static int s_last_h = 0;
    static int s_trace_w = 0, s_trace_h = 0;
    static int s_last_integer = -1;
    int w;
    int h;

    /* Widescreen: present on a true 16:9 logical canvas (canvas_w Ã— 16:9 height)
     * so the content fills the 16:9 window with no SDL letterbox. The authentic
     * 224-line frame scales into the 16:9 height; gameplay is full-bleed and
     * non-gameplay screens carry their pillarbox bars within the canvas. */
    if (ws_armed()) {
        w = ws_canvas_w();
        /* Integer scale keeps the 224 lines unstretched (square pixels). */
        h = g_app_config.integer_scale ? display_logical_height() : ws_canvas_h();
    } else {
        w = display_logical_width();
        h = display_logical_height();
    }

    /* The custom renderer sizes its canvas from the window, so it keeps the
     * fractional fill. */
    int integer = g_app_config.integer_scale && !s_video_frame.viewport;
    if (renderer != s_last_renderer || w != s_last_w || h != s_last_h || integer != s_last_integer) {
        /* SDL never scales below 1x, so a window smaller than the frame
         * would crop it; integer mode keeps the window at least 1x. */
        SDL_Window *window = SDL_RenderGetWindow(renderer);
        if (window) SDL_SetWindowMinimumSize(window, integer ? w : 1, integer ? h : 1);
        GENESIS_SDL_RENDER_SET_INTEGER_SCALE(renderer, integer ? SDL_TRUE : SDL_FALSE);
        if (GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, w, h) == 0) {
            s_last_renderer = renderer;
            s_last_w = w;
            s_last_h = h;
            s_last_integer = integer;
        }
    }
    if(getenv("GENESIS_DISPLAY_TRACE") &&
       (s_trace_w!=s_screen_width || s_trace_h!=s_screen_height)) {
        int ow=0,oh=0,mw=0,mh=0;SDL_Rect viewport;
        SDL_Window *traced_window=SDL_RenderGetWindow(renderer);
        if(traced_window)SDL_GetWindowMinimumSize(traced_window,&mw,&mh);
        SDL_GetRendererOutputSize(renderer,&ow,&oh);
        SDL_RenderGetViewport(renderer,&viewport);
        fprintf(stderr,"[display] raw=%dx%d logical=%dx%d output=%dx%d viewport=%d,%d,%d,%d integer=%d minimum=%dx%d hidpi=%d\n",
            s_screen_width,s_screen_height,s_last_w,s_last_h,ow,oh,
            viewport.x,viewport.y,viewport.w,viewport.h,
            GENESIS_SDL_RENDER_GET_INTEGER_SCALE(renderer),mw,mh,
            traced_window && (SDL_GetWindowFlags(traced_window)&SDL_WINDOW_ALLOW_HIGHDPI)!=0);
        s_trace_w=s_screen_width;s_trace_h=s_screen_height;
    }
}

/* Convert a Genesis CRAM value to ARGB8888.
 *
 * Genesis CRAM format (9 significant bits):
 *   bits  3:1  = Red   (0-7)
 *   bits  7:5  = Green (0-7)
 *   bits 11:9  = Blue  (0-7)
 * Expand 3-bit components to 8-bit via the authentic nonlinear Genesis DAC
 * ladder (genesis_dac.h), matching real hardware / the BlastEm oracle. */
static uint32_t md_colour_to_argb(cc_u16f colour)
{
    /* Genesis CRAM: ----BBB-GGG-RRR- (bits 1-3=R, 5-7=G, 9-11=B) */
    return genesis_dac_cram_to_argb((uint16_t)colour, GENESIS_DAC_NORMAL);
}


/* =========================================================================
 * clownmdemu callbacks
 * ========================================================================= */

static void colour_updated_cb(void *user_data,
                               cc_u16f index, cc_u16f colour)
{
    (void)user_data;
    if (index < 192)
        s_cram[index] = md_colour_to_argb(colour);
}

static void scanline_rendered_cb(void *user_data,
                                  cc_u16f scanline,
                                  const cc_u8l *pixels,
                                  cc_u16f left_boundary,
                                  cc_u16f right_boundary,
                                  cc_u16f screen_width,
                                  cc_u16f screen_height)
{
    (void)user_data;

    /* Track actual screen dimensions reported by VDP */
    s_screen_width  = (int)screen_width;
    s_screen_height = (int)screen_height;

    if ((int)scanline >= MAX_SCREEN_HEIGHT)
        return;

    uint32_t *row = s_framebuf + (int)scanline * MAX_SCREEN_WIDTH;


    /* pixels[0..count-1] are palette indices for columns
     * [left_boundary, right_boundary). */
    cc_u16f count = right_boundary - left_boundary;
    for (cc_u16f i = 0; i < count; i++) {
        int col = (int)left_boundary + (int)i;
        if (col >= MAX_SCREEN_WIDTH)
            break;
        row[col] = s_cram[pixels[i]];
    }
}

#include "genesis_machine.h"
#include "m68k_interp.h"
#ifdef GENESIS_Z80_RECOMP
#include "z80_recomp.h"
#endif
/* [Z80-SYNC] 68K<->Z80 handshake health (always on; printed on every normal
 * exit path, including an input-script EXIT). The three fallback counters
 * must stay 0: each counts a Z80 RAM read answered $00 without the Z80
 * having produced the value. unscheduled_reads counts Z80 RAM reads made
 * while neither a game chunk nor an interrupt service was running. */
static void report_z80_sync(void)
{
    extern unsigned long g_z80poll_fallback_hits, g_z80poll_yields;
    extern unsigned long g_z80poll_service_fallback_hits, g_z80poll_unscheduled_reads;
    uint64_t z[6];
    machine_z80_sync_stats(z);
    fprintf(stderr, "[Z80-SYNC] service_syncs=%llu runs=%llu z80_cycles=%llu "
            "halted_advances=%llu halted_z80_cycles=%llu irq_caps=%llu | poll_yields=%lu "
            "yield_fallbacks=%lu service_fallbacks=%lu unscheduled_reads=%lu\n",
            (unsigned long long)z[0], (unsigned long long)z[1],
            (unsigned long long)z[2], (unsigned long long)z[3],
            (unsigned long long)z[5], (unsigned long long)z[4], g_z80poll_yields, g_z80poll_fallback_hits,
            g_z80poll_service_fallback_hits, g_z80poll_unscheduled_reads);
}
/* Own-backend scanline sink: copy our VDP's rendered ARGB row to the framebuf. */
static const uint32_t *provided_native_row(void *ctx) { return (const uint32_t *)ctx; }
static void own_scanline_sink(void *u, int line, const uint32_t *argb, int width)
{
    (void)u;
    if (line < 0 || line >= MAX_SCREEN_HEIGHT) return;
    uint32_t *row = s_framebuf + line * MAX_SCREEN_WIDTH;
    s_screen_width = game_video_draw_row(&s_video_frame, &g_machine.vdp, line,
        width, row, MAX_SCREEN_WIDTH, provided_native_row, (void *)argb);
}

static int own_indexed_accepts(void *user,int line,int width)
{
    (void)user;
    return !s_video_frame.owner && line>=0 && line<MAX_SCREEN_HEIGHT && width>0 && width<=MAX_SCREEN_WIDTH;
}
static void own_indexed_sink(void *user,int line,const uint8_t *indices,int width,const uint32_t *palette)
{
    (void)user;
    uint32_t *row=s_framebuf+(size_t)line*(size_t)MAX_SCREEN_WIDTH;
    genesis_pixels_expand(row,indices,width,palette,GVDP_OUTPUT_PALETTE_SIZE,0xff000000u);
    uint32_t before[GVDP_MAX_WIDTH];
    int check_overlay=s_hd_requested&&s_video_frame.adapter&&s_video_frame.adapter->overlay_scanline&&width<=GVDP_MAX_WIDTH;
    if(check_overlay)memcpy(before,row,(size_t)width*4);
    if(s_video_frame.adapter && s_video_frame.adapter->overlay_scanline)
        s_video_frame.adapter->overlay_scanline(&g_machine.vdp,line,row,width);
    if(check_overlay&&memcmp(before,row,(size_t)width*4))gvdp_hd_ineligible();
    gvdp_hd_bind_palette((unsigned)line,palette,GVDP_OUTPUT_PALETTE_SIZE);
    s_screen_width=width;
}
static GenesisIndexedSink s_direct_pixels={NULL,own_scanline_sink,own_indexed_sink,own_indexed_accepts};

static int own_custom_row_enabled(void *user)
{
    (void)user;
    if(s_video_frame.height)return 1;
    const GameVideo *owner=s_video_frame.owner;
    const GameVideo *adapter=s_video_frame.adapter;
    int capture=g_app_config.presentation_rate && adapter && adapter->presentation_capture &&
                (owner || !s_ws_user_on);
    if(!owner || (!owner->scanline_lazy && !owner->scanline_presented))return capture?3:0;
    return 1 | (capture || (owner->scanline_presented && owner->raster_enabled &&
                owner->raster_enabled(&g_machine.vdp)) ? 2 : 0);
}

static void own_custom_row(void *user, const GVDP *vdp, int line, int native_w,
                           GenesisNativeRow native_row, void *native_ctx,
                           const GVDPRasterRow *raster)
{
    (void)user;
    if (line < 0 || line >= MAX_SCREEN_HEIGHT) return;
    if(s_video_frame.height) {
        s_video_frame.owner->canvas_scanline(vdp,line,native_w,s_framebuf,s_frame_stride,
            s_video_frame.width,s_video_frame.height,native_row,native_ctx);
        return;
    }
    /* The machine supplies actual H32/H40/margin/canvas row geometry. */
    uint32_t *row = s_framebuf + line * MAX_SCREEN_WIDTH;
    s_screen_width = game_video_draw_presented_row(&s_video_frame, vdp, line, native_w,
        row, MAX_SCREEN_WIDTH, native_row, native_ctx, raster);
    const GameVideo *adapter=s_video_frame.adapter;
    if(g_app_config.presentation_rate && adapter && adapter->presentation_capture &&
       (s_video_frame.owner || !s_ws_user_on))
        adapter->presentation_capture(vdp,line,row,s_screen_width,native_w,raster);
}

static const GenesisScanlineProducer s_custom_producer = {
    own_custom_row_enabled, own_custom_row
};

static void custom_video_prepare(void)
{
    int dw = 0, dh = 0;
    if (g_game_spec.video && s_video_renderer)
        SDL_GetRendererOutputSize(s_video_renderer, &dw, &dh);
    genesis_replay_viewport(&dw,&dh);
    s_video_frame = game_video_prepare_frame(g_game_spec.video, dw, dh, 320, 224);
    if (!s_video_renderer || !s_video_frame.owner) {
        game_video_native_fallback(&s_video_frame);
        return;
    }
    /* An independently selected native producer needs no wide allocation.
     * width() already published the configured simulation width above. */
    int width = s_video_frame.width;
    if (!width) return;
    GENESIS_SDL_RENDERER_INFO info;
    /* Legacy adapters may derive guest hooks from their published width.
     * Never invoke one at a smaller local width: preserve its logical request
     * and use exact native presentation when this host cannot fit it. */
    if (GENESIS_SDL_GET_RENDERER_INFO(s_video_renderer, &info) == 0 && info.max_texture_width > 0 &&
        width > info.max_texture_width) {
        game_video_native_fallback(&s_video_frame);
        return;
    }
    {   /* Validation only: pretend this machine's GPU has a smaller texture
         * limit (GENESIS_FORCE_MAX_TEXTURE_W), to prove the clamp stays
         * presentation. */
        const char *f = getenv("GENESIS_FORCE_MAX_TEXTURE_W");
        if (f && f[0] && atoi(f) > 0 && width > atoi(f)) {
            game_video_native_fallback(&s_video_frame);
            return;
        }
    }
    if (width < 320 || s_video_frame.height > MAX_SCREEN_HEIGHT) {
        game_video_native_fallback(&s_video_frame); return;
    }
    if (width > s_frame_stride) {
        size_t count = (size_t)width * MAX_SCREEN_HEIGHT;
        uint32_t *frame = (uint32_t *)calloc(count, sizeof(uint32_t));
        uint32_t *present = (uint32_t *)calloc(count, sizeof(uint32_t));
        SDL_Texture *next = GENESIS_SDL_CREATE_TEXTURE(s_video_renderer, SDL_PIXELFORMAT_ARGB8888,
                                              SDL_TEXTUREACCESS_STREAMING, width, MAX_SCREEN_HEIGHT);
        if (!frame || !present || !next) {
            free(frame); free(present); SDL_DestroyTexture(next);
            game_video_native_fallback(&s_video_frame);
            fprintf(stderr, "[VIDEO] custom framebuffer allocation failed (%d pixels): %s\n", width, SDL_GetError());
            return;
        }
        SDL_SetTextureScaleMode(next, s_frame_texture_filtered ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
        SDL_DestroyTexture(*s_video_texture);
        *s_video_texture = next;
#if RECOMP_LAUNCHER
        s_runtime_ui.texture = next;
#endif
        if (s_framebuf != s_native_storage) free(s_framebuf);
        if (s_present_buf != s_present_storage) free(s_present_buf);
        s_framebuf = frame; s_present_buf = present; s_frame_stride = width;
    }
    s_video_frame.width = width;
}

/* Presentation-only debug control for deterministic resize/mode probes. */
int runner_custom_video_set(const char *mode, int window_w, int window_h)
{
    if (!game_video_has_viewport(g_game_spec.video) || !s_video_renderer || window_w < 0 || window_h < 0 ||
        window_w > 65535 || window_h > 65535 || (!window_w != !window_h)) return 0;
    if (mode && *mode && (!game_video_has_viewport(g_game_spec.video) ||
                         !g_game_spec.video->configure(mode))) return 0;
    if (window_w && window_h) SDL_SetWindowSize(SDL_RenderGetWindow(s_video_renderer), window_w, window_h);
    s_ws_user_on = 0;
#if RECOMP_LAUNCHER
    s_runtime_ui.view_mode = game_video_viewport_enabled(g_game_spec.video) ? RECOMP_RUNTIME_UI_VIEW_ADAPTIVE : RECOMP_RUNTIME_UI_VIEW_NATIVE;
#endif
    return 1;
}

/* Decide the widescreen margin for the frame about to run, then (a) tell the
 * VDP how many extra columns to render and (b) write the same per-side margin
 * (in pixels) to the per-game RAM word so the recompiled 68K widens its own
 * object-cull / tile-load bounds to match. extra==0 â‡’ authentic 4:3 and a
 * vanilla game frame. Called immediately before machine_run_frame(), where the
 * game executes (scanline-interleaved) and the VDP renders. */
static void widescreen_update_for_frame(void)
{
    custom_video_prepare();
    extern int      g_ws_margin;   /* runtime widening signal (defined in glue.c) */
    int extra_px = 0;
    if (!s_video_frame.viewport && s_ws_user_on && g_game_layout.ws_capable) {
        int cells = s_ws_user_cells;
        if (g_game_layout.ws_max_extra_cells > 0 &&
            cells > g_game_layout.ws_max_extra_cells)
            cells = g_game_layout.ws_max_extra_cells;

        /* Eligible-mode gate: EXACT game-mode match (NO masking). Prefer the
         * [widescreen] eligible_modes list, else the gameplay level_modes. */
        int eligible = 1;
        if (g_game_layout.game_mode_addr) {
            const uint8_t *modes = g_game_layout.ws_eligible_mode_count
                ? g_game_layout.ws_eligible_modes : g_game_layout.level_modes;
            int n = g_game_layout.ws_eligible_mode_count
                ? g_game_layout.ws_eligible_mode_count : g_game_layout.level_mode_count;
            if (n > 0) {
                uint8_t mode = glue_peek8(g_game_layout.game_mode_addr);
                eligible = 0;
                for (int i = 0; i < n; i++)
                    if (modes[i] == mode) { eligible = 1; break; }
            }
        }
        /* Require the level to have actually started (excludes the title card /
         * act transitions that share the gameplay game-mode). */
        if (eligible && g_game_layout.ws_level_started_addr &&
            glue_peek8(g_game_layout.ws_level_started_addr) == 0)
            eligible = 0;
        /* Never widen 2-player split-screen. */
        if (eligible && g_game_layout.ws_two_player_addr &&
            glue_peek16(g_game_layout.ws_two_player_addr) != 0)
            eligible = 0;

        if (eligible) extra_px = cells * 8;
    }

    gvdp_set_ws_extra(extra_px);
    gvdp_set_bgdiag(s_ws_bgdiag_on);

    /* Arm the fixed 16:9 output canvas: while widescreen is on for a capable
     * game, EVERY frame emits the full canvas width â€” gameplay fills it with
     * widened content (extra_px>0), other screens center the authentic view and
     * pillarbox the sides (extra_px==0) â€” so the window never resizes. The width
     * matches the window the engine opened ((320 + 2*cells*8) * 2). 0 disarms
     * (authentic 4:3, byte-identical). Decoupled from extra_px on purpose. */
    int canvas_w = (!s_video_frame.viewport && s_ws_user_on && g_game_layout.ws_capable)
                       ? (320 + 2 * s_ws_user_cells * 8) : 0;
    gvdp_set_ws_canvas(canvas_w);
    gvdp_set_ws_bar_black(s_ws_bar_black);

    /* Post-patch widening layer (recompile-the-original-ROM approach): the
     * recompiler's [[widescreen_site]] injection reads g_ws_margin in the
     * generated C to widen object-cull / tile-load / ring bounds. 0 => no-op
     * (4:3). This supersedes the legacy disasm RAM-word path below. */
    g_ws_margin = extra_px;

    /* Legacy disasm-based path: write the Widescreen_extra RAM word the
     * (patched-disasm) recompiled 68K read. A ROM recompiled unmodified never
     * reads it; harmless to keep during the migration. */
    if (g_game_layout.ws_extra_ram_addr)
        glue_poke16(g_game_layout.ws_extra_ram_addr, (uint16_t)extra_px);

    /* On the frame widescreen first turns on (extra 0 -> nonzero), force one
     * full-screen tile redraw so the just-revealed side margins are filled.
     * The level's own initial fill ran earlier (during the title card / load)
     * while extra was still gated to 0, so it only covered the 4:3 area. */
    {
        static int s_prev_ws_extra = 0;
        if (extra_px > 0 && s_prev_ws_extra == 0 && g_game_layout.ws_redraw_flag_addr) {
            glue_poke8(g_game_layout.ws_redraw_flag_addr, 1);
        }
        s_prev_ws_extra = extra_px;
    }
}

/* Scripted input: --script "start@700,right@800" */
static uint32_t s_script_start_frame = 0;  /* frame to press Start (0=disabled) */
static uint32_t s_script_right_frame = 0;  /* frame to start holding Right */
static uint32_t s_current_frame_for_input = 0;

/* TCP debug server input override (set_input command) */
static int      s_tcp_input_active = 0;
static uint8_t  s_tcp_input_keys   = 0;  /* Genesis: Up=0,Down=1,Left=2,Right=3,B=4,C=5,A=6,Start=7 */
#if GENESIS_HAS_RECOMP_NET
static int      s_sampling_netplay_local = 0;
#endif

#include "input_script.h"

static cc_bool input_requested_cb(void *user_data,
                                   cc_u8f player_id,
                                   GenesisButton button_id)
{
    (void)user_data;
    if (player_id > 1)
        return cc_false;    /* P1 + P2 */

#if GENESIS_HAS_RECOMP_NET
    /* During a locked tick the published two-peer input is authoritative.
     * The staging helper temporarily bypasses this branch to sample the one
     * local device that belongs to this process. */
    if (genesis_netplay_active() && !s_sampling_netplay_local) {
        uint16_t net_mask = genesis_netplay_published_pad((int)player_id);
        GenesisButton net_button;
        switch (button_id) {
            case GB_UP:    net_button = GB_UP;    break;
            case GB_DOWN:  net_button = GB_DOWN;  break;
            case GB_LEFT:  net_button = GB_LEFT;  break;
            case GB_RIGHT: net_button = GB_RIGHT; break;
            case GB_A:     net_button = GB_A;     break;
            case GB_B:     net_button = GB_B;     break;
            case GB_C:     net_button = GB_C;     break;
            case GB_START: net_button = GB_START; break;
            default: return cc_false;
        }
        return (net_mask & input_button_bit(net_button)) ? cc_true : cc_false;
    }
#endif

    /* Published netplay rows above stay authoritative. Only local sampling
     * (including script/TCP input) belongs to the host options UI. */
    if (input_gameplay_blocked()) return cc_false;

    /* Dev-driven sources ((.input scripts, --script-* flags, TCP set_input)
     * MERGE with the live keyboard/gamepad instead of replacing it: a button
     * held by ANY source reads as held. Unattended runs stay deterministic
     * (nobody typing â‡’ identical stream), but a human can always grab the
     * controls mid-script â€” previously a script parked on WAIT_RAM16 or a
     * finished TCP probe locked the keyboard out entirely. Sources can only
     * ADD buttons, never mask a live press. Timeline scripts address both
     * native ports; enhanced actors can read the independent P3/P4 masks. */
    if (input_script_active()) {
        uint8_t mask = input_script_player_mask(player_id);
        switch (button_id) {
            case GB_UP:    if (mask & 0x01) return cc_true; break;
            case GB_DOWN:  if (mask & 0x02) return cc_true; break;
            case GB_LEFT:  if (mask & 0x04) return cc_true; break;
            case GB_RIGHT: if (mask & 0x08) return cc_true; break;
            case GB_B:     if (mask & 0x10) return cc_true; break;
            case GB_C:     if (mask & 0x20) return cc_true; break;
            case GB_A:     if (mask & 0x40) return cc_true; break;
            case GB_START: if (mask & 0x80) return cc_true; break;
            default: break;
        }
    }

    /* Scripted inputs override keyboard when active (P1 only) */
    if (player_id == 0 && (s_script_start_frame || s_script_right_frame)) {
        uint32_t f = s_current_frame_for_input;
        if (button_id == GB_START) {
            /* Press Start for exactly 2 frames at the target frame */
            if (s_script_start_frame && f >= s_script_start_frame && f < s_script_start_frame + 2)
                return cc_true;
        }
        if (button_id == GB_RIGHT) {
            if (s_script_right_frame && f >= s_script_right_frame)
                return cc_true;
        }
        if (button_id == GB_A) {
            /* Press A (jump) for 2 frames, multiple attempts */
            uint32_t base = s_script_start_frame;
            if (base) {
                /* Jump at base+700, base+750, base+800 (after gameplay loads ~frame 871) */
                uint32_t jumps[] = { base+700, base+750, base+800 };
                for (int j = 0; j < 3; j++)
                    if (f >= jumps[j] && f < jumps[j] + 2)
                        return cc_true;
            }
        }
    }

    /* TCP debug server input (set_input command) â€” additive, same merge rule
     * as the script sources above. `set_input keys=off` clears it entirely.
     * Bit mapping matches Genesis: Up=0,Down=1,Left=2,Right=3,B=4,C=5,A=6,Start=7 */
    if (player_id == 0 && s_tcp_input_active) {
        switch (button_id) {
            case GB_UP:    if (s_tcp_input_keys & 0x01) return cc_true; break;
            case GB_DOWN:  if (s_tcp_input_keys & 0x02) return cc_true; break;
            case GB_LEFT:  if (s_tcp_input_keys & 0x04) return cc_true; break;
            case GB_RIGHT: if (s_tcp_input_keys & 0x08) return cc_true; break;
            case GB_B:     if (s_tcp_input_keys & 0x10) return cc_true; break;
            case GB_C:     if (s_tcp_input_keys & 0x20) return cc_true; break;
            case GB_A:     if (s_tcp_input_keys & 0x40) return cc_true; break;
            case GB_START: if (s_tcp_input_keys & 0x80) return cc_true; break;
            default: break;
        }
    }

    /* Live input via the rebindable per-player map (keyboard + that player's
     * gamepad, device-gated; see input_map.c). Both players resolve here. The
     * 8 standard buttons map 1:1 onto GenesisButton; 6-button extras (X/Y/Z/
     * Mode) are not expressible through the GenesisButton callback and are
     * OR'd in directly by the own-backend pad push. */
    uint16_t mask = input_current_mask((int)player_id);
    GenesisButton gb;
    switch (button_id) {
        case GB_UP:    gb = GB_UP;    break;
        case GB_DOWN:  gb = GB_DOWN;  break;
        case GB_LEFT:  gb = GB_LEFT;  break;
        case GB_RIGHT: gb = GB_RIGHT; break;
        case GB_A:     gb = GB_A;     break;
        case GB_B:     gb = GB_B;     break;
        case GB_C:     gb = GB_C;     break;
        case GB_START: gb = GB_START; break;
        default:                      return cc_false;
    }
    return (mask & input_button_bit(gb)) ? cc_true : cc_false;
}

static uint16_t collect_pad_mask(int player)
{
    static const GenesisButton buttons[8] = {
        GB_UP, GB_DOWN,
        GB_LEFT, GB_RIGHT,
        GB_B, GB_C,
        GB_A, GB_START
    };
    static const uint16_t bits[8] = {
        GPAD_UP, GPAD_DOWN, GPAD_LEFT, GPAD_RIGHT,
        GPAD_B, GPAD_C, GPAD_A, GPAD_START
    };
    uint16_t mask = 0;
    int i;
#if GENESIS_HAS_RECOMP_NET
    s_sampling_netplay_local = 1;
#endif
    for (i = 0; i < 8; ++i)
        if (input_requested_cb(NULL, (cc_u8f)player, buttons[i])) mask |= bits[i];
    if (g_input_map.p[player].pad_type == PAD_6BUTTON)
        mask |= input_current_mask(player) & (GPAD_X | GPAD_Y | GPAD_Z | GPAD_MODE);
#if GENESIS_HAS_RECOMP_NET
    s_sampling_netplay_local = 0;
#endif
    return mask;
}

/* The sealed inputs of one tick (sim_step.h), from the same sources the
 * frame loop always used: ports 0/1 through input_requested_cb (published
 * netplay pads, scripts, TCP, live map) plus the 6-button extras; players 2..5
 * (adapter-only, e.g. the Sonic 2 party) from their live map and script. */
static void collect_sim_input(GenesisSimInput *in)
{
    static const GenesisButton own_btns[8] = {
        GB_UP,   GB_DOWN,
        GB_LEFT, GB_RIGHT,
        GB_B,    GB_C,
        GB_A,    GB_START };
    static const uint16_t own_bits[8] = {
        GPAD_UP, GPAD_DOWN, GPAD_LEFT, GPAD_RIGHT,
        GPAD_B,  GPAD_C,    GPAD_A,    GPAD_START };
    memset(in, 0, sizeof *in);
    for (int port = 0; port < 2; port++) {
        in->pad_type[port] = g_input_map.p[port].pad_type == PAD_6BUTTON ? 1 : 0;
        uint16_t pad_mask = 0;
        for (int b = 0; b < 8; b++)
            if (input_requested_cb(NULL, (cc_u8f)port, own_btns[b]))
                pad_mask |= own_bits[b];
        if (g_input_map.p[port].pad_type == PAD_6BUTTON)
#if GENESIS_HAS_RECOMP_NET
            pad_mask |= (genesis_netplay_active()
                             ? genesis_netplay_published_pad(port)
                             : input_current_mask(port)) &
                        (GPAD_X | GPAD_Y | GPAD_Z | GPAD_MODE);
#else
            pad_mask |= input_current_mask(port) &
                        (GPAD_X | GPAD_Y | GPAD_Z | GPAD_MODE);
#endif
        in->pad[port] = pad_mask;
    }
    for (int p = 2; p < GENESIS_SIM_MAX_PLAYERS; p++)
        if (!input_gameplay_blocked())
            in->pad[p] = (uint16_t)(input_current_mask(p) | input_script_player_mask(p));
    for (int p = 0; p < GENESIS_SIM_MAX_PLAYERS; p++)
        if (input_player_connected(p) || input_script_player_used(p))
            in->human_mask |= 1u << p;
}

/*
 * Audio accumulation buffers.
 *
 * The machine step calls fm_audio_cb and psg_audio_cb multiple times
 * per video frame (once per sync point).  We accumulate all callbacks into
 * these buffers and flush once per frame so we can mix FM + PSG together.
 *
 * Sizes: ~887 FM stereo frames / video-frame and ~3729 PSG mono frames /
 * video-frame at 60 Hz NTSC.  4Ã— headroom handles timing jitter.
 */
#define FM_ACCUM_FRAMES  4096
#define PSG_ACCUM_FRAMES 16384

static cc_s16l s_fm_accum [FM_ACCUM_FRAMES  * 2];  /* stereo */
static cc_s16l s_psg_accum[PSG_ACCUM_FRAMES];       /* mono   */
static size_t  s_fm_count  = 0;
static size_t  s_psg_count = 0;

/* Tier-3 audio localization: dump the mixer's DETERMINISTIC pre-resample output
 * (before the DRC resampler + host audio sink) so a boop can be pinned to the
 * mixer vs the resampler, and to FM vs PSG, and diffed across mixer-logic
 * toggles. Env GENESIS_AUDIO_PREDRC=<prefix> => <prefix>.fm.s16 (interleaved
 * stereo) + <prefix>.psg.s16 (mono), raw int16 LE. No-op unless the env is set,
 * so it's harmless in every build. */
static void dump_predrc(const cc_s16l *fm, size_t fm_frames,
                        const cc_s16l *psg, size_t psg_frames) {
    static FILE *ff = NULL, *pf = NULL;
    static GenesisHostStream *fs,*ps;
    static int inited = 0;
    if (!inited) {
        inited = 1;
        const char *pfx = getenv("GENESIS_AUDIO_PREDRC");
        if (pfx && *pfx) {
            char p[512];
            snprintf(p, sizeof p, "%s.fm.s16",  pfx); ff = fopen(p, "wb");
            if(ff)fs=genesis_host_stream_create(ff,256u*1024u);
            snprintf(p, sizeof p, "%s.psg.s16", pfx); pf = fopen(p, "wb");
            if(pf)ps=genesis_host_stream_create(pf,256u*1024u);
            fprintf(stderr, "[PREDRC] dumping pre-resample mixer output to %s.{fm,psg}.s16\n", pfx);
        }
    }
    if (ff && fm && fm_frames) {
        if(fs)genesis_host_stream_write(fs,fm,sizeof(cc_s16l)*fm_frames*2);
        else fwrite(fm,sizeof(cc_s16l),fm_frames*2,ff);
    }
    if (pf && psg && psg_frames) {
        if(ps)genesis_host_stream_write(ps,psg,sizeof(cc_s16l)*psg_frames);
        else fwrite(psg,sizeof(cc_s16l),psg_frames,pf);
    }
}

#include "audio/mixer.h"          /* audio_mixer_drain */
#include "audio/fm_shadow.h"
#include "engine_worker.h"

static GenesisWorker *s_shadow_worker;
static void shadow_worker_cleanup(void)
{
    audio_mixer_set_shadow_executor(NULL,NULL);
    if(s_shadow_worker)
        fprintf(stderr,"[Engine work] mode=shadow completed=%llu\n",
                (unsigned long long)genesis_worker_completed(s_shadow_worker));
    genesis_worker_destroy(s_shadow_worker);s_shadow_worker=NULL;
}
static void execute_shadow_jobs(AudioMixerJob main_job,void *main_context,
    AudioMixerJob shadow_job,void *shadow_context,void *context)
{
    GenesisWorker *worker=(GenesisWorker *)context;
    (void)genesis_worker_start(worker,shadow_job,shadow_context);
    main_job(main_context);genesis_worker_join(worker);
}
#ifdef GENESIS_COSIM
#include "cosim.h"                 /* cosim_init / cosim_frame_checkpoint */
#endif
#include "audio/observability.h"  /* boop detector */
#include "audio/event_queue.h"    /* audio_event_queue_reset (save-state load) */
#include "audio/ym2612.h"         /* ym2612_save/load_state */
#include "audio/sn76489.h"        /* psg_save/load_state */
extern uint32_t g_audio_cycle_counter;
extern uint64_t g_frame_count;
        extern uint64_t g_native_span_count,g_native_direct_calls,g_native_direct_tails;
extern uint32_t m68k_read32(uint32_t);
extern uint8_t  m68k_read8 (uint32_t);



/* =========================================================================
 * ROM loading
 * ========================================================================= */

#include "state_crc.h"
/* Captured only from validated on-disk bytes, before loaded-image mods.
 * Snapshot identity must not change when a valid mod changes cartridge data. */
static uint32_t s_original_rom_crc;
static int s_original_rom_identity_valid;
static uint32_t rom_crc32(const uint8_t *data, size_t len)
{
    return ~genesis_state_crc32_update(UINT32_MAX, data, len);
}

/* Reads the ROM file at path.  Allocates and returns a cc_u16l[] buffer
 * (host-native 16-bit, values byte-swapped from the big-endian ROM file).
 * *out_words receives the number of 16-bit words; *raw_bytes receives the
 * raw byte buffer (for glue_init's g_rom copy); *raw_len receives byte count.
 * Caller must free() both returned pointers. */
static cc_u16l *load_rom(const char *path,
                          cc_u32l *out_words,
                          uint8_t **raw_bytes,
                          cc_u32l *raw_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror("fopen"); return NULL; }

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    if (sz <= 0 || sz > 0x800000L) {
        fprintf(stderr, "ROM size out of range: %ld bytes\n", sz);
        fclose(fp);
        return NULL;
    }

    uint8_t *raw = (uint8_t *)malloc((size_t)sz);
    if (!raw) { fclose(fp); return NULL; }
    if (fread(raw, 1, (size_t)sz, fp) != (size_t)sz) {
        fprintf(stderr, "ROM read error\n");
        free(raw);
        fclose(fp);
        return NULL;
    }
    fclose(fp);

    cc_u32l words = (cc_u32l)(sz / 2);
    cc_u16l *buf  = (cc_u16l *)malloc(words * sizeof(cc_u16l));
    if (!buf) { free(raw); return NULL; }

    /* Genesis ROMs are big-endian.  Convert each 16-bit word to host order. */
    for (cc_u32l i = 0; i < words; i++)
        buf[i] = (cc_u16l)(((cc_u16l)raw[i * 2] << 8) | raw[i * 2 + 1]);

    *out_words  = words;
    *raw_bytes  = raw;
    *raw_len    = (cc_u32l)sz;
    return buf;
}

#if RECOMP_LAUNCHER && defined(RECOMP_LAUNCHER_HAS_VERIFIED_ROM_CHANGED)
/* The launcher has already validated this original cartridge. Bind only the
 * mod target identity here; a mod lookup must never veto base-game Play. */
static int preloaded_verified_rom_changed(const char *path)
{
    uint8_t *raw=NULL, digest[32];
    cc_u32l words=0, size=0;
    char hash[65];
    static const char hex[]="0123456789abcdef";
    genesis_preloaded_mod_bind_image(NULL);
    if (!path || !*path) return 1;
    cc_u16l *converted=load_rom(path,&words,&raw,&size);
    if (converted && rmod_sha256_bytes(raw,size,digest)) {
        for (unsigned i=0;i<32;++i) {
            hash[i*2]=hex[digest[i]>>4];hash[i*2+1]=hex[digest[i]&15];
        }
        hash[64]=0;
        genesis_preloaded_mod_bind_image(hash);
    }
    free(converted);free(raw);
    return 1;
}
#endif

/* =========================================================================
 * (legacy note: the old emulator instance lived here)
 * ========================================================================= */


static int path_is_absolute(const char *path)
{
    if (!path || !path[0])
        return 0;
#ifdef __SWITCH__
    if (!strncmp(path, "sdmc:/", 6)) return 1;
#endif
    if (path[0] == '/' || path[0] == '\\')
        return 1;
    return ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':';
}

static const char *resolve_runner_path(const char *path, char *buf, size_t buf_len)
{
    if (path_is_absolute(path))
        return path;
    snprintf(buf, buf_len, "%s", exe_relative(path));
    return buf;
}

/* Own-backend save container: versioned magic, then the glue blob (M68K regs,
 * frame count, cycle accumulators, V-int/H-int latches), WRAM, the whole machine
 * (VDP + bus incl. Z80 RAM/SRAM + the full embedded superzazu Z80 core), and
 * both audio chips. Raw-struct format, private to a build â€” same convention as
 * the clownmdemu-path states (which dumped g_clownmdemu raw); the magic keeps
 * the formats from being confused. GROWNS3 adds pending H-int ownership to
 * the glue state. GROWNS2 used the declown-headers machine
 * layout (superzazu z80 embedded in g_machine, no side ext blob); GROWNS1
 * and GROWNS2 saves are rejected with a clear message rather than misloaded. */
/* GROWNS4 includes YM2612 timer A in the raw machine image. */
static const char OWN_SAVE_MAGIC[8] = "GROWNS4\0";
#include "host_state.h"
#include "genesis_stage.h"

/* Local change: same-session exact states for games without a resume point.
 * The GROWNS2 container restores CPU, RAM and chips but not where the
 * recompiled code is in its native call chain; a game that maps no resume PC
 * (every generic drag-and-drop port) then continues the CURRENT native chain
 * with the saved guest state, and returns land in the wrong places. For those
 * games a state is the full rewind image instead (genesis_rb_save: machine
 * plus the game fiber's stack). That image holds host addresses, so it is
 * valid only in the process that wrote it: a random per-run token is stored
 * with it, and a state from another run is refused instead of misloaded. */
static const char OWN_SAVE_MAGIC_EXEC[8] = "GROWNS3\0";

static int state_needs_exec_image(void)
{
    if (g_game_spec.resume_main_loop_pc) return 0;
    if (g_game_spec.save_resume_pc && g_game_layout.game_mode_addr) return 0;
    return 1;
}

static uint64_t state_session_token(void)
{
    static uint64_t token;
    if (!token) {
        uint64_t t = SDL_GetPerformanceCounter();
        t ^= (uint64_t)time(NULL) << 32;
        t ^= (uint64_t)(uintptr_t)&token;
        t ^= (uint64_t)SDL_GetTicks64() * 0x9E3779B97F4A7C15ull;
        token = t ? t : 1;
    }
    return token;
}

/* The two state formats below are built in memory and then stored with the battery save's atomic store
 * (runner_sram_store, below): a temporary file beside the real file, then a rename. A save that fails part-way
 * (a full disk, a removed card) keeps the slot's previous state, and a slot that is a symbolic link keeps its
 * link, as fopen(path, "wb") followed it before. The state_size path does the same in host_state.h. */
static int runner_sram_store(const char *path, const void *data, size_t n);

static int store_state_image(const char *resolved, const void *data, size_t n)
{
    int ok = data && runner_sram_store(resolved, data, n);
    if (ok)
        fprintf(stderr, "[SAVE] saved %s\n", resolved);
    else
        fprintf(stderr, "[SAVE] failed while writing %s; previous state retained\n", resolved);
    return ok;
}

static int save_exec_image(const char *resolved)
{
    enum { HEAD = sizeof(OWN_SAVE_MAGIC_EXEC) + 2 * sizeof(uint64_t) };
    size_t cap = genesis_rb_bound();
    uint8_t *img = (uint8_t *)malloc(HEAD + cap);
    size_t len = img ? genesis_rb_save(img + HEAD, cap) : 0;
    if (!len) {
        free(img);
        fprintf(stderr, "[SAVE] could not capture the game state for %s\n", resolved);
        return 0;
    }
    uint64_t token = state_session_token(), n = (uint64_t)len;
    memcpy(img, OWN_SAVE_MAGIC_EXEC, sizeof(OWN_SAVE_MAGIC_EXEC));
    memcpy(img + sizeof(OWN_SAVE_MAGIC_EXEC), &token, sizeof token);
    memcpy(img + sizeof(OWN_SAVE_MAGIC_EXEC) + sizeof token, &n, sizeof n);
    int ok = store_state_image(resolved, img, HEAD + len);
    free(img);
    return ok;
}

/* Returns 1 loaded, 0 refused or failed (current state untouched). */
static int load_exec_image(FILE *sf, const char *resolved)
{
    uint64_t token = 0, n = 0;
    if (fread(&token, 1, sizeof token, sf) != sizeof token ||
        fread(&n, 1, sizeof n, sf) != sizeof n || n == 0 || n > (64u << 20)) {
        /* (The image's size depends on the game fiber's stack depth when it was
         * saved, so it is not checked against today's genesis_rb_bound().) */
        fprintf(stderr, "[LOAD] %s is damaged or truncated\n", resolved);
        return 0;
    }
    if (token != state_session_token()) {
        fprintf(stderr, "[LOAD] %s was saved by a different build of this port, or in an "
                "earlier session of a build that can only load states saved since it was "
                "started (they restore where the recompiled code was). The game's own saves "
                "are not affected.\n", resolved);
        return 0;
    }
    uint8_t *img = (uint8_t *)malloc((size_t)n);
    if (!img || fread(img, 1, (size_t)n, sf) != (size_t)n || fgetc(sf) != EOF) {
        free(img);
        fprintf(stderr, "[LOAD] %s is damaged or truncated\n", resolved);
        return 0;
    }
    int ok = genesis_rb_load(img, (size_t)n);
    free(img);
    if (!ok)
        fprintf(stderr, "[LOAD] could not restore %s\n", resolved);
    return ok;
}

static int save_state_file(const char *path)
{
    const char *reason=g_game_spec.state_unavailable_reason?g_game_spec.state_unavailable_reason():NULL;
    if (reason) { fprintf(stderr,"[SAVE] unavailable: %s\n",reason); return 0; }
    char full_path[512];
    const char *resolved = resolve_runner_path(path, full_path, sizeof(full_path));
    if (g_game_spec.state_size) {
        int ok=host_state_save(resolved);
        if(ok) {
            genesis_local_states_save_started(resolved);
            genesis_replay_save_requested();
        }
        return ok;
    }
    if (state_needs_exec_image())
        return save_exec_image(resolved);
    /* The machine writers take a FILE *: stage the state, then store the bytes. In memory where there is
     * open_memstream: tmpfile() needs a /tmp, which the Switch's SD card and Android do not have. */
#if defined(_WIN32) || (defined(__ANDROID_API__) && __ANDROID_API__ < 23)
#define STATE_STAGED_IN_TMPFILE 1
    FILE *sf = tmpfile();
#else
    char *staged = NULL;
    size_t staged_size = 0;
    FILE *sf = open_memstream(&staged, &staged_size);
#endif
    if (!sf) {
        fprintf(stderr, "[SAVE] could not stage the state for %s; previous state retained\n", resolved);
        return 0;
    }

    extern uint8_t g_ram[0x010000];
    int ok = fwrite(OWN_SAVE_MAGIC, 1, sizeof(OWN_SAVE_MAGIC), sf) == sizeof(OWN_SAVE_MAGIC);
    glue_save_state(sf);
    ok = ok && fwrite(g_ram, 1, 0x10000, sf) == 0x10000;
    ok = ok && machine_save_state(sf);
    ok = ok && ym2612_save_state(sf);
    ok = ok && psg_save_state(sf);
    ok = ok && fflush(sf) == 0 && !ferror(sf);
#ifdef STATE_STAGED_IN_TMPFILE
    long size = ok ? ftell(sf) : -1;
    uint8_t *img = size > 0 ? (uint8_t *)malloc((size_t)size) : NULL;
    ok = img && fseek(sf, 0, SEEK_SET) == 0 && fread(img, 1, (size_t)size, sf) == (size_t)size;
    fclose(sf);
#else
    ok = fclose(sf) == 0 && ok;   /* sets staged and staged_size; staged is allocated even when a write failed */
    uint8_t *img = (uint8_t *)staged;
    size_t size = staged_size;
#endif
    ok = store_state_image(resolved, ok ? img : NULL, ok ? (size_t)size : 0);
    free(img);
    return ok;
}

int runner_save_state_file(const char *path)
{
    /* Local change: the message. host_state.h reports its own (host_state_notice). */
    int ok = 0;
    /* A slot saved while torn would hold the part-restored machine, and loading
     * it is a whole load that clears the mark (every format), so none is saved. */
    if (genesis_rb_load_torn())
        fprintf(stderr, "[SAVE] unavailable: a state load stopped part-way (episode %u); load a whole state "
                "first\n", genesis_rb_load_torn());
    else
        ok = save_state_file(path);
    if (!g_game_spec.state_size) runner_state_notice(ok ? "Saved" : "Could not save", path);
    return ok;
}

static int load_state_file(const char *path)
{
    /* A scripted/debug load abandons any unfinished physical shortcut. */
    if (!s_load_hold.fired) cancel_load_hold();
    const char *reason=g_game_spec.state_unavailable_reason?g_game_spec.state_unavailable_reason():NULL;
    if (reason) { fprintf(stderr,"[LOAD] unavailable: %s\n",reason); return 0; }
    char full_path[512];
    const char *resolved = resolve_runner_path(path, full_path, sizeof(full_path));
    if (g_game_spec.state_size) {
        int ok = host_state_load(resolved);
        if (ok) {
            genesis_rb_load_whole();   /* restored outside genesis_rb_load */
            genesis_local_states_clear();
            if (g_game_spec.on_state_loaded) g_game_spec.on_state_loaded();
            if(g_game_spec.video && g_game_spec.video->presentation_reset)g_game_spec.video->presentation_reset();
            audio_discard_playback();
            genesis_replay_file_loaded(resolved);
        }
        return ok;
    }
    FILE *sf = fopen(resolved, "rb");
    if (!sf) {
        fprintf(stderr, "[LOAD] empty/missing %s\n", resolved);
        return 0;
    }

    char magic[8];
    if (state_needs_exec_image()) {
        /* Local change: see OWN_SAVE_MAGIC_EXEC. */
        int ok = 0;
        if (fread(magic, 1, sizeof(magic), sf) == sizeof(magic) &&
            memcmp(magic, OWN_SAVE_MAGIC_EXEC, sizeof(magic)) == 0)
            ok = load_exec_image(sf, resolved);
        else
            fprintf(stderr, "[LOAD] %s is an older save state without the recompiled "
                    "code's position; this port cannot load it safely\n", resolved);
        fclose(sf);
        if (ok) {
            fprintf(stderr, "[LOAD] loaded %s\n", resolved);
            audio_event_queue_reset();
            genesis_local_states_clear();
            if (g_game_spec.on_state_loaded) g_game_spec.on_state_loaded();
            audio_discard_playback();
            genesis_replay_file_loaded(resolved);
        }
        return ok;
    }
    if (fread(magic, 1, sizeof(magic), sf) != sizeof(magic) ||
        memcmp(magic, OWN_SAVE_MAGIC, sizeof(magic)) != 0) {
        fprintf(stderr, "[LOAD] %s is not an own-backend save (old format?)\n", resolved);
        fclose(sf);
        return 0;
    }

    extern uint8_t g_ram[0x010000];
    /* The legacy readers apply sections in place. A later short read must
     * not leave a rejected file's CPU/RAM/chips installed in the live game.
     * This snapshot is in-process only; current-build cold saves still use
     * their existing resume path. Battery progress files are independent. */
    size_t backup_cap = genesis_rb_bound();
    uint8_t *backup = (uint8_t *)malloc(backup_cap);
    unsigned backup_torn = genesis_rb_load_torn();
    size_t backup_len = backup ? genesis_rb_save(backup, backup_cap) : 0;
    if (!backup_len) {
        free(backup);
        fclose(sf);
        fprintf(stderr, "[LOAD] could not preserve current state: %s\n", resolved);
        return 0;
    }
    int ok = 1;
    glue_load_state(sf);
    ok = ok && fread(g_ram, 1, 0x10000, sf) == 0x10000;
    ok = ok && machine_load_state(sf);
    ok = ok && ym2612_load_state(sf);
    ok = ok && psg_load_state(sf);
    ok = ok && fgetc(sf) == EOF && !ferror(sf);
    fclose(sf);

    uint32_t resume_pc = 0;
    if (ok) {
        uint8_t mode = g_game_layout.game_mode_addr
            ? glue_peek8(g_game_layout.game_mode_addr)
            : 0u;
        if (!game_spec_resolve_save_resume_pc(
                &g_game_spec, g_game_layout.game_mode_addr != 0, mode,
                &resume_pc)) {
            fprintf(stderr,
                    "[LOAD] unsupported restored game mode $%02X; state cannot resume safely\n",
                    mode);
            ok = 0;
        }
    }

    if (!ok && !genesis_rb_load_tagged(backup, backup_len, backup_torn)) {
        fprintf(stderr, "[LOAD] fatal: could not restore pre-load state\n");
        abort();
    }
    free(backup);

    /* Drop any chip writes queued by the frame the save interrupted; the
     * restored chips already contain their effect. */
    if (ok) audio_event_queue_reset();

    if (ok && resume_pc)
        glue_restart_game_fiber(resume_pc);

    if (ok)
        fprintf(stderr, "[LOAD] loaded %s\n", resolved);
    else
        fprintf(stderr, "[LOAD] failed/truncated %s\n", resolved);
    if (ok) {
        genesis_rb_load_whole();   /* GROWNS4 restores outside genesis_rb_load */
        genesis_local_states_clear();
        if (g_game_spec.on_state_loaded) g_game_spec.on_state_loaded();
            if(g_game_spec.video && g_game_spec.video->presentation_reset)g_game_spec.video->presentation_reset();
        audio_discard_playback();
        genesis_replay_file_loaded(resolved);
    }
    return ok;
}

int runner_load_state_file(const char *path)
{
    /* Local change: the message, as for saving. */
    int ok = load_state_file(path);
    if (!g_game_spec.state_size) {
        char full_path[512];
        FILE *f = ok ? NULL : fopen(resolve_runner_path(path, full_path, sizeof full_path), "rb");
        runner_state_notice(ok ? "Loaded" : f ? "Could not load" : "Nothing saved in", path);
        if (f) fclose(f);
    }
    return ok;
}

/* =========================================================================
 * Battery-backed cartridge SRAM persistence (e.g. Sonic 3 save slots).
 *
 * The machine holds cartridge SRAM in its bus state
 * but never writes it to disk: its save_file_* callbacks drive Mega-CD
 * backup RAM only (bus-sub-m68k.c), not cartridge SRAM. So the runner owns
 * SRAM persistence â€” load the .srm at boot, auto-flush it shortly after the
 * game writes a save, and flush once more on exit.
 *
 * Fully game-agnostic: cartridges without battery SRAM report size==0 /
 * non_volatile==false (Sonic 1 & 2), so every entry point below no-ops for
 * them. Nothing here knows a game-specific address â€” the SRAM geometry comes
 * from the ROM header parse.
 * ========================================================================= */

static char     s_sram_path[512] = "";
static int      s_sram_active    = 0;  /* battery SRAM present this run */
static int      s_sram_loaded_at_boot;
static unsigned char *s_sram_boot_image;
static const char *s_replay_boot_path;
static uint64_t s_sram_hash      = 0;  /* last-seen content hash */
static int      s_sram_dirty     = 0;  /* content changed since last flush */
static uint32_t s_sram_dirty_at  = 0;  /* frame the pending change was seen */
static GenesisPersistWriter *s_sram_writer;
static int s_sram_store_failed;   /* a background store failed; the autosave tick restarts its wait */
static int s_sram_io_pending;

/* SRAM storage source: the own backend keeps cartridge SRAM in the own bus
 * (header-parsed geometry, genesis_bus.c); the clownmdemu path keeps it in
 * g_clownmdemu.state.external_ram. The persistence layer below is otherwise
 * identical for both. */
static unsigned char *sram_buf(void)  { return gbus_sram_buffer(&g_machine.bus); }
static size_t         sram_size(void) { return (size_t)gbus_sram_size(&g_machine.bus); }
static int            sram_battery_present(void) { return sram_size() != 0; }

static uint64_t sram_content_hash(void)
{
    const unsigned char *buf = sram_buf();
    size_t n = sram_size();
    uint64_t h = 0xCBF29CE484222325ULL;  /* FNV-1a-64, as in [FBHASH] */
    for (size_t i = 0; i < n; i++) { h ^= buf[i]; h *= 0x100000001B3ULL; }
    return h;
}

/* FNV-1a-64 over the active region of s_framebuf (the verified raw VDP output,
 * never the present-time color copy). Shared by the fixed-frame [FBHASH] path
 * and the state-anchored [MODEHASH] path. */
static uint64_t framebuf_active_hash(void)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    const uint8_t *p = (const uint8_t *)s_framebuf;
    int row_bytes = s_screen_width * (int)sizeof(uint32_t);
    int stride    = MAX_SCREEN_WIDTH * (int)sizeof(uint32_t);
    for (int y = 0; y < s_screen_height; y++) {
        const uint8_t *row = p + (size_t)y * stride;
        for (int x = 0; x < row_bytes; x++) { h ^= row[x]; h *= 0x100000001B3ULL; }
    }
    return h;
}

void runner_replay_sram_flushed(void)
{
    s_sram_dirty=0;
    if(g_game_spec.sram_flushed)g_game_spec.sram_flushed(s_sram_path,sram_buf(),sram_size());
}
/* Callbacks remain on the producer and receive the actual committed image.
 * Autosave may overlap presentation/pacing, but drains before another guest
 * frame or input/session/reset change; no simulation advances for a save ACK. */
static void runner_sram_completed(const char *path,const void *data,size_t n,void *context)
{
    (void)context;s_sram_io_pending=0;
    s_sram_dirty=n!=sram_size()||memcmp(data,sram_buf(),n)!=0;
    if(g_game_spec.sram_flushed)g_game_spec.sram_flushed(path,data,n);
    genesis_replay_sram_flushed();
    fprintf(stderr,"[SRAM] flushed %zu bytes to %s\n",n,path);
}
static void runner_sram_complete(int wait)
{
    if(!s_sram_writer||!s_sram_io_pending)return;
    int ok=wait?genesis_persist_wait(s_sram_writer):genesis_persist_poll(s_sram_writer);
    if(!ok) {
        (void)genesis_persist_destroy(s_sram_writer);s_sram_writer=NULL;
        s_sram_io_pending=0;s_sram_dirty=1;s_sram_store_failed=1;
        fprintf(stderr,"[SRAM] atomic flush failed; previous save retained, retry pending: %s\n",s_sram_path);
    }
}
/* The save file may be a symbolic link (a cloud-sync, Syncthing or SD-card copy). The atomic store
 * renames a temp file over its path, which would replace a link with a plain file, and recomp-persistence-core does
 * not resolve links by design (atomic_file.c). Every store (the autosave worker, the flush and the exit flush)
 * resolves the last path component here first: the temp then sits beside the real
 * target, the rename stays atomic and the link survives. A link whose target cannot be resolved fails the store (the
 * "previous save retained" path), so nothing replaces it. The same holds on Windows, for symbolic links.
 * A link that appears during a store: POSIX rename has no portable "fail if the destination is now a link"
 * flag, so the store is not atomic with the check. runner_sram_store_at narrows the window instead: it stores the
 * image with genesis_atomic_file_store at a name it reserved beside the destination (written, synced and complete),
 * then lstat-checks the destination again just before its own rename; a destination that became a link is not
 * renamed over (the staged file is removed, the image is still in the SRAM buffer) and the store runs once more
 * through the link, as above. The residual window is the time between that lstat and the rename (two system calls,
 * no I/O between them): a link made inside it is still
 * replaced. Windows: the tag check runs before genesis_atomic_file_store, so its window is the whole store. */
#ifndef _WIN32
/* 1 stored, 0 failed (the destination is unchanged), -1 the destination became a link before the rename (nothing
 * renamed, the temp removed). */
static int runner_sram_store_at(const char *path, const void *data, size_t n)
{
    size_t cap = strlen(path) + 48;
    char *tmp = malloc(cap);
    if (!tmp) return 0;
    FILE *f = NULL;
    for (unsigned attempt = 0; attempt < 16 && !f; ++attempt) {
        snprintf(tmp, cap, "%s.tmp-%lu-%u", path, (unsigned long)getpid(), attempt);
        f = fopen(tmp, "wbx");   /* reserve the staging name (exclusive create); the store replaces it atomically */
        if (!f && errno != EEXIST) break;
    }
    if (!f) { free(tmp); return 0; }
    int ok = fclose(f) == 0 && genesis_atomic_file_store(tmp, data, n);
    struct stat lst;
    if (ok && lstat(path, &lst) == 0 && S_ISLNK(lst.st_mode)) ok = -1;   /* the re-check */
    if (ok == 1 && rename(tmp, path)) ok = 0;
    if (ok != 1) (void)unlink(tmp);
    free(tmp);
    return ok;
}
#endif
static int runner_sram_store(const char *path, const void *data, size_t n)
{
#ifndef _WIN32
    for (int pass = 0; pass < 2; ++pass) {
        struct stat lst;
        char *real = NULL;
        if (lstat(path, &lst) == 0 && S_ISLNK(lst.st_mode)) {
            real = realpath(path, NULL);
            if (!real) {
                fprintf(stderr, "[SRAM] %s is a link whose target cannot be reached (%s); not stored\n", path,
                        strerror(errno));
                return 0;
            }
        }
        int ok = runner_sram_store_at(real ? real : path, data, n);
        if (ok < 0)
            fprintf(stderr, "[SRAM] %s became a link during the store; nothing was renamed over it%s\n",
                    real ? real : path, pass ? ", not stored" : "");
        free(real);
        if (ok >= 0) return ok;
    }
    return 0;
#else
    if (!host_link_win_linked(path)) {
        /* The store takes UTF-8; path is in the A functions' code page (init_exe_dir's GetModuleFileNameA). */
        char *utf8 = genesis_native_path_to_utf8(path);
        int ok = utf8 && genesis_atomic_file_store(utf8, data, n);
        free(utf8);
        return ok;
    }
    char *real = host_link_win_target(path);
    if (!real) {
        fprintf(stderr, "[SRAM] %s is a link whose target cannot be reached; not stored\n", path);
        return 0;
    }
    int ok = genesis_atomic_file_store(real, data, n);
    free(real);
    return ok;
#endif
}
static void runner_sram_writer_init(void)
{
    (void)genesis_persist_destroy(s_sram_writer);
    s_sram_writer=genesis_persist_create(s_sram_path,sram_buf(),sram_size(),runner_sram_store);
    genesis_persist_on_completed(s_sram_writer,runner_sram_completed,NULL);
}
static void runner_sram_flush(void)
{
    if(genesis_replay_playing())return;
    runner_sram_complete(1);
    /* Join any job still writing, polled or not, before the synchronous
     * store, so an older image is never renamed over this one afterwards. */
    if(s_sram_writer)(void)genesis_persist_wait(s_sram_writer);
    if (!s_sram_active) return;
#if GENESIS_HAS_RECOMP_NET
    /* A guest never publishes the host's SRAM to its local progress file. */
    if (!genesis_netplay_sram_writes_allowed()) {s_sram_dirty=0;return;}
#endif
    /* A state load stopped part-way: SRAM and the rest of the machine may come
     * from different states. Keep the file; s_sram_dirty stays set, so the
     * autosave stores once a whole state has loaded. */
    if (genesis_rb_load_torn()) {
        fprintf(stderr, "[SRAM] held: a state load stopped part-way (episode %u); the save file is kept\n",
                genesis_rb_load_torn());
        return;
    }
    size_t n=sram_size();
    if(!runner_sram_store(s_sram_path,sram_buf(),n)) {
        fprintf(stderr,"[SRAM] atomic flush failed: %s\n",s_sram_path);return;
    }
    s_sram_dirty=0;
    /* Rebase the committed marker before the notification can modify live
     * memory. Allocation failure retains the synchronous fallback. */
    runner_sram_writer_init();
    if(g_game_spec.sram_flushed)g_game_spec.sram_flushed(s_sram_path,sram_buf(),n);
    genesis_replay_sram_flushed();
    fprintf(stderr,"[SRAM] flushed %zu bytes to %s\n",n,s_sram_path);
}

/* Move src to dst only when dst does not exist, so a file that
 * appears at dst after the name was chosen is never replaced. 0 moved; 1 dst
 * exists (try another name); -1 failed, errno set, src untouched. */
static int runner_sram_move_noreplace(const char *src, const char *dst)
{
#ifdef _WIN32
    /* MoveFileExA without MOVEFILE_REPLACE_EXISTING fails when dst exists
     * (ERROR_ALREADY_EXISTS / ERROR_FILE_EXISTS): learn.microsoft.com,
     * winbase.h MoveFileExA, dwFlags. Same narrow path as fopen. */
    if (MoveFileExA(src, dst, 0)) return 0;
    DWORD e = GetLastError();
    if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS) return 1;
    errno = (e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED) ? EACCES : EIO;
    return -1;
#else
    /* link(2) never replaces dst (EEXIST); POSIX rename(2) would. A filesystem
     * without hard links (EPERM, ENOTSUP, EXDEV ...) fails here: the caller then
     * writes nothing this session, never a replacing rename. */
    if (link(src, dst) != 0) return errno == EEXIST ? 1 : -1;
    if (unlink(src) != 0) {
        /* Both names now hold the same bytes; leave them (removing dst could hit
         * another file) and let the caller write nothing this session. */
        int e = errno;
        fprintf(stderr, "[SRAM] %s is also linked as %s; the old name could not be removed\n", src, dst);
        errno = e;
        return -1;
    }
    return 0;
#endif
}

/* A save file is there but this session did not load it (wrong size,
 * short read, or an open error other than "no such file"). The autosave would
 * replace it 30 frames after the game initialises its blank SRAM, so keep it:
 * move it to <path>.rejected-<UTC stamp>[-N] (never over an existing name)
 * and start a fresh save; if it cannot be moved, write nothing this session
 * so the file stays as it is. Host files only: the SRAM buffer, `loaded` and
 * every guest-visible value are unchanged. */
static void runner_sram_keep_refused(const char *why)
{
    /* A link's target is never moved aside (link() on a link differs between Linux and macOS and
     * can fail with EXDEV); saves are off, so the link and its target stay as they are. */
#ifdef _WIN32
    const int linked = host_link_win_linked(s_sram_path);
#else
    struct stat lst;
    const int linked = lstat(s_sram_path, &lst) == 0 && S_ISLNK(lst.st_mode);
#endif
    if (linked) {
        s_sram_active = 0;
        fprintf(stderr, "[SRAM] save file %s is a link and its target was not loaded (%s); this session will NOT "
                "write saves, so the link and its target stay as they are. Fix or replace the target, and start "
                "again.\n", s_sram_path, why);
        return;
    }
    char stamp[32] = "unknown";
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    if (tm) strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%SZ", tm);
    char aside[sizeof s_sram_path + 48];
    int move_errno = EEXIST;
    for (int i = 0; i < 100; i++) {
        if (i) snprintf(aside, sizeof aside, "%s.rejected-%s-%d", s_sram_path, stamp, i);
        else   snprintf(aside, sizeof aside, "%s.rejected-%s", s_sram_path, stamp);
        int r = runner_sram_move_noreplace(s_sram_path, aside);
        if (r == 1) continue;
        if (r == 0) {
            fprintf(stderr, "[SRAM] save file %s was not loaded (%s); it is kept unchanged as %s and this "
                    "session starts a fresh save. To use it again, quit and rename it back.\n",
                    s_sram_path, why, aside);
            return;
        }
        move_errno = errno;
        break;
    }
    s_sram_active = 0;
    fprintf(stderr, "[SRAM] save file %s was not loaded (%s) and could not be moved aside (%s); this session "
            "will NOT write saves, so the file stays as it is. Quit, close any program using the file or fix "
            "its permissions, and start again.\n", s_sram_path, why, strerror(move_errno));
}

/* 1 when s_sram_path is a link this session must not use, after one [SRAM] line; saves are then off
 * (s_sram_active = 0), and the link and its target are left as they are: a link whose target cannot be resolved
 * (dangling, looping or unreadable). A working link is read through fopen and written through runner_sram_store.
 * Windows: cloud-files placeholders (OneDrive) and other reparse points are ordinary files. */
static int runner_sram_link_refused(void)
{
#ifdef _WIN32
    if (!host_link_win_linked(s_sram_path)) return 0;   /* absent or not openable: fopen decides, as before */
    char *real = host_link_win_target(s_sram_path);
    if (real) { free(real); return 0; }
    s_sram_active = 0;
    fprintf(stderr, "[SRAM] save file %s is a link whose target cannot be reached; this session will NOT write "
            "saves, so the link and its target stay as they are. Reconnect the drive or folder, or remove the link "
            "(or set GENESIS_USER_DIR to the folder you want), and start again.\n", s_sram_path);
    return 1;
#else
    struct stat lst;
    if (lstat(s_sram_path, &lst) != 0 || !S_ISLNK(lst.st_mode)) return 0;
    char *real = realpath(s_sram_path, NULL);
    if (real) { free(real); return 0; }
    int e = errno;
    char to[512];
    ssize_t k = readlink(s_sram_path, to, sizeof to - 1);
    if (k < 0) snprintf(to, sizeof to, "(unreadable)");
    else to[k] = '\0';
    s_sram_active = 0;
    fprintf(stderr, "[SRAM] save file %s is a link to %s, which cannot be reached (%s); this session will NOT write "
            "saves, so the link and its target stay as they are. Reconnect the drive or folder, or remove the link "
            "(or set GENESIS_USER_DIR to the folder you want), and start again.\n", s_sram_path, to, strerror(e));
    return 1;
#endif
}

/* Resolve <rom-basename>.srm next to the exe, then load it (if present) into
 * the cartridge SRAM buffer. Called once, right after hard reset
 * (which runs SetUpExternalRAM and so has populated size / non_volatile). */
static void runner_sram_init_and_load(const char *rom_path)
{
    if (!sram_battery_present())
        return;  /* no battery save on this cartridge */
    s_sram_active = 1;

    const char *base = rom_path;
    const char *s1 = strrchr(rom_path, '/');
    const char *s2 = strrchr(rom_path, '\\');
    const char *sep = (s2 > s1) ? s2 : s1;
    if (sep) base = sep + 1;

    char name[256];
    snprintf(name, sizeof(name), "%s", base);
    char *dot = strrchr(name, '.');
    if (dot) *dot = '\0';
    strncat(name, ".srm", sizeof(name) - strlen(name) - 1);
    const char *alternate = g_game_spec.sram_filename ? g_game_spec.sram_filename() : NULL;
    if (alternate && *alternate) {
        if (strchr(alternate, '/') || strchr(alternate, '\\') || strchr(alternate, ':') ||
            !strcmp(alternate, ".") || !strcmp(alternate, "..") || strlen(alternate) >= sizeof name) {
            fprintf(stderr, "[SRAM] invalid game-selected save filename\n");
            exit(EXIT_FAILURE);
        }
        snprintf(name, sizeof name, "%s", alternate);
    }
    snprintf(s_sram_path, sizeof(s_sram_path), "%s", exe_relative(name));

    int loaded=0;
    const char *refused=NULL;   /* a file is there that this session does not load */
    int link_off = runner_sram_link_refused();   /* nothing is read or written through it */
    errno = 0;
    FILE *f = link_off ? NULL : fopen(s_sram_path, "rb");
    int open_errno = errno;
    if (f) {
        size_t n = sram_size();
        /* Validate the file SIZE before loading. A .srm whose length doesn't
         * match this cart's SRAM size is truncated, oversized, or from another
         * cart; splicing it in leaves partial/foreign bytes in SRAM and the game
         * can boot into a corrupt save state. Reject -> start fresh (the buffer
         * keeps its power-on contents). Game-agnostic: only the size is checked
         * here â€” per-save semantic validity (slot checksums, etc.) is the game's
         * own responsibility, so a correctly-sized but game-"bad" save still
         * loads (the game must handle that). A title may explicitly declare
         * a known shorter image using the same low-address layout. */
        fseek(f, 0, SEEK_END);
        long fsz = ftell(f);
        fseek(f, 0, SEEK_SET);
        size_t legacy=g_game_spec.sram_legacy_size;
        int legacy_ok=legacy>0 && legacy<n && fsz==(long)legacy;
        if (fsz != (long)n && !legacy_ok) {
            fprintf(stderr, "[SRAM] IGNORING %s - file %ld B != cart SRAM %zu B "
                    "(truncated/oversized/foreign); starting fresh\n",
                    s_sram_path, fsz, n);
            refused = "wrong size";
        } else {
            size_t bytes=legacy_ok?legacy:n;
            uint8_t *image=calloc(n,1);
            size_t got=image?fread(image,1,bytes,f):0;
            loaded=image && got==bytes && fgetc(f)==EOF && !ferror(f);
            if(loaded)memcpy(sram_buf(),image,n);
            free(image);
            fprintf(stderr, "[SRAM] %s %zu/%zu bytes from %s%s\n",
                    loaded?"loaded":"could not load",got,n,s_sram_path,
                    legacy_ok?" (legacy image)":"");
            if(!loaded)refused = "short or unreadable";
        }
        fclose(f);
    } else if (link_off) {
        /* runner_sram_link_refused printed the line; saves are off */
    } else if (open_errno == ENOENT) {
        fprintf(stderr, "[SRAM] no save file yet (%s) - starting fresh\n", s_sram_path);
    } else {
        fprintf(stderr, "[SRAM] cannot open %s: %s\n", s_sram_path, strerror(open_errno));
        refused = "cannot open";
    }
    if(refused)runner_sram_keep_refused(refused);
    if(s_replay_boot_path && !genesis_replay_boot_sram(s_replay_boot_path,sram_buf(),sram_size(),&loaded)) {
        fprintf(stderr,"[feedback-replay] invalid startup SRAM attachment\n");exit(2);
    }
    s_sram_loaded_at_boot=loaded;
    if(!s_replay_boot_path && !s_sram_boot_image) {
        s_sram_boot_image=malloc(sram_size());
        if(s_sram_boot_image)memcpy(s_sram_boot_image,sram_buf(),sram_size());
        else {fprintf(stderr,"[feedback-replay] cannot preserve startup SRAM; recording disabled\n");g_app_config.replay_diagnostics=0;}
    }
    s_sram_hash  = sram_content_hash();
    s_sram_dirty = 0;
    runner_sram_writer_init();
    if(g_game_spec.sram_loaded)g_game_spec.sram_loaded(s_sram_path,sram_buf(),sram_size(),loaded);
}

/* Per-frame: detect a change to SRAM and flush a short while after it settles.
 * The delay coalesces the game's multi-frame save burst into one write and
 * still persists well before a manual taskkill (the standard relaunch path,
 * PRINCIPLES #24). Hashing the buffer is cheap and has no per-frame I/O. */
static void runner_sram_autosave_tick(uint32_t frame_num)
{
    if(genesis_replay_playing())return;
    if (!s_sram_active) return;
    /* Settle an accepted write here; nothing else polls the writer each
     * frame. A forced resubmit while it was unpolled stored the image twice:
     * the submit's own poll ran the completion (dirty 0, io_pending 0) and then
     * started a second job that nothing polled. Submit only when none is in
     * flight. */
    runner_sram_complete(0);
    /* A failed store waits the settle delay again before the next try, instead
     * of a synchronous store per frame. The failure is seen by whichever
     * runner_sram_complete ran it (this poll, or the main loop's drain at the
     * start of the frame), so it is kept in a flag until this tick. */
    if (s_sram_store_failed) { s_sram_store_failed = 0; s_sram_dirty_at = frame_num; }
    uint64_t h = sram_content_hash();
    if (h != s_sram_hash) {
        s_sram_hash     = h;
        s_sram_dirty    = 1;
        s_sram_dirty_at = frame_num;
    }
    if (s_sram_dirty && !s_sram_io_pending && (frame_num - s_sram_dirty_at) >= 30) {
#if GENESIS_HAS_RECOMP_NET
        if(!genesis_netplay_sram_writes_allowed()){s_sram_dirty=0;return;}
#endif
        if(genesis_rb_load_torn())return;   /* held while torn; dirty stays set */
        if(s_sram_writer) {
            s_sram_io_pending=1;
            if(genesis_persist_submit_force(s_sram_writer,sram_buf())<0)runner_sram_complete(1);
        } else runner_sram_flush();
        /* Still dirty with nothing in flight: that store failed. */
        if (s_sram_dirty && !s_sram_io_pending) { s_sram_store_failed = 0; s_sram_dirty_at = frame_num; }
    }
}

static uint8_t runner_ram_byte(uint32_t addr)
{
    uint16_t off = (uint16_t)(addr & 0xFFFFu);
    extern uint8_t g_ram[0x010000];   /* own bus's authoritative WRAM */
    return g_ram[off];
}

static int runner_dump_ram_file(const char *path)
{
    char full_path[512];
    const char *resolved = resolve_runner_path(path, full_path, sizeof(full_path));
    FILE *df = fopen(resolved, "wb");
    if (!df) {
        fprintf(stderr, "[RAMDUMP] failed to open %s\n", resolved);
        return 0;
    }

    uint8_t bytes[0x10000];
    for (uint32_t i = 0; i < 0x10000u; i++)
        bytes[i] = runner_ram_byte(i);

    size_t wrote = fwrite(bytes, 1, sizeof(bytes), df);
    int ok = (wrote == sizeof(bytes)) && !ferror(df);
    fclose(df);

    if (ok)
        fprintf(stderr, "[RAMDUMP] wrote %s\n", resolved);
    else
        fprintf(stderr, "[RAMDUMP] failed while writing %s\n", resolved);
    return ok;
}

static int runner_dump_vram_file(const char *path)
{
    char full_path[512];
    const char *resolved = resolve_runner_path(path, full_path, sizeof(full_path));
    FILE *df = fopen(resolved, "wb");
    if (!df) {
        fprintf(stderr, "[VRAMDUMP] failed to open %s\n", resolved);
        return 0;
    }

    size_t wrote = fwrite(g_machine.vdp.vram, 1, 0x10000, df);
    int ok = (wrote == 0x10000) && !ferror(df);
    fclose(df);

    if (ok)
        fprintf(stderr,
                "[VRAMDUMP] wrote %s (planeA=$%04X planeB=$%04X "
                "window=$%04X sprites=$%04X hscroll=$%04X)\n",
                resolved,
                (unsigned)((g_machine.vdp.reg[2] & 0x38u) << 10),
                (unsigned)((g_machine.vdp.reg[4] & 0x07u) << 13),
                (unsigned)((g_machine.vdp.reg[3] & 0x3Eu) << 10),
                (unsigned)((g_machine.vdp.reg[5] & 0x7Fu) << 9),
                (unsigned)((g_machine.vdp.reg[13] & 0x3Fu) << 10));
    else
        fprintf(stderr, "[VRAMDUMP] failed while writing %s\n", resolved);
    return ok;
}

int runner_write_screenshot_file(const char *path)
{
    char full_path[512];
    const char *resolved = resolve_runner_path(path, full_path, sizeof(full_path));
    int ok = png_write_argb(resolved, s_framebuf,
                            s_screen_width, s_screen_height,
                            MAX_SCREEN_WIDTH) == 0;
    /* Local change: GENESIS_VDP_DEBUG=1 adds the VDP registers, how much of
     * CRAM/VRAM is non-zero to each script screenshot. */
    if (getenv("GENESIS_VDP_DEBUG")) {
        int cram_nz = 0, vram_nz = 0;
        for (int i = 0; i < GVDP_CRAM_ENTRIES; i++) cram_nz += g_machine.vdp.cram[i] != 0;
        for (int i = 0; i < 0x10000; i++) vram_nz += g_machine.vdp.vram[i] != 0;
        fprintf(stderr, "[VDPDBG] regs");
        for (int i = 0; i < 24; i++) fprintf(stderr, " %02X", g_machine.vdp.reg[i]);
        extern unsigned g_vdpdbg_cram_writes, g_vdpdbg_cram_nzw, g_vdpdbg_cmd[64];
        fprintf(stderr, " | cram_nz=%d vram_nz=%d cram_writes=%u nz=%u cmds", cram_nz, vram_nz,
                g_vdpdbg_cram_writes, g_vdpdbg_cram_nzw);
        for (int i = 0; i < 64; i++)
            if (g_vdpdbg_cmd[i]) fprintf(stderr, " %02X:%u", i, g_vdpdbg_cmd[i]);
        { extern void genesis_dbg_cpu(uint32_t*,uint32_t*,uint16_t*); uint32_t dpc, dsp; uint16_t dsr;
          genesis_dbg_cpu(&dpc,&dsp,&dsr); fprintf(stderr, " | PC=%06X SP=%06X SR=%04X", dpc, dsp, dsr); }
        { extern void genesis_dbg_snd(void); genesis_dbg_snd(); }
        fprintf(stderr, "\n");
    }
    if (ok)
        fprintf(stderr, "[SCREENSHOT] wrote %s\n", resolved);
    else
        fprintf(stderr, "[SCREENSHOT] failed to write %s\n", resolved);
    return ok;
}

/* F12: the picture as the port's title screen: .titlescreen inside the port's own folder, named after
 * that folder. The port's folder is the exe's folder, out of Release\ and then b\ as PortBox unwraps
 * them. One file per game: each press replaces the last. */
static void save_title_screen(void)
{
#ifdef _WIN32
#define title_mkdir(p) _mkdir(p)
#else
#define title_mkdir(p) mkdir((p), 0755)
#endif
    char dir[512];
    snprintf(dir, sizeof dir, "%s", s_exe_dir);
    size_t len = strlen(dir);
    while (len > 1 && (dir[len - 1] == '\\' || dir[len - 1] == '/')) dir[--len] = 0;
    char *sep = strrchr(dir, '\\'), *bsep = strrchr(dir, '/');   /* the exe's own folder */
    if (bsep > sep) sep = bsep;
    if (sep && (!strcmp(sep + 1, "Release") || !strcmp(sep + 1, "b"))) {
        *sep = 0;                                                  /* out of Release\ and then b\ */
        sep = strrchr(dir, '\\'); bsep = strrchr(dir, '/');
        if (bsep > sep) sep = bsep;
        if (sep && !strcmp(sep + 1, "b")) *sep = 0;
    }
    sep = strrchr(dir, '\\'); bsep = strrchr(dir, '/');
    if (bsep > sep) sep = bsep;
    if (!sep) { runner_notice("Title screen: cannot find the port's folder"); return; }
    char folder[640], path[1280];
    snprintf(folder, sizeof folder, "%s/.titlescreen", dir);
    snprintf(path, sizeof path, "%s/.titlescreen/%s.png", dir, sep + 1);
    title_mkdir(folder);
    if (png_write_argb(path, s_framebuf, s_screen_width, s_screen_height, MAX_SCREEN_WIDTH) == 0)
        runner_notice("Title screen saved");
    else
        runner_notice("Title screen: cannot save");
#undef title_mkdir
}

/* =========================================================================
 * Frame logging (main-loop version, works in ALL build modes)
 * ========================================================================= */

static FILE *s_framelog_file = NULL;

/* Dump full 64KB work RAM at a specific game frame counter for comparison */
static void check_ramdump(void)
{
#if GEN_ENABLE_TRACE
    /* This legacy comparison capture opens/writes/closes a file mid-game.
     * Keep it explicit in development builds, like the yield stream. Manual
     * input-script/TCP RAM captures retain their existing caller contract. */
    static int enabled=-1;
    if(enabled<0) {
        const char *request=getenv("GENESIS_AUTO_RAMDUMP");
        enabled=request && *request && *request!='0';
    }
    if(!enabled) return;
    /* Align by game state: dump when in a gameplay mode (per-game
     * level_modes from g_game_layout) with the player object active
     * (obj_id byte = $01 = Sonic) and 50 frames into stable state. */
    extern uint8_t g_ram[0x10000];
    #define EMU_BYTE_D(a) (g_ram[(a) & 0xFFFF])
    uint8_t mode = EMU_BYTE_D(g_game_layout.game_mode_addr);
    uint8_t obj0 = EMU_BYTE_D(g_game_layout.player_object_addr);
    static uint32_t s_gameplay_frames = 0;
    /* Accept any of the per-game gameplay modes (with or without high
     * bit set, since some games flip $80 during transitions). */
    uint8_t base_mode = mode & 0x7Fu;
    bool in_gameplay = false;
    for (int i = 0; i < g_game_layout.level_mode_count; i++) {
        if (base_mode == g_game_layout.level_modes[i]) { in_gameplay = true; break; }
    }
    if (in_gameplay && obj0 == 0x01u)
        s_gameplay_frames++;
    if (s_gameplay_frames == 50) {  /* 50 frames into stable gameplay */
        static int s_dumped = 0;
        if (!s_dumped) {
            s_dumped = 1;
            const char *path = exe_relative("ramdump_native.bin");
            FILE *df = fopen(path, "wb");
            if (df) {
                fwrite(g_ram, 1, 0x10000, df);
                fclose(df);
                fprintf(stderr, "[RAMDUMP] Wrote %s (50 gameplay frames in)\n", path);
            }
        }
    }
#endif
}

static void write_framelog(uint32_t frame)
{
    if (!s_framelog_file) return;
    if (frame > 9999) return;

    /* Read work RAM as big-endian. The two backends keep WRAM in different
     * buffers: clownmdemu in a word array (state.m68k.ram), the own backend
     * in our byte array (g_ram). Reading the wrong one yields a stale/blank
     * log â€” which is why the own-backend framelog must source g_ram so the
     * two logs are directly diffable (clean-room A/B against the oracle). */
    extern uint8_t g_ram[0x010000];
    #define EMU_BYTE(addr) ((uint8_t)g_ram[(addr) & 0xFFFF])
    #define EMU_WORD(addr) ((uint16_t)((g_ram[(addr) & 0xFFFF] << 8) | \
                                        g_ram[((addr) + 1) & 0xFFFF]))
    #define EMU_LONG(addr) (((uint32_t)EMU_WORD(addr) << 16) | EMU_WORD((addr)+2))

    /* Universal fields come from g_game_layout. Game-specific fields
     * (cnt $F628, scrl $F700, plc $F680, P1 ctrl mirrors, Sonic-1
     * object-slot offsets) keep raw addresses â€” they are S1-shaped
     * debug telemetry and are decorative on other games. Use the
     * FrameRecord ring + per-game fill_frame_record() for game-
     * specific debug data. */
    uint32_t player = g_game_layout.player_object_addr;
    uint32_t rdb_func = 0;
#if SONIC_REVERSE_DEBUG
    rdb_func = g_rdb_current_func;
#endif

    /* Game-agnostic divergence signal: FNV-1a-64 over the full 64 KB of work
     * RAM, sourced from the backend's authoritative WRAM (the EMU_* macros pick
     * g_ram vs clownmdemu ram per build), so a native vs oracle framelog diff
     * pinpoints the first frame at which 68K memory state diverges â€” without
     * relying on any per-game address. The Sonic-shaped fields below stay for
     * S1 telemetry; on other games read `wh` (and DUMP_RAM at the divergent
     * frame to localise the bytes). */
    uint64_t wh = 0xCBF29CE484222325ULL;
    for (uint32_t a = 0; a < 0x10000u; a++) {
        wh ^= (uint64_t)EMU_BYTE(a);
        wh *= 0x100000001B3ULL;
    }

    fprintf(s_framelog_file,
            "F%03u wh=%016llX mode=%02X vbl=%02X cnt=%04X scrl=%04X plc=%04X "
            "fcnt=%08X obj0=%02X/%02X xpos=%04X ypos=%04X xvel=%04X yvel=%04X inrt=%04X "
            "rtn=%02X log=%02X/%02X phys=%02X/%02X st=%02X lk=%02X "
            "pc=%06X tc=%02X/%02X x=%04X tgt=%04X dur=%02X bg=%02X/%02X left=%02X/%02X bottom=%02X/%02X tf=%02X\n",
            frame,
            (unsigned long long)wh,
            EMU_BYTE(g_game_layout.game_mode_addr),
            EMU_BYTE(g_game_layout.vint_routine_addr),
            EMU_WORD(0xF628),
            EMU_WORD(0xF700), EMU_WORD(0xF680),
            EMU_LONG(g_game_layout.vint_runcount_addr),
            EMU_BYTE(player + 0x00), EMU_BYTE(player + 0x01),
            EMU_WORD(player + 0x08),  /* player X position */
            EMU_WORD(player + 0x0C),  /* player Y position */
            EMU_WORD(player + 0x10),  /* player X velocity */
            EMU_WORD(player + 0x12),  /* player Y velocity */
            EMU_WORD(player + 0x14),  /* player inertia */
            EMU_BYTE(player + 0x24),  /* player routine     */
            EMU_BYTE(0xF602),  /* P1 held (logical) â€” S1-shaped */
            EMU_BYTE(0xF603),  /* P1 pressed (logical) */
            EMU_BYTE(0xF604),  /* P1 held (physical) */
            EMU_BYTE(0xF605),  /* P1 pressed (physical) */
            EMU_BYTE(player + 0x22),  /* player status */
            EMU_BYTE(g_game_layout.vint_routine_addr),
            rdb_func,
            EMU_BYTE(0xB080), EMU_BYTE(0xB0A4),
            EMU_WORD(0xB088), EMU_WORD(0xB0B0), EMU_BYTE(0xB09E),
            EMU_BYTE(0xB140), EMU_BYTE(0xB164),
            EMU_BYTE(0xB1C0), EMU_BYTE(0xB1E4),
            EMU_BYTE(0xB180), EMU_BYTE(0xB1A4),
            EMU_BYTE(0xF623));
    fflush(s_framelog_file);

    #undef EMU_BYTE
    #undef EMU_WORD
    #undef EMU_LONG
}

#if SONIC_REVERSE_DEBUG
/* Tier-2 park drain. Called after each machine step that may
 * have parked the game fiber at a block-entry breakpoint. When the
 * game fiber is parked we own the main thread and must keep
 * cmd_server polling alive until a TCP command (rdb_step/continue/
 * step_over) sets g_rdb_resume_now â€” at which point we SwitchToFiber
 * back. If the resumed fiber parks again, we loop. Exits when the
 * fiber yielded for any other reason (vblank / cycle budget / done).
 *
 * Safe to call unconditionally after Iterate â€” if the fiber didn't
 * park for a break, glue_game_yielded_for_break() is 0 and we return
 * immediately.
 */
static int s_quit_via_park_drain = 0;
static void rdb_park_drain(void)
{
    while (glue_game_yielded_for_break()) {
        SDL_Event pev;
        while (window_poll_event(&pev)) {
            if (pev.type == SDL_QUIT) { s_quit_via_park_drain = 1; return; }
        }
        (void)cmd_server_poll();
        if (g_rdb_resume_now) {
            g_rdb_resume_now = 0;
            glue_resume_from_break();
        } else {
            SDL_Delay(2);
        }
    }
}
#endif

/* ---- host hooks of one live tick (sim_step.h) ---------------------------- */

/* Pre-raster, debugger extra frames: the widescreen margin only. */
static void widescreen_pre_raster(void *ctx)
{
    (void)ctx;
    widescreen_update_for_frame();   /* set VDP margin + game RAM word */
}

/* Pre-raster, live tick: the chip-trace stamp, then the widescreen margin. */
static void live_pre_raster(void *ctx)
{
    (void)ctx;
    { extern unsigned long g_snd_vint;       /* [CHIP-TRACE] cross-backend sync stamp */
      g_snd_vint = g_game_layout.vint_runcount_addr
          ? (unsigned long)glue_peek32(g_game_layout.vint_runcount_addr) : 0ul; }
    widescreen_update_for_frame();   /* set VDP margin + game RAM word */
}

/* A REPLAYED tick (rollback resim, determinism probe): only the pre-raster
 * work that sets simulation parameters (the widescreen margin and its RAM
 * word -- session-pinned online), no rendering, no observation hooks. */
static const GenesisSimHooks s_resim_hooks = { widescreen_pre_raster, NULL, NULL, NULL, NULL };
const GenesisSimHooks *genesis_main_resim_hooks(void) {
    if(g_game_spec.video && g_game_spec.video->presentation_reset)g_game_spec.video->presentation_reset();
    return &s_resim_hooks;
}

#if GENESIS_HAS_RECOMP_NET
/* A replayed tick for the rollback driver (INLINE replay): the same
 * genesis_sim_step as live, with the resim hooks (no sink, no observation)
 * and sim_step's scratch audio -- the device stream is never rewound. */
static void netplay_replay_tick(const GenesisSimInput *in)
{
    genesis_sim_step(in, NULL, &s_resim_hooks);
}
static int s_netplay_match_over = 0;
static uint8_t s_rom_sha256[32];
/* Headless rounds (GENESIS_LOBBY_SELFTEST_FRAMES): drain each match here. */
static uint32_t s_netplay_match_frames = 0;
#endif
/* The offline Play a headless room takes after its matches: runs this many
 * ticks, then prints RUN_DONE like a fresh process's --max-frames run. */
static int s_offline_after_netplay = 0;

static int s_digest_every = -1;
static const char *s_custom_video_cli;   /* --widescreen, if given */

/* ---- exit path audit + stage split (genesis_stage.h) ----------------------- */
static void report_processor_instructions(const char *processor,
                                         uint64_t native, uint64_t interpreted)
{
    fprintf(stderr, "[NATIVE-SHARE] processor=%s unit=guest_instructions "
                    "native=%llu interpreted=%llu native_percent=",
            processor, (unsigned long long)native,
            (unsigned long long)interpreted);
    double total = (double)native + (double)interpreted;
    if (total) fprintf(stderr, "%.6f\n", 100.0 * (double)native / total);
    else fputs("n/a\n", stderr);
}
static void report_native_instruction_share(void)
{
    /* Native hooks replace guest work; neither a hook nor a dispatch is an
     * invented guest instruction. Count only instructions actually executed.
     * The historical total includes the cycle-accounted interpreter work. */
    report_processor_instructions("M68000",
        g_native_insn_count - g_m68ki_retired_accounted_insns,
        g_m68ki_retired_accounted_insns + g_m68ki_retired_capsule_returns);
#ifdef GENESIS_Z80_RECOMP
    report_processor_instructions("Z80", z80_recomp_native_steps(),
                                  z80_recomp_fallback_steps());
#else
    report_processor_instructions("Z80", 0,
                                  machine_z80_interpreted_instructions());
#endif
}
static int  s_stage_netplay_seen;
static char s_stage_renderer[48];
static void print_stage_report(uint32_t frames)
{
    GenesisPathAudit *p = &g_gpath;
    p->vdp_plane_impl = gvdp_plane_implementation();
#ifdef GENESIS_Z80_RECOMP
    p->z80_impl = "recompiled";
#else
    p->z80_impl = "interpreter";
#endif
    p->digest_impl = genesis_rb_digest_implementation();
#if GEN_ENABLE_TRACE
    p->trace_server = 1;
#endif
#ifdef GEN_DEV_TRACE
    p->dev_trace = 1;
#endif
#if GENESIS_HAS_RECOMP_NET
    p->netplay_built = 1;
#endif
    p->netplay_active = s_stage_netplay_seen;
    p->replay_recording = genesis_replay_recording();
    p->rewind_enabled = g_app_config.rewind_enabled;
    p->rewind_interval = g_app_config.rewind_interval;
    p->video_mode = s_custom_video_cli ? s_custom_video_cli
                  : g_game_spec.video ? (g_app_config.custom_widescreen
                                         ? app_config_aspect_mode(g_app_config.custom_aspect) : "off")
                  : (g_app_config.widescreen ? "widescreen" : "native");
    p->renderer = s_stage_renderer[0] ? s_stage_renderer : NULL;
    p->hd_scale = (int)s_hd_scale;
    g_gunit[0][GUNIT_REWIND_CAPTURES] = genesis_local_states_captures();
    genesis_stage_report(stderr, frames);
}

/* What reopening the launcher for a soft return needs (set on first use). */
static struct {
    int  used;
    char ltitle[200], initial_rom[600], picked[600];
    const char *settings_ini, *rom_cfg_path;
} s_launcher_ctx;

/* ---- cold reset (rematch / offline Play after netplay) -------------------- */
static uint8_t *s_cold_blob;
static size_t   s_cold_len;

static void genesis_session_capture_cold(void)
{
    if (s_cold_blob) return;
    size_t need = genesis_rb_bound();
    s_cold_blob = (uint8_t *)malloc(need);
    s_cold_len = s_cold_blob ? genesis_rb_save(s_cold_blob, need) : 0;
    if (!s_cold_len)
        fprintf(stderr, "[session] could not capture the cold machine; rematch will be refused\n");
}

static void runner_sram_init_and_load(const char *rom_path);
/* session_reset: cold power-on in-process. Every piece of simulation state
 * is in the rb_state section table (the determinism probe's _STATICS pass
 * finds no carrier outside it), so restoring the pre-first-tick snapshot IS
 * the cold boot; then the battery save is re-read from disk exactly as a
 * fresh process reads it, and host-side playback is flushed. */
static int genesis_session_reset(const char *rom_path)
{
    runner_sram_complete(1);
    if (!s_cold_len || !genesis_rb_load(s_cold_blob, s_cold_len)) {
        fprintf(stderr, "[session] cold reset FAILED\n");
        return 0;
    }
    if (rom_path) runner_sram_init_and_load(rom_path);
    s_sram_dirty = 0;
    audio_discard_playback();
    fprintf(stderr, "[session] cold reset: machine restored to its pre-boot state\n");
    return 1;
}

#if GENESIS_HAS_RECOMP_NET
/* Retain local preferences separately from the adopted match configuration.
 * A launcher can CREATE/START before the renderer and machine exist, and its
 * controls can change between those two actions. Capture from preferences,
 * not from initialized simulation state or a once-only startup cache. */
static GenesisSessionConfig s_local_session_config;
static int s_have_local_session_config;
static void capture_local_session_config(const RecompLauncherCSettings *settings,
                                         GenesisSessionConfig *out)
{
    GenesisSessionConfig c;
    {
        memset(&c, 0, sizeof c);
        for (int p = 0; p < 2; ++p)
            c.pad_type[p] = (uint8_t)(settings ? settings->pad_mode[p] == 1
                                               : g_input_map.p[p].pad_type == PAD_6BUTTON);
        const char *pt = getenv("GENESIS_NET_PAD_TYPES");   /* "a,b", 0/1 */
        if (pt && pt[0]) {
            c.pad_type[0] = (uint8_t)(pt[0] == '1');
            c.pad_type[1] = (uint8_t)(strchr(pt, ',') && strchr(pt, ',')[1] == '1');
        }
        int ws_on = settings ? settings->widescreen : g_app_config.widescreen;
        int ws_cells = settings ? settings->widescreen_cells : g_app_config.widescreen_cells;
        const char *ws = getenv("GENESIS_WIDESCREEN");
        const char *cols = getenv("GENESIS_WIDESCREEN_COLUMNS");
        if (ws && (ws[0] == '1' || ws[0] == 'y' || ws[0] == 'Y' ||
                   ws[0] == 't' || ws[0] == 'T' ||
                   ((ws[0] == 'o' || ws[0] == 'O') && (ws[1] == 'n' || ws[1] == 'N'))))
            ws_on = 1;
        if (cols && atoi(cols) > 0) ws_cells = atoi(cols);
        c.ws_on = (uint8_t)(!game_video_has_viewport(g_game_spec.video) && ws_on != 0);
        if (game_video_has_viewport(g_game_spec.video)) {
            /* The host's custom-video mode, window-independent. */
            const char *m = s_custom_video_cli ? s_custom_video_cli
                          : g_app_config.custom_widescreen ? app_config_aspect_mode(g_app_config.custom_aspect)
                          : "off";
            if (!strcmp(m, "adaptive") || !strcmp(m, "fit")) {
                int dw = 0, dh = 0, w = 398;   /* no window yet: 16:9 */
                if (s_video_renderer) SDL_GetRendererOutputSize(s_video_renderer, &dw, &dh);
                if (dw > 0 && dh > 0) w = (int)((double)224 * dw / dh + 0.5);
                if (w < 320) w = 320;
                snprintf(c.video, sizeof c.video, "%d:224", w);
            } else {
                snprintf(c.video, sizeof c.video, "%s", m);
            }
        }
        c.ws_cells = (uint8_t)(ws_cells > 0 && ws_cells < 256 ? ws_cells : 0);
        if (g_game_spec.netplay_config_image)
            g_game_spec.netplay_config_image(c.game, sizeof c.game);
    }
    s_local_session_config = c;
    s_have_local_session_config = 1;
    if (out) *out = c;
}

static const GenesisSessionConfig *local_session_config(void)
{
    if (!s_have_local_session_config) capture_local_session_config(NULL, NULL);
    return &s_local_session_config;
}

/* After a match: the next session, if any. Headless rooms rematch from the
 * waiting room (GENESIS_LOBBY_SELFTEST_ROUNDS) or take the room's Offline
 * Play (GENESIS_LOBBY_SELFTEST_THEN_OFFLINE); anything else exits. */
static int run_recomp_launcher(const char *, const char *, char *, size_t, const char **,
                               const char *, const char *, void *, int);
static int netplay_next_session(GenesisNetplayConfig *cfg, int round)
{
    int role = genesis_host_lobby_selftest_role();
    const char *v = getenv("GENESIS_LOBBY_SELFTEST_ROUNDS");
    int rounds = v && v[0] ? atoi(v) : 1;
#if RECOMP_LAUNCHER
    if (!role && s_launcher_ctx.used) {
        /* Soft return: the launcher reopens on the waiting room. PLAY with a
         * netplay launch is a rematch; PLAY without one is offline Play;
         * both boot cold in this process. Closing it exits. */
        const char *picked_rom = NULL;
        /* Restore the guest's own roster before the next launcher can edit
         * or advertise it. The host's settings stay session-only. */
        if (g_game_spec.netplay_config_adopt)
            g_game_spec.netplay_config_adopt(local_session_config()->game);
        genesis_netplay_adopt_session_config(NULL);
        GenesisNetplayConfig next;
        genesis_netplay_config_defaults(&next);
        genesis_netplay_apply_env(&next);
        next.enabled = 0;
        int lr = run_recomp_launcher(s_launcher_ctx.ltitle, s_launcher_ctx.initial_rom,
                                     s_launcher_ctx.picked, sizeof s_launcher_ctx.picked,
                                     &picked_rom, s_launcher_ctx.settings_ini,
                                     s_launcher_ctx.rom_cfg_path, &next, 1);
        if (lr != 0) return 0;
        if (picked_rom && s_launcher_ctx.initial_rom[0] &&
            strcmp(picked_rom, s_launcher_ctx.initial_rom) != 0)
            fprintf(stderr, "[session] a different ROM was picked; it runs from the next start "
                            "(this process stays on the loaded cartridge)\n");
        *cfg = next;
        if (!cfg->enabled) {
            genesis_netplay_adopt_session_config(NULL);
            if (g_game_spec.video) {
                if (s_custom_video_cli && game_video_has_viewport(g_game_spec.video))
                    g_game_spec.video->configure(s_custom_video_cli);
                else app_config_apply_video(g_game_spec.video);
            }
            if (g_game_spec.netplay_config_adopt)
                g_game_spec.netplay_config_adopt(local_session_config()->game);
        }
        return 1;
    }
#endif
    if (!role) return 0;
    genesis_host_lobby_prepare_rematch();
    genesis_host_lobby_selftest_report_room(round + 1);
    if (round < rounds) {
        RecompLauncherCNetplayLaunch l;
        if (genesis_host_lobby_selftest_room(round + 1, &l) != 0) return 0;
        genesis_netplay_config_defaults(cfg);
        genesis_netplay_apply_env(cfg);
        if (genesis_host_lobby_config_from_launch(&l, cfg) != 0) return 0;
        fprintf(stderr, "[lobby-selftest] round %d: rematch session=%u\n", round + 1,
                (unsigned)cfg->session_id);
        return 1;
    }
    v = getenv("GENESIS_LOBBY_SELFTEST_THEN_OFFLINE");
    if (v && v[0] && v[0] != '0') {
        cfg->enabled = 0;
        s_offline_after_netplay = 1;
        genesis_netplay_adopt_session_config(NULL);
        if (g_game_spec.video) {   /* back to this build's own video mode */
            if (s_custom_video_cli && game_video_has_viewport(g_game_spec.video))
                    g_game_spec.video->configure(s_custom_video_cli);
            else app_config_apply_video(g_game_spec.video);
        }
        if (g_game_spec.netplay_config_adopt)
            g_game_spec.netplay_config_adopt(local_session_config()->game);
        fprintf(stderr, "[lobby-selftest] offline Play after %d match(es)\n", round);
        return 1;
    }
    return 0;
}
#endif

/* Post-drain, debugger extra frames: the reverse-debug park only. */
static int rdb_post_drain(void *ctx)
{
    (void)ctx;
#if SONIC_REVERSE_DEBUG
    rdb_record_iterate();
    rdb_park_drain();
    if (s_quit_via_park_drain) return 0;
#endif
    return 1;
}

/* Post-drain, live tick: pre-resample capture and observability over the
 * tick's audio, then the reverse-debug park. */
static int live_post_drain(void *ctx)
{
    (void)ctx;
    /* Tier-3: deterministic pre-resample mixer capture (env-gated). */
    dump_predrc(s_fm_accum, s_fm_count, s_psg_accum, s_psg_count);
    /* Observability runs regardless â€” we want to detect boops in
     * whichever backend is providing samples. */
    audio_obs_ingest_fm ((const int16_t *)s_fm_accum,  s_fm_count);
    audio_obs_ingest_psg((const int16_t *)s_psg_accum, s_psg_count);
    audio_obs_tick_frame(g_frame_count,
                         g_game_layout.vint_runcount_addr
                             ? glue_peek32(g_game_layout.vint_runcount_addr) : 0u,
                         g_game_layout.game_mode_addr
                             ? glue_peek8(g_game_layout.game_mode_addr) : 0u);
    return rdb_post_drain(NULL);
}

#if RECOMP_LAUNCHER
/* The shared recomp-ui launcher window, once before boot and again for every
 * soft return to a netplay waiting room (soft_return = 1). Returns the
 * launcher's result: 0 PLAY, 1 closed, 2 unavailable. On PLAY a netplay launch
 * is folded into *netplay_config_v (a GenesisNetplayConfig). */
static int run_recomp_launcher(const char *ltitle, const char *initial_rom, char *picked,
                               size_t picked_cap, const char **rom_path_io,
                               const char *settings_ini, const char *rom_cfg_path,
                               void *netplay_config_arg, int soft_return)
{
    int lr = 2;
#if GENESIS_HAS_RECOMP_NET
    GenesisNetplayConfig *netplay_config_v = (GenesisNetplayConfig *)netplay_config_arg;
#else
    (void)netplay_config_arg; (void)soft_return;
#endif
    {
        RecompLauncherCSettings ls;
        genesis_app_launcher_settings(&ls);

        RecompLauncherCGameInfo gi;
        memset(&gi, 0, sizeof gi);
        gi.name                 = g_game_spec.display_name;
        gi.region               = "NTSC-U (USA)";
        gi.expected_crc         = g_game_spec.expected_rom_crc32;
        gi.has_expected_crc     = g_game_spec.expected_rom_crc32 != 0;
#ifdef RECOMP_LAUNCHER_HAS_ROM_REVISIONS
        /* The same game-owned allowlist drives the picker and CLI gate.
         * Digests and labels are borrowed only while the launcher runs. */
        size_t alias_count = g_game_spec.rom_aliases ? g_game_spec.num_rom_aliases : 0;
        RecompLauncherCRomRevision *rom_aliases = NULL;
        char (*alias_crc)[9] = NULL;
        if (alias_count) {
            /* Include the primary image too: the launcher's refusal panel
             * lists supported catalog entries instead of its legacy CRC. */
            rom_aliases = calloc(alias_count + 1, sizeof(*rom_aliases));
            alias_crc = calloc(alias_count + 1, sizeof(*alias_crc));
            if (!rom_aliases || !alias_crc) {
                free(rom_aliases); free(alias_crc);
                return 1;
            }
            snprintf(alias_crc[0], sizeof(alias_crc[0]), "%08X",
                     (unsigned)g_game_spec.expected_rom_crc32);
            rom_aliases[0].label = g_game_spec.display_name;
            rom_aliases[0].crc32_hex = alias_crc[0];
            rom_aliases[0].supported = 1;
            for (size_t i = 0; i < alias_count; ++i) {
                snprintf(alias_crc[i + 1], sizeof(alias_crc[i + 1]), "%08X",
                         (unsigned)g_game_spec.rom_aliases[i].crc32);
                rom_aliases[i + 1].label = g_game_spec.rom_aliases[i].label;
                rom_aliases[i + 1].crc32_hex = alias_crc[i + 1];
                rom_aliases[i + 1].supported = 1;
            }
            gi.rom_revisions = rom_aliases;
            gi.num_rom_revisions = (int)alias_count + 1;
        }
#endif
        gi.widescreen_supported = !g_game_spec.video && g_game_layout.ws_capable;
#ifdef RECOMP_LAUNCHER_HAS_VERIFIED_ROM_CHANGED
        gi.verified_rom_changed_cb = preloaded_verified_rom_changed;
#endif
        gi.mods = app_config_video_mods(g_game_spec.video,settings_ini);
        if (g_game_spec.mods) gi.mods = g_game_spec.mods(gi.mods);
        gi.num_players = g_game_spec.logical_players ? (int)g_game_spec.logical_players : 2;
        if (gi.num_players > INPUT_MAX_PLAYERS) gi.num_players = INPUT_MAX_PLAYERS;
        gi.platform             = "SEGA GENESIS";  /* infers the genesis profile */
        gi.theme                = "genesis";
        gi.rom_noun             = "ROM";
#ifdef RECOMP_LAUNCHER_HAS_ROM_PATTERNS
        /* Steam's unheadered Mega Drive images use .68K. The picker only
         * selects a file; the game's normal byte/revision check still owns it. */
        static const char *const rom_patterns[]={"*.bin","*.md","*.gen","*.smd","*.68k"};
        gi.rom_patterns=rom_patterns;
        gi.num_rom_patterns=(int)(sizeof rom_patterns/sizeof rom_patterns[0]);
        gi.rom_filter_desc="Sega Genesis ROM (.bin/.md/.gen/.smd/.68k)";
#endif
        gi.pad_mode_supported   = 1;   /* 3-Button / 6-Button selector */
        gi.pad_mode_selectable  = 1;
#ifdef RECOMP_LAUNCHER_HAS_COMBINED_INPUT
        gi.combined_input_supported = 1;
#endif
#ifdef RECOMP_LAUNCHER_HAS_VOLUME_MAX
        gi.volume_max_percent = 200;
#endif
#ifdef RECOMP_LAUNCHER_HAS_REWIND_DEPTH
        gi.has_rewind_depth     = 1;
#endif
    #if GENESIS_HAS_RECOMP_NET
        gi.netplay_supported    = 1;
        gi.netplay              = genesis_host_lobby_callbacks();
    #endif
        /* Point the launcher's bind bridge at the engine's OWN
         * settings.ini (not a separate keybinds.ini) so key/pad
         * rebinds land where app_config_load() reads them. */
        gi.keybinds_path        = settings_ini;
        /* SRAM panel: the engine names its battery file
         * <rom-basename>.srm next to the exe (runner_sram_init_and_load,
         * ~main.c:1024). Mirror that from the current ROM so the
         * launcher's Import/Clear act on the real save file. */
        static char sram_path[600];
        if (g_game_spec.sram_start != 0 && initial_rom[0] && !g_game_spec.sram_filename) {
            const char *b = initial_rom;
            const char *s1 = strrchr(initial_rom, '/');
            const char *s2 = strrchr(initial_rom, '\\');
            const char *sep = (s2 > s1) ? s2 : s1;
            if (sep) b = sep + 1;
            char nm[256]; snprintf(nm, sizeof nm, "%s", b);
            char *dot = strrchr(nm, '.'); if (dot) *dot = '\0';
            strncat(nm, ".srm", sizeof(nm) - strlen(nm) - 1);
            snprintf(sram_path, sizeof sram_path, "%s", exe_relative(nm));
            gi.sram_path = sram_path;
        }
        /* Per-mode box art: a repo that builds several game modes
         * into ONE exe dir (Sonic3AndKnucklesRecomp) sets g_game_spec.boxart
         * so each mode shows its own; NULL keeps the shared boxart.tga. */
        static char boxart_rel[128];
        if (g_game_spec.boxart && g_game_spec.boxart[0]) {
            snprintf(boxart_rel, sizeof boxart_rel, "assets/img/%s", g_game_spec.boxart);
            gi.boxart_path = boxart_rel;
        }

        char assets_dir[600];
#if defined(__APPLE__) && defined(GENESIS_MACOS_BUNDLE)
        snprintf(assets_dir, sizeof assets_dir, "%s../Resources/assets", s_exe_dir);
#else
        snprintf(assets_dir, sizeof assets_dir, "%sassets", s_exe_dir);
#endif
        #if GENESIS_HAS_RECOMP_NET
        /* Soft return: reopen on the waiting room of the match that just ended
         * (recomp-ui HOST_NETPLAY.md: prepare_rematch + resume_netplay_room). */
        if (soft_return) genesis_host_lobby_begin_soft_return(&gi);
        capture_local_session_config(&ls, NULL);
        genesis_netplay_set_local_session_config(local_session_config());
    #endif
#if defined(__ANDROID__)
        genesis_android_register_document_picker();
#endif
        lr = genesis_app_launcher_run(ltitle, &ls, &gi, assets_dir,
                                        initial_rom, picked, picked_cap);
#ifdef RECOMP_LAUNCHER_HAS_ROM_REVISIONS
        free(rom_aliases);
        free(alias_crc);
#endif
        if (lr == 0) {                  /* PLAY */
            if (picked[0]) *rom_path_io = picked;
    #if GENESIS_HAS_RECOMP_NET
            /* Save guest-local preferences before adopting the host's image. */
            capture_local_session_config(&ls, NULL);
            genesis_netplay_set_local_session_config(local_session_config());
            if (ls.netplay_launch.enabled &&
                genesis_host_lobby_config_from_launch(&ls.netplay_launch, netplay_config_v) != 0)
                fprintf(stderr, "genesis_netplay: launch refused\n");
    #endif
        }
        genesis_app_launcher_finish(lr, &ls, &gi, settings_ini, rom_cfg_path, *rom_path_io);
    }
    return lr;
}
#endif

/* =========================================================================
 * main
 * ========================================================================= */

/* The guest is frozen while browsing a save or picking a rewind snapshot.
 * Present the last game texture behind the software-drawn panel. */
/* Local change: where a 640x448 panel (pw x ph) goes in lw x lh: the largest of its shape the area holds, centred, as
 * the family's runners place theirs (C:\agent\RUNNER_MENUS.md: scale = min(w/640, h/448)). */
static SDL_Rect panel_fit(int lw, int lh, int pw, int ph)
{
    int dw = lw, dh = (int)((int64_t)lw * ph / pw);
    if (dh > lh) { dh = lh; dw = (int)((int64_t)lh * pw / ph); }
    SDL_Rect dst = {(lw - dw) / 2, (lh - dh) / 2, dw, dh};
    return dst;
}

/* Local change: where the state panel (pw x ph) goes, in the renderer's logical units (its output pixels when no logical
 * size is set). */
static SDL_Rect states_panel_rect(SDL_Renderer *renderer, int pw, int ph)
{
    int logical_w=0,logical_h=0;
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer,&logical_w,&logical_h);
    if(logical_w<=0 || logical_h<=0) {
        logical_w=display_logical_width();logical_h=display_logical_height();
    }
    return panel_fit(logical_w, logical_h, pw, ph);
}

/* Local change: a mouse event over the state panel, in the panel's pixels. With a logical size SDL gives motion and
 * clicks in logical units already; without one, window points are turned into output pixels. A wheel turn is
 * placed where the pointer last moved. Returns genesis_local_states_mouse's answer (1: loaded or restored). */
static int states_mouse(SDL_Renderer *renderer, const SDL_Event *ev, int pw, int ph)
{
    static int last_x = -1, last_y = -1;
    int x, y, what;
#if GENESIS_SDL3
    SDL_Event render_event;
    ev = genesis_sdl3_render_pointer_event(renderer, ev, &render_event);
#endif
    switch (ev->type) {
    case SDL_MOUSEMOTION: x = ev->motion.x; y = ev->motion.y; what = LS_MOUSE_MOVE; break;
    case SDL_MOUSEBUTTONDOWN:
        x = ev->button.x; y = ev->button.y;
        if (ev->button.button == SDL_BUTTON_LEFT) what = LS_MOUSE_CLICK;
        else if (ev->button.button == SDL_BUTTON_RIGHT) what = LS_MOUSE_BACK;
        else return 0;
        break;
    case SDL_MOUSEWHEEL:
        if (ev->wheel.y == 0) return 0;
        x = last_x; y = last_y;
        what = ev->wheel.y > 0 ? LS_MOUSE_WHEEL_UP : LS_MOUSE_WHEEL_DOWN;
        break;
    default: return 0;
    }
    if (ev->type != SDL_MOUSEWHEEL) {
        int logical_w=0,logical_h=0;
        GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer,&logical_w,&logical_h);
        if (logical_w<=0 || logical_h<=0) {   /* (window points to output pixels: high DPI) */
            int ww=0,wh=0,ow=0,oh=0;
            SDL_GetWindowSize(SDL_RenderGetWindow(renderer),&ww,&wh);
            SDL_GetRendererOutputSize(renderer,&ow,&oh);
            if (ww>0 && wh>0) { x = (int)((int64_t)x * ow / ww); y = (int)((int64_t)y * oh / wh); }
        }
        last_x = x; last_y = y;
    }
    const SDL_Rect dst = states_panel_rect(renderer, pw, ph);
    if (dst.w < 1 || dst.h < 1) return 0;
    const int px = x < dst.x ? -1 : (int)((int64_t)(x - dst.x) * pw / dst.w);
    const int py = y < dst.y ? -1 : (int)((int64_t)(y - dst.y) * ph / dst.h);
    return genesis_local_states_mouse(what, px, py);
}

static void local_states_modal(SDL_Renderer *renderer, SDL_Texture *game,
                               int *running, int turbo)
{
    cancel_load_hold();
    SDL_Texture *panel = GENESIS_SDL_CREATE_TEXTURE(renderer, SDL_PIXELFORMAT_ARGB8888,
                                           SDL_TEXTUREACCESS_STREAMING, 640, 448);
    if (!panel) { genesis_local_states_cancel(); return; }
    SDL_SetTextureBlendMode(panel, SDL_BLENDMODE_BLEND);
    audio_set_playback_enabled(0);
    uint32_t prev_pad = gamepad_overlay_mask();
    uint32_t repeat_dir = 0, repeat_at = 0;
    while (*running && genesis_local_states_is_open()) {
        SDL_Event ev;
        if (window_wait_event_timeout(&ev, 16)) {
            do {
                load_hold_event(&ev, SDL_RenderGetWindow(renderer));
                if (ev.type == SDL_QUIT) { *running = 0; break; }
                if (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEWHEEL) {   /* Local change */
                    const int mode_before = genesis_local_states_is_open();
                    if (states_mouse(renderer, &ev, 640, 448) && mode_before == 1) audio_discard_playback();
                    continue;
                }
                if (ev.type != SDL_KEYDOWN) continue;
                int mode = genesis_local_states_is_open();
                SDL_Keycode key = GENESIS_SDL_KEY_SYM(ev.key);
                if (!ev.key.repeat && (key == SDLK_ESCAPE || key == SDLK_F7 || key == SDLK_F8))
                    genesis_local_states_cancel();
                else if (key == SDLK_LEFT) genesis_local_states_move(-1);
                else if (key == SDLK_RIGHT) genesis_local_states_move(1);
                else if (mode == 2 && key == SDLK_UP) genesis_local_states_move(-3);
                else if (mode == 2 && key == SDLK_DOWN) genesis_local_states_move(3);
                else if (!ev.key.repeat && (key == SDLK_RETURN || key == SDLK_SPACE)) {
                    if (genesis_local_states_accept() && mode == 1) {
                        audio_discard_playback();
                    }
                } else if (!ev.key.repeat && mode == 2 && key == SDLK_s)
                    genesis_local_states_save();
            } while (*running && window_poll_event(&ev));
        }
        if (!*running || !genesis_local_states_is_open()) break;
        uint32_t pad = gamepad_overlay_mask();
        uint32_t press = pad & ~prev_pad;
        prev_pad = pad;
        int mode = genesis_local_states_is_open();
        if (press & GP_OVERLAY_B) genesis_local_states_cancel();
        else if (press & GP_OVERLAY_A) {
            if (genesis_local_states_accept() && mode == 1) {
                audio_discard_playback();
            }
        } else if (mode == 2 && (press & GP_OVERLAY_X)) genesis_local_states_save();
        else if (press & GP_OVERLAY_LEFT) genesis_local_states_move(-1);
        else if (press & GP_OVERLAY_RIGHT) genesis_local_states_move(1);
        else if (mode == 2 && (press & GP_OVERLAY_UP)) genesis_local_states_move(-3);
        else if (mode == 2 && (press & GP_OVERLAY_DOWN)) genesis_local_states_move(3);
        {
            uint32_t dir = pad & (GP_OVERLAY_LEFT | GP_OVERLAY_RIGHT |
                                  GP_OVERLAY_UP | GP_OVERLAY_DOWN);
            uint32_t now = SDL_GetTicks();
            if (dir != repeat_dir) {
                repeat_dir = dir;
                repeat_at = now + 350;
            } else if (dir && (int32_t)(now - repeat_at) >= 0) {
                if (dir & GP_OVERLAY_LEFT) genesis_local_states_move(-1);
                else if (dir & GP_OVERLAY_RIGHT) genesis_local_states_move(1);
                else if (mode == 2 && (dir & GP_OVERLAY_UP)) genesis_local_states_move(-3);
                else if (mode == 2 && (dir & GP_OVERLAY_DOWN)) genesis_local_states_move(3);
                repeat_at = now + 90;
            }
        }
        const uint32_t *pixels;
        int pw, ph;
        if (!genesis_local_states_overlay(&pixels, &pw, &ph)) break;
        SDL_UpdateTexture(panel, NULL, pixels, pw * (int)sizeof(uint32_t));
        SDL_Rect src = {0, 0, s_screen_width, s_screen_height};
        SDL_Rect dst = states_panel_rect(renderer, pw, ph);   /* Local change: shared with the mouse */
        SDL_RenderClear(renderer);
        GENESIS_SDL_RENDER_COPY(renderer, game, &src, NULL);
        GENESIS_SDL_RENDER_COPY(renderer, panel, NULL, &dst);
        SDL_RenderPresent(renderer);
    }
    SDL_DestroyTexture(panel);
    (void)gamepad_consume_quicksave();
    (void)gamepad_consume_quickload();
    /* Do not forward a held accept/cancel button into the resumed guest. */
    while (*running) {
        /* The cooperative wait below updates input without entering a
         * native move/resize loop on the scheduler stack. */
        const GENESIS_SDL_KEY_STATE *keys = SDL_GetKeyboardState(NULL);
        int key_held = keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_SPACE] ||
                       keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_F7] ||
                       keys[SDL_SCANCODE_F8];
        int pad_held = gamepad_overlay_mask() &
            (GP_OVERLAY_A | GP_OVERLAY_B | GP_OVERLAY_BACK | GP_OVERLAY_RB | GP_OVERLAY_R3);
        if (!key_held && !pad_held) break;
        SDL_Event ev;
        if (window_wait_event_timeout(&ev, 16)) {
            load_hold_event(&ev, SDL_RenderGetWindow(renderer));
            if (ev.type == SDL_QUIT) *running = 0;
        }
    }
    audio_set_playback_enabled(!turbo && !cmd_server_is_paused());
}

/* ---- Local change: in-game ESC menu (runner/pause_menu.c) ----------------
 * The host side of the menu: settings get/set, actions and the modal loop.
 * Built in every configuration; RECOMP_LAUNCHER builds keep recomp-ui's own
 * runtime menu on ESC and do not reach this. */
static SDL_Window   *s_pm_window;
static SDL_Renderer *s_pm_renderer;
static SDL_Texture  *s_pm_texture;
static const char   *s_pm_rom_path;
static int s_pm_color_correction;   /* stub: value only */
static const int s_pm_res_scales[] = {1, 2, 4, 8, 16, 32, 64};
static int s_pm_player;   /* Controls section: player being edited (0/1) */

/* Short, font-safe names for controller inputs (A-Z, digits, few symbols). */
static const char *pm_pad_button_name(int b)
{
    /* Local change: the names every port's menu and PortBox use (ui/schema.js PAD_BUTTONS), by position. */
    static const char *const n[] = {"A", "B", "X", "Y", "BACK", "GUIDE", "START",
        "L3", "R3", "LB", "RB", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT",
        "MISC", "PADDLE 1", "PADDLE 2", "PADDLE 3", "PADDLE 4", "TOUCHPAD"};
    return (b >= 0 && b < (int)(sizeof n / sizeof n[0])) ? n[b] : "PAD?";
}

static void pm_pad_bind_name(const GamepadBind *g, char *out, size_t cap)
{
    static const char *const sticks[4][2] = {{"LS LEFT", "LS RIGHT"}, {"LS UP", "LS DOWN"},
        {"RS LEFT", "RS RIGHT"}, {"RS UP", "RS DOWN"}};   /* as PortBox names them */
    if (g->kind == GP_BIND_BUTTON) snprintf(out, cap, "%s", pm_pad_button_name(g->code));
    else if (g->kind == GP_BIND_AXIS && g->code >= 0 && g->code < 4)
        snprintf(out, cap, "%s", sticks[g->code][g->axis_dir > 0]);
    else if (g->kind == GP_BIND_AXIS && (g->code == 4 || g->code == 5)) snprintf(out, cap, "%s", g->code == 4 ? "LT" : "RT");
    else snprintf(out, cap, "-");
}

/* Local change: the SAVE STATE / LOAD STATE rows (Controls). Their keyboard
 * key is global; the controller side is upstream's player 1 controller state
 * shortcut (g_input_map.shortcuts), "original" being LB / RB. */
/* The hotkey rows (Controls): a keyboard key for every player and a player 1
 * controller button each. `shortcut`: the button belongs to upstream's
 * controller state shortcuts and needs that switch on. `orig`: what an
 * "original" button is (3-button pads; a 6-button pad uses Back as Mode). */
typedef struct { int *key, *button; int shortcut; const char *orig; } PmHotkey;
static const PauseMenuId s_pm_hotkeys[] = {
    PM_HOTKEY_MENU, PM_HOTKEY_SAVE, PM_HOTKEY_LOAD, PM_HOTKEY_STATES,
    PM_HOTKEY_REWIND, PM_HOTKEY_FULLSCREEN, PM_HOTKEY_FF };
#define PM_HOTKEY_COUNT ((int)(sizeof s_pm_hotkeys / sizeof s_pm_hotkeys[0]))

static int pm_hotkey(int id, PmHotkey *h)
{
    InputShortcuts *s = &g_input_map.shortcuts;
    switch (id) {
    case PM_HOTKEY_MENU:   *h = (PmHotkey){ &s->menu_key, &s->menu_button, 0, "-" }; return 1;
    case PM_HOTKEY_SAVE:   *h = (PmHotkey){ &s->save_key, &s->save_button, 1, "LB" }; return 1;
    case PM_HOTKEY_LOAD:   *h = (PmHotkey){ &s->load_key, &s->load_button, 1, "RB" }; return 1;
    case PM_HOTKEY_STATES: *h = (PmHotkey){ &s->states_key, &s->states_button, 1, "BACK+RB" }; return 1;
    case PM_HOTKEY_REWIND: *h = (PmHotkey){ &s->rewind_key, &s->rewind_button, 1, "BACK+R3" }; return 1;
    case PM_HOTKEY_FULLSCREEN: *h = (PmHotkey){ &s->fs_key, &s->fs_button, 0, "-" }; return 1;
    case PM_HOTKEY_FF:     *h = (PmHotkey){ &s->ff_key, &s->ff_button, 0, "BACK" }; return 1;
    default: return 0;
    }
}

static int pm_is_hotkey(int id) { PmHotkey h; return pm_hotkey(id, &h); }
static int *pm_hotkey_key(PauseMenuId id) { PmHotkey h; pm_hotkey(id, &h); return h.key; }
static int *pm_hotkey_button(PauseMenuId id) { PmHotkey h; pm_hotkey(id, &h); return h.button; }

/* The menu must stay reachable from the keyboard: a cleared OPEN MENU key
 * goes back to Esc (which no other row can take: it cancels binding). */
static void pm_hotkey_keep_menu_key(void)
{
    if (g_input_map.shortcuts.menu_key <= 0) g_input_map.shortcuts.menu_key = SDL_SCANCODE_ESCAPE;
}

/* Take a key off every hotkey row (except `keep`). */
static void pm_hotkeys_drop_key(int scancode, PauseMenuId keep)
{
    for (int i = 0; i < PM_HOTKEY_COUNT; ++i)
        if (s_pm_hotkeys[i] != keep && *pm_hotkey_key(s_pm_hotkeys[i]) == scancode)
            *pm_hotkey_key(s_pm_hotkeys[i]) = 0;
    pm_hotkey_keep_menu_key();
}

/* Take a controller button off every hotkey row (except `keep`). */
static void pm_hotkeys_drop_button(int button, PauseMenuId keep)
{
    for (int i = 0; i < PM_HOTKEY_COUNT; ++i)
        if (s_pm_hotkeys[i] != keep && *pm_hotkey_button(s_pm_hotkeys[i]) == button)
            *pm_hotkey_button(s_pm_hotkeys[i]) = INPUT_SHORTCUT_NONE;
}

static void pm_hotkey_label(PauseMenuId id, char *out, int cap)
{
    PmHotkey h; pm_hotkey(id, &h);
    int sc = *h.key, code = *h.button;
    const char *kn = sc ? SDL_GetScancodeName((SDL_Scancode)sc) : "";
    const char *pad = "-";
    if (g_input_map.shortcuts.enabled || !h.shortcut) {
        if (code == INPUT_SHORTCUT_ORIGINAL)
            pad = g_input_map.p[0].pad_type == PAD_6BUTTON ? "-" : h.orig;
        else if (code >= 0)
            pad = pm_pad_button_name(code);
    }
    snprintf(out, (size_t)cap, "%s / %s", (kn && kn[0]) ? kn : "-", pad);
}

/* A key on a hotkey row leaves every player's buttons and the other hotkey
 * rows, so one press never both saves and moves the game. */
static void pm_bind_hotkey_key(PauseMenuId id, int scancode)
{
    for (int p = 0; p < INPUT_MAX_PLAYERS; ++p)
        for (int i = 0; i < GB_COUNT; ++i)
            if (g_input_map.p[p].key[i] == scancode) g_input_map.p[p].key[i] = 0;
    *pm_hotkey_key(id) = scancode;
    pm_hotkeys_drop_key(scancode, id);
}

/* A controller button on a hotkey row becomes player 1's, taken off player
 * 1's buttons and the other hotkey rows. */
static void pm_bind_hotkey_pad(PauseMenuId id, int button)
{
    PlayerInput *p1 = &g_input_map.p[0];
    for (int i = 0; i < GB_COUNT; ++i)
        if (p1->pad[i].kind == GP_BIND_BUTTON && p1->pad[i].code == button)
            memset(&p1->pad[i], 0, sizeof p1->pad[i]);
    pm_hotkeys_drop_button(button, id);
    *pm_hotkey_button(id) = button;
    PmHotkey h; pm_hotkey(id, &h);
    if (h.shortcut) g_input_map.shortcuts.enabled = 1;
}

void pause_menu_host_bind_label(PauseMenuId id, char *out, int cap)
{
    if (pm_is_hotkey(id)) { pm_hotkey_label(id, out, cap); return; }
    int b = (int)id - PM_BIND_FIRST;
    if (b < 0 || b >= GB_COUNT) { snprintf(out, (size_t)cap, "?"); return; }
    const PlayerInput *pi = &g_input_map.p[s_pm_player];
    char key[32], pad[24];
    const char *kn = pi->key[b] ? SDL_GetScancodeName((SDL_Scancode)pi->key[b]) : "";
    snprintf(key, sizeof key, "%s", (kn && kn[0]) ? kn : "-");
    pm_pad_bind_name(&pi->pad[b], pad, sizeof pad);
    snprintf(out, (size_t)cap, "%s / %s", key, pad);
}

/* Bind a key (scancode) or a pad input to button b of the edited player. The
 * same input is taken off that player's other buttons so one press never
 * drives two Genesis buttons. */
static void pm_bind_key(int b, int scancode)
{
    PlayerInput *pi = &g_input_map.p[s_pm_player];
    for (int i = 0; i < GB_COUNT; ++i) if (pi->key[i] == scancode) pi->key[i] = 0;
    pi->key[b] = scancode;
    /* Local change: and off the hotkey rows (Controls). */
    pm_hotkeys_drop_key(scancode, PM_ID_COUNT);
}

static void pm_bind_pad(int b, GamepadBind g)
{
    PlayerInput *pi = &g_input_map.p[s_pm_player];
    for (int i = 0; i < GB_COUNT; ++i)
        if (pi->pad[i].kind == g.kind && pi->pad[i].code == g.code &&
            pi->pad[i].axis_dir == g.axis_dir)
            memset(&pi->pad[i], 0, sizeof pi->pad[i]);
    pi->pad[b] = g;
    /* Local change: a player 1 button stops being a state shortcut. */
    if (s_pm_player == 0 && g.kind == GP_BIND_BUTTON) {
        InputShortcuts *s = &g_input_map.shortcuts;
        if (s->save_button == g.code) s->save_button = INPUT_SHORTCUT_NONE;
        if (s->load_button == g.code) s->load_button = INPUT_SHORTCUT_NONE;
        (void)s;
        pm_hotkeys_drop_button(g.code, PM_ID_COUNT);
    }
}

static int pm_netplay(void)
{
#if GENESIS_HAS_RECOMP_NET
    return genesis_netplay_active();
#else
    return 0;
#endif
}

static int pm_states_ok(void)
{
    /* Local change: as the save/load keys, buttons and the browser decide. A build without a fixed-size state
     * (state_size 0) still saves an execution image (save_state_file), so its STATE SLOT, SAVE STATE and LOAD
     * STATE rows were greyed out while the keys worked, leaving the slot stuck at 1. */
    if (pm_netplay()) return 0;
    return !g_game_spec.state_unavailable_reason || !g_game_spec.state_unavailable_reason();
}

static void pm_apply_audio(void)
{
    audio_set_master_volume(g_app_config.audio_enabled ? g_app_config.volume : 0);
}

static void pm_apply_window_size(void)
{
    if (!s_pm_window || (SDL_GetWindowFlags(s_pm_window) & SDL_WINDOW_FULLSCREEN)) return;
    int sc = g_app_config.window_scale < 1 ? 1 : g_app_config.window_scale > 8 ? 8 : g_app_config.window_scale;
    int w = 320 * sc, h = 224 * sc;
    if (game_video_viewport_enabled(g_game_spec.video)) w = (h * 16 + 4) / 9;
    else if (ws_armed()) { w = ws_canvas_w() * sc; h = w * WS_ASPECT_H / WS_ASPECT_W; }
    SDL_SetWindowSize(s_pm_window, w, h);
}

/* Local change: rapid-fire rows (PM_RAPID_FIRST + 0..5 = A, B, C, X, Y, Z). */
static int pm_rapid_button(PauseMenuId id)
{
    static const GenesisButton b[6] = {GB_A, GB_B, GB_C, GB_X, GB_Y, GB_Z};
    return (id >= PM_RAPID_FIRST && id <= PM_RAPID_LAST) ? (int)b[id - PM_RAPID_FIRST] : -1;
}

/* Cheat rows: one id per entry of the cheat files (runner/cheats.c). */
static int pm_cheat_index(PauseMenuId id)
{
    int i = (int)id - PM_CHEAT_FIRST;
    return (id >= PM_CHEAT_FIRST && id <= PM_CHEAT_LAST && i < genesis_cheats_count()) ? i : -1;
}

int pause_menu_host_available(PauseMenuId id)
{
    if (id >= PM_CHEAT_FIRST && id <= PM_CHEAT_LAST) {
        int i = pm_cheat_index(id);
        return i >= 0 && genesis_cheats_valid(i) && !pm_netplay();
    }
    switch (id) {
    case PM_VIEW_MODE: case PM_RESOLUTION_SCALE: return !pm_netplay();
    case PM_SAVE_STATE: case PM_LOAD_STATE: case PM_STATES_MENU: case PM_STATE_SLOT:
        return pm_states_ok();
    case PM_REWIND: return !pm_netplay() && g_app_config.rewind_enabled;
    case PM_RESET:  return !pm_netplay() && s_cold_len != 0;
    case PM_CHEATS_ENABLED: case PM_CHEAT_RELOAD: return !pm_netplay();
    case PM_CTRL_DEVICE: case PM_CTRL_PAD_TYPE: case PM_CTRL_RESET:
        return !pm_netplay();   /* pad type is session config online */
    case PM_HOTKEY_SAVE: case PM_HOTKEY_LOAD: case PM_HOTKEY_STATES: case PM_HOTKEY_REWIND:
        return !pm_netplay();   /* Local change: disabled online anyway */
    default: return 1;
    }
}

int pause_menu_host_get(PauseMenuId id)
{
    if (id >= PM_CHEAT_FIRST && id <= PM_CHEAT_LAST) {
        int i = pm_cheat_index(id);
        return i >= 0 && genesis_cheats_enabled(i);
    }
    if (pm_rapid_button(id) >= 0) return g_input_map.p[s_pm_player].rapid[pm_rapid_button(id)];
    switch (id) {
    case PM_FULLSCREEN: {
        Uint32 f = s_pm_window ? GENESIS_SDL_GET_WINDOW_FLAGS(s_pm_window) : 0;
        if ((f & GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP) == GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP) return 1;
        return (f & SDL_WINDOW_FULLSCREEN) ? 2 : 0;
    }
    case PM_WINDOW_SCALE:   return g_app_config.window_scale;
    case PM_VIEW_MODE:
        if (game_video_has_viewport(g_game_spec.video)) {
            if (!game_video_viewport_enabled(g_game_spec.video)) return 0;
            return g_app_config.custom_aspect == 0 ? 2 : 1;
        }
        return s_ws_user_on ? 1 : 0;
    case PM_EDGE_HUD:       return g_app_config.edge_hud;
    case PM_MENU_DIM:       return g_app_config.menu_dim;
    case PM_MENU_OPACITY:   return g_app_config.menu_opacity;
    case PM_MOUSE_HIDE:     return g_app_config.mouse_hide;   /* Local change */
    case PM_INTEGER_SCALE:  return g_app_config.integer_scale;
    case PM_LINEAR_FILTER:  return g_app_config.linear_filter;
    case PM_FRAME_PACING:   return g_app_config.pacing;   /* Local change */
    case PM_PERF_OVERLAY:   return g_app_config.perf_overlay;
    case PM_PERF_POSITION:  return g_app_config.perf_overlay_position;
    case PM_RESOLUTION_SCALE:
        for (int n = 0; n < 7; ++n) if (s_pm_res_scales[n] == g_app_config.internal_scale) return n;
        return 0;
    case PM_COLOR_CORRECTION: return s_pm_color_correction;
    case PM_AUDIO_ENABLED:  return g_app_config.audio_enabled;
    case PM_VOLUME:         return g_app_config.volume;
    case PM_STATE_SLOT:     return g_app_config.state_slot;
    case PM_PAUSE_IN_MENU:  return g_app_config.pause_in_menu;
    case PM_CHEATS_ENABLED: return g_app_config.cheats_enabled;
    case PM_CTRL_PLAYER:    return s_pm_player;
    case PM_CTRL_DEVICE:    return g_input_map.p[s_pm_player].device;
    case PM_CTRL_PAD_TYPE:  return g_input_map.p[s_pm_player].pad_type == PAD_6BUTTON;
    case PM_CTRL_DEADZONE:  return g_input_map.p[s_pm_player].deadzone_pct;
    default:                return 0;
    }
}

int pause_menu_host_set(PauseMenuId id, int v)
{
    if (id >= PM_CHEAT_FIRST && id <= PM_CHEAT_LAST) {
        int i = pm_cheat_index(id);
        if (i < 0 || !genesis_cheats_valid(i) || pm_netplay()) return 0;
        genesis_cheats_set_enabled(i, v != 0);   /* applied from the next frame */
        return 1;
    }
    if (pm_rapid_button(id) >= 0) {
        g_input_map.p[s_pm_player].rapid[pm_rapid_button(id)] = v != 0;
        return 1;
    }
    switch (id) {
    case PM_FULLSCREEN:
        if (v < 0 || v > 2 || !s_pm_window) return 0;
        if (v) g_app_config.fullscreen = v;   /* F11 toggles back to this mode */
        GENESIS_SDL_SET_WINDOW_FULLSCREEN(s_pm_window, v == 2 ? SDL_WINDOW_FULLSCREEN
                                           : v == 1 ? GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
        if (!v) { g_app_config.fullscreen = 0; pm_apply_window_size(); }
        update_render_logical_size(s_pm_renderer);
        return 1;
    case PM_WINDOW_SCALE:
        if (v < 1 || v > 8) return 0;
        g_app_config.window_scale = v; pm_apply_window_size(); return 1;
    case PM_VIEW_MODE:
        if (pm_netplay() || v < 0 || v > 2) return 0;
        if (game_video_has_viewport(g_game_spec.video)) {
            g_app_config.custom_widescreen = v != 0;
            if (v) g_app_config.custom_aspect = v == 2 ? 0 : 1;   /* adaptive : 16:9 */
            app_config_apply_video(g_game_spec.video);
            s_ws_user_on = 0;
        } else {
            if (v == 2) return 0;   /* legacy VDP widescreen has no adaptive mode */
            s_ws_user_on = v;
            g_app_config.widescreen = v;
        }
        update_render_logical_size(s_pm_renderer);
        pm_apply_window_size();
        return 1;
    case PM_EDGE_HUD:      g_app_config.edge_hud = v != 0; return 1;          /* stub */
    case PM_MENU_DIM:      g_app_config.menu_dim = v; return 1;
    case PM_MENU_OPACITY:  g_app_config.menu_opacity = v; return 1;
    case PM_MOUSE_HIDE:    g_app_config.mouse_hide = v < 1 ? 1 : v > 10 ? 10 : v; return 1;
    case PM_INTEGER_SCALE:
        g_app_config.integer_scale = v != 0;
        if (s_pm_renderer) GENESIS_SDL_RENDER_SET_INTEGER_SCALE(s_pm_renderer, v ? SDL_TRUE : SDL_FALSE);
        return 1;
    case PM_LINEAR_FILTER: {
        SDL_ScaleMode mode = v ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
        g_app_config.linear_filter = v != 0;
        if (s_pm_texture && GENESIS_SDL_RC(SDL_SetTextureScaleMode(s_pm_texture, mode)) == 0)
            s_frame_texture_filtered = mode != SDL_ScaleModeNearest;
        return 1;
    }
    case PM_RESOLUTION_SCALE:
        if (pm_netplay() || v < 0 || v > 6) return 0;
        g_app_config.internal_scale = s_pm_res_scales[v]; return 1;   /* next launch */
    case PM_COLOR_CORRECTION: s_pm_color_correction = v != 0; return 1;   /* stub */
    /* Local change: the frame loop reads these every frame (pacing_update). */
    case PM_FRAME_PACING:  if (v < 0 || v > 2) return 0; g_app_config.pacing = v; return 1;
    case PM_PERF_OVERLAY:  g_app_config.perf_overlay = v != 0; return 1;
    case PM_PERF_POSITION: g_app_config.perf_overlay_position = v & 3; return 1;
    case PM_AUDIO_ENABLED: g_app_config.audio_enabled = v != 0; pm_apply_audio(); return 1;
    case PM_VOLUME:        g_app_config.volume = v; pm_apply_audio(); return 1;
    case PM_STATE_SLOT:    if (v < 1 || v > 9) return 0; g_app_config.state_slot = v; return 1;
    case PM_PAUSE_IN_MENU: g_app_config.pause_in_menu = v != 0; return 1;    /* stub */
    case PM_CHEATS_ENABLED: g_app_config.cheats_enabled = v != 0; return 1;
    case PM_CTRL_PLAYER:   if (v < 0 || v > 1) return 0; s_pm_player = v; return 1;
    case PM_CTRL_DEVICE:
        if (pm_netplay() || v < INPUT_DEV_NONE || v > INPUT_DEV_BOTH) return 0;
        g_input_map.p[s_pm_player].device = v; return 1;
    case PM_CTRL_PAD_TYPE:
        if (pm_netplay()) return 0;
        g_input_map.p[s_pm_player].pad_type = v ? PAD_6BUTTON : PAD_3BUTTON; return 1;
    case PM_CTRL_DEADZONE:
        if (v < 0 || v > 90) return 0;
        g_input_map.p[s_pm_player].deadzone_pct = v; return 1;
    default: return 0;
    }
}

int pause_menu_host_action(PauseMenuId id)
{
    char path[48];
    switch (id) {
    case PM_SAVE_STATE:
        if (!pm_states_ok()) return 0;
        snprintf(path, sizeof path, "native_save_%d.bin", g_app_config.state_slot);
        if (!runner_save_state_file(path)) return 0;
        genesis_local_states_slot_saved(g_app_config.state_slot);
        return 2;
    case PM_LOAD_STATE:
        if (!pm_states_ok()) return 0;
        snprintf(path, sizeof path, "native_save_%d.bin", g_app_config.state_slot);
        return runner_load_state_file(path) ? 2 : 0;
    case PM_RESET:
        if (pm_netplay() || !genesis_session_reset(s_pm_rom_path)) return 0;
        genesis_local_states_clear();   /* pre-reset rewind history is stale */
        return 2;
    case PM_CHEAT_RELOAD:
        if (pm_netplay()) return 0;
        genesis_cheats_reload();
        return genesis_cheats_path()[0] != 0;
    case PM_CTRL_RESET: {   /* this player's defaults, others untouched */
        if (pm_netplay()) return 0;
        InputMap saved = g_input_map;
        input_map_init_defaults();
        PlayerInput def = g_input_map.p[s_pm_player];
        g_input_map = saved;
        g_input_map.p[s_pm_player] = def;
        return 1;
    }
    case PM_RETURN_TO_LAUNCHER:   /* stub: no in-process launcher in this build */
    default:
        return 0;
    }
}

void pause_menu_host_save(void)
{
    if (!app_config_save(exe_relative("settings.ini")))
        fprintf(stderr, "[NOTE] Could not save runtime settings.ini\n");
    if (!genesis_cheats_save())
        fprintf(stderr, "[cheats] could not write the on/off switches to %s\n", genesis_cheats_path());
}

/* Local change: where the ESC menu's panel (pw x ph) goes, in the renderer's logical units: as the state panel
 * (panel_fit). The drawing and the mouse both use it. */
static SDL_Rect menu_panel_rect(SDL_Renderer *renderer, int pw, int ph)
{
    int lw = 0, lh = 0;
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer, &lw, &lh);
    if (lw <= 0 || lh <= 0) { lw = s_screen_width; lh = s_screen_height; }
    return panel_fit(lw, lh, pw, ph);
}

/* Local change: a mouse event over the ESC menu, handed to pause_menu_mouse in the panel's pixels (as states_mouse
 * does for the state browser). A wheel turn is placed where the pointer last moved. */
static void menu_mouse(SDL_Renderer *renderer, const SDL_Event *ev)
{
    static int last_x = -1, last_y = -1;
    int x, y;
    PauseMenuMouse what;
#if GENESIS_SDL3
    SDL_Event render_event;
    ev = genesis_sdl3_render_pointer_event(renderer, ev, &render_event);
#endif
    switch (ev->type) {
    case SDL_MOUSEMOTION: x = ev->motion.x; y = ev->motion.y; what = PM_MOUSE_MOVE; break;
    case SDL_MOUSEBUTTONDOWN:
        x = ev->button.x; y = ev->button.y;
        if (ev->button.button == SDL_BUTTON_LEFT) what = PM_MOUSE_CLICK;
        else if (ev->button.button == SDL_BUTTON_RIGHT) what = PM_MOUSE_BACK;
        else return;
        break;
    case SDL_MOUSEWHEEL:
        if (ev->wheel.y == 0) return;
        x = last_x; y = last_y;
        what = ev->wheel.y > 0 ? PM_MOUSE_WHEEL_UP : PM_MOUSE_WHEEL_DOWN;
        break;
    default: return;
    }
    if (ev->type != SDL_MOUSEWHEEL) {
        int logical_w = 0, logical_h = 0;
        GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer, &logical_w, &logical_h);
        if (logical_w <= 0 || logical_h <= 0) {   /* (window points to output pixels: high DPI) */
            int ww = 0, wh = 0, ow = 0, oh = 0;
            SDL_GetWindowSize(SDL_RenderGetWindow(renderer), &ww, &wh);
            SDL_GetRendererOutputSize(renderer, &ow, &oh);
            if (ww > 0 && wh > 0) { x = (int)((int64_t)x * ow / ww); y = (int)((int64_t)y * oh / wh); }
        }
        last_x = x; last_y = y;
    }
    const SDL_Rect dst = menu_panel_rect(renderer, 640, 448);
    if (dst.w < 1 || dst.h < 1) return;
    const int px = x < dst.x ? -1 : (int)((int64_t)(x - dst.x) * 640 / dst.w);
    const int py = y < dst.y ? -1 : (int)((int64_t)(y - dst.y) * 448 / dst.h);
    pause_menu_mouse(what, px, py);
}

/* Runs the ESC menu over the frozen game. Returns what to do next. */
static PauseMenuResult pause_menu_modal(SDL_Renderer *renderer, SDL_Texture *game,
                                        int *running, int turbo)
{
    SDL_Texture *panel = GENESIS_SDL_CREATE_TEXTURE(renderer, SDL_PIXELFORMAT_ARGB8888,
                                           SDL_TEXTUREACCESS_STREAMING, 640, 448);
    if (!panel) return PM_RESULT_RESUME;
    s_pm_texture = game;
    SDL_SetTextureBlendMode(panel, SDL_BLENDMODE_BLEND);
    pause_menu_open(g_game_spec.display_name);
    audio_set_playback_enabled(0);
    uint32_t prev_pad = gamepad_overlay_mask();
    uint32_t repeat_dir = 0, repeat_at = 0, capture_ended = 0;
    while (*running && pause_menu_is_open()) {
        SDL_Event ev;
        if (SDL_WaitEventTimeout(&ev, 16)) {
            do {
                gamepad_handle_event(&ev);
                cursor_autohide_update(s_pm_window, &ev);
                if (ev.type == SDL_QUIT) { *running = 0; break; }
                if (pm_is_hotkey(pause_menu_capture_id())) {   /* Local change: hotkeys */
                    PauseMenuId hk = (PauseMenuId)pause_menu_capture_id();
                    if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                        SDL_Scancode sc = GENESIS_SDL_KEY_SCANCODE(ev.key);
                        if (sc == SDL_SCANCODE_ESCAPE) pause_menu_capture_end(PM_CAPTURE_CANCELLED);
                        else if (sc == SDL_SCANCODE_DELETE) {
                            *pm_hotkey_key(hk) = 0;
                            pm_hotkey_keep_menu_key();
                            *pm_hotkey_button(hk) = INPUT_SHORTCUT_NONE;
                            pause_menu_capture_end(PM_CAPTURE_CLEARED);
                        } else { pm_bind_hotkey_key(hk, (int)sc); pause_menu_capture_end(PM_CAPTURE_BOUND); }
                    } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                        pm_bind_hotkey_pad(hk, ev.GENESIS_SDL_CBUTTON.button);
                        pause_menu_capture_end(PM_CAPTURE_BOUND);
                    }   /* sticks and triggers can't be hotkeys */
                    if (pause_menu_capture_id() < 0) {
                        prev_pad = gamepad_overlay_mask() | GP_OVERLAY_A | GP_OVERLAY_B;
                        capture_ended = SDL_GetTicks();
                    }
                    continue;
                }
                if (pause_menu_capture_id() >= 0) {   /* binding capture */
                    int b = pause_menu_capture_id() - PM_BIND_FIRST;
                    if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                        SDL_Scancode sc = GENESIS_SDL_KEY_SCANCODE(ev.key);
                        if (sc == SDL_SCANCODE_ESCAPE) pause_menu_capture_end(PM_CAPTURE_CANCELLED);
                        else if (sc == SDL_SCANCODE_DELETE) {
                            g_input_map.p[s_pm_player].key[b] = 0;
                            memset(&g_input_map.p[s_pm_player].pad[b], 0, sizeof(GamepadBind));
                            pause_menu_capture_end(PM_CAPTURE_CLEARED);
                        } else { pm_bind_key(b, (int)sc); pause_menu_capture_end(PM_CAPTURE_BOUND); }
                    } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                        GamepadBind g = {GP_BIND_BUTTON, ev.GENESIS_SDL_CBUTTON.button, 0};
                        pm_bind_pad(b, g); pause_menu_capture_end(PM_CAPTURE_BOUND);
                    } else if (ev.type == SDL_CONTROLLERAXISMOTION &&
                               (ev.GENESIS_SDL_CAXIS.value > 20000 || ev.GENESIS_SDL_CAXIS.value < -20000)) {
                        int trigger = ev.GENESIS_SDL_CAXIS.axis >= SDL_CONTROLLER_AXIS_TRIGGERLEFT;
                        GamepadBind g = {GP_BIND_AXIS, ev.GENESIS_SDL_CAXIS.axis,
                                         (trigger || ev.GENESIS_SDL_CAXIS.value > 0) ? +1 : -1};
                        pm_bind_pad(b, g); pause_menu_capture_end(PM_CAPTURE_BOUND);
                    }
                    if (pause_menu_capture_id() < 0) {   /* done: don't act on the held input */
                        prev_pad = gamepad_overlay_mask() | GP_OVERLAY_A | GP_OVERLAY_B;
                        capture_ended = SDL_GetTicks();
                    }
                    continue;
                }
                if (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEWHEEL) {
                    menu_mouse(renderer, &ev);   /* Local change: the mouse */
                    continue;
                }
                if (ev.type != SDL_KEYDOWN) continue;
                switch (GENESIS_SDL_KEY_SYM(ev.key)) {
                case SDLK_PAGEUP:   pause_menu_input(PM_IN_PREV_SECTION); break;
                case SDLK_PAGEDOWN: pause_menu_input(PM_IN_NEXT_SECTION); break;
                case SDLK_UP:     pause_menu_input(PM_IN_UP); break;
                case SDLK_DOWN:   pause_menu_input(PM_IN_DOWN); break;
                case SDLK_LEFT:   pause_menu_input(PM_IN_LEFT); break;
                case SDLK_RIGHT:  pause_menu_input(PM_IN_RIGHT); break;
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_KP_ENTER:
                    if (!ev.key.repeat) pause_menu_input(PM_IN_ACCEPT);
                    break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE:
                    if (!ev.key.repeat) pause_menu_input(PM_IN_BACK);
                    break;
                default: break;
                }
            } while (*running && pause_menu_is_open() && SDL_PollEvent(&ev));
        }
        if (!*running || !pause_menu_is_open()) break;
        uint32_t pad = gamepad_overlay_mask();
        uint32_t press = pad & ~prev_pad;
        prev_pad = pad;
        /* While capturing, pad presses belong to the binding; just after it,
         * swallow the press that made the binding. */
        if (pause_menu_capture_id() >= 0 || SDL_GetTicks() - capture_ended < 250u) {
            press = 0; repeat_dir = pad;
        }
        if (press & GP_OVERLAY_B) pause_menu_input(PM_IN_BACK);
        else if (press & GP_OVERLAY_A) pause_menu_input(PM_IN_ACCEPT);
        else if (press & GP_OVERLAY_UP) pause_menu_input(PM_IN_UP);
        else if (press & GP_OVERLAY_DOWN) pause_menu_input(PM_IN_DOWN);
        else if (press & GP_OVERLAY_LEFT) pause_menu_input(PM_IN_LEFT);
        else if (press & GP_OVERLAY_RIGHT) pause_menu_input(PM_IN_RIGHT);
        {
            uint32_t dir = pad & (GP_OVERLAY_LEFT | GP_OVERLAY_RIGHT | GP_OVERLAY_UP | GP_OVERLAY_DOWN);
            uint32_t now = SDL_GetTicks();
            if (dir != repeat_dir) { repeat_dir = dir; repeat_at = now + 350; }
            else if (dir && (int32_t)(now - repeat_at) >= 0) {
                pause_menu_input(dir & GP_OVERLAY_UP ? PM_IN_UP : dir & GP_OVERLAY_DOWN ? PM_IN_DOWN
                                 : dir & GP_OVERLAY_LEFT ? PM_IN_LEFT : PM_IN_RIGHT);
                repeat_at = now + 90;
            }
        }
        if (!pause_menu_is_open()) break;
        cursor_autohide_update(s_pm_window, NULL);
        int pw, ph;
        const uint32_t *pixels = pause_menu_render(&pw, &ph);
        SDL_UpdateTexture(panel, NULL, pixels, pw * (int)sizeof(uint32_t));
        SDL_Rect src = {0, 0, s_screen_width, s_screen_height};
        SDL_Rect dst = menu_panel_rect(renderer, pw, ph);   /* Local change: shared with the mouse */
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        GENESIS_SDL_RENDER_COPY(renderer, game, &src, NULL);
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(g_app_config.menu_dim * 255 / 100));
        GENESIS_SDL_RENDER_FILL_RECT(renderer, NULL);
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        GENESIS_SDL_RENDER_COPY(renderer, panel, NULL, &dst);
        SDL_RenderPresent(renderer);
    }
    SDL_DestroyTexture(panel);
    PauseMenuResult result = pause_menu_take_result();
    if (pause_menu_is_open()) { pause_menu_input(PM_IN_BACK); (void)pause_menu_take_result(); }
    if (!*running) result = PM_RESULT_QUIT;
    (void)gamepad_consume_quicksave();
    (void)gamepad_consume_quickload();
    /* Do not forward a held accept/cancel key into the resumed guest. */
    while (*running && result != PM_RESULT_QUIT) {
        SDL_PumpEvents();
        const GENESIS_SDL_KEY_STATE *keys = SDL_GetKeyboardState(NULL);
        int key_held = keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_SPACE] ||
                       keys[SDL_SCANCODE_ESCAPE] || keys[SDL_SCANCODE_BACKSPACE] ||
                       keys[SDL_SCANCODE_KP_ENTER];
        int pad_held = gamepad_overlay_mask() & (GP_OVERLAY_A | GP_OVERLAY_B);
        if (!key_held && !pad_held) break;
        SDL_Event ev;
        if (SDL_WaitEventTimeout(&ev, 16)) {
            gamepad_handle_event(&ev);
            if (ev.type == SDL_QUIT) { *running = 0; result = PM_RESULT_QUIT; }
        }
    }
    audio_set_playback_enabled(!turbo);
    return result;
}

static void replay_view(GenesisReplayView *v,int apply)
{
    if(apply) {
        int changed=g_app_config.custom_widescreen!=v->custom_on || g_app_config.custom_aspect!=v->custom_aspect;
        g_app_config.custom_widescreen=v->custom_on;g_app_config.custom_aspect=v->custom_aspect;
        if(changed)app_config_apply_video(g_game_spec.video);
        s_ws_user_on=v->widescreen;s_ws_user_cells=v->cells;g_pacing_mode=(GluePacingMode)v->pacing;
    } else {
        if(s_video_renderer)SDL_GetRendererOutputSize(s_video_renderer,&v->drawable_w,&v->drawable_h);
        v->custom_on=g_app_config.custom_widescreen;v->custom_aspect=g_app_config.custom_aspect;
        v->widescreen=s_ws_user_on;v->cells=s_ws_user_cells;v->pacing=g_pacing_mode;
    }
}

#if GENESIS_STANDARD_REVIEW
static RecompReviewServer *s_standard_review;
static uint32_t *s_review_frame;
static int s_review_paused,s_review_pending,s_review_ready,s_review_quit;
static SDL_Renderer *s_review_renderer;
static SDL_Texture *s_review_texture;
static SDL_Rect s_review_src;
static const char *s_review_scene="none",*s_review_completion="cold_start";
static int standard_review_online(void) {
#if GENESIS_HAS_RECOMP_NET
    return genesis_netplay_active();
#else
    return 0;
#endif
}
static void standard_review_presented(SDL_Renderer *renderer,SDL_Texture *texture,const SDL_Rect *src) {
    if(!s_standard_review)return;
    s_review_renderer=renderer;s_review_texture=texture;s_review_src=*src;
    if(s_review_pending){s_review_pending=0;s_review_paused=1;s_review_ready=1;s_review_scene=s_review_completion;}
}
static void standard_review_status(void *unused,RecompReviewStatus *s) {
    (void)unused;s->frame=*s_review_frame;s->paused=s_review_paused;
    s->phase=s_review_pending?"preparing":s_review_paused?(s_review_ready?"ready":"paused"):"running";
    s->scene=s_review_scene;s->scripted_input=input_script_active()||s_tcp_input_active;
}
static bool standard_review_prepare(void *unused,const char *key,const char *mode,const char *args,char *error,size_t size) {
    (void)unused;(void)key;(void)mode;
    if(standard_review_online()){snprintf(error,size,"Local preparation is unavailable in netplay");return false;}
    char state[32768];int found=recomp_review_json_string(args,"state",state,sizeof state);
    if(found<0||(found&&!state[0])){snprintf(error,size,"Invalid state path");return false;}
    s_review_ready=0;
    if(found&&!runner_load_state_file(state)){
        s_review_scene="failed";s_review_pending=0;s_review_paused=1;return true;
    }
    s_review_completion=found?"restored":"cold_start";s_review_scene="pending";
    s_review_pending=1;s_review_paused=0;return true;
}
static bool standard_review_pause(void *unused,char *error,size_t size) {
    (void)unused;
    if(standard_review_online()||s_review_pending){snprintf(error,size,"Local pause is unavailable during preparation or netplay");return false;}
    s_review_paused=1;s_review_ready=0;return true;
}
static bool standard_review_resume(void *unused,char *error,size_t size) {
    (void)unused;
    if(standard_review_online()||s_review_pending){snprintf(error,size,"Local resume is unavailable during preparation or netplay");return false;}
    input_script_load(NULL);s_tcp_input_active=0;s_tcp_input_keys=0;cancel_load_hold();
    s_review_paused=0;s_review_ready=0;return true;
}
static bool standard_review_capture(void *unused,const char *path,const char *view,char *error,size_t size) {
    (void)unused;(void)view;
    if(!s_review_renderer||!s_review_texture){snprintf(error,size,"No complete presented picture yet");return false;}
    SDL_Renderer *r=s_review_renderer;int width=0,height=0,lw=0,lh=0;
    SDL_RenderClear(r);GENESIS_SDL_RENDER_COPY(r,s_review_texture,&s_review_src,NULL);draw_load_hold(r);
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(r,&lw,&lh);GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(r,0,0);
    SDL_GetRendererOutputSize(r,&width,&height);
    unsigned char *rgba=NULL;bool ok=false;
    if(width>0&&height>0&&(uint64_t)width*height<=16000000u)rgba=malloc((size_t)width*height*4);
    if(rgba&&GENESIS_SDL_RENDER_READ_PIXELS(r,NULL,SDL_PIXELFORMAT_RGBA32,rgba,width*4)==0)
        ok=recomp_review_write_png_rgba(path,(unsigned)width,(unsigned)height,rgba,(size_t)width*4,error,size);
    else snprintf(error,size,"Presented client readback is unavailable");
    free(rgba);GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(r,lw,lh);SDL_RenderPresent(r);return ok;
}
static void standard_review_quit(void *unused){(void)unused;s_review_quit=1;}
static int standard_review_begin(uint32_t *frame) {
    s_review_frame=frame;RecompReviewConfig c={0};c.engine="segagenesisrecomp";
    c.build_json="{\"purpose\":\"developer\",\"source\":\"" GENESIS_BUILD_ENGINE_GIT "\",\"game\":\"" GENESIS_BUILD_GAME_GIT "\"}";
    c.prepare="in_process";c.restart="relaunch_owner_play";
    c.status=standard_review_status;c.prepare_case=standard_review_prepare;
    c.pause=standard_review_pause;c.resume=standard_review_resume;
    c.capture_png=standard_review_capture;c.request_quit=standard_review_quit;
    char error[1024];s_standard_review=recomp_review_create_from_env(&c,error,sizeof error);
    if(!s_standard_review&&error[0]){fprintf(stderr,"[review] %s\n",error);return 0;}
    if(s_standard_review){s_review_pending=1;s_review_scene="pending";}
    return 1;
}
#endif
/* ---- Local change: frame pacing modes (GRAPHICS > FRAME PACING) ----------
 * Host presentation only; no clock or decision here reaches the simulation.
 * VRR (default) is the runner's original behaviour: the frame pacer's timer
 * at the guest rate with vsync on. TIMER turns vsync off. VSYNC shows each
 * guest frame for a whole number of refreshes when the display is within 2%
 * of a multiple of the guest rate, so the game runs on the display's clock
 * (the audio DRC absorbs up to 0.5%); a refresh farther off paces as VRR.
 * If vsync turns out not to block (driver override, a minimized window) the
 * lock is dropped until the mode or display changes. */
static int    s_host_lock;          /* refreshes per guest frame while locked; 0 = timer */
static int    s_host_hz;            /* the display's refresh, Hz (0 unknown) */
static int    s_host_mode = -1;     /* mode the lock was chosen for */
static int    s_host_vsync_bad;     /* vsync measured not blocking: no lock */
static Uint64 s_host_check_start;   /* lock health window */
static int    s_host_check_frames;

static void pacing_update(SDL_Window *window, double target_fps, int vsync_allowed, uint32_t frame)
{
    int mode = g_app_config.pacing;
    if (mode == s_host_mode && (frame % 120u) != 0) return;
    int hz = 0;
    SDL_DisplayMode dm;
    int display = SDL_GetWindowDisplayIndex(window);
    if (display >= 0 && GENESIS_SDL_GET_CURRENT_DISPLAY_MODE(display, &dm) == 0) hz = dm.refresh_rate;
    if (mode == s_host_mode && hz == s_host_hz) return;
    if (mode != s_host_mode || hz != s_host_hz) s_host_vsync_bad = 0;
    int lock = 0;
    if (mode == APP_PACING_VSYNC && vsync_allowed && !s_host_vsync_bad && hz > 0 && target_fps > 0) {
        int n = (int)(hz / target_fps + 0.5);
        if (n >= 1 && n <= 4 && fabs(hz / (double)n - target_fps) <= target_fps * 0.02) lock = n;
    }
    char text[32];
    if (!vsync_allowed) snprintf(text, sizeof text, "UNCAPPED");
    else if (lock) snprintf(text, sizeof text, "VSYNC %d HZ", hz);
    else if (mode == APP_PACING_TIMER) snprintf(text, sizeof text, "TIMER");
    else if (mode == APP_PACING_VSYNC) snprintf(text, sizeof text, "TIMER+VSYNC");
    else snprintf(text, sizeof text, "VRR");
    perf_overlay_set_pacing(text);
    if (mode != s_host_mode || hz != s_host_hz || lock != s_host_lock) {
        if (lock)
            fprintf(stderr, "[frame pacing] display %d Hz: vsync lock, %d refresh%s per frame (game at %.3f fps)\n",
                    hz, lock, lock > 1 ? "es" : "", hz / (double)lock);
        else
            fprintf(stderr, "[frame pacing] display %d Hz: %s, timer at %.3f fps%s\n", hz,
                    mode == APP_PACING_TIMER ? "timer, vsync off" : mode == APP_PACING_VSYNC ?
                    "vsync requested but the refresh is not a multiple of the game's rate" : "VRR, vsync on",
                    target_fps, s_host_vsync_bad ? " (vsync did not block)" : "");
    }
    s_host_mode = mode;
    s_host_hz = hz;
    s_host_lock = lock;
    s_host_check_start = 0;
    s_host_check_frames = 0;
}

/* After each locked guest frame: if 120 of them came in under 80% of the
 * time the refreshes take, vsync is not blocking and the timer takes over. */
static void pacing_check(Uint64 now, Uint64 frequency)
{
    if (!s_host_lock || !s_host_hz) return;
    if (!s_host_check_start) { s_host_check_start = now; s_host_check_frames = 0; return; }
    if (++s_host_check_frames < 120) return;
    double took = (double)(now - s_host_check_start) / (double)frequency;
    double expect = 120.0 * s_host_lock / (double)s_host_hz;
    if (took < expect * 0.8) {
        fprintf(stderr, "[frame pacing] vsync is not blocking (120 frames in %.0f ms, expected %.0f): timer pacing\n",
                took * 1000.0, expect * 1000.0);
        s_host_vsync_bad = 1;
        s_host_lock = 0;
        perf_overlay_set_pacing("TIMER+VSYNC");
    }
    s_host_check_start = now;
    s_host_check_frames = 0;
}

/* ---- Local change: the performance overlay's card -------------------------
 * Drawn in the output's own pixels (not the game's logical canvas), in the
 * corner GRAPHICS > OVERLAY POSITION chose. `redraw` is 0 for the extra
 * presents of a vsync lock, which show the same card again. */
static SDL_Texture *s_perf_tex;
static SDL_Renderer *s_perf_renderer;
static int s_perf_w, s_perf_h, s_perf_cw, s_perf_ch;

static void perf_overlay_render(SDL_Renderer *renderer, int redraw)
{
    if (!g_app_config.perf_overlay) return;
    int lw = 0, lh = 0, ow = 0, oh = 0;
    GENESIS_SDL_RENDER_GET_LOGICAL_SIZE(renderer, &lw, &lh);
    if (lw > 0 && lh > 0) GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, 0, 0);
    SDL_GetRendererOutputSize(renderer, &ow, &oh);
    if (s_perf_renderer != renderer) { s_perf_tex = NULL; s_perf_w = s_perf_h = 0; s_perf_renderer = renderer; redraw = 1; }
    if (redraw || !s_perf_tex) {
        int w = 0, h = 0;
        const uint32_t *pixels = perf_overlay_draw(oh, &w, &h);
        if (pixels && w > 0 && h > 0) {
            if (!s_perf_tex || w > s_perf_w || h > s_perf_h) {
                if (s_perf_tex) SDL_DestroyTexture(s_perf_tex);
                s_perf_w = w > s_perf_w ? w : s_perf_w;
                s_perf_h = h > s_perf_h ? h : s_perf_h;
                s_perf_tex = GENESIS_SDL_CREATE_TEXTURE(renderer, SDL_PIXELFORMAT_ARGB8888,
                                               SDL_TEXTUREACCESS_STREAMING, s_perf_w, s_perf_h);
                if (s_perf_tex) SDL_SetTextureBlendMode(s_perf_tex, SDL_BLENDMODE_BLEND);
            }
            if (s_perf_tex) {
                SDL_Rect r = {0, 0, w, h};
                SDL_UpdateTexture(s_perf_tex, &r, pixels, w * 4);
                s_perf_cw = w;
                s_perf_ch = h;
            }
        }
    }
    if (s_perf_tex && s_perf_cw > 0) {
        float k = oh / 1080.0f;
        if (k < 0.5f) k = 0.5f;
        if (k > 3.0f) k = 3.0f;
        int m = (int)(16 * k + 0.5f), pos = g_app_config.perf_overlay_position & 3;
        SDL_Rect src = {0, 0, s_perf_cw, s_perf_ch};
        SDL_Rect dst = {pos & 1 ? ow - m - s_perf_cw : m, pos & 2 ? oh - m - s_perf_ch : m, s_perf_cw, s_perf_ch};
        GENESIS_SDL_RENDER_COPY(renderer, s_perf_tex, &src, &dst);
    }
    if (lw > 0 && lh > 0) GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, lw, lh);
}

#if defined(__ANDROID__)
DECLSPEC int SDLCALL SDL_main(int argc, char *argv[])
#else
int main(int argc, char *argv[])
#endif
{
    /* First: capture console output from launch (console_capture.h). */
    (void)console_capture_install();
#if (defined(GENESIS_REVIEW_INTERFACE) && GENESIS_REVIEW_INTERFACE) || \
    (defined(GEN_ENABLE_TRACE) && GEN_ENABLE_TRACE)
    cmd_server_owner_review_init(getenv("GENESIS_OWNER_REVIEW"));
#endif
    init_exe_dir(argv[0]);
    const char *user_dir=getenv("GENESIS_USER_DIR");
#if GENESIS_STANDARD_REVIEW
    char review_profile[sizeof s_data_dir],review_endpoint[32768];
    int review_env=recomp_review_environment("RECOMP_REVIEW_ENDPOINT_FILE",review_endpoint,sizeof review_endpoint);
    if(review_env<0){fprintf(stderr,"Invalid review endpoint environment\n");return 1;}
    if(review_env){
        if(recomp_review_environment("RECOMP_REVIEW_PROFILE_DIR",review_profile,sizeof review_profile)!=1){
            fprintf(stderr,"An isolated review profile directory is required\n");return 1;
        }
        user_dir=review_profile;
    }
#endif
    if(user_dir && *user_dir) {
        if(!path_is_absolute(user_dir) || strlen(user_dir)>sizeof s_data_dir-2) {
            fprintf(stderr,"GENESIS_USER_DIR must be an absolute directory path\n");return 1;
        }
        snprintf(s_data_dir,sizeof s_data_dir,"%s/",user_dir);
#if defined(__ANDROID__)
        if (chdir(user_dir) != 0) { fprintf(stderr,"Cannot use application storage\n"); return 1; }
        if (freopen("android-runtime.log","w",stderr)) {
            setvbuf(stderr,NULL,_IONBF,0); dup2(fileno(stderr),fileno(stdout));
            setvbuf(stdout,NULL,_IONBF,0);
        }
#endif
    }
#if defined(__APPLE__) && defined(GENESIS_MACOS_BUNDLE)
    else {
        const char *app = g_game_spec.short_name && g_game_spec.short_name[0]
            ? g_game_spec.short_name : "game";
        char *pref = SDL_GetPrefPath("GenesisRecomp", app);
        if (!pref) {
            fprintf(stderr, "Cannot create the macOS application data directory: %s\n",
                    SDL_GetError());
            return 1;
        }
        if (strlen(pref) >= sizeof s_data_dir) {
            fprintf(stderr, "macOS application data directory path is too long\n");
            SDL_free(pref);
            return 1;
        }
        snprintf(s_data_dir, sizeof s_data_dir, "%s", pref);
        SDL_free(pref);
    }
#endif
#if defined(__ANDROID__)
    SDL_SetHint(SDL_HINT_ORIENTATIONS,"LandscapeLeft LandscapeRight");
#endif
    input_map_init_defaults();   /* today's mapping; app_config_load may override */
#if GENESIS_HAS_RECOMP_NET
    GenesisNetplayConfig netplay_config;
    genesis_netplay_config_defaults(&netplay_config);
    genesis_netplay_apply_env(&netplay_config);
#endif

    /* --- Parse arguments --- */
    const char *rom_path = NULL;
    const char *replay_path = NULL;
    const char *framelog_path = NULL;
    uint32_t max_frames  = 0;   /* 0 = unlimited */
    int start_turbo      = 0;   /* --turbo: skip frame delay + audio */
    uint32_t benchmark_frames = 0; /* finite uncapped core workload */
    uint32_t runtime_measure_frames = 0; /* full paced runtime incl. audio/display */
    int runtime_uncapped = 0; /* preserve full work, skip only host pacing */
    uint32_t snd_dump_frame = 0; /* [SND-TRACE] headless auto-dump of both rings at this frame (0=off, use F12) */
    uint32_t snd_dump_vint  = 0; /* [CHIP-TRACE] dump chip_ring when vint_runcount hits N (0=off) */
    int      snd_dump_done  = 0;
    /* Debug-server port: precedence is --port > debug.ini "port" > compile-time
     * DEFAULT_DEBUG_PORT (4378 native, 4379 oracle). 0 here means "unset; use
     * the compile-time default unless debug.ini overrides it". */
#ifndef DEFAULT_DEBUG_PORT
#  define DEFAULT_DEBUG_PORT 4378
#endif
    int debug_port_cli = 0;

    /* Launcher gate: --launcher forces the GUI on (even if skip_launcher is
     * set), --no-launcher / GENESIS_NO_LAUNCHER forces it off (headless). */
    int force_launcher = 0;
    int no_launcher    = 0;
    const char *custom_video_cli = NULL;

    /* --- Paced-native spike (option 2) ---
     * --target-fps N artificially throttles the wall-clock frame rate.
     * Default 0 = use NTSC 59.94 Hz. Non-zero forces the pacer to wait
     * until 1/N seconds have elapsed per frame. Both binaries can be
     * launched with the same --target-fps so they run in wall-clock
     * lockstep â€” making wall-frame N a meaningful sync key in addition
     * to the state-marker sync compare_runs.py uses by default. */
    double target_fps_cli = 0.0;

    /* --mem-write-log=ADDR1,ADDR2,...[@FRAMES]  â€” arm at boot so we catch
     * gm=0 writes that TCP arming misses due to startup latency. */
    const char *mem_write_log_spec = NULL;
    const char *wav_path = NULL;

    /* Headless capture contract (E:\Videos\YearInReview2026\HEADLESS_CAPTURE_SPEC.md):
     * --capture-out DIR --capture-size WxH [--capture-from N --capture-to M
     * --capture-every K] [--capture-wav FILE] [--exit-at-frame N]
     * [--load-state FILE]. Hidden window, no audio device, unpaced. */
    const char *capture_out = NULL, *capture_wav = NULL, *capture_state = NULL;
    int capture_w = 1920, capture_h = 1080;
    uint32_t capture_from = 0, capture_to = 0xFFFFFFFFu, capture_every = 1;
    uint32_t capture_written = 0, capture_exit_at = 0;
    int capture_mode = 0, capture_wav_started = 0, capture_failed = 0;

    /* --exec-coverage-out PATH â€” at exit, dump the clean-room interpreter's
     * always-on executed-PC set as text. In the named GENESIS_EXECUTION_PROFILE=lle build this is
     * whole-program coverage; otherwise it contains only any Tier-3 floor
     * capsules that ran during native execution. */
    const char *exec_cov_out = NULL;

    /* Headless smoke / framebuffer-hash assertion mode. When --hash-frames
     * is set, emit a [FBHASH] line every N wall frames with an FNV-1a-64
     * fingerprint of the framebuffer's active region. Used by CI / golden
     * comparison to detect regressions without a human watching the screen.
     * Pairs naturally with --max-frames; together they make the runner a
     * one-shot regression test. */
    uint32_t hash_frames = 0;
    int      hash_on_mode = 0;   /* --hash-on-mode: hash on Game_Mode transitions (pacing-invariant) */

    /* --input-script PATH â€” load a .input scripting file (button
     * timeline + RAM assertions + EXIT). See runner/input_script.h
     * for the format spec. Combined with --max-frames + --hash-frames,
     * makes the runner a one-shot regression-test driver. */
    const char *input_script_path = NULL;

    /* Pacing mode override: --pacing fiber|accurate or --pacing=...
     * NULL = not set via CLI (debug.ini may still override; otherwise
     * compiled default in glue.c wins). */
    const char *pacing_cli = NULL;
    const char *interlace_display_cli = NULL;

    /* --yield-log (or GENESIS_YIELD_LOG=1): write yield_log_native.log, one
     * line per WaitForVBla park (frame, cycle accumulator, V-int counter,
     * V-int routine). A developer timing trace â€” off by default so release
     * builds do not leave a header-only file beside every user's exe (games
     * whose WaitForVBla is not pattern-detected never write a line). */
    int yield_log = 0;
    {
        const char *v = getenv("GENESIS_YIELD_LOG");
        yield_log = v && v[0] && v[0] != '0';
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--capture-out") == 0 && i + 1 < argc) {
            capture_out = argv[++i]; capture_mode = 1;
        } else if (strcmp(argv[i], "--capture-size") == 0 && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &capture_w, &capture_h) != 2 ||
                capture_w < 64 || capture_h < 64 || capture_w > 16384 || capture_h > 16384) {
                fprintf(stderr, "--capture-size requires WxH\n");
                return 2;
            }
            capture_mode = 1;
        } else if (strcmp(argv[i], "--capture-from") == 0 && i + 1 < argc) {
            capture_from = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--capture-to") == 0 && i + 1 < argc) {
            capture_to = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--capture-every") == 0 && i + 1 < argc) {
            capture_every = (uint32_t)strtoul(argv[++i], NULL, 10);
            if (!capture_every) capture_every = 1;
        } else if (strcmp(argv[i], "--capture-wav") == 0 && i + 1 < argc) {
            capture_wav = argv[++i]; capture_mode = 1;
        } else if (strcmp(argv[i], "--exit-at-frame") == 0 && i + 1 < argc) {
            capture_exit_at = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--load-state") == 0 && i + 1 < argc) {
            capture_state = argv[++i];
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            max_frames = (uint32_t)atol(argv[++i]);
        } else if (strcmp(argv[i], "--runtime-uncapped") == 0) {
            runtime_uncapped = 1;
        } else if (strcmp(argv[i], "--measure-runtime") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--measure-runtime requires a positive frame count\n");
                return 2;
            }
            char *end = NULL;
            unsigned long count = strtoul(argv[++i], &end, 10);
            if (!argv[i][0] || argv[i][0] == '-' || *end || !count || count > 1000000) {
                fprintf(stderr, "--measure-runtime requires 1..1000000 frames\n");
                return 2;
            }
            runtime_measure_frames = (uint32_t)count;
        } else if (strcmp(argv[i], "--benchmark") == 0 && i + 1 < argc) {
            benchmark_frames = (uint32_t)atol(argv[++i]);
            if (benchmark_frames == 0) {
                fprintf(stderr, "--benchmark requires a positive frame count\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--benchmark") == 0) {
            fprintf(stderr, "--benchmark requires a positive frame count\n");
            return 2;
        } else if (strcmp(argv[i], "--framelog") == 0 && i + 1 < argc) {
            framelog_path = argv[++i];
        } else if (strcmp(argv[i], "--turbo") == 0) {
            start_turbo = 1;
        } else if (strcmp(argv[i], "--launcher") == 0) {
            force_launcher = 1;
        } else if (strcmp(argv[i], "--replay-diagnostic") == 0 && i+1<argc) {
            replay_path=argv[++i];no_launcher=1;
        } else if (strcmp(argv[i], "--no-launcher") == 0) {
            no_launcher = 1;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            debug_port_cli = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--target-fps") == 0 && i + 1 < argc) {
            target_fps_cli = atof(argv[++i]);
        } else if (strcmp(argv[i], "--snd-dump-frame") == 0 && i + 1 < argc) {
            snd_dump_frame = (uint32_t)atol(argv[++i]);   /* [SND-TRACE] */
        } else if (strcmp(argv[i], "--snd-dump-vint") == 0 && i + 1 < argc) {
            snd_dump_vint = (uint32_t)atol(argv[++i]);    /* [CHIP-TRACE] dump when
                vint_runcount ($FFFE0C) hits N â€” the cross-backend sync key, so
                native & oracle dump at the SAME logical sound-driver state
                (frame numbers misalign across backends). */
        } else if (strcmp(argv[i], "--psg-vol-div") == 0 && i + 1 < argc) {
            extern void audio_set_psg_vol_div(int);       /* [SND-TRACE] PSG balance knob */
            int d = atoi(argv[++i]); audio_set_psg_vol_div(d);
            fprintf(stderr, "[audio] PSG vol div = %d\n", d);
        } else if (strcmp(argv[i], "--script-start") == 0 && i + 1 < argc) {
            s_script_start_frame = (uint32_t)atol(argv[++i]);
        } else if (strcmp(argv[i], "--script-right") == 0 && i + 1 < argc) {
            s_script_right_frame = (uint32_t)atol(argv[++i]);
        } else if (strcmp(argv[i], "--mem-write-log") == 0 && i + 1 < argc) {
            mem_write_log_spec = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            wav_path = argv[++i];
        } else if (strcmp(argv[i], "--pacing") == 0 && i + 1 < argc) {
            pacing_cli = argv[++i];
        } else if (strncmp(argv[i], "--pacing=", 9) == 0) {
            pacing_cli = argv[i] + 9;
        } else if (strcmp(argv[i], "--interlace-display") == 0 && i + 1 < argc) {
            interlace_display_cli = argv[++i];
        } else if (strncmp(argv[i], "--interlace-display=", 20) == 0) {
            interlace_display_cli = argv[i] + 20;
        } else if (strcmp(argv[i], "--hash-frames") == 0 && i + 1 < argc) {
            hash_frames = (uint32_t)atol(argv[++i]);
        } else if (strcmp(argv[i], "--hash-on-mode") == 0) {
            hash_on_mode = 1;
        } else if (strcmp(argv[i], "--input-script") == 0 && i + 1 < argc) {
            input_script_path = argv[++i];
        } else if (strcmp(argv[i], "--exec-coverage-out") == 0 && i + 1 < argc) {
            exec_cov_out = argv[++i];
        } else if (strcmp(argv[i], "--yield-log") == 0) {
            yield_log = 1;
        } else if (strcmp(argv[i], "--fresh-evidence") == 0) {
            /* Start dispatch_misses.toml & co. empty for this launch (the
             * previous contents move to <name>.prev.toml). Default: evidence
             * accumulates across launches of the same build. Env equivalent:
             * GENESIS_EVIDENCE_FRESH=1. */
            runtime_evidence_request_fresh();
        } else if (strncmp(argv[i], "--audio-backend=", 16) == 0) {
            /* Vestigial: there is one audio path now. Accepted and ignored so
             * existing scripts and shortcuts keep working. */
            fprintf(stderr, "[audio] --audio-backend is obsolete (one backend)\n");
        } else if (strcmp(argv[i], "--widescreen") == 0) {
            if (i + 1 >= argc || !game_video_has_viewport(g_game_spec.video) || !g_game_spec.video->configure(argv[i+1])) {
                fprintf(stderr, "--widescreen requires off, fit, stage, or W:H and a custom renderer\n");
                return 2;
            }
            custom_video_cli = argv[++i];
            s_custom_video_cli = custom_video_cli;
        } else if (argv[i][0] != '-') {
            rom_path = argv[i];
        }
    }

    if (runtime_uncapped && !runtime_measure_frames) {
        fprintf(stderr, "--runtime-uncapped requires --measure-runtime\n");
        return 2;
    }
    if (runtime_measure_frames) {
        if (benchmark_frames || start_turbo || max_frames) {
            fprintf(stderr, "--measure-runtime cannot combine with --benchmark, --turbo or --max-frames\n");
            return 2;
        }
        max_frames = runtime_measure_frames;
        no_launcher = 1;
    }
    if (benchmark_frames) {
        max_frames = benchmark_frames;
        start_turbo = 1;
        no_launcher = 1;
    }
    if (capture_mode) {
        if (benchmark_frames || runtime_measure_frames) {
            fprintf(stderr, "--capture-* cannot combine with --benchmark/--measure-runtime\n");
            return 2;
        }
        /* Unpaced deterministic stepping, no launcher, no audio device. */
        start_turbo = 1;
        no_launcher = 1;
        if (capture_exit_at) max_frames = capture_exit_at;
        else if (!max_frames && capture_to != 0xFFFFFFFFu) max_frames = capture_to + 1;
        else if (!max_frames) {
            fprintf(stderr, "capture mode needs --exit-at-frame, --capture-to or --max-frames\n");
            return 2;
        }
        if (capture_out) {
            char mk[700];
#ifdef _WIN32
            snprintf(mk, sizeof mk, "mkdir \"%s\" 2>nul", capture_out);
#else
            snprintf(mk, sizeof mk, "mkdir -p \"%s\" 2>/dev/null", capture_out);
#endif
            (void)system(mk);
        }
    }

    if(replay_path) {
        s_replay_boot_path=replay_path;
        if(!*s_data_dir) {fprintf(stderr,"Replay needs a separate application storage folder.\n");return 1;}
#if GENESIS_HAS_RECOMP_NET
        if(netplay_config.enabled) {fprintf(stderr,"Diagnostic playback is offline only\n");return 1;}
#endif
    }
    /* ---- Settings + pre-boot launcher ------------------------------------
     * settings.ini (display/audio/launcher + controller bindings) and rom.cfg
     * (last ROM) live next to the exe. Loaded unconditionally so the persisted
     * knobs apply even when the launcher is skipped. */
    char settings_ini[600], rom_cfg_path[600];
    snprintf(settings_ini, sizeof settings_ini, "%s", exe_relative("settings.ini"));
    /* rom.cfg is per-game (keyed by short_name) so multiple game exes sharing one
     * output directory â€” the Sonic3AndKnucklesRecomp repo's 3 modes â€” each
     * remember their own last ROM. settings.ini stays shared (one set of
     * controls/video for the repo). */
    {
        char rc[80];
        snprintf(rc, sizeof rc, "rom-%s.cfg",
                 g_game_spec.short_name ? g_game_spec.short_name : "game");
        snprintf(rom_cfg_path, sizeof rom_cfg_path, "%s", exe_relative(rc));
    }
    if (g_game_spec.video && !app_config_set_video_default(g_game_spec.video_default))
        fprintf(stderr, "[config] ignoring invalid video_default \"%s\"; widescreen stays opt-in\n",
                g_game_spec.video_default);
    app_config_defaults();
    app_config_load(settings_ini);   /* also seeds g_input_map controller bindings */
    genesis_preloaded_mod_initialize(settings_ini,g_game_spec.short_name);
    if (g_game_spec.load_settings) g_game_spec.load_settings(settings_ini);
#if GENESIS_HAS_RECOMP_NET
    /* Offers Mods > Diagnostics > Online diagnostics and, when it is on,
     * starts the file now (before the launcher and lobby run). */
    online_diagnostics_init();
#endif
#if GENESIS_HAS_RECOMP_NET && RECOMP_LAUNCHER
    {
        /* Content identity for the lobby: the ROM's SHA-256, when a ROM is
         * already known (command line or the remembered rom.cfg). */
        static char rom_hex[65];
        char known[600] = "";
        if (rom_path) snprintf(known, sizeof known, "%s", rom_path);
        else rom_cfg_read(rom_cfg_path, known, sizeof known);
        rom_hex[0] = 0;
        if (known[0]) {
            FILE *rf = fopen(known, "rb");
            if (rf) {
                fseek(rf, 0, SEEK_END);
                long n = ftell(rf);
                fseek(rf, 0, SEEK_SET);
                uint8_t *b = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
                if (b && fread(b, 1, (size_t)n, rf) == (size_t)n) {
                    uint8_t d[32];
                    genesis_identity_sha256(b, (size_t)n, d);
                    genesis_identity_hex(d, 32, rom_hex);
                }
                free(b);
                fclose(rf);
            }
        }
        GenesisHostLobbyIdentity lid;
        memset(&lid, 0, sizeof lid);
        lid.game_name = g_game_spec.display_name;
        lid.release_version = GENESIS_GAME_VERSION;
        lid.rom_sha256_hex = rom_hex;
        lid.lan_registry_path = exe_relative("genesis-netplay-room.txt");
        lid.max_players = g_game_spec.logical_players ? (int)g_game_spec.logical_players : 2;
        lid.capture_local_config = capture_local_session_config;
        genesis_host_lobby_init(&lid);
    }
    /* Exercise the same pre-machine lobby ordering as the graphical launcher.
     * The usual headless selftest joins only after machine initialization. */
    if (genesis_host_lobby_selftest_role() && getenv("GENESIS_LOBBY_SELFTEST_PREBOOT")) {
        RecompLauncherCNetplayLaunch l;
        fprintf(stderr, "[lobby-selftest] preboot launcher ordering\n");
        if (genesis_host_lobby_selftest_room(1, &l) != 0) return 3;
        if (genesis_host_lobby_config_from_launch(&l, &netplay_config) != 0) return 3;
    }
#endif

    /* Scripted launches must never request desktop input. Resolve the saved
     * path before either launcher or native chooser, then fail closed if the
     * test did not supply a readable image. Explicit --launcher still allows
     * launcher tests, with this same known image prefilled. */
    int automation = (max_frames || hash_frames || hash_on_mode || input_script_path ||
                      snd_dump_frame || snd_dump_vint || target_fps_cli != 0.0 ||
                      mem_write_log_spec || wav_path || s_script_start_frame ||
                      s_script_right_frame || debug_port_cli || start_turbo ||
                      no_launcher || getenv("GENESIS_NO_LAUNCHER") != NULL ||
                      getenv("GENESIS_NONINTERACTIVE") != NULL ||
                      getenv("LNG_SCRIPT") != NULL ||
                      getenv("LNG_TEST_HIDDEN") != NULL);
    if (automation) {
        static char automation_rom[600];
        if (!rom_path && rom_cfg_read(rom_cfg_path, automation_rom, sizeof automation_rom))
            rom_path = automation_rom;
        FILE *probe = rom_path && rom_path[0] ? fopen(rom_path, "rb") : NULL;
        if (!probe) {
            fprintf(stderr, "[rom] Noninteractive launch requires a readable ROM path; "
                    "pass the original image on the command line or prefill rom.cfg.\n");
            return 1;
        }
        fclose(probe);
    }
    {
        /* A positional image normally boots directly. --launcher explicitly
         * opens the launcher and uses that image as its initial selection. */
        int positional_rom = (rom_path != NULL);
#if RECOMP_LAUNCHER
        if (force_launcher || (!positional_rom && !automation)) {
            static char cached_rom[600];
            int booted_cached = 0;
            if (g_app_config.skip_launcher && !force_launcher &&
                rom_cfg_read(rom_cfg_path, cached_rom, sizeof cached_rom)) {
                FILE *probe = fopen(cached_rom, "rb");
                if (probe) { fclose(probe); rom_path = cached_rom; booted_cached = 1; }
            }
            if (!booted_cached) {
                char initial_rom[600] = "";
                if (rom_path) snprintf(initial_rom, sizeof initial_rom, "%s", rom_path);
                else rom_cfg_read(rom_cfg_path, initial_rom, sizeof initial_rom);
                char ltitle[200];
                snprintf(ltitle, sizeof ltitle, "%s",
                         g_game_spec.display_name ? g_game_spec.display_name : "Genesis");
                static char picked[600] = "";
                int lr = 2;   /* default UNAVAILABLE -> native picker below */

                /* ---- shared recomp-ui (Dear ImGui) launcher ------------------
                 * The new cross-console launcher (recomp_launcher.h, linked via
                 * the game target + recomp_ui.cmake). It persists key/pad rebinds
                 * straight into the engine's own settings.ini [input.pN] through
                 * its genesis bridge; the display/audio/device knobs round-trip
                 * through the settings struct below. */
                s_launcher_ctx.used = 1;
                snprintf(s_launcher_ctx.ltitle, sizeof s_launcher_ctx.ltitle, "%s", ltitle);
                snprintf(s_launcher_ctx.initial_rom, sizeof s_launcher_ctx.initial_rom, "%s", initial_rom);
                s_launcher_ctx.settings_ini = settings_ini;
                s_launcher_ctx.rom_cfg_path = rom_cfg_path;
                lr = run_recomp_launcher(ltitle, initial_rom, picked, sizeof picked, &rom_path,
                                         settings_ini, rom_cfg_path,
#if GENESIS_HAS_RECOMP_NET
                                         &netplay_config,
#else
                                         NULL,
#endif
                                         0);
                if (lr == 1) return 0;   /* user closed the launcher */
                /* lr == 2 (unavailable) -> fall through to the native picker. */
            }
        }
#else
        (void)positional_rom; (void)automation; (void)force_launcher;
#endif
    }

    if (!rom_path) {
        if (automation) {
            fprintf(stderr, "[rom] Noninteractive launch has no ROM; file picker suppressed.\n");
            return 1;
        }
#ifdef _WIN32
        static char picked_path[512] = {0};
        {
            char picker_title[256];
            extern int __stdcall GetOpenFileNameA(void *);
            typedef struct {
                unsigned long lStructSize; void *hwndOwner; void *hInstance;
                const char *lpstrFilter; char *lpstrCustomFilter;
                unsigned long nMaxCustFilter; unsigned long nFilterIndex;
                char *lpstrFile; unsigned long nMaxFile;
                char *lpstrFileTitle; unsigned long nMaxFileTitle;
                const char *lpstrInitialDir; const char *lpstrTitle;
                unsigned long Flags; unsigned short nFileOffset;
                unsigned short nFileExtension; const char *lpstrDefExt;
                long lCustData; void *lpfnHook; const char *lpTemplateName;
            } OPENFILENAMEA;
            OPENFILENAMEA ofn = {0};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = "Genesis/Mega Drive ROM\0*.bin;*.md;*.gen;*.smd\0All Files\0*.*\0";
            ofn.lpstrFile = picked_path;
            ofn.nMaxFile = sizeof(picked_path);
            snprintf(picker_title, sizeof(picker_title), "Select %s ROM",
                     g_game_spec.display_name ? g_game_spec.display_name
                                              : "Genesis/Mega Drive");
            ofn.lpstrTitle = picker_title;
            ofn.Flags = 0x00080000 | 0x00001000;
            if (GetOpenFileNameA(&ofn))
                rom_path = picked_path;
        }
#elif defined(__SWITCH__)
        /* The launcher owns the SD picker. There is no desktop fallback. */
        static char switch_rom[1024];
        if (rom_cfg_read(rom_cfg_path, switch_rom, sizeof switch_rom)) rom_path = switch_rom;
#elif defined(__ANDROID__)
        /* No file-picker processes on Android. Boot the ROM cached in
         * rom-<short_name>.cfg when it still exists, else the first Genesis
         * ROM (*.bin/*.md/*.gen/*.smd) in the app files dir (cwd â€” see
         * init_exe_dir). */
        static char droid_rom[600];
        if (rom_cfg_read(rom_cfg_path, droid_rom, sizeof droid_rom)) {
            FILE *probe = fopen(droid_rom, "rb");
            if (probe) {
                fclose(probe);
                /* Same header gate as the scan below: a cfg written before
                 * the gate existed (or hand-edited) may point at a
                 * savestate/dump; booting it aborts. */
                const char *dot = strrchr(droid_rom, '.');
                if ((dot && strcasecmp(dot, ".smd") == 0) ||
                    rom_has_sega_header(droid_rom))
                    rom_path = droid_rom;
            }
        }
        if (!rom_path) {
            DIR *d = opendir(".");
            if (d) {
                struct dirent *e;
                while ((e = readdir(d)) != NULL) {
                    const char *dot = strrchr(e->d_name, '.');
                    if (!dot) continue;
                    if (strcasecmp(dot, ".bin") != 0 && strcasecmp(dot, ".md") != 0 &&
                        strcasecmp(dot, ".gen") != 0 && strcasecmp(dot, ".smd") != 0)
                        continue;
                    if (strcasecmp(dot, ".smd") != 0 && !rom_has_sega_header(e->d_name))
                        continue;
                    snprintf(droid_rom, sizeof droid_rom, "%s", e->d_name);
                    rom_path = droid_rom;
                    rom_cfg_write(rom_cfg_path, rom_path);
                    break;
                }
                closedir(d);
            }
        }
#else
        /* Native graphical chooser, preference order; each gated on
         * `command -v` so an absent tool falls through. No new link deps. */
        static char picked_path[1024] = {0};
        static const char *const pickers[] = {
            "command -v zenity >/dev/null 2>&1 && "
            "zenity --file-selection --title='Select Genesis/Mega Drive ROM' "
            "--file-filter='Genesis ROMs | *.bin *.md *.gen *.smd *.BIN *.MD *.GEN *.SMD' "
            "--file-filter='All files | *' 2>/dev/null",
            "command -v kdialog >/dev/null 2>&1 && "
            "kdialog --getopenfilename \"${HOME:-/}\" "
            "'*.bin *.md *.gen *.smd|Genesis/Mega Drive ROMs' 2>/dev/null",
            "command -v qarma >/dev/null 2>&1 && "
            "qarma --file-selection --title='Select Genesis/Mega Drive ROM' 2>/dev/null",
            "command -v osascript >/dev/null 2>&1 && "
            "osascript -e 'POSIX path of (choose file with prompt \"Select Genesis ROM\")' "
            "2>/dev/null",
        };
        for (size_t i = 0; i < sizeof(pickers) / sizeof(pickers[0]); i++)
            if (run_picker_cmd(pickers[i], picked_path, sizeof(picked_path))) {
                rom_path = picked_path;
                break;
            }
#endif
        if (!rom_path) {
            fprintf(stderr, "Usage: %s <rom.bin>  "
                    "(or install zenity/kdialog for a file picker)\n", argv[0]);
            return 1;
        }
    }

    /* --- Load ROM --- */
    cc_u32l rom_words = 0;
    uint8_t *rom_raw  = NULL;
    cc_u32l rom_raw_len = 0;
    cc_u16l *rom_buf  = load_rom(rom_path, &rom_words, &rom_raw, &rom_raw_len);
    if (!rom_buf) return 1;

    /* Recompiled code is tied to one exact ROM layout. A same-size regional
     * variant can boot far enough to look plausible while executing the wrong
     * data and code addresses, so enforce identity on CLI/headless paths too
     * (the launcher already exposes the expected CRC to its picker). */
    if (g_game_spec.expected_rom_size &&
        rom_raw_len != g_game_spec.expected_rom_size) {
        fprintf(stderr,
                "ROM identity mismatch for %s: size=%u, expected=%u. "
                "Refusing to execute address-specific recompiled code.\n",
                g_game_spec.display_name ? g_game_spec.display_name : "game",
                (unsigned)rom_raw_len,
                (unsigned)g_game_spec.expected_rom_size);
        free(rom_buf);
        free(rom_raw);
        return 1;
    }
    if (g_game_spec.expected_rom_crc32) {
        uint32_t actual_crc = rom_crc32(rom_raw, rom_raw_len);
        int accepted = actual_crc == g_game_spec.expected_rom_crc32;
        if (!accepted && g_game_spec.rom_aliases &&
            g_game_spec.expected_rom_size && rom_raw_len == g_game_spec.expected_rom_size) {
            for (size_t i = 0; i < g_game_spec.num_rom_aliases; ++i)
                if (actual_crc == g_game_spec.rom_aliases[i].crc32) {
                    accepted = 1;
                    fprintf(stderr, "ROM verified: %s (CRC32=%08X)\n",
                            g_game_spec.rom_aliases[i].label,
                            (unsigned)actual_crc);
                    break;
                }
        }
        if (!accepted) {
            fprintf(stderr,
                    "ROM identity mismatch for %s: CRC32=%08X, expected=%08X. "
                    "Refusing to execute address-specific recompiled code.\n",
                    g_game_spec.display_name ? g_game_spec.display_name : "game",
                    (unsigned)actual_crc,
                    (unsigned)g_game_spec.expected_rom_crc32);
            free(rom_buf);
            free(rom_raw);
            return 1;
        }
    }

    if (g_game_spec.prepare_original_image &&
        !g_game_spec.prepare_original_image(rom_raw, rom_raw_len)) {
        fprintf(stderr, "Cannot prepare compiled native modules for %s from the verified original image.\n",
                g_game_spec.display_name ? g_game_spec.display_name : "game");
        free(rom_buf);
        free(rom_raw);
        return 1;
    }

    if(replay_path) {
#if RECOMP_LAUNCHER
        const RecompLauncherCModProvider *p=app_config_video_mods(g_game_spec.video,settings_ini);
        if(g_game_spec.mods)p=g_game_spec.mods(p);
#else
        const struct RecompLauncherCModProvider *p=NULL;
#endif
        if(!genesis_replay_mods(p,replay_path)) {fprintf(stderr,"[feedback-replay] cannot restore recorded mods\n");return 1;}
    }
    s_original_rom_crc=rom_crc32(rom_raw,rom_raw_len);
    s_original_rom_identity_valid=1;
    uint32_t replay_rom_crc=s_original_rom_crc;
    /* --- Load input script (if requested) before the SDL window opens
     * so any parse error fails fast without a flash of black window. */
    if (input_script_path && !input_script_load(input_script_path)) {
        /* Without its script the run would never reach the script's EXIT. */
        fprintf(stderr, "input_script: '%s' was refused; not starting\n", input_script_path);
        free(rom_buf);
        free(rom_raw);
        return 2;
    }

    /* --- Load symbol table for crash reports ---
     * Look for `annotations_from_disasm.csv` adjacent to the ROM.
     * Falls back silently if not present â€” crash reports will just
     * show raw $XXXXXX addresses without names. */
    {
        extern int crash_report_load_symbols(const char *);
        char sym_path[640];
        const char *slash  = strrchr(rom_path, '/');
        const char *bslash = strrchr(rom_path, '\\');
        const char *sep    = slash > bslash ? slash : bslash;
        if (sep) {
            int dir_len = (int)(sep - rom_path) + 1;
            snprintf(sym_path, sizeof(sym_path),
                     "%.*sannotations_from_disasm.csv", dir_len, rom_path);
        } else {
            snprintf(sym_path, sizeof(sym_path), "annotations_from_disasm.csv");
        }
        int n = crash_report_load_symbols(sym_path);
        if (n > 0)
            fprintf(stderr, "[crash_report] loaded %d symbols from %s\n", n, sym_path);
    }

    /* --- SDL init ---
     * GAMECONTROLLER enables XInput (Xbox pads) and HID gamepads via SDL's
     * controller database. Init is non-fatal if no controller is attached. */
    /* Local change: face buttons by position, as on an Xbox pad (SDL3's rule): a Nintendo controller's right-hand button is
     * button 1 like an Xbox pad's B, not button 0 for its printed A (SDL2's default). The controls and PortBox, which
     * binds by position, then agree, and a Switch Pro Controller plays the SNES layout it shares. */
#if !GENESIS_SDL3
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
#endif
#if GENESIS_SDL3
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS
                  | SDL_INIT_GAMEPAD)) {
#else
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS
                 | SDL_INIT_GAMECONTROLLER) != 0) {
#endif
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#if defined(__ANDROID__) || defined(__SWITCH__)
    RpHost platform_host;
    RpCallbacks callbacks = {0};
#ifdef __SWITCH__
    callbacks.display = switch_display;
#endif
    rp_init(&platform_host, callbacks);
#endif
    gamepad_init_players(g_game_spec.logical_players);

    /* Every Genesis game uses a clean title. Backend/build/debug-port identity
     * belongs in diagnostics and About, never in the window caption. */
    const char *window_title = g_game_spec.display_name && *g_game_spec.display_name
                                   ? g_game_spec.display_name : "Sega Genesis";

    /* Resolve the widescreen request (env: GENESIS_WIDESCREEN / _COLUMNS /
     * _BARS) BEFORE sizing the window â€” ws_armed()/ws_canvas_w() below depend
     * on it. Only reads env + the compile-time g_game_layout, so it is safe to
     * run this early. */
    widescreen_setup();
    /* Aspect/viewport qualification does not override the independent FPS choice. */
    if(g_game_spec.video && g_game_spec.video->presentation_configure)
        g_game_spec.video->presentation_configure(g_app_config.presentation_rate!=0);
    if(game_video_has_viewport(g_game_spec.video)) {
        if(custom_video_cli) {
            int aspect=app_config_aspect_index(custom_video_cli);
            g_app_config.custom_widescreen=strcmp(custom_video_cli,"off")!=0;
            if(aspect>=0)g_app_config.custom_aspect=aspect;
            g_game_spec.video->configure(custom_video_cli);
        } else app_config_apply_video(g_game_spec.video);
        /* Custom-renderer games expose one Widescreen mod, not a competing
         * legacy VDP toggle. Other games retain their original view controls. */
        s_ws_user_on=0;
#if GENESIS_HAS_RECOMP_NET
        /* Online the custom-video mode is session configuration (sealed and
         * adopted from the lobby host at session start), not forced off. */
#endif
    }

    /* Start widescreen games in a wide window. The built-in custom renderer
     * does not arm the legacy VDP widescreen path, so check it separately.
     * Adaptive mode then has a 16:9 window to follow on the first frame. */
    int win_scale = g_app_config.window_scale;
    if (win_scale < 1) win_scale = 1; else if (win_scale > 8) win_scale = 8;
    int win_w = 320 * win_scale, win_h = 224 * win_scale;   /* scale 2 = 640x448 (4:3) */
    int custom_video_on = game_video_viewport_enabled(g_game_spec.video);
    if (custom_video_on) {
        win_w = (win_h * 16 + 4) / 9;
    } else if (ws_armed()) {
        win_w = ws_canvas_w() * win_scale;
        win_h = win_w * WS_ASPECT_H / WS_ASPECT_W;   /* true 16:9 */
    }
    /* Scripted launcher tests must stay hidden after the handoff to gameplay. */
    int test_hidden = getenv("LNG_SCRIPT") && getenv("LNG_TEST_HIDDEN");
    if (capture_mode) { win_w = capture_w; win_h = capture_h; }
    Uint32 win_flags = ((benchmark_frames || test_hidden || capture_mode) ? SDL_WINDOW_HIDDEN : GENESIS_SDL_WINDOW_SHOWN)
                     | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    /* Launcher tri-state: 1 = borderless (desktop resolution, letterboxed by
     * SDL_RenderSetLogicalSize), 2 = exclusive (real mode change). */
    if (!benchmark_frames && !capture_mode) {
        if (g_app_config.fullscreen == 2)      win_flags |= SDL_WINDOW_FULLSCREEN;
        else if (g_app_config.fullscreen == 1) win_flags |= GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
    }
    win_flags |= genesis_android_fullscreen_flags(0);
#ifdef __SWITCH__
    win_flags = rp_window_flags(win_flags);
    win_w = platform_host.mode == RP_DOCKED ? 1920 : 1280;
    win_h = platform_host.mode == RP_DOCKED ? 1080 : 720;
#endif
    SDL_Window *window = GENESIS_SDL_CREATE_WINDOW(
        window_title,
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        win_w, win_h,
        win_flags);
    if (!window) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    cancel_load_hold();
#ifdef __SWITCH__
    platform_host.callbacks.user = window;
    rp_gameplay(&platform_host, true);
#endif
    s_load_hold_focused = (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
    fprintf(stderr, "[VIDEO] window %dx%d (%s)\n", win_w, win_h,
            (custom_video_on || ws_armed()) ? "16:9 widescreen" : "4:3");

    /* Texture scaling filter (settings.ini / launcher): nearest vs bilinear. */
    SDL_SetHint(GENESIS_SDL_HINT_RENDER_SCALE_QUALITY, g_app_config.linear_filter ? "1" : "0");

    /* settings.ini `renderer`: an SDL driver name overrides the defaults below
     * (normal priority); SDL_RENDER_DRIVER in the environment still wins. */
    const int renderer_explicit =
        genesis_render_explicit(getenv("SDL_RENDER_DRIVER"), g_app_config.renderer);
    if (genesis_render_explicit(NULL, g_app_config.renderer))
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, g_app_config.renderer, SDL_HINT_NORMAL);

#ifdef _WIN32
    /* SDL's D3D9 copy presentation path produces uneven display intervals on
     * high-refresh desktops. Prefer D3D11's flip path. Default priority keeps
     * SDL_RENDER_DRIVER and existing hints authoritative; SDL falls back to
     * another available driver if D3D11 cannot initialize. */
    SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "direct3d11", SDL_HINT_DEFAULT);
#endif
    s_hd_scale=genesis_hd_scale((unsigned)g_app_config.internal_scale);
    s_hd_requested=s_hd_scale>1||getenv("GENESIS_INTERNAL_SCALE")!=NULL;

    /* PRESENTVSYNC aligns each present to the display's vblank, which kills
     * the scroll tearing visible without it (notably on macOS/Metal). The
     * manual frame pacer still bounds the rate, so on a 60/120 Hz display the
     * two simply settle on whichever is slower. Fall back to no-vsync if the
     * driver can't provide it. */
    Uint32 renderer_flags = GENESIS_SDL_RENDERER_ACCELERATED;
    if (!benchmark_frames && !runtime_uncapped && !capture_mode)
        renderer_flags |= GENESIS_SDL_RENDERER_PRESENTVSYNC;
    SDL_Renderer *renderer = genesis_hd_create_renderer(window,renderer_flags,s_hd_scale);
    if (!renderer) {
        renderer = GENESIS_SDL_CREATE_RENDERER(window, -1, GENESIS_SDL_RENDERER_ACCELERATED);
    }
    /* A direct3d11 renderer on WARP (no 3D driver) presents slower than SDL's
     * software renderer: switch unless the player chose a renderer. */
    renderer = genesis_render_select(window, renderer, renderer_flags, renderer_explicit);
    if (!renderer) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return 1;
    }
    /* Some SDL software drivers enable vsync independently of creation flags.
     * An explicitly uncapped qualification must disable that driver pacing. */
    if (benchmark_frames || runtime_uncapped)
        (void)SDL_RenderSetVSync(renderer, 0);
    {
        GENESIS_SDL_RENDERER_INFO ri;
        memset(&ri, 0, sizeof(ri));
        GENESIS_SDL_GET_RENDERER_INFO(renderer, &ri);
        snprintf(s_stage_renderer, sizeof s_stage_renderer, "%s", ri.name ? ri.name : "");
        fprintf(stderr, "%s name=%s vsync=%d\n",
                benchmark_frames ? "GENESISRECOMP_BENCHMARK_RENDERER" : "[VIDEO] renderer",
                ri.name ? ri.name : "(unknown)",
                (ri.flags & GENESIS_SDL_RENDERER_PRESENTVSYNC) != 0);
    }
    update_render_logical_size(renderer);
    if (g_app_config.integer_scale) GENESIS_SDL_RENDER_SET_INTEGER_SCALE(renderer, SDL_TRUE);   /* Local change */
    s_pm_window = window; s_pm_renderer = renderer;   /* Local change: ESC menu */

    SDL_Texture *texture = GENESIS_SDL_CREATE_TEXTURE(
        renderer,
        SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING,
        MAX_SCREEN_WIDTH, MAX_SCREEN_HEIGHT);
    if (!texture) {
        fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
        return 1;
    }
    s_video_renderer = renderer;
    s_video_texture = &texture;
    GenesisHdGpu *hd_gpu=NULL;
    int hd_checked=0;
    {
        SDL_ScaleMode mode = SDL_ScaleModeNearest;
        if (GENESIS_SDL_RC(SDL_GetTextureScaleMode(texture, &mode)) == 0)
            s_frame_texture_filtered = mode != SDL_ScaleModeNearest;
        else
            s_frame_texture_filtered = 1;
    }
    /* Created lazily at the exact peer-view dimensions. An isolated texture
     * prevents linear filtering from sampling across the stacked split edge. */
    SDL_Texture *peer_view_texture = NULL;
    int peer_view_texture_w = 0;
    int peer_view_texture_h = 0;

    /* Output at PSG rate (~223721 Hz NTSC) â€” matches the reference mixer.
     * PSG never needs resampling; FM is upsampled to this rate. */
    if (!benchmark_frames && !capture_mode) {
        audio_set_output_rate(g_app_config.audio_freq);
        int audio_status = audio_init(GENESIS_PSG_SAMPLE_RATE_NTSC);
        if (runtime_measure_frames && audio_status != 0) {
            fprintf(stderr, "--measure-runtime requires a working audio device/mixer\n");
            SDL_Quit();
            free(rom_buf);
            return 2;
        }
        pm_apply_audio(); /* settings.ini / launcher; Local change: honours audio_enabled */
    }
#if RECOMP_LAUNCHER
    {
        RecompRuntimeUiStandardConfig cfg = {0};
#ifdef RECOMP_RUNTIME_UI_HAS_VOLUME_MAX
        cfg.volume_max_percent = 200;
#endif
        s_runtime_ui.window = window; s_runtime_ui.renderer = renderer; s_runtime_ui.texture = texture;
        s_runtime_ui.view_mode = s_ws_user_on ? RECOMP_RUNTIME_UI_VIEW_FIXED_16_9 : RECOMP_RUNTIME_UI_VIEW_NATIVE;
        if (game_video_viewport_enabled(g_game_spec.video)) s_runtime_ui.view_mode = RECOMP_RUNTIME_UI_VIEW_ADAPTIVE;
        cfg.menu.title = g_game_spec.display_name; cfg.menu.subtitle = "Genesis runtime settings"; cfg.menu.theme = "genesis";
        cfg.menu.callbacks.context = &s_runtime_ui; cfg.menu.callbacks.get_value = runtime_ui_get;
        cfg.menu.callbacks.set_value = runtime_ui_set; cfg.menu.callbacks.run_action = runtime_ui_action;
        cfg.menu.callbacks.save = runtime_ui_save;
        cfg.menu.callbacks.visibility_changed = input_gameplay_capture_changed;
#if defined(__ANDROID__) && defined(RECOMP_RUNTIME_UI_HAS_POINTER)
        cfg.menu.presentation_flags |= RECOMP_RUNTIME_UI_PRESENTATION_TOUCH_FRIENDLY;
#endif
        cfg.features = RECOMP_RUNTIME_UI_STANDARD_FULLSCREEN | RECOMP_RUNTIME_UI_STANDARD_WINDOW_SCALE |
            RECOMP_RUNTIME_UI_STANDARD_VIEW_MODE | RECOMP_RUNTIME_UI_STANDARD_LINEAR_FILTER |
            RECOMP_RUNTIME_UI_STANDARD_VOLUME | RECOMP_RUNTIME_UI_STANDARD_RESUME;
        cfg.view_modes = RECOMP_RUNTIME_UI_VIEW_MODE_NATIVE | RECOMP_RUNTIME_UI_VIEW_MODE_FIXED_16_9 |
            RECOMP_RUNTIME_UI_VIEW_MODE_ADAPTIVE;
        if(game_video_has_viewport(g_game_spec.video)) {
            cfg.features &= ~RECOMP_RUNTIME_UI_STANDARD_VIEW_MODE;
        }
        {
            static RecompRuntimeUiItem items[8]; unsigned count=0;
            if (game_video_has_viewport(g_game_spec.video)) {
                memcpy(items,s_video_mod_items,sizeof s_video_mod_items); count=2;
            }
            if(g_game_spec.video && g_game_spec.video->interpolate)
                items[count++]=s_presentation_item;
            items[count++]=s_audio_filter_item;
            memcpy(items+count,s_hd_items,sizeof s_hd_items);++count;
            if (!g_game_spec.state_unavailable_reason || !g_game_spec.state_unavailable_reason()) {
                memcpy(items+count,s_quickstate_items,sizeof s_quickstate_items);count+=3;
            }
            cfg.extra_items=items;cfg.extra_item_count=count;
        }
        s_runtime_ui.ui = recomp_runtime_ui_create_standard(&cfg);
    }
#endif

    /* --- clownmdemu init (debug/oracle backend only) ---
     * The own backend uses machine_init() below and links ZERO clownmdemu
     * code, so its entire emulator lifecycle (Constant_Initialise / Initialise
     * / SetCartridge / HardReset) is skipped. ROM still reaches g_rom via
     * glue_init() further down, which is backend-independent. */
    machine_init();   /* clean-room own backend (VDP + bus + Z80) */

    /* Battery-backed cartridge SRAM (Sonic 3 save slots): HardReset has run
     * SetUpExternalRAM, so size / non_volatile are now valid. Load the .srm
     * if one exists; a no-op for cartridges without battery save. */
    /* (battery-SRAM init moved below glue_init â€” the own backend parses SRAM
     * geometry from g_rom, which glue_init populates.) */

    /* Step 2 / Hybrid: initialise glue (Step 2 also starts the game thread).
     * The own backend has no clownmdemu instance â€” glue keeps s_emu NULL and
     * routes everything through g_machine. */
    glue_init(rom_raw, rom_raw_len);
    /* Include ordinary window closes and script exits, even when the detailed
     * frame timing report is not requested. Telemetry outlives SDL teardown. */
    atexit(report_native_instruction_share);
    machine_apply_header_region();   /* local change: Japan-only carts see a Japanese console */
    gvdp_hd_enable(s_hd_requested);

    /* Audio arch overhaul: initialise our cycle-stamped YM2612 + PSG
     * instances. Safe to call on oracle too (init functions are idempotent
     * no-ops if stubs). */
    audio_mixer_init();
    audio_mixer_set_filter_bypass(g_app_config.audio_filter_bypass);
    /* Fixed before the first drain. The existing shadow opt-in remains the
     * feature switch; unavailable workers and diagnostic off use serial. */
    if(!benchmark_frames && fm_shadow_enabled()){
        const char *mode=getenv("GENESIS_ENGINE_WORKERS");
        if(!mode || (strcmp(mode,"off") && strcmp(mode,"0"))){
            s_shadow_worker=genesis_worker_create();
            if(s_shadow_worker){
                audio_mixer_set_shadow_executor(execute_shadow_jobs,s_shadow_worker);
                atexit(shadow_worker_cleanup);
            }
        }
    }
    audio_obs_init();
    color_lut_setup();   /* present-time screen-color LUT (default raw passthrough) */
    /* widescreen_setup() was hoisted above window creation (it sizes the 16:9
     * window); nothing else here depends on it. */

    /* g_rom is populated now (glue_init). */
    gbus_sram_setup(&g_machine.bus, (uint32_t)rom_raw_len);
    /* Per-game SRAM override for lock-on carts whose header carries no "RA"
     * marker (S3&K combined, standalone S&K). No-op when the header already
     * declared SRAM or the spec leaves sram_start at 0. */
    gbus_sram_set_geometry(&g_machine.bus,
                           g_game_spec.sram_start, g_game_spec.sram_end,
                           (uint32_t)rom_raw_len);
    runner_sram_init_and_load(rom_path);

#if GENESIS_HAS_RECOMP_NET
    genesis_identity_sha256(rom_raw, rom_raw_len, s_rom_sha256);
#endif
    if(!genesis_mod_initialize(g_game_spec.short_name,rom_raw,rom_raw_len)) {
        fputs("Cannot bind guarded mods to the verified original ROM\n",stderr);return 1;
    }
    free(rom_raw);   /* glue_init copied what it needs */

    /* TCP debug server â€” only if debug.ini exists next to the exe.
     * Port resolution (highest priority first):
     *   1. --port N                  command-line flag
     *   2. "port=N" in debug.ini     project-level config
     *   3. DEFAULT_DEBUG_PORT macro  compile-time default per build target
     *      (4378 native, 4379 oracle â€” set in CMakeLists.txt) */
    static int s_debug_enabled    = 0;
    if (cmd_server_is_paused()) s_debug_enabled = 1;
    int    debug_port_from_ini    = 0;
    double target_fps_from_ini    = 0.0;
    char   pacing_from_ini[32]    = {0};
    char   interlace_display_from_ini[32] = {0};
    {
        FILE *df = fopen(exe_relative("debug.ini"), "r");
        if (df) {
            s_debug_enabled = 1;
            char ln[256];
            while (fgets(ln, sizeof(ln), df)) {
                /* tolerant key=value parser; skips blanks/comments */
                char *eq = strchr(ln, '=');
                if (!eq) continue;
                *eq = '\0';
                char *k = ln, *v = eq + 1;
                while (*k == ' ' || *k == '\t') k++;
                char *ke = k + strlen(k);
                while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                *ke = '\0';
                while (*v == ' ' || *v == '\t') v++;
                /* Strip trailing whitespace from value too. */
                char *ve = v + strlen(v);
                while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' ||
                                  ve[-1] == '\r' || ve[-1] == '\n')) ve--;
                *ve = '\0';
                if      (strcmp(k, "port")       == 0) debug_port_from_ini = atoi(v);
                else if (strcmp(k, "target_fps") == 0) target_fps_from_ini = atof(v);
                else if (strcmp(k, "pacing")     == 0)
                    strncpy(pacing_from_ini, v, sizeof(pacing_from_ini) - 1);
                else if (strcmp(k, "interlace_display") == 0)
                    strncpy(interlace_display_from_ini, v, sizeof(interlace_display_from_ini) - 1);
            }
            fclose(df);
        }
    }
    {
        const char *chosen = interlace_display_cli ? interlace_display_cli :
            (interlace_display_from_ini[0] ? interlace_display_from_ini : NULL);
        if (chosen)
            set_interlace_display_mode(chosen);
        fprintf(stderr, "[display] interlace_display=%s\n",
                s_interlace_display_mode == INTERLACE_DISPLAY_RAW ? "raw" : "tv");
    }
    /* --target-fps wins over debug.ini, which wins over default 59.94. */
    double target_fps = (target_fps_cli > 0.0)     ? target_fps_cli :
                        (target_fps_from_ini > 0.0) ? target_fps_from_ini :
                                                       (60000.0 / 1001.0);  /* NTSC */
    fprintf(stderr, "[pacer] target frame rate: %.4f fps\n", target_fps);
    int debug_port = debug_port_cli ? debug_port_cli :
                     (debug_port_from_ini ? debug_port_from_ini :
                      DEFAULT_DEBUG_PORT);
    if (s_debug_enabled)
        cmd_server_init(debug_port);

#ifdef GENESIS_COSIM
    /* Differential co-simulation: bring up the lockstep TCP server + checkpoint
     * machinery BEFORE the first 68K instruction runs (env GENESIS_COSIM_PORT /
     * _STRIDE / _CLOCK). Only built into the genesis-cosim target. */
    cosim_init();
#endif

#if SONIC_REVERSE_DEBUG
    /* Always-on Tier 1 store ring â€” install before the first 68K
     * instruction so probes have full coverage from boot without any
     * arm-then-attach sequence. Per the global ring-buffer rule:
     * observation must not require timing or pre-arming. */
    { extern void rdb_autostart(void); rdb_autostart(); }
#endif

    /* Pacing resolution: --pacing wins over debug.ini, which wins over
     * the compiled default in glue.c (CYCLE_ACCURATE since the cycle-
     * tables fix made the per-instruction cycle counts exact). */
    {
        const char *chosen = pacing_cli ? pacing_cli :
                             (pacing_from_ini[0] ? pacing_from_ini : NULL);
        if (chosen) {
            if (strcmp(chosen, "accurate") == 0)
                g_pacing_mode = GLUE_PACING_CYCLE_ACCURATE;
            else if (strcmp(chosen, "fiber") == 0)
                g_pacing_mode = GLUE_PACING_FIBER_FULL;
            else
                fprintf(stderr, "[pacing] unknown mode '%s' â€” using compiled default\n",
                        chosen);
        }
        fprintf(stderr, "[pacing] mode=%s\n",
                g_pacing_mode == GLUE_PACING_CYCLE_ACCURATE ? "accurate" : "fiber");
    }

    /* --mem-write-log: arm the memory-write logger BEFORE the first frame.
     * Spec format: "0xFFF001,0xFFF002,0xFFF009[@FRAMES]".  Output file name
     * mirrors the TCP convention so the comparator picks it up unchanged. */
    if (mem_write_log_spec) {
        uint32_t addrs_lo[32];
        uint32_t addrs_hi[32];
        int n_addrs = 0;
        int frames = 0;
        char buf[256];
        strncpy(buf, mem_write_log_spec, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        char *at = strchr(buf, '@');
        if (at) { *at = '\0'; frames = atoi(at + 1); }
        char *tok = strtok(buf, ",");
        while (tok && n_addrs < 32) {
            char *dash = strchr(tok, '-');
            addrs_lo[n_addrs] = (uint32_t)strtoul(tok, NULL, 0);
            addrs_hi[n_addrs] = dash ? (uint32_t)strtoul(dash + 1, NULL, 0)
                                     : addrs_lo[n_addrs];
            n_addrs++;
            tok = strtok(NULL, ",");
        }
        const char *path =
            exe_relative("mem_write_log_native.log");
        if (!cmd_server_mem_write_log_start_ranges(addrs_lo, addrs_hi, n_addrs, frames, path))
            fprintf(stderr, "[MEM-WRITE-LOG] failed to arm (spec=%s)\n", mem_write_log_spec);
    }

    if (capture_state && !runner_load_state_file(capture_state)) {
        fprintf(stderr, "[capture] --load-state failed: %s\n", capture_state);
        return 2;
    }
    if (wav_path) {
        extern int audio_wav_start(const char *);
        if (audio_wav_start(wav_path) != 0)
            fprintf(stderr, "[WAV] failed to open %s\n", wav_path);
    }

    if (framelog_path)
        s_framelog_file = fopen(framelog_path, "w");

    if (yield_log) {
        extern FILE *g_yield_log_file;
        /* File streaming is an explicit development capture. A buffered
         * fprintf eventually calls WriteFile on the game fiber; busy disks
         * have blocked this for >1 second during normal gameplay. The frame
         * and host timing rings remain the default retrospective evidence. */
        const char *yp = getenv("GENESIS_YIELD_LOG");
        if (!yp || !*yp || !strcmp(yp, "1")) yp = exe_relative("yield_log_native.log");
        g_yield_log_file = fopen(yp, "w");
        if (g_yield_log_file) {
            fprintf(g_yield_log_file, "# frame cycle_acc v_vblank_count vbla_routine\n");
            fprintf(stderr, "[yield-log] writing %s\n", yp);
        } else {
            fprintf(stderr, "[yield-log] cannot open %s\n", yp);
        }
    }

    /* --- Save state (quick & dirty: snapshot the entire machine struct).
     * Oracle/hybrid only; the own backend has the GROWNS file states. --- */

    /* --- Main loop --- */
    rb_probe_set_resim_hooks(&s_resim_hooks);
    if (s_digest_every < 0) {
        const char *de = getenv("GENESIS_RB_DIGEST_EVERY");
        s_digest_every = de && de[0] && de[0] != '0';
    }
    /* The cold machine: the state a fresh process has before its first tick
     * (after glue/machine init and the battery-save load). A rematch or an
     * offline Play after netplay restores it in-process (genesis_session_reset:
     * NETPLAY.md section 3, every session starts from a deterministic cold
     * boot), so nothing a previous session left behind reaches the next. */
    {
#if RECOMP_LAUNCHER
        const RecompLauncherCModProvider *p=app_config_video_mods(g_game_spec.video,settings_ini);
        if(g_game_spec.mods)p=g_game_spec.mods(p);
#else
        const struct RecompLauncherCModProvider *p=NULL;
#endif
        if(!replay_path && !genesis_replay_mods(p,NULL)) {
            fprintf(stderr,"[feedback-replay] cannot capture effective mod settings; capture disabled\n");
            g_app_config.replay_diagnostics=0;
        }
        if(!genesis_replay_init(*s_data_dir?s_data_dir:s_exe_dir,replay_path,replay_rom_crc,rom_raw_len,
            replay_path?sram_buf():s_sram_boot_image,sram_size(),s_sram_loaded_at_boot,settings_ini,replay_view)) {genesis_replay_shutdown();return 1;}
        free(s_sram_boot_image);s_sram_boot_image=NULL;
    }
    genesis_session_capture_cold();
    s_pm_rom_path = rom_path;   /* Local change: ESC menu Reset game */
    if (!benchmark_frames && !runtime_measure_frames)   /* Local change: cheats */
        genesis_cheats_load(exe_relative(""), rom_path, g_game_spec.display_name);
    int session_round = 1;
session_begin:;
#if GENESIS_HAS_RECOMP_NET
    if (netplay_config.enabled && g_game_spec.netplay_allowed && !g_game_spec.netplay_allowed()) {
        fprintf(stderr, "genesis_netplay: this local enhancement/roster is not supported online\n");
        return 1;
    }
    genesis_netplay_set_tick_runner(netplay_replay_tick);
    if (session_round == 1 && genesis_host_lobby_selftest_role()) {
        RecompLauncherCNetplayLaunch l;
        const char *f = getenv("GENESIS_LOBBY_SELFTEST_FRAMES");
        s_netplay_match_frames = f && f[0] ? (uint32_t)atoi(f) : 1200u;
        if (!getenv("GENESIS_LOBBY_SELFTEST_PREBOOT")) {
            genesis_netplay_set_local_session_config(local_session_config());
            if (genesis_host_lobby_selftest_room(1, &l) != 0) return 3;
            if (genesis_host_lobby_config_from_launch(&l, &netplay_config) != 0) return 3;
        }
    }
    if (netplay_config.enabled) {
        const GenesisSessionConfig *sc;
        genesis_netplay_set_local_session_config(local_session_config());
        sc = genesis_netplay_session_config();
        /* Apply the settled session configuration (the host's, online). */
        if (game_video_has_viewport(g_game_spec.video) && !g_game_spec.video->configure(sc->video[0] ? sc->video : "off")) {
            fprintf(stderr, "genesis_netplay: cannot run the host's custom-video mode (%s) â€” refusing\n",
                    sc->video);
            return 1;
        }
        s_ws_user_on = sc->ws_on;
        if (sc->ws_on && sc->ws_cells) s_ws_user_cells = sc->ws_cells;
        if (g_game_spec.netplay_config_adopt && g_game_spec.netplay_config_adopt(sc->game) != 0) {
            fprintf(stderr, "genesis_netplay: cannot run the host's configuration (%s) â€” refusing\n",
                    sc->game);
            return 1;
        }
        {
            /* Simulation-affecting developer knobs, sealed verbatim. */
            static const char *const knob_env[] = {
                "GENESIS_INTERLEAVE_IRQ",
                "GENESIS_MIXER_NO_SPREAD", "GENESIS_MIXER_NO_PAIRGUARD",
                "GENESIS_MIXER_NO_LEFTOVER", "GENESIS_MIXER_NO_CLAMP",
                "GENESIS_COSIM_WAITVBL_PC" };
            char knobs[256];
            int n = snprintf(knobs, sizeof knobs, "pacing=%d", (int)g_pacing_mode);
            for (unsigned k = 0; k < sizeof knob_env / sizeof knob_env[0]; k++) {
                const char *v = getenv(knob_env[k]);
                if (v && v[0] && n > 0 && (size_t)n < sizeof knobs)
                    n += snprintf(knobs + n, sizeof knobs - (size_t)n, " %s=%s", knob_env[k] + 8, v);
            }
            genesis_netplay_set_engine_knobs(knobs);
        }
        genesis_netplay_config_seal();
        genesis_netplay_set_identity(genesis_identity_build_fp(), s_rom_sha256);
        genesis_netplay_set_sram(sram_battery_present() ? sram_buf() : NULL,
                                 sram_battery_present() ? (uint32_t)sram_size() : 0u);
        if (rb_probe_armed())
            fprintf(stderr, "genesis_netplay: GENESIS_RB_PROBE ignored online (it would simulate "
                            "ticks the peers never see)\n");
    }
    if (netplay_config.enabled) {
        /* Online refusals (NETPLAY.md sections 3, 4 and 6): a script that
         * mutates the machine, and TCP execution control. Quickstates, turbo,
         * rewind-style debugger frames and the view-mode toggle are refused
         * at their call sites; wall-clock audio catch-up does not exist in
         * this runner (audio is a pure consumer: audio_flush queues what the
         * tick produced and never drives the simulation). */
        if (input_script_active() && input_script_mutates_state()) {
            fprintf(stderr, "genesis_netplay: this input script writes RAM or loads/saves "
                            "state; refused online (input-only scripts are allowed)\n");
            return 1;
        }
        { extern int (*g_cmd_server_online)(void); g_cmd_server_online = genesis_netplay_active; }
    }
    if (netplay_config.enabled && genesis_netplay_start(&netplay_config) != 0) {
        fprintf(stderr, "genesis_netplay: failed to start session\n");
        return 1;
    }
#endif
    (void)window_pump_init(window);
    window_pump_set_modal_callback(audio_set_host_modal);
    int running = 1;
    int window_close_requested = 0;
    int turbo   = start_turbo;   /* F5 toggles turbo (uncapped frame rate, no audio) */
    uint32_t prev_overlay_pad = 0;
    genesis_local_states_configure(*s_data_dir?s_data_dir:s_exe_dir, g_app_config.rewind_enabled &&
                                   (!g_game_spec.state_unavailable_reason ||
                                    !g_game_spec.state_unavailable_reason()),
                                   g_app_config.rewind_depth,
                                   g_app_config.rewind_interval);
    audio_set_playback_enabled(!turbo && !cmd_server_is_paused());
    uint32_t frame_num = 0;
    HostTiming host_timing = {0};
    const Uint64 host_perf_freq = SDL_GetPerformanceFrequency();
    int      mode_prev = -1;     /* --hash-on-mode: last Game_Mode seen (-1 = none yet) */
    uint32_t mode_seq  = 0;      /* --hash-on-mode: transition sequence counter */
    const Uint64 perf_frequency = SDL_GetPerformanceFrequency();
    FramePacer frame_pacer;
    frame_pacer_init(&frame_pacer, perf_frequency, target_fps);
    PresentationClock presentation_clock={0};
    uint32_t *interpolation_image=NULL;size_t interpolation_capacity=0;
    uint64_t presentation_count=0,interpolation_count=0;
    int presentation_vsync=-1;
    GENESIS_SDL_RENDERER_INFO initial_renderer_info={0};GENESIS_SDL_GET_RENDERER_INFO(renderer,&initial_renderer_info);
    int original_vsync=(initial_renderer_info.flags&GENESIS_SDL_RENDERER_PRESENTVSYNC)!=0;
    const char *presentation_trace_path=getenv("GENESIS_PRESENT_TRACE");
    FILE *presentation_trace=presentation_trace_path && *presentation_trace_path?fopen(presentation_trace_path,"w"):NULL;
    if(presentation_trace)fputs("guest_tick,present,phase,interpolated,counter,hash\n",presentation_trace);
    const char *presentation_snap=getenv("GENESIS_PRESENT_SNAP");
    const char *presentation_snap_at=getenv("GENESIS_PRESENT_SNAP_FRAME");
    uint64_t presentation_snap_frame=presentation_snap_at?strtoull(presentation_snap_at,NULL,10):0;
    Uint64 benchmark_start = (benchmark_frames || runtime_measure_frames) ? SDL_GetPerformanceCounter() : 0;
    double benchmark_cpu_start =
        (benchmark_frames || runtime_measure_frames) ? benchmark_process_cpu_seconds() : 0.0;
    uint64_t benchmark_cycles_start =
        (benchmark_frames || runtime_measure_frames) ? benchmark_process_cpu_cycles() : 0;
    genesis_stage_begin();
#if GENESIS_STANDARD_REVIEW
    if(!standard_review_begin(&frame_num))return 1;
#endif

    while (running) {
        if (max_frames && frame_num >= max_frames) break;
#if GENESIS_HAS_RECOMP_NET
        if (s_offline_after_netplay && frame_num >= s_netplay_match_frames) break;
#endif
        Uint64 phase_start=SDL_GetPerformanceCounter();
        Uint64 frame_start=phase_start;
        uint32_t phase_us[9]={0};
        Uint64 pacer_wait_ticks=0;   /* Local change: timer waits, for the performance overlay */
        int vsync_lock=0;            /* Local change: refreshes per guest frame this frame */
#define FRAME_PHASE(n) do { Uint64 now=SDL_GetPerformanceCounter(); phase_us[n]=(uint32_t)((now-phase_start)*1000000ull/host_perf_freq); phase_start=now; } while (0)

        runner_sram_complete(1); /* before guest progress or session/input changes */
#if GENESIS_STANDARD_REVIEW
        recomp_review_poll(s_standard_review);
        if(s_review_quit){running=0;break;}
#endif

        /* Poll TCP debug server */
        CmdResult cmd_cr = {0};
        if (s_debug_enabled) cmd_cr = cmd_server_poll();
        if (cmd_cr.should_quit) { running = 0; break; }
        if (cmd_cr.input_override) {
            s_tcp_input_active = 1;
            s_tcp_input_keys = cmd_cr.input_keys;
        }
        if (cmd_cr.input_release) {
            s_tcp_input_active = 0;
            s_tcp_input_keys = 0;
        }
        /* run_extra_frames handled after normal frame */

        /* Explicit offline review holds execution; bounded steps instead
         * complete the normal scripts/audio/bookkeeping/presentation path. */
        if ((cmd_server_is_paused() && !cmd_server_owner_review_can_advance()
#if GENESIS_STANDARD_REVIEW
            || s_review_paused
#endif
            )
#if GENESIS_HAS_RECOMP_NET
            && !genesis_netplay_active()   /* no pause online: it is refused at the server */
#endif
            ) {
            audio_set_playback_enabled(0);
            frame_pacer_reset(&frame_pacer);
            presentation_clock_reset(&presentation_clock);
            perf_overlay_reset();   /* Local change: a pause is not a frame */
            cancel_load_hold();
            SDL_Event pev;
            while (window_poll_event(&pev)) {
                load_hold_event(&pev, window);
                (void)gamepad_consume_quickload();
                if (pev.type == SDL_QUIT) { running = 0; window_close_requested = 1; break; }
            }
            if (!running) break;
            SDL_Delay(5);
            continue;   /* re-check at loop top */
        }

        int overlay_request = 0;
        int pause_request = 0;   /* Local change: ESC menu */
        SDL_Event ev;
        while (window_poll_event(&ev)) {
#if defined(__ANDROID__) || defined(__SWITCH__)
            rp_event(&platform_host, &ev);
#endif
            if(ev.type==SDL_RENDER_TARGETS_RESET||ev.type==SDL_RENDER_DEVICE_RESET) {
                genesis_hd_gpu_destroy(hd_gpu);hd_gpu=NULL;hd_checked=0;
                SDL_DestroyTexture(s_load_hold_texture);s_load_hold_texture=NULL;
            }
            load_hold_event(&ev, window);
            cursor_autohide_update(window, &ev);   /* Local change */
#if RECOMP_LAUNCHER && defined(RECOMP_RUNTIME_UI_HAS_POINTER)
            if (runtime_ui_pointer_event(renderer,&ev,s_screen_width==256?320:s_screen_width,s_screen_height)) continue;
#endif
#if RECOMP_LAUNCHER
            if (recomp_runtime_ui_is_open(s_runtime_ui.ui))
                (void)gamepad_consume_quickload();
#ifdef __SWITCH__
            if (ev.type == SDL_CONTROLLERBUTTONDOWN && ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                cancel_load_hold();
                recomp_runtime_ui_handle_input(s_runtime_ui.ui, RECOMP_RUNTIME_UI_INPUT_TOGGLE, 1, 0);
                continue;
            }
#endif
            if (ev.type == SDL_KEYDOWN && (GENESIS_SDL_KEY_SYM(ev.key) == SDLK_ESCAPE || GENESIS_SDL_KEY_SYM(ev.key) == SDLK_AC_BACK) && !recomp_runtime_ui_is_open(s_runtime_ui.ui)) {
                cancel_load_hold();
                recomp_runtime_ui_open(s_runtime_ui.ui); continue;
            }
            if (recomp_runtime_ui_is_open(s_runtime_ui.ui) && (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP)) {
                int k = runtime_ui_key(GENESIS_SDL_KEY_SYM(ev.key)); if (k >= 0) recomp_runtime_ui_handle_input(s_runtime_ui.ui, k, ev.type == SDL_KEYDOWN, ev.key.repeat);
                continue;
            }
#endif
            if (ev.type == SDL_QUIT) { running = 0; window_close_requested = 1; break; }
            if (ev.type == SDL_KEYDOWN) {
                /* Local change: STATE BROWSER / REWIND keys (Controls; F7 / F8). */
                if (!ev.key.repeat && !(GENESIS_SDL_KEY_MOD(ev.key) & (KMOD_SHIFT | KMOD_CTRL)) &&
                    g_input_map.shortcuts.states_key > 0 &&
                    (int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.states_key) {
                    overlay_request = 2; continue;
                }
                if (!ev.key.repeat && !(GENESIS_SDL_KEY_MOD(ev.key) & (KMOD_SHIFT | KMOD_CTRL)) &&
                    g_input_map.shortcuts.rewind_key > 0 &&
                    (int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.rewind_key) {
                    overlay_request = 1; continue;
                }
#if !RECOMP_LAUNCHER
                /* Local change: ESC opens the in-game menu (pause_menu.c)
                 * instead of quitting; Quit game is in the menu. Online the
                 * menu would stall the peers, so ESC still quits there. */
                if ((int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.menu_key) {   /* OPEN MENU key */
                    if (!ev.key.repeat && !pm_netplay()) { pause_request = 1; continue; }
                    if (pm_netplay()) { running = 0; window_close_requested = 1; break; }
                    continue;
                }
#endif

                /* Fullscreen toggle: F11, Alt+Enter, or Cmd/Ctrl+F.
                 * FULLSCREEN_DESKTOP keeps the desktop resolution and lets
                 * SDL_RenderSetLogicalSize letterbox the 320Ã—224 image. */
                {
                    SDL_Keymod mod = GENESIS_SDL_KEY_MOD(ev.key);
                    int alt_enter = (GENESIS_SDL_KEY_SYM(ev.key) == SDLK_RETURN) &&
                                    (mod & KMOD_ALT);
                    int cmd_f = (GENESIS_SDL_KEY_SYM(ev.key) == SDLK_f) &&
                                (mod & (KMOD_GUI | KMOD_CTRL));
                    int fs_key = g_input_map.shortcuts.fs_key > 0 &&   /* Local change: FULLSCREEN key */
                                 (int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.fs_key;
                    if (!ev.key.repeat && (fs_key || alt_enter || cmd_f)) {
                        /* Toggle between windowed and the CONFIGURED fullscreen
                         * mode (2 = exclusive, otherwise borderless-desktop) so
                         * the hotkey respects the launcher's tri-state choice.
                         * SDL_WINDOW_FULLSCREEN_DESKTOP contains the
                         * SDL_WINDOW_FULLSCREEN bit, so one mask covers both. */
                        Uint32 is_fs = SDL_GetWindowFlags(window) &
                                       GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
                        Uint32 want = (g_app_config.fullscreen == 2)
                                          ? SDL_WINDOW_FULLSCREEN
                                          : GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
                        GENESIS_SDL_SET_WINDOW_FULLSCREEN(window, genesis_android_fullscreen_flags(is_fs ? 0 : want));
                        update_render_logical_size(renderer);
                        continue;   /* don't also treat Enter/F-key as a save slot */
                    }
                }

                /* Local change: the SAVE STATE / LOAD STATE keys bound in the
                 * pause menu use its STATE SLOT. Saving is immediate; loading
                 * is a 1.5 second hold, like F1-F9 and the controller. */
                if (!ev.key.repeat && GENESIS_SDL_KEY_SCANCODE(ev.key) != SDL_SCANCODE_UNKNOWN &&
                    ((int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.save_key ||
                     (int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.load_key)) {
                    int is_save = (int)GENESIS_SDL_KEY_SCANCODE(ev.key) == g_input_map.shortcuts.save_key;
                    char slot_name[48];
                    snprintf(slot_name, sizeof(slot_name), "native_save_%d.bin", g_app_config.state_slot);
                    if (pm_netplay() || input_gameplay_blocked()) {
                    } else if (is_save) {
                        cancel_load_hold();
                        if (runner_save_state_file(slot_name) && !g_game_spec.state_size)
                            genesis_local_states_slot_saved(g_app_config.state_slot);
                    } else if (!s_load_hold.source && s_load_hold_focused &&
                               (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS)) {
                        genesis_load_hold_begin(&s_load_hold, GENESIS_LOAD_HOLD_KEYBOARD,
                                                g_app_config.state_slot, SDL_GetTicks64());
                        s_load_key = GENESIS_SDL_KEY_SYM(ev.key);
                    }
                    continue;
                }

                /* Shift+F1-F9 saves; hold F1-F9 for 1.5 seconds to load.
                 * Unmodified F7/F8 above retain their browser shortcuts. */
                {
                    int slot = -1;
                    if (GENESIS_SDL_KEY_SYM(ev.key) >= SDLK_F1 && GENESIS_SDL_KEY_SYM(ev.key) <= SDLK_F9)
                        slot = GENESIS_SDL_KEY_SYM(ev.key) - SDLK_F1 + 1;
                    if (slot >= 1 && slot <= 9) {
                        int is_save = (GENESIS_SDL_KEY_MOD(ev.key) & KMOD_SHIFT) != 0;
                        char slot_name[48];
                        snprintf(slot_name, sizeof(slot_name), "native_save_%d.bin", slot);
#if GENESIS_HAS_RECOMP_NET
                        if (genesis_netplay_active()) {
                            fprintf(stderr, "genesis_netplay: save/load disabled during netplay\n");
                        } else
#endif
                        if (is_save) {
                            cancel_load_hold();
                            if (runner_save_state_file(slot_name) && !g_game_spec.state_size)
                                genesis_local_states_slot_saved(slot);
                        }
                        else if (!ev.key.repeat && !s_load_hold.source &&
                                 s_load_hold_focused &&
                                 !input_gameplay_blocked() &&
                                 (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS)) {
                            genesis_load_hold_begin(&s_load_hold, GENESIS_LOAD_HOLD_KEYBOARD,
                                                    slot, SDL_GetTicks64());
                            s_load_key = GENESIS_SDL_KEY_SYM(ev.key);
                        }
                    }
                }
                /* [SND-TRACE] Ctrl+F12 = dump the sound-command lifecycle ring AND
                 * the [CHIP-TRACE] FM/PSG register-write stream, coincidentally
                 * so the two snapshots line up for native-vs-oracle A/B. */
                /* Local change: F10 switches the performance overlay. */
                if (GENESIS_SDL_KEY_SYM(ev.key) == SDLK_F10 && !ev.key.repeat) {
                    g_app_config.perf_overlay = !g_app_config.perf_overlay;
                    fprintf(stderr, "[perf] overlay %s\n", g_app_config.perf_overlay ? "on" : "off");
                    if (!app_config_save(exe_relative("settings.ini")))
                        fprintf(stderr, "[NOTE] Could not save runtime settings.ini\n");
                }
                if (GENESIS_SDL_KEY_SYM(ev.key) == SDLK_F12 && !ev.key.repeat) {
                    if (GENESIS_SDL_KEY_MOD(ev.key) & KMOD_CTRL) {
                        /* chip_ring = shared stream (both builds); snd_ring = own only. */
                        { extern void chip_trace_dump(const char *path); chip_trace_dump("chip_ring.txt"); }
                        { extern void snd_trace_dump(const char *path); snd_trace_dump("snd_ring.txt"); }
                    } else {
                        save_title_screen();   /* Local change: title screen beside the port's folder */
                    }
                }
            }
        }

#if defined(__ANDROID__) || defined(__SWITCH__)
        if (!rp_poll(&platform_host)) { running = 0; window_close_requested = 1; }
#endif
        if (!running) break; /* Close must not execute another game/render tick. */
#ifdef __SWITCH__
        if (platform_host.suspended) { SDL_Delay(16); continue; }
#endif
        gamepad_retry_open();   /* Local change: pads refused at startup */
#if RECOMP_LAUNCHER && defined(__SWITCH__)
        runtime_ui_gamepad_poll(s_runtime_ui.ui, &s_runtime_ui_pad,
                                gamepad_overlay_mask(), SDL_GetTicks64());
#endif
        cursor_autohide_update(window, NULL);   /* Local change */
        {
            uint32_t pad = gamepad_overlay_mask();
            uint32_t menu = GP_OVERLAY_BACK | GP_OVERLAY_RB;
            uint32_t rewind = GP_OVERLAY_BACK | GP_OVERLAY_R3;
            int shortcuts=g_input_map.shortcuts.enabled&&(g_input_map.p[0].device&INPUT_DEV_GAMEPAD);
            if (shortcuts && g_input_map.shortcuts.rewind_button==INPUT_SHORTCUT_ORIGINAL &&
                (pad & rewind) == rewind && (prev_overlay_pad & rewind) != rewind)
                overlay_request = 1;
            else if (shortcuts && g_input_map.shortcuts.states_button==INPUT_SHORTCUT_ORIGINAL &&
                     (pad & menu) == menu && (prev_overlay_pad & menu) != menu)
                overlay_request = 2;
            prev_overlay_pad = pad;
            /* Local change: player 1 controller buttons bound to OPEN MENU,
             * STATE BROWSER and FULLSCREEN (Controls), on press. */
            {
                static uint32_t s_prev_hk = 0;
                const InputShortcuts *hs = &g_input_map.shortcuts;
                uint32_t hk = 0;
                if (gamepad_p1_button_held(hs->menu_button)) hk |= 1u;
                if (shortcuts && hs->states_button >= 0 && gamepad_p1_button_held(hs->states_button)) hk |= 2u;
                if (gamepad_p1_button_held(hs->fs_button)) hk |= 4u;
                uint32_t press = hk & ~s_prev_hk;
                s_prev_hk = hk;
                if (press && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS)) {
                    if ((press & 1u) && !pm_netplay()) pause_request = 1;
                    if ((press & 2u) && !overlay_request && !input_gameplay_blocked()) overlay_request = 2;
                    if (press & 4u) {
                        Uint32 is_fs = SDL_GetWindowFlags(window) & GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
                        Uint32 want = (g_app_config.fullscreen == 2) ? SDL_WINDOW_FULLSCREEN
                                                                     : GENESIS_SDL_WINDOW_FULLSCREEN_DESKTOP;
                        GENESIS_SDL_SET_WINDOW_FULLSCREEN(window, genesis_android_fullscreen_flags(is_fs ? 0 : want));
                        update_render_logical_size(renderer);
                    }
                }
            }
            int rewind_press=gamepad_consume_rewind(),state_press=0;
            if(g_input_map.shortcuts.selector) {
                int save=gamepad_consume_quicksave(),load=gamepad_consume_quickload();
                state_press=save||load;
            }
            if(!overlay_request && !input_gameplay_blocked() && s_load_hold_focused &&
               (SDL_GetWindowFlags(window)&SDL_WINDOW_INPUT_FOCUS)) {
                if(rewind_press)overlay_request=1;
                else if(state_press)overlay_request=2;
            }
        }
        if (pause_request) {   /* Local change: in-game ESC menu */
            PauseMenuResult pr = pause_menu_modal(renderer, texture, &running, turbo);
            prev_overlay_pad = gamepad_overlay_mask();
            perf_overlay_reset();   /* Local change: the time in the menu is not a frame */
            if (pr == PM_RESULT_QUIT) { running = 0; window_close_requested = 1; break; }
            if (pr == PM_RESULT_OPEN_REWIND) overlay_request = 1;
            else if (pr == PM_RESULT_OPEN_STATES) overlay_request = 2;
            else continue;
        }
        if (overlay_request) {
#if GENESIS_HAS_RECOMP_NET
            if (!genesis_netplay_active())
#endif
            {
                int opened = overlay_request == 1 ? genesis_local_states_open_rewind()
                                                  : genesis_local_states_open_menu();
                if (opened && overlay_request != 1)   /* Local change: opens on the STATE SLOT */
                    genesis_local_states_select(g_app_config.state_slot);
                if (opened) {
                    local_states_modal(renderer, texture, &running, turbo);
                    /* Local change: the slot chosen in the browser is the STATE SLOT from now on */
                    if (overlay_request != 1 && genesis_local_states_menu_slot() &&
                        genesis_local_states_menu_slot() != g_app_config.state_slot) {
                        g_app_config.state_slot = genesis_local_states_menu_slot();
                        if (!app_config_save(exe_relative("settings.ini")))
                            fprintf(stderr, "[NOTE] Could not save settings.ini\n");
                    }
                    perf_overlay_reset();   /* Local change */
                    if (!running) { window_close_requested = 1; break; }
                    prev_overlay_pad = gamepad_overlay_mask();
                    continue;
                }
            }
        }

#if RECOMP_LAUNCHER
        input_set_gameplay_blocked(recomp_runtime_ui_is_open(s_runtime_ui.ui));
#if defined(__ANDROID__) || defined(__SWITCH__)
        rp_gameplay(&platform_host, !recomp_runtime_ui_is_open(s_runtime_ui.ui) && !genesis_local_states_is_open());
#endif
#endif

        /* LB saves immediately. RB starts a continuous hold to load slot 1;
         * only a new press starts it, never a menu exit or a key repeat. */
        {
            int save_slot = gamepad_consume_quicksave();
            int load_slot = gamepad_consume_quickload();
            if ((save_slot || load_slot) && !input_gameplay_blocked()) {
                int slot = save_slot ? save_slot : load_slot;
                if (!g_input_map.shortcuts.selector) slot = g_app_config.state_slot;   /* Local change: menu STATE SLOT */
                char slot_name[48];
                snprintf(slot_name, sizeof(slot_name), "native_save_%d.bin", slot);
#if GENESIS_HAS_RECOMP_NET
                if (genesis_netplay_active())
                    fprintf(stderr, "genesis_netplay: quicksave/load disabled during netplay\n");
                else
#endif
                if (save_slot) {
                    cancel_load_hold();
                    if (runner_save_state_file(slot_name) && !g_game_spec.state_size)
                        genesis_local_states_slot_saved(slot);
                }
                else if (s_load_hold_focused &&
                         (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS))
                    genesis_load_hold_begin(&s_load_hold, GENESIS_LOAD_HOLD_PAD,
                                            slot, SDL_GetTicks64());
            }
        }

        /* Local change: settings.ini [controller.states] load_hold. */
        genesis_load_hold_set_duration_ms((unsigned)(g_app_config.load_hold * 1000.0f + 0.5f));
        if (s_load_hold.source) {
            int allowed = s_load_hold_focused && !input_gameplay_blocked() &&
                          (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS);
#if GENESIS_HAS_RECOMP_NET
            if (genesis_netplay_active()) allowed = 0;
#endif
            int held = s_load_hold.source == GENESIS_LOAD_HOLD_PAD
                ? gamepad_quickload_held()
                : !(SDL_GetModState() & KMOD_SHIFT);
            int slot = genesis_load_hold_update(&s_load_hold, SDL_GetTicks64(), held, allowed);
            if (slot) {
                char slot_name[48];
                snprintf(slot_name, sizeof(slot_name), "native_save_%d.bin", slot);
                runner_load_state_file(slot_name);
            }
        }

        /* Hold for turbo: the FAST FORWARD key (default Tab) or controller
         * button (default Back on a 3-button pad). Local change: bindable in
         * the pause menu, Controls. */
        { const GENESIS_SDL_KEY_STATE *ks = SDL_GetKeyboardState(NULL);
          int ffk = g_input_map.shortcuts.ff_key;
          int held = !input_gameplay_blocked() &&
                     ((ffk > 0 && ffk < SDL_NUM_SCANCODES && ks[ffk]) || gamepad_turbo_held());
          turbo = held ? 1 : (start_turbo ? 1 : 0);
          if (runtime_measure_frames) turbo = 0;
#if GENESIS_HAS_RECOMP_NET
          if (genesis_netplay_active()) turbo = 0;
#endif
          audio_set_playback_enabled(!turbo && !cmd_server_is_paused());
          genesis_host_frame_priority(!turbo && !runtime_uncapped); }

#if GENESIS_HAS_RECOMP_NET
        if (genesis_netplay_active()) {
            s_stage_netplay_seen = 1;
            const GenesisStage net_stage = gstage_enter(GSTAGE_NETPLAY);
            uint32_t desync_tick = 0, local_hash = 0, remote_hash = 0;
            if (genesis_netplay_needs_local_sample())
                genesis_netplay_stage_local(
                    collect_pad_mask(genesis_netplay_input_player()));
            if (genesis_netplay_input_desync(&desync_tick, &local_hash, &remote_hash)) {
                fprintf(stderr,
                        "genesis_netplay: input desync tick=%u local=%08X remote=%08X\n",
                        desync_tick, local_hash, remote_hash);
                genesis_netplay_request_return_to_lobby();
            }
            /* The rollback driver's coordinated stop (SIGUSR1 in harnesses)
             * finished: leave. */
            if (genesis_netplay_quiesced()) {
                fprintf(stderr, "genesis_netplay: coordinated stop complete â€” leaving the match\n");
                s_netplay_match_over = 1;
                running = 0;
                gstage_leave(net_stage);
                continue;
            }
            /* Headless rounds end by draining at a fixed tick count. */
            if (s_netplay_match_frames && genesis_netplay_sim_tick() >= s_netplay_match_frames)
                genesis_netplay_request_quiesce();
            /* A peer that left (BYE / silence) ends the match; while the
             * driver drains it must keep polling on a dead session. */
            if (!genesis_netplay_rollback_active() || !genesis_netplay_draining())
                if (genesis_netplay_peer_disconnected(3000)) {
                    fprintf(stderr, "genesis_netplay: peer gone â€” ending the match\n");
                    genesis_netplay_request_return_to_lobby();
                }
            if (genesis_netplay_return_to_lobby_requested()) {
                const char *why = genesis_netplay_refusal();
                fprintf(stderr, "genesis_netplay: match over (%s) â€” return to lobby\n",
                        why ? why : "peer left or local request");
                s_netplay_match_over = 1;
                running = 0;
                gstage_leave(net_stage);
                continue;
            }
            if (!genesis_netplay_poll_admit()) {
                genesis_netplay_link_status(0, g_app_config.online_diagnostics);
                /* Wake as soon as peer UDP arrives. SDL_Delay(1) can stretch
                 * several milliseconds under two-process render/audio load,
                 * putting every input-confirm round trip outside the frame
                 * budget and visibly slowing the game. */
                genesis_netplay_wait_recv(1);
                gstage_leave(net_stage);
                continue;
            }
            genesis_netplay_link_status(1, g_app_config.online_diagnostics);
            gstage_leave(net_stage);
        }
#endif

        FRAME_PHASE(0);
        /* Zero accum buffers before Iterate(): PSG_Update (and FM_OutputSamples)
         * use += to accumulate into the provided buffer, not overwrite.
         * Without this, each frame adds to the previous frame's leftovers,
         * railing to maximum amplitude within a few frames (the "drone"). */
        memset(s_fm_accum,  0, s_fm_count  * 2 * sizeof(cc_s16l));
        memset(s_psg_accum, 0, s_psg_count *     sizeof(cc_s16l));
        s_fm_count  = 0;
        s_psg_count = 0;

        /* Single-threaded fiber loop:
         * 1. Run game code until WaitForVBlank yields
         * 2. Service VBlank: run handlers (palette DMA, joypad, PLC)
         * 3. Iterate: render VDP frame using updated state, generate audio
         *
         * Scanline interleave: game code runs INSIDE Iterate via DoCycles.
         * DoCycles switches to game fiber for each scanline's worth of
         * cycles. Game code and VDP rendering interleave naturally. */
        s_current_frame_for_input = frame_num;
        input_rapid_fire_tick();   /* Local change */
        genesis_cheats_frame(g_app_config.cheats_enabled && !pm_netplay());   /* Local change */
        {
          GenesisSimInput sim_in;
#if GENESIS_HAS_RECOMP_NET
          /* Online the tick reads PUBLISHED rows only (NETPLAY.md section 2). */
          if (genesis_netplay_active()) genesis_netplay_sim_input(&sim_in);
          else
#endif
          collect_sim_input(&sim_in);
          GenesisSimAudio sim_audio = {
              (int16_t *)s_fm_accum,  FM_ACCUM_FRAMES,  &s_fm_count,
              (int16_t *)s_psg_accum, PSG_ACCUM_FRAMES, &s_psg_count };
          GenesisSimHooks sim_hooks = { live_pre_raster, genesis_indexed_sink_adapter, &s_direct_pixels,
                                        live_post_drain, NULL, &s_custom_producer };
          int probing = rb_probe_armed()
#if GENESIS_HAS_RECOMP_NET
                        && !genesis_netplay_active()
#endif
                        ;
          if (probing) rb_probe_pre_tick();
#if GENESIS_HAS_RECOMP_NET
          Uint64 tick_t0 = SDL_GetPerformanceCounter();
#endif
          int completed = genesis_sim_step(&sim_in, &sim_audio, &sim_hooks);
#if GENESIS_HAS_RECOMP_NET
          if (genesis_netplay_rollback_active())
              genesis_netplay_rb_note_live_tick_us((uint32_t)((SDL_GetPerformanceCounter() - tick_t0) *
                                                   1000000ull / SDL_GetPerformanceFrequency()));
#endif
          if (completed && probing) rb_probe_post_tick();
          /* GENESIS_RB_DIGEST_EVERY=1 (offline, rb_sweep pre-flight): digest
           * every tick; the run must end on the undigested run's machine. */
          if (completed && s_digest_every) { GenesisRbDigest dd; genesis_rb_digest(&dd); }
          FRAME_PHASE(1);
          s_screen_width = game_video_output_width(&s_video_frame, gvdp_active_width(&g_machine.vdp));
          /* Output height doubles in interlace mode 2 (S2 2P split-screen);
           * the existing interlace display modes (tv squash / raw) take over
           * from here, same as the clownmdemu path. */
          s_screen_height = s_video_frame.height ? s_video_frame.height : gvdp_output_height(&g_machine.vdp);
          if (!completed) {                        /* reverse-debug quit */
              fprintf(stderr,genesis_replay_finished()?"[session] diagnostic replay completed\n":
                  "[session] tick stopped by the post-drain hook (reverse-debug quit)\n");
              running = 0; break;
          }
          FRAME_PHASE(7);
#ifdef GENESIS_COSIM
          /* Differential co-sim FRAME checkpoint. Own-backend: master_cycle is the
           * ruler. Oracle (pairing #2): no g_machine â€” use the wall-frame number
           * (both backends run one frame per checkpoint; the chain folds the
           * ordinal, so the clock value is report-only). */
          cosim_frame_checkpoint(g_machine.master_cycle);
#endif
        }
        check_ramdump();
#if GENESIS_HAS_RECOMP_NET
        genesis_netplay_finish_frame();
        {
            /* GENESIS_SCREENSHOT_AT_TICK=T (harness): the frame each peer
             * presents when its sim reaches T, with the digest of the state
             * it shows. Peers compare their PNGs; "SHOT t=T live=D" against
             * the confirmed "TIMELINE t=T d=D" says whether the frame showed
             * the agreed state or a prediction that was later corrected. */
            /* GENESIS_SCREENSHOT_AT_TICK=T[,T2,...] (up to 16 ticks). */
            static long shot_ticks[16];
            static int shot_n = -1, shot_i;
            if (shot_n < 0) {
                const char *e = getenv("GENESIS_SCREENSHOT_AT_TICK");
                shot_n = 0;
                for (const char *p = e; p && *p && shot_n < 16; ) {
                    shot_ticks[shot_n++] = atol(p);
                    p = strchr(p, ',');
                    if (p) p++;
                }
            }
            if (shot_i < shot_n && genesis_netplay_active() &&
                genesis_netplay_sim_tick() == (uint32_t)shot_ticks[shot_i]) {
                long shot_tick = shot_ticks[shot_i++];
                const char *base = getenv("GENESIS_SCREENSHOT_AT_EXIT");
                char path[600];
                GenesisRbDigest dd;
                genesis_rb_digest(&dd);
                snprintf(path, sizeof path, "%s.t%ld.png", base && base[0] ? base : "shot", shot_tick);
                runner_write_screenshot_file(path);
                fprintf(stderr, "SHOT t=%ld live=%08x path=%s\n", shot_tick,
                        genesis_rb_fold32(dd.master), path);
            }
        }
        if (genesis_netplay_active() && !genesis_netplay_rollback_active()) {
            const GenesisStage net_stage = gstage_enter(GSTAGE_NETPLAY);
            /* Delay-sync: kick off the next tick immediately. Audio mixing,
             * texture upload, and the blocking vsync present below then
             * overlap the peer's INPUT/CONFIRM work instead of serialising it
             * after vblank. (Rollback runs ahead of the wire by design and
             * admits once per loop at the top.) */
            if (genesis_netplay_needs_local_sample())
                genesis_netplay_stage_local(
                    collect_pad_mask(genesis_netplay_input_player()));
            (void)genesis_netplay_poll_admit();
            gstage_leave(net_stage);
        }
#endif

#ifdef GEN_DEV_TRACE
        /* [POLL-DIAG] measure how often the 256-poll bounded fallback fires
         * (own-backend vs oracle). Dev builds only. */
        {
            extern unsigned long g_z80poll_fallback_hits, g_z80poll_yields, g_spin_yields;
            if ((frame_num % 120u) == 0)
                fprintf(stderr, "[POLL-DIAG] frame=%u fallback_hits=%lu yields=%lu spin_yields=%lu\n",
                        (unsigned)frame_num, g_z80poll_fallback_hits, g_z80poll_yields,
                        g_spin_yields);
        }
#endif


        /* --framelog: works in ALL build modes */
        write_framelog(frame_num);

        /* [SND-TRACE] headless auto-dump: when --snd-dump-frame N is set, dump
         * both always-on rings once at frame N (no F12 needed for agent-driven
         * captures). Strip with the rest of the [SND-TRACE] diagnostics. */
        if (snd_dump_frame && frame_num == snd_dump_frame) {
            /* chip_ring is the SHARED dev-only stream (chip_trace.c) â€” both the
             * own backend and the oracle capture it, so dump in BOTH builds for
             * the native-vs-oracle stream diff. */
            { extern void chip_trace_dump(const char *path); chip_trace_dump("chip_ring.txt"); }
            { extern void snd_trace_dump(const char *path); snd_trace_dump("snd_ring.txt"); }
            { extern void z80_ram_dump(const char *path); z80_ram_dump("z80_ram.bin"); }
            fprintf(stderr, "[CHIP-TRACE] auto-dumped chip_ring at frame %u\n", (unsigned)frame_num);
        }

        /* [CHIP-TRACE] vint-triggered dump: fire once when vint_runcount reaches
         * the target. vint ($FFFE0C, big-endian longword) is the cross-backend
         * sync key â€” both builds reach a given vint at the SAME logical sound
         * state (unlike wall frame, which misaligns across native/oracle). */
        if (snd_dump_vint && !snd_dump_done) {
            uint32_t vint = g_game_layout.vint_runcount_addr
                ? glue_peek32(g_game_layout.vint_runcount_addr) : 0u;
            if (vint >= snd_dump_vint) {
                { extern void chip_trace_dump(const char *path); chip_trace_dump("chip_ring.txt"); }
                snd_dump_done = 1;
                fprintf(stderr, "[CHIP-TRACE] auto-dumped chip_ring at vint %u (frame %u)\n",
                        (unsigned)vint, (unsigned)frame_num);
            }
        }

        /* Record frame state into debug server ring buffer */
        if (s_debug_enabled) {
            cmd_server_record_frame(frame_num);
            cmd_server_fm_trace_tick();
        }
        /* mem_write_log runs outside the debug gate so --mem-write-log works
         * standalone (no debug.ini required).  Both ticks are no-ops when
         * their respective trace is inactive. */
        cmd_server_mem_write_log_tick();

        /* Handle run_extra_frames from debug server */
        if (cmd_cr.run_extra_frames > 0
#if GENESIS_HAS_RECOMP_NET
            && !genesis_netplay_active()
#endif
        ) {
            for (int ef = 0; ef < cmd_cr.run_extra_frames; ef++) {
                frame_num++;
                s_current_frame_for_input = frame_num;
                input_rapid_fire_tick();   /* Local change */
                memset(s_fm_accum,  0, sizeof(s_fm_accum));
                memset(s_psg_accum, 0, sizeof(s_psg_accum));
                s_fm_count = 0; s_psg_count = 0;
                /* The same tick as the main loop (sim_step.h). Before
                 * 2026-09-25 this debugger path ran machine_run_frame without
                 * the audio drain, so its extra frames left the chips behind
                 * the raster; it now advances them like every other tick. */
                { GenesisSimInput sim_in;
                  collect_sim_input(&sim_in);
                  GenesisSimAudio sim_audio = {
                      (int16_t *)s_fm_accum,  FM_ACCUM_FRAMES,  &s_fm_count,
                      (int16_t *)s_psg_accum, PSG_ACCUM_FRAMES, &s_psg_count };
                  GenesisSimHooks sim_hooks = { widescreen_pre_raster, genesis_indexed_sink_adapter, &s_direct_pixels,
                                                rdb_post_drain, NULL, &s_custom_producer };
                  if (!genesis_sim_step(&sim_in, &sim_audio, &sim_hooks)) { running = 0; break; } }
                if (s_debug_enabled) cmd_server_record_frame(frame_num);
            }
            if (s_debug_enabled) cmd_server_send_frame_result(cmd_cr.run_extra_frames);
        }

        FRAME_PHASE(3);
        if (capture_wav && !capture_wav_started && frame_num >= capture_from) {
            extern int audio_wav_start(const char *);
            if (audio_wav_start(capture_wav) != 0) {
                fprintf(stderr, "[capture] failed to open %s\n", capture_wav);
                capture_failed = 1;
                break;
            }
            capture_wav_started = 1;
        }
        if (capture_wav && capture_wav_started && frame_num > capture_to) {
            extern int audio_wav_active(void); extern void audio_wav_stop(void);
            if (audio_wav_active()) audio_wav_stop();
        }
        /* audio_flush is normally gated off in turbo (no SDL playback), but
         * WAV capture lives inside audio_flush â€” keep flushing while a WAV
         * is being recorded so --wav works with --turbo for headless
         * paired captures. */
        { extern int audio_wav_active(void);
          if (!turbo || audio_wav_active()) {
            const GenesisStage audio_stage = gstage_enter(GSTAGE_AUDIO_OUT);
            audio_flush(frame_num, !turbo,
                        (const int16_t *)s_fm_accum, s_fm_count,
                        (const int16_t *)s_psg_accum, s_psg_count);
            gstage_leave(audio_stage);
            gunit_add(GUNIT_AUDIO_FLUSHES, 1);
            gunit_add(GUNIT_MIX_FRAMES, s_psg_count);
          } }

        FRAME_PHASE(4);
        /* Audio queue drift monitor â€” log every 300 frames (~5 seconds) */
        if (s_debug_enabled && !turbo && (frame_num % 300) == 0 && frame_num > 0) {
            Uint32 qb = audio_queued_bytes();
            Uint32 one_frame_bytes = (Uint32)(s_psg_count * 2 * sizeof(int16_t));
            fprintf(stderr, "[AUDIO-Q] frame=%u  queued=%u bytes (%.1f frames worth)  psg_count=%zu  fm_count=%zu\n",
                    frame_num, qb,
                    one_frame_bytes > 0 ? (double)qb / one_frame_bytes : 0.0,
                    s_psg_count, s_fm_count);
        }

        frame_num++;

        if (g_game_spec.state_size) host_state_tick();

        /* Tick the input script (if loaded). RAM read helpers route
         * through clownmdemu's main RAM via emu_read8/16 â€” same
         * accessors the cmd_server uses. Auto-exit if the script
         * ran an EXIT directive. */
        if (input_script_active()) {
            input_script_tick(frame_num, glue_peek8, glue_peek16,
                              glue_poke8, glue_poke16, glue_poke32);
            {
                char state_path[260];
                if (input_script_take_save_state(state_path, sizeof(state_path)))
                    runner_save_state_file(state_path);
                if (input_script_take_load_state(state_path, sizeof(state_path)))
                    runner_load_state_file(state_path);
                {
                    uint32_t restart_pc;
                    if (input_script_take_restart_game(&restart_pc))
                        glue_restart_game_fiber(restart_pc);
                }
                if (input_script_take_ram_dump(state_path, sizeof(state_path)))
                    runner_dump_ram_file(state_path);
                if (input_script_take_vram_dump(state_path, sizeof(state_path)))
                    runner_dump_vram_file(state_path);
                if (input_script_take_screenshot(state_path, sizeof(state_path)))
                    runner_write_screenshot_file(state_path);
            }
            if (input_script_should_exit()) {
                if(host_state_writer)audio_set_playback_enabled(0);
                host_state_shutdown();
                if(presentation_trace)fclose(presentation_trace);
                perf_overlay_summary();   /* Local change */
    if(g_app_config.presentation_rate)fprintf(stderr,"[presentation] guest_ticks=%u presents=%llu interpolated=%llu counter_frequency=%llu\n",
        frame_num,(unsigned long long)presentation_count,(unsigned long long)interpolation_count,(unsigned long long)perf_frequency);
    free(interpolation_image);
    host_timing_dump(&host_timing, stderr);
                fprintf(stderr, "[input_script] exiting per script directive (code=%d)\n",
                        input_script_exit_code());
                /* EXIT precedes the ordinary autosave tick. Observe changes
                 * made by this last guest/script frame, while benchmark runs
                 * keep their existing read-only battery-save policy. */
                if(!benchmark_frames&&s_sram_active) {
                    if(sram_content_hash()!=s_sram_hash)s_sram_dirty=1;
                    if(s_sram_dirty)runner_sram_flush();
                }
                runner_sram_complete(1);
                (void)genesis_persist_destroy(s_sram_writer);s_sram_writer=NULL;
                audio_wav_stop();
                if(!genesis_host_stream_flush_all())fprintf(stderr,"[capture] final write failed\n");
                print_stage_report(frame_num);
                genesis_replay_shutdown();
                report_z80_sync();
                return input_script_exit_code();
            }
        }

        /* FNV-1a-64 hash of the framebuffer's active region. Emitted
         * every `hash_frames` frames when --hash-frames is set so CI /
         * golden-image comparison can detect rendering regressions
         * without a human watching the screen. NOTE: fixed-frame sampling is
         * drift-fragile â€” any timing change slides content past the sample
         * points (see GENESIS_ACCURACY_BURNDOWN.md item 8). Prefer
         * --hash-on-mode for a pacing-invariant regression guard. */
        if (hash_frames > 0 && (frame_num % hash_frames) == 0) {
            fprintf(stderr, "[FBHASH] frame=%u w=%d h=%d hash=0x%016llX\n",
                    frame_num, s_screen_width, s_screen_height,
                    (unsigned long long)framebuf_active_hash());
        }

        /* State-anchored hash: emit a framebuffer hash on each Game_Mode
         * TRANSITION rather than at fixed wall frames. The transition sequence
         * is deterministic; only its wall-frame timing drifts, so anchoring to
         * "the game reached state X" makes the guard immune to pacing drift.
         * Tag carries the sequence index + the mode so the harness compares
         * like-for-like (seq, mode), never absolute frame. */
        if (hash_on_mode && g_game_layout.game_mode_addr) {
            int mode = (int)glue_peek8(g_game_layout.game_mode_addr);
            if (mode != mode_prev) {
                fprintf(stderr,
                        "[MODEHASH] seq=%u mode=0x%02X frame=%u w=%d h=%d hash=0x%016llX\n",
                        mode_seq, (unsigned)mode, frame_num,
                        s_screen_width, s_screen_height,
                        (unsigned long long)framebuf_active_hash());
                mode_prev = mode;
                mode_seq++;
            }
        }

        /* Benchmarks are read-only and exclude host persistence work. */
        if (!benchmark_frames
#if GENESIS_HAS_RECOMP_NET
            /* Online the save is written once, by the host, at the end of the
             * match: an autosave mid-match could persist a PREDICTED tick
             * that a rollback later rewrites. */
            && !genesis_netplay_active()
#endif
            )
            runner_sram_autosave_tick(frame_num);

        FRAME_PHASE(5);
        /* Upload framebuffer to GPU texture. When a present-time color model
         * is enabled, transform a COPY into s_present_buf and upload that â€”
         * s_framebuf (the verified/hashed raw VDP output) is never modified. */
        if (!benchmark_frames) {
        const GenesisStage present_stage = gstage_enter(GSTAGE_PRESENT);
        const uint32_t *present_src = s_framebuf;
#if RECOMP_LAUNCHER
        if (!g_game_spec.video && s_runtime_ui.view_mode == RECOMP_RUNTIME_UI_VIEW_ADAPTIVE
#if GENESIS_HAS_RECOMP_NET
            /* window-size-dependent simulation: pinned online (config seal) */
            && !genesis_netplay_active()
#endif
            ) {
            int ow, oh; SDL_GetRendererOutputSize(renderer, &ow, &oh);
            if (oh > 0) { int cells = (((224 * ow + oh/2) / oh) - 320 + 15) / 16; if (cells < 1) cells = 1; if (cells > 12) cells = 12; s_ws_user_cells = cells; s_ws_user_on = 1; }
        }
#endif
        int ui_open = 0;
#if RECOMP_LAUNCHER
        ui_open = recomp_runtime_ui_is_open(s_runtime_ui.ui);
#endif
#if GENESIS_FINAL_PIXEL_PIPELINE
        GenesisPixelView view;
        int prepared = genesis_frame_pixels(&view, s_framebuf, s_frame_stride * 4,
            s_present_buf, (size_t)s_frame_stride * MAX_SCREEN_HEIGHT * sizeof(uint32_t),
            s_frame_stride * 4, s_screen_width, s_screen_height,
            s_frame_stride, MAX_SCREEN_HEIGHT, ui_open,
            s_color_lut_on ? present_color_row : NULL, &s_color_lut);
        if (prepared) present_src = (const uint32_t *)view.pixels;
        else
#endif
        {
            if (s_color_lut_on) {
                color_lut_map_frame(&s_color_lut, s_framebuf, s_present_buf,
                    s_screen_width, s_screen_height, MAX_SCREEN_WIDTH);
                present_src = s_present_buf;
            }
            if (ui_open && present_src != s_present_buf) {
                memcpy(s_present_buf, present_src,
                    (size_t)s_frame_stride * MAX_SCREEN_HEIGHT * sizeof(uint32_t));
                present_src = s_present_buf;
            }
        }
#if RECOMP_LAUNCHER
        int ui_width=s_screen_width;
        if (ui_open && s_screen_width==256) {
            /* Compose host text after H32 sample expansion so its glyphs keep
             * their ordinary H40 proportions. Expand backwards in place. */
            ui_width=320;
            for(int y=0;y<s_screen_height;++y) {
                uint32_t *row=s_present_buf+(size_t)y*s_frame_stride;
                for(int x=319;x>=0;--x)row[x]=row[x*256/320];
            }
        }
        if (ui_open)
            recomp_runtime_ui_render_argb8888(s_runtime_ui.ui, s_present_buf,
                ui_width, s_screen_height, MAX_SCREEN_WIDTH * 4);
#endif
        update_render_logical_size(renderer);

        /* Nearest-filtered presentation uploads only the active area the VDP
         * reported. Linear filtering keeps the full upload so edge sampling
         * after frame-size transitions never sees stale texture contents. */
        SDL_Rect src = { 0, 0, s_screen_width, s_screen_height };
#if RECOMP_LAUNCHER
        if(ui_open)src.w=ui_width;
#endif
        SDL_Rect upload_rect = src;
        const SDL_Rect *base_upload_rect =
            s_frame_texture_filtered ? NULL : &upload_rect;
        SDL_Texture *frame_texture = texture;
        int base_upload_pending=0;
        if(s_hd_requested&&!ui_open&&!netplay_peer_view_active()&&!s_video_frame.owner) {
            if(!hd_checked){hd_gpu=genesis_hd_gpu_create(renderer,texture);hd_checked=1;
                if(!hd_gpu)fprintf(stderr,"[HD_GPU] unavailable; native presentation retained\n");}
            const GVDPRasterFrame *job=gvdp_hd_acquire();
            if(job){if(job->width==(unsigned)s_screen_width&&job->height==(unsigned)s_screen_height){
                SDL_Texture *enhanced=genesis_hd_gpu_render(hd_gpu,job,s_hd_scale,s_color_lut_on?&s_color_lut:NULL);
                if(enhanced){SDL_SetTextureScaleMode(enhanced,s_frame_texture_filtered?SDL_ScaleModeLinear:SDL_ScaleModeNearest);
                    frame_texture=enhanced;GENESIS_SDL_QUERY_TEXTURE(enhanced,NULL,NULL,&src.w,&src.h);src.x=src.y=0;}
            }gvdp_hd_release(job);}
        }
        /* Guest deadlines stay at the original tick rate. The independent
         * display clock may issue two OR three fractional pictures in one
         * tick (144/59.94), without another sim/audio/input call. */
        double display_rate=g_app_config.presentation_rate;
        int high_refresh=display_rate!=0 && !turbo && !runtime_uncapped &&
            target_fps>40 && target_fps<70 && s_screen_height==224 && !s_video_frame.height &&
            g_game_spec.video && g_game_spec.video->interpolate && frame_texture==texture;
#if RECOMP_LAUNCHER
        if(recomp_runtime_ui_is_open(s_runtime_ui.ui))high_refresh=0;
#endif
#if GENESIS_HAS_RECOMP_NET
        if(netplay_peer_view_active())high_refresh=0;
#endif
        /* Local change: VSYNC lock presents whole refreshes itself. */
        pacing_update(window,target_fps,original_vsync,frame_num);
        vsync_lock=(!turbo && !runtime_uncapped)?s_host_lock:0;
        if(vsync_lock)high_refresh=0;
        if(high_refresh && display_rate<0) {
            SDL_DisplayMode dm;int display=SDL_GetWindowDisplayIndex(window);
            display_rate=display>=0 && GENESIS_SDL_GET_CURRENT_DISPLAY_MODE(display,&dm)==0 && dm.refresh_rate>0?dm.refresh_rate:target_fps;
        }
        if(high_refresh) {
            size_t need=(size_t)s_frame_stride*MAX_SCREEN_HEIGHT;
            if(need>interpolation_capacity) {
                uint32_t *next=(uint32_t*)realloc(interpolation_image,need*sizeof *next);
                if(next){interpolation_image=next;interpolation_capacity=need;}else high_refresh=0;
            }
        }
        /* Nothing is drawn yet: a fractional slot below draws and uploads its
         * own picture, and the base frame is drawn only when no slot was
         * submitted (ordinary playback or a missed high-refresh deadline). */
        if(frame_texture==texture) {
            static int peer_view_was_active = 0;
            int peer_view_is_active = netplay_peer_view_active();
            if (peer_view_is_active) {
#if GENESIS_HAS_RECOMP_NET
                int slot = genesis_netplay_local_slot() == 1 ? 1 : 0;
                int peer_source_y;
                src.h = s_screen_height / 2;
                peer_source_y = slot * src.h;
                if (!peer_view_texture ||
                    peer_view_texture_w != src.w ||
                    peer_view_texture_h != src.h) {
                    SDL_DestroyTexture(peer_view_texture);
                    peer_view_texture = GENESIS_SDL_CREATE_TEXTURE(
                        renderer, SDL_PIXELFORMAT_ARGB8888,
                        SDL_TEXTUREACCESS_STREAMING, src.w, src.h);
                    peer_view_texture_w = src.w;
                    peer_view_texture_h = src.h;
                    if (!peer_view_texture)
                        fprintf(stderr, "[NETVIEW] texture create failed: %s\n",
                                SDL_GetError());
                }
                if (peer_view_texture) {
                    SDL_UpdateTexture(
                        peer_view_texture, NULL,
                        present_src + peer_source_y * MAX_SCREEN_WIDTH,
                        MAX_SCREEN_WIDTH * (int)sizeof(uint32_t));
                    frame_texture = peer_view_texture;
                    src.y = 0;
                } else {
                    SDL_UpdateTexture(texture, base_upload_rect, present_src,
                                      MAX_SCREEN_WIDTH * (int)sizeof(uint32_t));
                    src.y = peer_source_y;
                }
                if (!peer_view_was_active)
                    fprintf(stderr, "[NETVIEW] slot=%d crop=%d,%d %dx%d\n",
                            slot, src.x, peer_source_y, src.w, src.h);
#endif
            } else if(high_refresh && s_frame_texture_filtered) {
                /* Linear sampling still needs the full initialized texture
                 * before a fractional slot replaces only its active area. */
                SDL_UpdateTexture(texture, base_upload_rect, present_src,
                                  MAX_SCREEN_WIDTH * (int)sizeof(uint32_t));
            } else {
                base_upload_pending=1;
            }
            peer_view_was_active = peer_view_is_active;
        }
#if GENESIS_HAS_RECOMP_NET
        /* Process the peer INPUT and emit our CONFIRM before the blocking
         * present, so confirmation delivery overlaps vsync as well. */
        if (genesis_netplay_active() && !genesis_netplay_rollback_active())
            (void)genesis_netplay_poll_admit();
#endif
        int want_vsync=(high_refresh || g_app_config.pacing==APP_PACING_TIMER)?0:original_vsync;   /* Local change */
        if(want_vsync!=presentation_vsync) {
            if(GENESIS_SDL_RC(SDL_RenderSetVSync(renderer,want_vsync))==0)presentation_vsync=want_vsync;
        }
        Uint64 guest_deadline=SDL_GetPerformanceCounter();
        if(turbo || runtime_uncapped || vsync_lock)frame_pacer_reset(&frame_pacer);   /* Local change: lock waits in present */
        else guest_deadline=frame_pacer_deadline(&frame_pacer,guest_deadline);
        int submitted=0;
        if(high_refresh) {
            Uint64 now=SDL_GetPerformanceCounter();
            Uint64 guest_work=now-frame_start;
            presentation_clock_begin(&presentation_clock,perf_frequency,display_rate,guest_deadline);
            Uint64 at;double phase;
            while(presentation_clock_next(&presentation_clock,guest_deadline,
                    (double)perf_frequency/target_fps,&at,&phase)) {
                /* A late draw drops an output deadline rather than queuing
                 * overdue pictures or changing the guest clock. */
                if(now>at && now-at>(Uint64)((double)perf_frequency/display_rate))continue;
                /* An extra picture can be on time for the display and still
                 * leave too little time for the next guest frame. */
                Uint64 ready=now>at?now:at;
                if(submitted && (ready>=frame_pacer.next || frame_pacer.next-ready<=guest_work))break;
                int interpolated=g_game_spec.video->interpolate(phase,interpolation_image,s_frame_stride,s_screen_height);
                const uint32_t *pixels=interpolated?interpolation_image:s_framebuf;
                if(s_color_lut_on) {
                    color_lut_map_frame(&s_color_lut,pixels,s_present_buf,s_screen_width,s_screen_height,s_frame_stride);
                    pixels=s_present_buf;
                }
                SDL_Rect active={0,0,s_screen_width,s_screen_height};
                SDL_UpdateTexture(texture,&active,pixels,s_frame_stride*(int)sizeof(uint32_t));
                SDL_RenderClear(renderer);GENESIS_SDL_RENDER_COPY(renderer,texture,&src,NULL);
                now=SDL_GetPerformanceCounter();
                if(now<at){const GenesisStage s=gstage_enter(GSTAGE_PACER);genesis_host_wait_until(at,perf_frequency);gstage_leave(s);
                    pacer_wait_ticks+=SDL_GetPerformanceCounter()-now;}
                draw_load_hold(renderer);
#if GENESIS_STANDARD_REVIEW
                standard_review_presented(renderer,texture,&src);
#endif
                perf_overlay_render(renderer,!submitted);   /* Local change */
                draw_notice(renderer);                      /* Local change */
                SDL_RenderPresent(renderer);
                gunit_add(GUNIT_PRESENTS, 1);
                submitted=1;
                ++presentation_count;interpolation_count+=interpolated!=0;
                if(presentation_trace) {
                    uint64_t hash=14695981039346656037ull;
                    for(int y=0;y<s_screen_height;++y)for(int x=0;x<s_screen_width;++x)
                        {hash^=pixels[(size_t)y*s_frame_stride+x];hash*=1099511628211ull;}
                    fprintf(presentation_trace,"%u,%llu,%.9f,%d,%llu,%016llx\n",frame_num,
                        (unsigned long long)presentation_count,phase,interpolated,
                        (unsigned long long)SDL_GetPerformanceCounter(),(unsigned long long)hash);
                }
                if(presentation_snap && presentation_count==presentation_snap_frame)
                    png_write_argb(presentation_snap,pixels,s_screen_width,s_screen_height,s_frame_stride);
                now=SDL_GetPerformanceCounter();
            }
        }
        if(!submitted) {
            if(!high_refresh)presentation_clock_reset(&presentation_clock);
            /* A fractional submission owns its complete upload. The base
             * frame is needed only for ordinary playback or a missed deadline. */
            SDL_RenderClear(renderer);
            if(base_upload_pending)
                SDL_UpdateTexture(texture,base_upload_rect,present_src,s_frame_stride*(int)sizeof(uint32_t));
            GENESIS_SDL_RENDER_COPY(renderer,frame_texture,&src,NULL);
            Uint64 now=SDL_GetPerformanceCounter();
            if(!turbo && !runtime_uncapped && now<guest_deadline) {
                const GenesisStage s = gstage_enter(GSTAGE_PACER);
                genesis_host_wait_until(guest_deadline,perf_frequency);
                gstage_leave(s);
                pacer_wait_ticks+=SDL_GetPerformanceCounter()-now;   /* Local change */
            }
            draw_load_hold(renderer);
        if (capture_out) {
            uint32_t idx = frame_num - 1;   /* 0-based game frame just rendered */
            if (idx >= capture_from && idx <= capture_to &&
                ((idx - capture_from) % capture_every) == 0) {
                int ow = 0, oh = 0;
                GENESIS_SDL_RENDER_SET_LOGICAL_SIZE(renderer, 0, 0);   /* read physical output */
                SDL_GetRendererOutputSize(renderer, &ow, &oh);
                uint32_t *px = ow > 0 && oh > 0
                    ? (uint32_t *)malloc((size_t)ow * oh * 4) : NULL;
                char fp[900];
                int len = snprintf(fp, sizeof fp, "%s/frame_%06u.png", capture_out,
                                   (unsigned)capture_written);
                int wrote = px && len >= 0 && (size_t)len < sizeof fp &&
                    GENESIS_SDL_RENDER_READ_PIXELS(renderer, NULL, SDL_PIXELFORMAT_ARGB8888,
                                         px, ow * 4) == 0 &&
                    png_write_argb(fp, px, ow, oh, ow) == 0;
                free(px);
                update_render_logical_size(renderer);
                if (!wrote) {
                    fprintf(stderr, "[capture] failed to write frame %u in %s\n",
                            (unsigned)idx, capture_out);
                    capture_failed = 1;
                    break;
                }
                capture_written++;
            }
        }
#if GENESIS_STANDARD_REVIEW
        standard_review_presented(renderer,frame_texture,&src);
#endif
        perf_overlay_render(renderer,1);   /* Local change */
        draw_notice(renderer);             /* Local change */
        SDL_RenderPresent(renderer);++presentation_count;
        gunit_add(GUNIT_PRESENTS, 1);
        /* Local change: VSYNC lock: the same picture for the remaining
         * refreshes of this guest frame (a flip leaves the back buffer
         * undefined, so it is drawn again). */
        for(int extra=1;extra<vsync_lock;++extra) {
            SDL_RenderClear(renderer);
            GENESIS_SDL_RENDER_COPY(renderer,frame_texture,&src,NULL);
            draw_load_hold(renderer);
            perf_overlay_render(renderer,0);
            draw_notice(renderer);
            SDL_RenderPresent(renderer);++presentation_count;
            gunit_add(GUNIT_PRESENTS, 1);
        }
        }
        FRAME_PHASE(8);
#if GENESIS_HAS_RECOMP_NET
        if (!genesis_netplay_active())
#endif
#if RECOMP_LAUNCHER
        if (!recomp_runtime_ui_is_open(s_runtime_ui.ui))
#endif
        {
            (void)gstage_enter(GSTAGE_REWIND);
            genesis_local_states_note_frame(present_src, s_frame_stride,
                                            s_screen_width, s_screen_height);
        }
        gstage_leave(present_stage);
        }
        FRAME_PHASE(6);
        {   /* Local change: the frame's stages for the performance overlay
             * and its hitch log, then the frame itself. */
            double wait_ms=(double)pacer_wait_ticks*1000.0/(double)host_perf_freq;
            double present_ms=phase_us[8]/1000.0-wait_ms;
            double stages[PERF_STAGE_COUNT];
            stages[PERF_STAGE_EVENTS]=phase_us[0]/1000.0;
            stages[PERF_STAGE_EMULATE]=(phase_us[1]+phase_us[2]+phase_us[3])/1000.0;
            stages[PERF_STAGE_AUDIO]=phase_us[4]/1000.0;
            stages[PERF_STAGE_HOST]=(phase_us[5]+phase_us[6]+phase_us[7])/1000.0;
            stages[PERF_STAGE_WAIT]=wait_ms;
            stages[PERF_STAGE_PRESENT]=present_ms>0?present_ms:0;
            AudioHostTiming at;audio_get_host_timing(&at);
            AudioStats ast;audio_get_stats(&ast);
            perf_overlay_stages(stages,at.fill_us/1000.0,(unsigned)(at.conceal_events+ast.underrun_flushes));
            Uint64 now=SDL_GetPerformanceCounter();
            if(!benchmark_frames && !capture_mode)
                perf_overlay_presented((uint64_t)((double)now*1e9/(double)host_perf_freq),1,target_fps);
            if(vsync_lock)pacing_check(now,host_perf_freq);
        }
#if GEN_ENABLE_TRACE
        if (s_debug_enabled) cmd_server_record_timing(frame_num-1,phase_us);
#endif

#if GENESIS_HAS_RECOMP_NET
        /* Confirmation normally arrived during vsync. The top-of-loop barrier
         * remains authoritative if either peer missed this opportunity. */
        if (genesis_netplay_active() && !genesis_netplay_rollback_active())
            (void)genesis_netplay_poll_admit();
#endif

        if (!turbo && !benchmark_frames) {
            AudioHostTiming audio_timing;
            audio_get_host_timing(&audio_timing);
            host_timing_record(&host_timing, frame_num - 1,
                              (uint32_t)((phase_start - frame_start) * 1000000ull / host_perf_freq),
                              phase_us, &audio_timing);
        }
#undef FRAME_PHASE
        cmd_server_owner_review_frame_done(frame_num);
    }
    if (window_close_requested) {
        SDL_HideWindow(window);
        audio_close(); /* stop playback before persistence/optional diagnostics */
    }
    if(presentation_trace)fclose(presentation_trace);
    perf_overlay_summary();   /* Local change */
    if(g_app_config.presentation_rate)fprintf(stderr,"[presentation] guest_ticks=%u presents=%llu interpolated=%llu counter_frequency=%llu\n",
        frame_num,(unsigned long long)presentation_count,(unsigned long long)interpolation_count,(unsigned long long)perf_frequency);
    free(interpolation_image);
    runner_sram_complete(1); /* settle last-frame ACK before final state/report */
    if (capture_mode) {
        extern int audio_wav_active(void); extern void audio_wav_stop(void);
        if (audio_wav_active()) audio_wav_stop();
        fprintf(stderr, "[capture] frames_written=%u present=%dx%d wav=%s last_frame=%u\n",
                (unsigned)capture_written, capture_w, capture_h,
                capture_wav ? capture_wav : "none", (unsigned)frame_num);
    }
    host_timing_dump(&host_timing, stderr);
    if (!window_close_requested || host_timing_dump_requested())
        fprintf(stderr, "[session] loop ended: running=%d frame=%u\n", running, (unsigned)frame_num);
    {
        /* RUN_DONE: one comparable line per session (GENESIS_RUN_DONE=1):
         * the machine state fingerprint after the session's last tick. A
         * fresh process's --max-frames N run and a room's offline Play of N
         * ticks after its matches must print the same line. */
        const char *rd = getenv("GENESIS_RUN_DONE");
        if (rd && rd[0] && rd[0] != '0' && !
#if GENESIS_HAS_RECOMP_NET
            genesis_netplay_active()
#else
            0
#endif
            )
            fprintf(stderr, "RUN_DONE frames=%u state=%016llx\n", (unsigned)frame_num,
                    (unsigned long long)cosim_state_hash(NULL));
    }
    {
        /* GENESIS_SCREENSHOT_AT_EXIT=path.png: the last presented framebuffer
         * (the engine's own dump), per session round -- what a harness shows
         * as "what each peer had on screen". */
        const char *shot = getenv("GENESIS_SCREENSHOT_AT_EXIT");
        if (shot && shot[0]) {
            char path[600];
            if (session_round > 1) {
                const char *dot = strrchr(shot, '.');
                int stem = dot ? (int)(dot - shot) : (int)strlen(shot);
                snprintf(path, sizeof path, "%.*s.round%d%s", stem, shot, session_round, dot ? dot : "");
            } else {
                snprintf(path, sizeof path, "%s", shot);
            }
            runner_write_screenshot_file(path);
        }
    }
    rb_probe_summary();
#if GENESIS_HAS_RECOMP_NET
    if (s_netplay_match_over) {
        s_netplay_match_over = 0;
        genesis_netplay_print_summary();
        const char *refusal = genesis_netplay_refusal();
        /* Settle while the session role still identifies its SRAM authority.
         * shutdown clears that role; flushing afterward would allow a guest's
         * received host image to overwrite the guest's local progress. */
        if (s_sram_dirty || sram_battery_present()) runner_sram_flush();
        genesis_netplay_shutdown();
        if (refusal) genesis_host_lobby_set_runtime_error(refusal);
        if (netplay_next_session(&netplay_config, session_round)) {
            genesis_session_reset(rom_path);
            session_round++;
            goto session_begin;
        }
    }
#endif

    if (max_frames)
        fprintf(stderr, "[DONE] %u frames completed\n", frame_num);
    if (benchmark_frames || runtime_measure_frames) {
        Uint64 benchmark_end = SDL_GetPerformanceCounter();
        double seconds = (double)(benchmark_end - benchmark_start)
                       / (double)SDL_GetPerformanceFrequency();
        double fps = seconds > 0.0 ? (double)frame_num / seconds : 0.0;
        double cpu_seconds = benchmark_process_cpu_seconds() - benchmark_cpu_start;
        double cpu_fps = cpu_seconds > 0.0 ? (double)frame_num / cpu_seconds : 0.0;
        uint64_t cpu_cycles =
            benchmark_process_cpu_cycles() - benchmark_cycles_start;
        double cycles_per_frame =
            frame_num ? (double)cpu_cycles / (double)frame_num : 0.0;
        /* Hash after the timer stops: correctness metadata must not reduce
         * the throughput being measured. The audio fingerprint folds the
         * complete FM, PSG, and pending event-queue state from the same
         * pointer-free architectural surface as differential co-simulation. */
        CosimSubHashes benchmark_sub;
        uint64_t state_hash = cosim_state_hash(&benchmark_sub);
        uint64_t audio_hash = cosim_fnv_init();
        audio_hash = cosim_fold(audio_hash, benchmark_sub.fm);
        audio_hash = cosim_fold(audio_hash, benchmark_sub.psg);
        audio_hash = cosim_fold(audio_hash, benchmark_sub.evq);
        AudioStats delivery_stats;
        audio_get_stats(&delivery_stats);
        uint64_t audio_pushed = 0, audio_overflow = 0;
        audio_get_bridge_counts(&audio_pushed, &audio_overflow);
        printf("GENESISRECOMP_BENCHMARK "
               "{\"game\":\"%s\",\"frames\":%u,\"seconds\":%.9f,"
               "\"fps\":%.3f,\"ms_per_frame\":%.6f,"
               "\"cpu_seconds\":%.9f,\"cpu_fps\":%.3f,"
               "\"cpu_cycles\":%llu,\"cycles_per_frame\":%.3f,"
               "\"state_fnv1a64\":\"%016llX\","
               "\"audio_state_fnv1a64\":\"%016llX\","
               "\"vdp_plane_impl\":\"%s\",\"host_wait_native\":%s,\"rb_digest_impl\":\"%s\",\"workload_scope\":\"%s\","
               "\"requested_frames\":%u,\"complete\":%s,"
               "\"audio_flushes\":%u,\"mixed_fm_frames\":%llu,"
               "\"mixed_psg_frames\":%llu,\"audio_pushed_frames\":%llu,"
               "\"audio_overflow_drops\":%llu,\"native_register_spans\":%llu,"
               "\"native_direct_calls\":%llu,\"native_direct_tails\":%llu}\n",
               g_game_spec.short_name ? g_game_spec.short_name : "game",
               frame_num, seconds, fps,
               frame_num ? seconds * 1000.0 / (double)frame_num : 0.0,
               cpu_seconds, cpu_fps,
               (unsigned long long)cpu_cycles, cycles_per_frame,
               (unsigned long long)state_hash,
               (unsigned long long)audio_hash, gvdp_plane_implementation(),
               genesis_host_wait_native_active() ? "true" : "false",
               genesis_rb_digest_implementation(),
               runtime_measure_frames ? (runtime_uncapped ? "uncapped-runtime" : "paced-runtime")
                   : "uncapped-core",
               runtime_measure_frames ? runtime_measure_frames : benchmark_frames,
               frame_num == (runtime_measure_frames ? runtime_measure_frames : benchmark_frames)
                   ? "true" : "false", delivery_stats.total_flushes,
               (unsigned long long)delivery_stats.total_fm_frames,
               (unsigned long long)delivery_stats.total_psg_frames,
               (unsigned long long)audio_pushed, (unsigned long long)audio_overflow,
               (unsigned long long)g_native_span_count,
               (unsigned long long)g_native_direct_calls,
               (unsigned long long)g_native_direct_tails);
        fflush(stdout);
    }

    if (!window_close_requested || host_timing_dump_requested()) {
    print_stage_report(frame_num);
    { extern int glue_interp_total_calls(void);
      extern int glue_interp_seen_count(void);
      extern uint64_t glue_miss_count_any(void);
      fprintf(stderr, "[INTERP] hybrid_jmp/call_interpret: %d total calls, "
                      "%d unique true-miss addrs, %llu raw miss events\n",
              glue_interp_total_calls(), glue_interp_seen_count(),
              (unsigned long long)glue_miss_count_any()); }
    { extern uint64_t g_cvblank_fires_total;
      extern int g_dbg_b64_count;
      extern int g_dbg_b5e_count;
      extern int g_dbg_b88_count;
      fprintf(stderr, "[VBLA] cvblank_fires=%llu VBla_Exit=%d VBla_Music=%d loc_B88=%d\n",
              (unsigned long long)g_cvblank_fires_total,
              g_dbg_b64_count, g_dbg_b5e_count, g_dbg_b88_count); }
    report_z80_sync();
    }

    /* --- Discovery runtime oracle: dump executed-PC coverage ---
     * Sourced from the clean-room Tier-3 interpreter's always-on coverage
     * bitmap. This used to require the clown68000 oracle build, which was
     * deleted with the emulator core; m68k_interp now provides it with no
     * third-party code. Build GENESIS_EXECUTION_PROFILE=lle for a COMPLETE
     * executed-PC set (the interpreter drives the whole program); without it
     * the dump covers only what the Tier-3 floor executed. */
    if (exec_cov_out) {
        extern long m68k_interp_cov_dump(FILE *);        /* m68k_interp.c */
        extern int genesis_force_interp(void);           /* glue.c */
        const int _cov_forced = genesis_force_interp();
        FILE *cf = fopen(exec_cov_out, "w");
        if (!cf) {
            fprintf(stderr, "[EXECCOV] cannot open '%s' for writing\n", exec_cov_out);
        } else {
            fprintf(cf, "# executed-PC coverage from the Tier-3 interpreter "
                        "(m68k_interp). One word-aligned address per line.\n");
            fprintf(cf, "# lle_build=%d â€” in the named LLE build this is the\n"
                        "# complete set for the run; otherwise it is floor capsules only.\n",
                    _cov_forced);
            long n = m68k_interp_cov_dump(cf);
            fclose(cf);
            if (n < 0)
                fprintf(stderr, "[EXECCOV] nothing was interpreted this run; "
                                "'%s' has no addresses. Select GENESIS_EXECUTION_PROFILE=lle "
                                "to interpret the whole program.\n", exec_cov_out);
            else
                fprintf(stderr, "[EXECCOV] wrote %ld executed PCs to %s\n",
                        n, exec_cov_out);
        }
    }

    /* --- Cleanup --- */
    if(host_state_writer)audio_set_playback_enabled(0);
    host_state_shutdown();
    genesis_host_frame_priority(0);
    genesis_host_wait_shutdown();
#if GENESIS_HAS_RECOMP_NET
    genesis_netplay_print_summary();
#endif
    runner_sram_complete(1);
    if (s_sram_dirty) runner_sram_flush();  /* final flush of any pending save */
    (void)genesis_persist_destroy(s_sram_writer);s_sram_writer=NULL;
#if GENESIS_HAS_RECOMP_NET
    genesis_netplay_shutdown();
#endif
#if GENESIS_STANDARD_REVIEW
    recomp_review_destroy(s_standard_review);s_standard_review=NULL;
#endif
    if (s_debug_enabled) cmd_server_shutdown();
    if (s_framelog_file) fclose(s_framelog_file);
    { extern int audio_wav_active(void); extern void audio_wav_stop(void);
      if (audio_wav_active()) audio_wav_stop(); }
    if(!genesis_host_stream_flush_all())fprintf(stderr,"[capture] final write failed\n");
    genesis_local_states_shutdown();
    if(!window_pump_shutdown()) {
        fprintf(stderr,"[window] cannot finish active move/resize loop at shutdown\n");
        return 1;
    }
    glue_shutdown();
    audio_close();
    shadow_worker_cleanup();
    genesis_hd_gpu_destroy(hd_gpu);
    cancel_load_hold();
    SDL_DestroyTexture(s_load_hold_texture);s_load_hold_texture=NULL;
    SDL_DestroyTexture(peer_view_texture);
    SDL_DestroyTexture(texture);
    if (s_framebuf != s_native_storage) free(s_framebuf);
    if (s_present_buf != s_present_storage) free(s_present_buf);
    gamepad_shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    genesis_replay_shutdown();
    SDL_Quit();
    free(rom_buf);
    if (capture_failed) return 2;
    if(replay_path && (genesis_replay_failed() || !genesis_replay_finished()))return 2;
    return runtime_measure_frames && frame_num != runtime_measure_frames ? 2 : 0;
}
