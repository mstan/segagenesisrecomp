/*
 * app_config.h — persistent launcher/runtime settings (settings.ini) + the
 * last-ROM pointer (rom.cfg), both stored next to the executable.
 *
 * settings.ini is a simple [section] key=value file (same flavour as debug.ini).
 * It carries the video/audio/launcher knobs the launcher edits AND the per-player
 * controller bindings (which live in g_input_map). Load seeds both; save writes
 * both back. Absent fields keep their defaults, so a hand-trimmed or first-run
 * file is fine.
 */
#ifndef RUNNER_APP_CONFIG_H
#define RUNNER_APP_CONFIG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AppConfig {
    /* video */
    int window_scale;       /* integer scale, 1..N (display window) */
    int fullscreen;         /* 0 windowed, 1 borderless-desktop */
    int linear_filter;      /* 0 nearest, 1 bilinear */
    int internal_scale;     /* local GPU density, 1..64; applied at launch */
    int integer_scale;      /* 1 = whole-number output scale, square pixels */
    int widescreen;         /* 0 = 4:3, 1 = 16:9 (only if the game is ws_capable) */
    int widescreen_cells;   /* extra 8px cells per side in widescreen */
    /* Opt-in custom scene renderer, independent of the legacy VDP view. */
    int custom_widescreen;
    int custom_aspect;      /* 0 adaptive, 1 16:9, 2 21:9, 3 32:9 */
    int presentation_rate; /* 0 off, 120, 144, -1 display; host only */
    char renderer[32];      /* "auto" or an SDL render driver name; applied at launch */
    /* Local change: frame pacing and the performance overlay (host only). */
    int pacing;             /* APP_PACING_VRR / _VSYNC / _TIMER */
    int perf_overlay;       /* 1 = the performance overlay (F10) */
    int perf_overlay_position; /* 0 top left, 1 top right, 2 bottom left, 3 bottom right */
    /* audio */
    int volume;             /* 0..100 */
    int audio_freq;         /* requested host-device rate, Hz */
    int audio_filter_bypass; /* native output without hardware low-pass filters */
    /* launcher */
    int skip_launcher;      /* 1 = boot straight to the game next time */
    int rewind_enabled;     /* local rewind; never available in netplay */
    int rewind_depth;       /* snapshot slots */
    int rewind_interval;    /* guest frames between snapshots */
    int replay_diagnostics; /* default-on replayable player feedback */
    int online_diagnostics; /* opt-in console/netplay log for player reports */
    /* Local change: in-game ESC menu (runner/pause_menu.c). integer_scale
     * above is upstream's own field and serves the menu too. */
    int audio_enabled;      /* 0 = mute game audio */
    int menu_dim;           /* 0..100 % game dimming behind the menu */
    int menu_opacity;       /* 0..100 % menu panel opacity */
    int pause_in_menu;      /* 1 = hold the game while the menu is open (stub: always held) */
    int edge_hud;           /* stub: anchor HUD to widescreen edges */
    int cheats_enabled;     /* master switch for cheats/<game>.cht (runner/cheats.c) */
    int mouse_hide;         /* Local change: seconds (1..10) before the fullscreen cursor hides */
    float load_hold;        /* Local change: seconds (0..10) a load-state hold lasts */
    int state_slot;         /* Local change: 1..9, the pause menu's STATE SLOT (save/load keys, buttons, browser) */
} AppConfig;

/* Local change: how frames are paced (GRAPHICS > FRAME PACING).
 * VRR: the high-resolution timer paces the guest rate with vsync on, for a
 *      G-Sync/FreeSync display (on a fixed-rate display vsync bounds it).
 * VSYNC: each guest frame is shown for a whole number of display refreshes
 *      when the refresh is within 2% of a multiple of the guest rate; the
 *      game then follows the display clock and the audio DRC absorbs the
 *      difference. Otherwise it paces as VRR.
 * TIMER: the timer alone, vsync off (may tear). */
enum { APP_PACING_VRR = 0, APP_PACING_VSYNC = 1, APP_PACING_TIMER = 2 };

extern AppConfig g_app_config;

/* Reset g_app_config to defaults (does NOT touch g_input_map). */
void app_config_defaults(void);

/* Game-requested custom-video default used by later app_config_defaults()
 * calls (GameSpec.video_default). NULL/"off" = opt-in; otherwise an aspect
 * preset ("fit"/"adaptive", "16:9", "21:9", "32:9"). A saved settings.ini
 * value loaded afterwards still wins. Returns 0, unchanged, for bad input. */
int  app_config_set_video_default(const char *mode);

/* Load settings.ini at `path` into g_app_config + g_input_map. Missing file is
 * not an error (defaults stand). Returns 1 if a file was read, 0 otherwise. */
int  app_config_load(const char *path);
/* Import bindings saved by the launcher without discarding live Mods edits. */
void app_config_reload_preserving_mods(const char *path);

/* Write g_app_config + g_input_map to settings.ini at `path`. Returns 1 on
 * success. */
int  app_config_save(const char *path);

struct GameVideo;
struct RecompLauncherCModProvider;
const char *app_config_aspect_mode(int aspect);
int app_config_aspect_index(const char *mode); /* -1 if not a UI preset */
int app_config_presentation_index(int rate);
int app_config_presentation_rate(int index);
void app_config_apply_video(const struct GameVideo *video);
/* Online diagnostics (runner/online_diagnostics.c) registers these; until it
 * does, the Mods entry is not offered. apply opens/closes the file to match
 * g_app_config.online_diagnostics; status is the launcher's status line; path
 * is the file's location relative to the game folder. */
void app_config_online_diagnostics_hooks(void (*apply)(void), const char *(*status)(void),
                                         const char *(*path)(void));

/* Capability form for companion machines with their own presentation driver.
 * Uses the same settings, preloaded-mod catalog and Mods provider. */
const struct RecompLauncherCModProvider *app_config_machine_mods(
    int widescreen, int interpolation, const char *settings_path);
/* A companion can omit controls its runtime does not implement. The existing
 * entry above and the Genesis video provider retain all original controls. */
const struct RecompLauncherCModProvider *app_config_machine_mods_supported(
    int widescreen, int interpolation, int audio_filters, int controller_states,
    const char *settings_path);

/* Built-in recomp-ui provider; available on launcher-enabled targets. */
const struct RecompLauncherCModProvider *app_config_video_mods(
    const struct GameVideo *video, const char *settings_path);

/* rom.cfg: one line holding the absolute path of the last ROM played, used by
 * skip-launcher to boot straight in. */
int  rom_cfg_read(const char *path, char *out, size_t out_len);   /* 1 if read */
void rom_cfg_write(const char *path, const char *rom_path);

#ifdef __cplusplus
}
#endif

#endif /* RUNNER_APP_CONFIG_H */
