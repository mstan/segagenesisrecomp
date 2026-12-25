/* The exception frame of a native interrupt delivery reaches the debug
 * write-trace hook byte by byte, before it lands; with no hook installed the
 * frame write is unchanged. */
#include "../../runner/mem_trace.h"
#include <assert.h>
#include <string.h>

void (*g_mem_write_trace_fn)(uint32_t byte_address, uint8_t value, uint32_t target_cycle) = NULL;

static uint8_t ram[65536];
static struct { uint32_t address, cycle; uint8_t value, before; } calls[16];
static unsigned ncalls;

static void record(uint32_t byte_address, uint8_t value, uint32_t target_cycle)
{
    assert(ncalls < 16);
    calls[ncalls].address = byte_address;
    calls[ncalls].value = value;
    calls[ncalls].cycle = target_cycle;
    calls[ncalls].before = ram[byte_address & 0xFFFFu];
    ncalls++;
}

int main(void)
{
    static uint8_t plain[65536];
    memset(ram, 0xA5, sizeof ram);
    memset(plain, 0xA5, sizeof plain);

    /* No hook: the same bytes as the untraced write, and no call. */
    native_interrupt_frame_write(plain, 0xFFFDFAu, 0x2315, 0x00001EC4u);
    native_interrupt_frame_write_traced(ram, 0xFFFDFAu, 0x2315, 0x00001EC4u, 123);
    assert(!memcmp(ram, plain, sizeof ram) && ncalls == 0);

    /* Hook installed: six byte writes, SR then PC, in address order, each
     * reported before it lands, with the caller's cycle. */
    memset(ram, 0xA5, sizeof ram);
    g_mem_write_trace_fn = record;
    native_interrupt_frame_write_traced(ram, 0xFFFDFAu, 0x2700, 0x00123456u, 4567);
    const uint8_t bytes[6] = {0x27, 0x00, 0x00, 0x12, 0x34, 0x56};
    assert(ncalls == 6);
    for (unsigned i = 0; i < 6; ++i) {
        assert(calls[i].address == 0xFFFDFAu + i);
        assert(calls[i].value == bytes[i]);
        assert(calls[i].cycle == 4567);
        assert(calls[i].before == 0xA5);
    }
    assert(!memcmp(ram + 0xFDFA, bytes, 6) && ram[0xFDF9] == 0xA5 && ram[0xFE00] == 0xA5);
    return 0;
}
