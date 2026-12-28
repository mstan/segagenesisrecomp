/* SPDX-License-Identifier: MIT
 * Optional dynamic 2D visual remix plugin adapter for segagenesisrecomp.
 * Zero compile-time dependency on any remix implementation; when inactive,
 * VDP scanline taps and presentation hooks reduce to a single flag check.
 */
#ifndef GENESIS_REMIX_H
#define GENESIS_REMIX_H

#include "genesis_vdp.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern bool g_genesis_remix_tap_enabled;

void genesis_remix_init(const char *game_id, const char *display_name);
void genesis_remix_shutdown(void);
void genesis_remix_set_netplay_active(bool active);
bool genesis_remix_is_active(void);

/* Per-scanline VDP layer tap hooks (invoked only when g_genesis_remix_tap_enabled). */
void genesis_remix_tap_clear_line(int line, int total);
void genesis_remix_tap_scanline(const GVDP *v, int line, int total, int content_start,
                                int content_end, int native_w, int offset,
                                int hs_a, int vs_a, int hs_b, int vs_b,
                                int window_x, int window_h_right, int window_v_in,
                                const uint8_t *plane_a, const uint8_t *plane_b,
                                const uint8_t *spr_idx, const uint8_t *spr_op);

/* Present a frame through the active 2D remix plugin.
 * Returns true and populates out_pixels / out_width / out_height (1x or HD scaled)
 * when a remixed frame was produced; returns false when inactive. */
bool genesis_remix_present(const uint32_t *base_argb, int width, int height, int src_stride,
                           const GVDP *vdp, const uint32_t **out_pixels,
                           int *out_width, int *out_height);

#ifdef __cplusplus
}
#endif

#endif /* GENESIS_REMIX_H */
