#ifndef GENESIS_HOST_WAIT_H
#define GENESIS_HOST_WAIT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Host presentation only: no clock, handle or selected path enters simulation. */
void genesis_host_wait_until(uint64_t deadline, uint64_t frequency);
/* Low-CPU delivery wait: no final busy spin, including the portable fallback. */
void genesis_host_park_until(uint64_t deadline, uint64_t frequency);
void genesis_host_wait_shutdown(void);
int genesis_host_wait_native_active(void);
/* Local change: while a visible game is paced, run the calling (main) thread
 * above ordinary programs. Controller drivers such as BetterJoy run at Windows
 * priority 14 and preempt a normal thread many times a second; where the power
 * plan parks idle cores, Windows can leave it queued until its next 15.6 ms
 * clock tick. Call with 0 to go back. Repeated calls cost nothing. */
void genesis_host_frame_priority(int on);
#ifdef __cplusplus
}
#endif
#endif
