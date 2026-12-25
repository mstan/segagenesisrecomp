#ifndef GENESIS_MEM_TRACE_H
#define GENESIS_MEM_TRACE_H
#include <stdint.h>
#include "native_interrupt_frame.h"

/* Debug memory-write trace hook on the own backend (glue.c defines it).
 *
 * g_mem_write_trace_fn: one call per byte the 68000 writes, in address order,
 *   before the byte lands: m68k_write8/16/32, and the 6-byte exception frame
 *   the runner pushes for a native interrupt delivery (which the 68000 writes
 *   itself on hardware). Users: --mem-write-log, reverse_debug.
 *
 * target_cycle is g_audio_cycle_counter at the call. Host-side accesses
 * (glue_poke, state load, the stack-area restore after a plain
 * interrupt delivery) are not 68000 writes and are not reported. The hook
 * defaults to NULL; with none installed the runner does nothing beyond the
 * NULL test. */
extern void (*g_mem_write_trace_fn)(uint32_t byte_address, uint8_t value, uint32_t target_cycle);

/* native_interrupt_frame_write, reporting the six frame bytes (SR, then PC)
 * to g_mem_write_trace_fn first, as m68k_write* does for its bytes. */
static inline void native_interrupt_frame_write_traced(uint8_t ram[65536], uint32_t sp,
                                                       uint16_t sr, uint32_t pc,
                                                       uint32_t target_cycle)
{
    void (*const trace)(uint32_t, uint8_t, uint32_t) = g_mem_write_trace_fn;
    if (trace) {
        const uint8_t bytes[6] = {(uint8_t)(sr >> 8), (uint8_t)sr, (uint8_t)(pc >> 24),
                                  (uint8_t)(pc >> 16), (uint8_t)(pc >> 8), (uint8_t)pc};
        for (unsigned i = 0; i < 6; ++i)
            trace((sp + i) & 0xFFFFFFu, bytes[i], target_cycle);
    }
    native_interrupt_frame_write(ram, sp, sr, pc);
}
#endif
