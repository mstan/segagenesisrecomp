#pragma once
#include <stddef.h>
#include <stdio.h>

#ifndef GENESIS_PRELOADED_MODS
#define GENESIS_PRELOADED_MODS 0
#endif
#define GENESIS_HAS_PRELOADED_MODS GENESIS_PRELOADED_MODS

struct RecompLauncherCModProvider;
#ifdef __cplusplus
extern "C" {
#endif
#if GENESIS_PRELOADED_MODS
/* Engine-owned catalog/preferences. Called by the shared runner, including
 * standalone starts. Package metadata comes from bundled manifest.toml files. */
void genesis_preloaded_mod_initialize(const char *settings, const char *game);
void genesis_preloaded_mod_bind_image(const char *original_sha256);
void genesis_preloaded_mod_write_settings(FILE *file);
const struct RecompLauncherCModProvider *genesis_preloaded_mod_provider(
    const struct RecompLauncherCModProvider *base);

/* Title hooks query once at their own activation/reset boundary. Choices are
 * staged for the next start; this API never rewrites guest memory or code. */
int genesis_preloaded_mod_feature_enabled(const char *package, const char *feature);
int genesis_preloaded_mod_option(const char *package, const char *feature,
                                const char *option, char *out, size_t capacity);
/* A plain, player-facing failure sentence; NULL clears the previous reason.
 * Reporting does not refuse Play or overwrite the player's enabled choice. */
void genesis_preloaded_mod_report_error(const char *package, const char *feature,
                                      const char *reason);
#else
/* Small standalone engine checks that do not use the runner target keep the
 * pre-existing settings contract without adding a launcher dependency. */
static inline void genesis_preloaded_mod_initialize(const char *a,const char *b) {(void)a;(void)b;}
static inline void genesis_preloaded_mod_bind_image(const char *a) {(void)a;}
static inline void genesis_preloaded_mod_write_settings(FILE *a) {(void)a;}
static inline const struct RecompLauncherCModProvider *genesis_preloaded_mod_provider(
    const struct RecompLauncherCModProvider *base) {return base;}
static inline int genesis_preloaded_mod_feature_enabled(const char *a,const char *b) {(void)a;(void)b;return 0;}
static inline int genesis_preloaded_mod_option(const char *a,const char *b,const char *c,char *d,size_t n)
{(void)a;(void)b;(void)c;if(d&&n)*d=0;return 0;}
static inline void genesis_preloaded_mod_report_error(const char *a,const char *b,const char *c)
{(void)a;(void)b;(void)c;}
#endif
#ifdef __cplusplus
}
#endif
