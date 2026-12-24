/*
 * Runtime side of generated cartridge code for the tool tests. Return slots and
 * TRAP are the runner's own code (guest_return.c); the rest models what glue.c
 * does with fibers and interrupts, which these tests do not have.
 * Include it after the harness's m68k_read, m68k_write and g_rom.
 */
#include "guest_return.c"

static int m68k_be32_nonzero(const uint8_t *p) { return p[0] | p[1] | p[2] | p[3]; }

/* Return-address checks read the instruction before the address, so the ROM
 * must be there even when a harness maps all guest reads to RAM. */
uint16_t glue_peek16(uint32_t a)
{
    a &= 0xFFFFFFu;
    if (a >= sizeof g_rom) return m68k_read16(a);
    if (!m68k_be32_nonzero(g_rom + 4)) {
        FILE *f = fopen("test.bin", "rb");
        if (!f || !fread(g_rom, 1, sizeof g_rom, f)) { fprintf(stderr, "no test.bin\n"); abort(); }
        fclose(f);
    }
    return (uint16_t)(g_rom[a] << 8 | g_rom[a + 1]);
}
uint32_t glue_peek32(uint32_t a) { return (uint32_t)glue_peek16(a) << 16 | glue_peek16(a + 2u); }
uint32_t genesis_loaded_rom_limit(void) { return (uint32_t)sizeof g_rom; }
void glue_check_vblank_at(uint32_t next_pc) { (void)next_pc; glue_check_vblank(); }
void genesis_sp_reload_from(uint32_t next_pc, uint32_t prev_sp) { (void)next_pc; (void)prev_sp; }
void genesis_continue_after_call(uint32_t pc) { recomp_tail_call(pc); }
/* Every RTE in these tests ends an exception handler. */
void genesis_rte_signal(void) { genesis_rte_raised(); g_rte_pending = 1; }
int genesis_trap_continue_at(uint32_t pc) { recomp_tail_call(pc); return 1; }
