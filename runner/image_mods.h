#pragma once
#include <stddef.h>
#include <stdio.h>

/* Title-owned resource descriptions; parsing, settings, UI and loaded-image
 * transactions are shared by the engine. Hashes are lowercase SHA-256. */
typedef struct GenesisImageMod {
    const char *id;
    const char *name;
    const char *description;
    const char *author;
    const char *patch_path;
    const char *patch_sha256;
    const char *output_sha256;
    size_t output_size;
    int default_enabled;
} GenesisImageMod;

struct RecompLauncherCModProvider;
#ifdef __cplusplus
extern "C" {
#endif
int genesis_image_mods_configure(const GenesisImageMod *mods, size_t count,
                                 const char *settings_path,
                                 const char *resource_root);
void genesis_image_mods_save(FILE *file);
const struct RecompLauncherCModProvider *genesis_image_mods_provider(
    const struct RecompLauncherCModProvider *base);
/* Apply once after the original was verified/bound, before guest execution.
 * No disk image is ever a destination. Failure rolls back all image writes. */
int genesis_image_mods_apply(void);
const char *genesis_image_mods_error(void);
#ifdef __cplusplus
}
#endif
