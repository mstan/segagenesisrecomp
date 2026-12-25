#ifndef GENESIS_MEM_TRACE_H
#define GENESIS_MEM_TRACE_H
#include <stdint.h>
#include "native_interrupt_frame.h"

/* Debug memory-access trace hooks on the own backend (glue.c defines them).
 *
 * g_mem_write_trace_fn: one call per byte the 68000 writes, in address order,
 *   before the byte lands: m68k_write8/16/32, and the 6-byte exception frame
 *   the runner pushes for a native interrupt delivery (which the 68000 writes
 *   itself on hardware). Users: --mem-write-log, reverse_debug.
 * g_mem_read_trace_fn: one call per 68000 data read (m68k_read8/16/32), at
 *   entry, with the access size in bytes (1, 2 or 4). No in-tree user; for
 *   tools that need read coverage (RAM ownership, watchpoints).
 *   Development builds only (GEN_ENABLE_TRACE); player builds never call it.
 *
 * target_cycle is g_audio_cycle_counter at the call. Writes are stamped after
 * the access's cycle bump and reads at entry, so with a main-CPU divisor above
 * 1, or a read that yields to the Z80, a read can carry a later stamp than the
 * write after it; order tools by call order, not by stamp.
 *
 * Any read made through m68k_read8/16/32 is reported, including the runner's
 * own peeks through them (BRA.W trampoline detection, the guest return-address
 * peek, the interpreter's vector fetches). Not reported: glue_peek, glue_poke,
 * state load, the stack-area restore after a plain interrupt delivery,
 * instruction fetch and VDP DMA source reads. Both hooks default to NULL; with
 * none installed the runner does nothing beyond the NULL test. */
extern void (*g_mem_write_trace_fn)(uint32_t byte_address, uint8_t value, uint32_t target_cycle);
extern void (*g_mem_read_trace_fn)(uint32_t byte_address, uint32_t size, uint32_t target_cycle);

/* native_interrupt_frame_write, reporting the six frame bytes in address
 * order (the SR word, then the PC long, as laid out in the frame) to
 * g_mem_write_trace_fn first, as m68k_write* does for its bytes. This is the
 * frame's layout order, not the bus order of a hardware exception. */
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
