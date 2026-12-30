/* genesis_remix.h -- optional Visual Remix presentation adapter.
 *
 * Compile-time adapter for recomp-remix-api (recomp_remix_api.h). Built only
 * when GENESIS_ENABLE_VISUAL_REMIX is set; a build without it contains none
 * of this code.
 *
 * Presentation only, read-only inputs. The adapter is activated strictly by
 * an enabled data-only preloaded mod package whose manifest names the trusted
 * plugin "segagenesisrecomp.visual_remix". There is no runtime library
 * loading, no environment variable, no settings key and no startup probe.
 * With no remix package enabled nothing is logged or allocated, no scanline
 * is observed and every hook returns on one null check.
 *
 * Everything here runs on the frontend's main thread, which also runs the
 * simulation tick and presents the picture.
 */
#ifndef GENESIS_REMIX_H
#define GENESIS_REMIX_H

#include <stddef.h>
#include <stdint.h>

#include "genesis_vdp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GENESIS_REMIX_PLUGIN_ID "segagenesisrecomp.visual_remix"

struct RrmxContext;
/* Non-null only while a remix package is active. Read it through
 * genesis_remix_active(); only the adapter writes it. */
extern struct RrmxContext *g_genesis_remix_context;
static inline int genesis_remix_active(void) { return g_genesis_remix_context != NULL; }

/* Tell the mod runtime this executable provides the plugin. Call once before
 * genesis_preloaded_mod_initialize. Registration alone changes nothing. */
void genesis_remix_register_mod_plugin(void);

/* Game start, after the verified original image is bound to the mod runtime.
 * Activates the package the player enabled, if any. Reads no file and logs
 * nothing otherwise. */
void genesis_remix_start(const char *game_id, const char *display_name);

/* Activate directly from a package directory (used by genesis_remix_start and
 * by tests). Fails closed with one log line. Returns the RrmxStatus value;
 * 0 is success. */
int genesis_remix_activate_package(const char *game_id, const char *display_name,
                                   const char *package_root, char *error, size_t error_capacity);

/* A simulation tick is about to draw a new picture: forget what the previous
 * one was made of. */
void genesis_remix_begin_frame(void);

/* One finished output row of that picture, in order from row 0, called while
 * the VDP still holds the state the row was drawn from. `vdp` is only read.
 * `planes` is zero when the caller's raster job capture is enabled; plane
 * layers are then left out, because drawing them would disturb that capture. */
void genesis_remix_observe_line(const GVDP *vdp, int line, int planes);

/* The same for a row that went through a title's own video hooks. `native` is
 * the machine's row and `shown` the row the title presents, both ARGB8888 and
 * `width` pixels wide. Where the two differ the picture is no longer what the
 * machine drew: a sprite touching such a pixel is not listed, and one differing
 * row leaves out the picture's plane list. A row with no native counterpart
 * leaves the picture without any list. */
void genesis_remix_observe_title_line(const GVDP *vdp, int line, int planes,
                                      const uint32_t *native, const uint32_t *shown, int width);

/* Process one finished ARGB8888 picture. The input is never modified.
 * Returns the remixed ARGB8888 picture (tightly packed, *out_width pixels per
 * row) or NULL when inactive or when the core produced nothing, so ordinary
 * presentation continues. The pointer stays valid until the next call. */
const uint32_t *genesis_remix_process(const uint32_t *argb, size_t stride_pixels,
                                      int width, int height,
                                      int *out_width, int *out_height);

/* Build version text for a launcher. With no core linked this returns `base`
 * itself (the same pointer, NULL included) and leaves `out` untouched. */
const char *genesis_remix_format_build_version(const char *base, char *out, size_t capacity);

/* Destroy the remix context first, then release every host buffer. */
void genesis_remix_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* GENESIS_REMIX_H */
