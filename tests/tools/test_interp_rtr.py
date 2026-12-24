#!/usr/bin/env python3
"""Run the interpreter capsules on an RTR at their own return level.

No game ROM and no recompiler are needed. Pass a native GCC-compatible C
compiler. The test links runner/m68k_interp.c with minimal bus stubs and runs
code from work RAM through m68k_interp_run_ram_handler and
m68k_interp_run_framed. Needs the external/m68k-recomp-core submodule (the
decoder). RTR pops the CCR word, then the PC (M68000 PRM, RTR); the capsule
peeks the PC and leaves the return slot to its caller, so after an RTR at the
capsule's return level:

  * the CCR holds the popped word's flags (bits 5-7 read as zero) and the
    system byte of SR is unchanged;
  * A7 points at the caller's return slot (A7-neutral, as for RTS);
  * the exit PC is the caller's return address.

The same RTR one call deeper (exec_one) and a plain RTS are the baselines.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

HARNESS = r'''
#include <stdio.h>
#include <string.h>
#include "genesis_runtime.h"
#include "m68k_interp.h"
M68KState g_cpu;
uint8_t g_rom[0x400000], g_ram[0x10000];
uint32_t g_cycle_accumulator, g_audio_cycle_counter, g_vblank_threshold = 0xFFFFFFFFu;
uint64_t g_native_insn_count;
static int pending; int *g_rte_pending_ptr = &pending;
static uint8_t rd(uint32_t a) {
    a &= 0xFFFFFFu;
    return a >= 0xFF0000u ? g_ram[a & 0xFFFFu] : a < 0x400000u ? g_rom[a] : 0xFF;
}
uint8_t  m68k_read8(uint32_t a)  { return rd(a); }
uint16_t m68k_read16(uint32_t a) { return (uint16_t)(rd(a) << 8 | rd(a + 1)); }
uint32_t m68k_read32(uint32_t a) { return (uint32_t)m68k_read16(a) << 16 | m68k_read16(a + 2); }
void m68k_write8(uint32_t a, uint8_t v)   { a &= 0xFFFFFFu; if (a >= 0xFF0000u) g_ram[a & 0xFFFFu] = v; }
void m68k_write16(uint32_t a, uint16_t v) { m68k_write8(a, v >> 8); m68k_write8(a + 1, (uint8_t)v); }
void m68k_write32(uint32_t a, uint32_t v) { m68k_write16(a, v >> 16); m68k_write16(a + 2, (uint16_t)v); }
uint32_t glue_peek32(uint32_t a) { return m68k_read32(a); }
uint16_t glue_peek16(uint32_t a) { return m68k_read16(a); }
void glue_check_vblank(void) {}
uint64_t g_frame_count;
void genesis_rte_raised(void) {}
void genesis_sp_reload_from(uint32_t next_pc, uint32_t prev_sp) { (void)next_pc; (void)prev_sp; }
void recomp_call_addr(uint32_t a) { (void)a; }
void genesis_stop_until_interrupt(uint16_t sr) { (void)sr; }
void glue_sr_written(void) {}
int game_instruction_hook_site(uint32_t pc) { (void)pc; return 0; }
int genesis_game_instruction_hook(uint32_t pc) { (void)pc; return 0; }

/* Run code from $FF0100 with CCR $00 and A7 = $FFFE00, where the caller's
 * return slot holds $001234. Check status, exit PC, A7 and CCR. */
static int run(const char *name, int framed, const uint8_t *code, size_t n, unsigned want_ccr) {
    memset(g_ram, 0, sizeof g_ram); memset(&g_cpu, 0, sizeof g_cpu);
    memcpy(&g_ram[0x0100], code, n);
    g_cpu.SR = 0x2700;
    g_cpu.A[7] = 0xFFFE00u;
    m68k_write32(0xFFFE00u, 0x00001234u);
    uint32_t exit_pc = 0;
    M68kiStatus st = framed ? m68k_interp_run_framed(0xFF0100u, &exit_pc)
                            : m68k_interp_run_ram_handler(0xFF0100u, &exit_pc);
    unsigned a7 = g_cpu.A[7] & 0xFFFFFFu, ccr = g_cpu.SR & 0xFFu;
    int ok = st == M68KI_OK && exit_pc == 0x001234u && a7 == 0xFFFE00u && ccr == want_ccr
             && (g_cpu.SR & 0xFF00u) == 0x2700u;
    printf("%s %s: status=%d exit_pc=$%06X A7=$%06X SR=$%04X (want $001234, $FFFE00, $%04X)\n",
           ok ? "ok  " : "FAIL", name, (int)st, exit_pc, a7, g_cpu.SR, 0x2700u | want_ccr);
    return !ok;
}

int main(void) {
    /* move.w #$0015,-(sp) ; rtr */
    static const uint8_t top[] = {0x3F,0x3C,0x00,0x15, 0x4E,0x77};
    /* move.w #$FFF5,-(sp) ; rtr  (bits 5-7 of the CCR read as zero) */
    static const uint8_t high[] = {0x3F,0x3C,0xFF,0xF5, 0x4E,0x77};
    /* bsr.s +2 ; rts ; move.w #$0015,-(sp) ; rtr  (the RTR one call deeper) */
    static const uint8_t nested[] = {0x61,0x02, 0x4E,0x75, 0x3F,0x3C,0x00,0x15, 0x4E,0x77};
    /* rts */
    static const uint8_t rts[] = {0x4E,0x75};
    int bad = 0;
    bad |= run("ram_handler rts", 0, rts, sizeof rts, 0x00);
    bad |= run("ram_handler top-level rtr", 0, top, sizeof top, 0x15);
    bad |= run("ram_handler top-level rtr, word $FFF5", 0, high, sizeof high, 0x15);
    bad |= run("ram_handler nested rtr", 0, nested, sizeof nested, 0x15);
    bad |= run("framed rts", 1, rts, sizeof rts, 0x00);
    bad |= run("framed top-level rtr", 1, top, sizeof top, 0x15);
    bad |= run("framed top-level rtr, word $FFF5", 1, high, sizeof high, 0x15);
    bad |= run("framed nested rtr", 1, nested, sizeof nested, 0x15);
    return bad;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", required=True,
                    help="C compiler: a bare name is looked up on PATH, a path is taken as given")
    args = ap.parse_args()
    cc = shutil.which(args.cc) if "/" not in args.cc else str(Path(args.cc).resolve())
    if not cc:
        raise SystemExit(f"--cc not found: {args.cc}")
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="genesis-interp-rtr-") as temp:
        td = Path(temp)
        (td / "harness.c").write_text(HARNESS)
        exe = td / "test.exe"
        sources = [td / "harness.c", root / "runner/m68k_interp.c",
                   root / "recompiler/src/m68k_decoder.c", root / "recompiler/src/rom_parser.c"]
        cmd = [cc, "-std=c11", "-O1", "-I", root / "runner/include",
               "-I", root / "runner", "-I", root / "recompiler/src", *sources, "-o", exe]
        p = subprocess.run([str(x) for x in cmd], cwd=td, capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(f"compile failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
        p = subprocess.run([str(exe)], cwd=td, capture_output=True, text=True)
        print(p.stdout, end="")
        if p.returncode:
            raise SystemExit("FAIL interpreter capsule RTR (see lines above)")
        print("PASS capsule-level RTR pops and restores the CCR in both capsules")


if __name__ == "__main__":
    main()
