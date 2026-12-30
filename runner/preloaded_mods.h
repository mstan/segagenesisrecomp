#pragma once
#include <stddef.h>
#include <stdio.h>

/* Title libraries use the real API too. Only small engine unit targets
 * explicitly opt into stubs; an absent runner definition is not an Off mode. */
#if defined(GENESIS_PRELOADED_MODS_STUBS) && GENESIS_PRELOADED_MODS_STUBS
#define GENESIS_HAS_PRELOADED_MODS 0
#else
#define GENESIS_HAS_PRELOADED_MODS 1
#endif

struct RecompLauncherCModProvider;
#ifdef __cplusplus
extern "C" {
#endif
#if GENESIS_HAS_PRELOADED_MODS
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

/* Trusted plugins are presentation code linked into this executable, never
 * loaded from a package. A manifest names one with a [[plugin]] table (feature,
 * id). Register every id this executable provides before
 * genesis_preloaded_mod_initialize. A feature that names an id this executable
 * does not provide says so on the Mods page and never reads as enabled. */
int genesis_preloaded_mod_register_plugin(const char *id);
/* The enabled feature, matching the verified image, that names `plugin`.
 * Returns 0 when there is none or a buffer is too small. `root` receives the
 * directory that holds the package's manifest.toml, or "" when the package is
 * not a plain directory (APK assets). */
int genesis_preloaded_mod_plugin_package(const char *plugin, char *package, size_t package_capacity,
                                         char *feature, size_t feature_capacity,
                                         char *root, size_t root_capacity);
#else
/* Explicit engine-unit isolation; production title code never uses stubs. */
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
static inline int genesis_preloaded_mod_register_plugin(const char *a) {(void)a;return 0;}
static inline int genesis_preloaded_mod_plugin_package(const char *a,char *b,size_t bn,char *c,size_t cn,char *d,size_t dn)
{(void)a;if(b&&bn)*b=0;if(c&&cn)*c=0;if(d&&dn)*d=0;return 0;}
#endif
#ifdef __cplusplus
}
#endif
