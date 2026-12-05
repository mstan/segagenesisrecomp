#pragma once
#include "recomp_launcher.h"

/* The launcher/settings bridge is shared by every machine using this runner.
 * A machine supplies only its GameInfo (images, capabilities and providers). */
void genesis_app_launcher_settings(RecompLauncherCSettings *settings);
int genesis_app_launcher_run(const char *title, RecompLauncherCSettings *settings,
    const RecompLauncherCGameInfo *game, const char *assets,
    const char *initial_rom, char *picked, size_t capacity);
/* Call after machine-specific Play/session handling, before boot. This preserves
 * the original netplay ordering and imports the binding editor's saved changes. */
void genesis_app_launcher_finish(int result, const RecompLauncherCSettings *settings,
    const RecompLauncherCGameInfo *game, const char *settings_path,
    const char *rom_cache, const char *rom_path);
