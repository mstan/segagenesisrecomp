#if RECOMP_LAUNCHER
/* Common launcher seam: settings, bindings and the real recomp-ui Play handler. */
#include "app_launcher.h"
#include "app_config.h"
#include "input_map.h"
#include <string.h>

void genesis_app_launcher_settings(RecompLauncherCSettings *settings)
{
    memset(settings, 0, sizeof *settings);
    settings->output_method    = 2;   /* OpenGL (matches the launcher) */
    settings->window_scale     = g_app_config.window_scale;
    settings->fullscreen       = g_app_config.fullscreen;
    settings->linear_filter    = g_app_config.linear_filter;
    settings->widescreen       = g_app_config.widescreen;
    settings->widescreen_cells = g_app_config.widescreen_cells;
    settings->enable_audio     = 1;
    settings->audio_freq       = g_app_config.audio_freq;
    settings->volume           = g_app_config.volume;
    settings->skip_launcher    = g_app_config.skip_launcher;
#ifdef RECOMP_LAUNCHER_HAS_REWIND_ENABLED
    settings->rewind_enabled   = g_app_config.rewind_enabled;
#endif
#ifdef RECOMP_LAUNCHER_HAS_REWIND_DEPTH
    settings->rewind_depth     = g_app_config.rewind_depth;
#endif
#ifdef RECOMP_LAUNCHER_HAS_REWIND_INTERVAL
    settings->rewind_interval  = g_app_config.rewind_interval;
#endif
    for (int p = 0; p < INPUT_MAX_PLAYERS; p++) {
        int dev = g_input_map.p[p].device;
#ifdef RECOMP_LAUNCHER_HAS_COMBINED_INPUT
        settings->player_src[p] = dev == (INPUT_DEV_KEYBOARD | INPUT_DEV_GAMEPAD)
            ? RECOMP_LAUNCHER_SRC_BOTH : dev;
        memcpy(settings->player_gamepad_guid[p], g_input_map.p[p].gamepad_guid,
               sizeof g_input_map.p[p].gamepad_guid);
#else
        settings->player_src[p] = (dev == INPUT_DEV_NONE) ? 0
                         : (dev & INPUT_DEV_KEYBOARD) ? 1 : 2;
#endif
        settings->pad_mode[p]   = (g_input_map.p[p].pad_type == PAD_6BUTTON) ? 1 : 0;
        settings->deadzone[p]   = g_input_map.p[p].deadzone_pct;
    }

}

int genesis_app_launcher_run(const char *title, RecompLauncherCSettings *settings,
    const RecompLauncherCGameInfo *game, const char *assets,
    const char *initial_rom, char *picked, size_t capacity)
{
    int lr = recomp_launcher_run_window(title, settings, game, assets,
                                    initial_rom, picked, capacity);
    return lr;
}

void genesis_app_launcher_finish(int lr, const RecompLauncherCSettings *settings,
    const RecompLauncherCGameInfo *game, const char *settings_path,
    const char *rom_cache, const char *rom_path)
{
    if (lr == 0 || lr == 1) {
        app_config_reload_preserving_mods(settings_path);
        g_app_config.window_scale     = settings->window_scale;
        g_app_config.fullscreen       = settings->fullscreen;
        g_app_config.linear_filter    = settings->linear_filter;
        g_app_config.widescreen       = settings->widescreen;
        g_app_config.widescreen_cells = settings->widescreen_cells;
        g_app_config.volume           = settings->volume;
        g_app_config.audio_freq       = settings->audio_freq;
        g_app_config.skip_launcher    = settings->skip_launcher;
#ifdef RECOMP_LAUNCHER_HAS_REWIND_ENABLED
        g_app_config.rewind_enabled   = settings->rewind_enabled != 0;
#endif
#ifdef RECOMP_LAUNCHER_HAS_REWIND_DEPTH
        g_app_config.rewind_depth     = settings->rewind_depth;
#endif
#ifdef RECOMP_LAUNCHER_HAS_REWIND_INTERVAL
        g_app_config.rewind_interval  = settings->rewind_interval;
#endif
        for (int p = 0; p < game->num_players; p++) {
            int src = settings->player_src[p];
#ifdef RECOMP_LAUNCHER_HAS_COMBINED_INPUT
            g_input_map.p[p].device = src == RECOMP_LAUNCHER_SRC_BOTH
                ? INPUT_DEV_KEYBOARD | INPUT_DEV_GAMEPAD
                : src == 1 ? INPUT_DEV_KEYBOARD : src == 2 ? INPUT_DEV_GAMEPAD : INPUT_DEV_NONE;
            if (g_input_map.p[p].device & INPUT_DEV_GAMEPAD) {
                const char *guid=settings->player_gamepad_guid[p];
                if(strcmp(g_input_map.p[p].gamepad_guid,guid)) {
                    g_input_map.p[p].gamepad_order=0;
                    g_input_map.p[p].gamepad_serial[0]=0;
                    g_input_map.p[p].gamepad_name[0]=0;
                    memcpy(g_input_map.p[p].gamepad_guid,guid,sizeof g_input_map.p[p].gamepad_guid);
                    g_input_map.p[p].gamepad_guid[sizeof g_input_map.p[p].gamepad_guid-1]=0;
                }
            }
#else
            /* Older launcher pins expose the combined choice as Keyboard. */
            if (!(src == 1 && g_input_map.p[p].device ==
                  (INPUT_DEV_KEYBOARD | INPUT_DEV_GAMEPAD)))
                g_input_map.p[p].device = (src == 1) ? INPUT_DEV_KEYBOARD
                                            : (src == 2) ? INPUT_DEV_GAMEPAD
                                            : INPUT_DEV_NONE;
#endif
            if (game->pad_mode_selectable)
                g_input_map.p[p].pad_type = (settings->pad_mode[p] == 1) ? PAD_6BUTTON : PAD_3BUTTON;
            g_input_map.p[p].deadzone_pct = settings->deadzone[p];
        }
        app_config_save(settings_path);
        if (lr == 0 && rom_path && rom_path[0] && rom_cache) rom_cfg_write(rom_cache, rom_path);
    }
}

#endif
