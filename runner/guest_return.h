#ifndef GENESIS_GUEST_RETURN_H
#define GENESIS_GUEST_RETURN_H

#include <stdint.h>

/* End of the loaded cartridge image (glue.c). */
uint32_t genesis_loaded_rom_limit(void);
/* 1 when `pc` directly follows a JSR, BSR or TRAP. */
int genesis_follows_call(uint32_t pc);
/* 1 when `pc` directly follows a TRAP. */
int genesis_follows_trap(uint32_t pc);
/* Replace the "a real RTE raised this flag" mark; returns the old one. */
int *genesis_rte_mark(int *mark);
/* Continue at `pc`, where a TRAP handler returned instead of after the TRAP
 * (glue.c). Returns 1: the generated caller must return. */
int genesis_trap_continue_at(uint32_t pc);

#endif
