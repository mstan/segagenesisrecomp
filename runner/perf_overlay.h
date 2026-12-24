#ifndef GENESIS_PERF_OVERLAY_H
#define GENESIS_PERF_OVERLAY_H

#include <stdint.h>

/* Local change: the performance overlay. A small card in a corner of the
 * window with the frame rate, the frame time, the 1% and 0.1% lows, hitches
 * per minute, the game's speed, the sound buffered and the pacing mode; under
 * them a graph of the last 300 frame times (0-50 ms) and a log-scale histogram
 * of the last 3600 (about a minute), from which the lows and the hitch count
 * are taken. Ported from capcomcps1recomp's runtime/host/perf_overlay.cpp
 * (itself after Super3D's metrics panel, MIT, Copyright (c) 2026 vfjoo888),
 * drawn here with the runner's bitmap font (overlay_draw.h).
 *
 * Host presentation only: it reads host clocks, never guest state, and adds
 * no I/O to the frame except a rate-limited stderr line on a hitch.
 * F10 or GRAPHICS > PERFORMANCE OVERLAY switches it on and off (settings.ini
 * [video] perf_overlay, perf_overlay_position). */

#ifdef __cplusplus
extern "C" {
#endif

/* Each guest frame presented: the time now (ns, any monotonic clock), how many
 * guest frames ran for it, and the guest's own frame rate. */
void perf_overlay_presented(uint64_t now_ns, int guest_frames, double target_hz);

/* The stages of the loop iteration that ends with the next
 * perf_overlay_presented call (ms each), the sound buffered and the times the
 * sound ran dry so far. A frame that takes more than 1.5 frame periods is a
 * hitch: it is logged to stderr with these stages (at most 10 lines a second),
 * whether or not the card is shown. */
enum { PERF_STAGE_EVENTS, PERF_STAGE_EMULATE, PERF_STAGE_AUDIO, PERF_STAGE_HOST,
       PERF_STAGE_WAIT, PERF_STAGE_PRESENT, PERF_STAGE_COUNT };
void perf_overlay_stages(const double ms[PERF_STAGE_COUNT], double audio_ms, unsigned dry);

/* How frames are paced, for the card ("VRR", "VSYNC 120 HZ", "TIMER"). */
void perf_overlay_set_pacing(const char *text);
/* One line of totals on stderr: frames, hitches, 1% and 0.1% lows. */
void perf_overlay_summary(void);
/* Forget the previous present (after a menu or pause: that time is not a
 * frame). The history stays, as the graph's past. */
void perf_overlay_reset(void);

/* The card at the size it is drawn at for an output `out_height` pixels tall:
 * ARGB8888 pixels with alpha, its width and height. */
const uint32_t *perf_overlay_draw(int out_height, int *width, int *height);

#ifdef __cplusplus
}
#endif

#endif
