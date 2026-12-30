#!/usr/bin/env python3
"""Execute real generated C where linear flow leaves a function body at an address the body does not contain.

No game ROM is needed. Pass a built GenesisRecomp and a native GCC-compatible C compiler (same shape as
test_trap_call.py). The function scan stops at an instruction that does not validate (here MOVE.B D0,A1,
$1240, which has no byte form). The 68000 still falls through to that address; the generated code must not
act as if it does not. The synthetic ROM checks three shapes:

  * end of body: the last emitted instruction falls through to the stop. The function must leave through the
    dispatcher at the stop address, not return to its caller as if an RTS had run;
  * mid body: a conditional branch's not-taken path falls through to the stop, and the branch target is later
    in the same body. The not-taken path must leave through the dispatcher at the stop address, not run on into
    the branch target's code;
  * empty body: an entry whose first instruction does not validate. A call to it (static or by address) must
    reach the dispatcher's miss path for that address, not return at once.

The harness records dispatcher misses instead of interpreting them (a runner hands them to its interpreter).
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

CONFIG = """[game]
output_prefix = "ft"
[functions]
extra = [0x300, 0x320, 0x360]
[ram_layout]
game_mode = 0
vint_runcount = 0
vint_routine = 0
plc_pending = 0
initial_ssp = 0xFFFE00
vbla_stack = 0
intr_stack = 0
player_object = 0
level_modes = []
"""

HARNESS = r'''
#include "genesis_runtime.h"
#include "game_spec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
M68KState g_cpu;
uint8_t g_rom[0x400000], g_ram[0x10000];
const GameSpec g_game_spec = {0};
uint64_t g_native_insn_count, g_frame_count, g_native_direct_calls, g_native_direct_tails;
uint32_t g_cycle_accumulator, g_audio_cycle_counter, g_vblank_threshold = 0xFFFFFFFFu;
int pending, *g_rte_pending_ptr = &pending, g_early_return, g_ws_margin;
static uint32_t misses[16];
static int miss_count;
uint8_t m68k_read8(uint32_t a) { return g_ram[a & 65535]; }
uint16_t m68k_read16(uint32_t a) { return (m68k_read8(a)<<8)|m68k_read8(a+1); }
uint32_t m68k_read32(uint32_t a) { return ((uint32_t)m68k_read16(a)<<16)|m68k_read16(a+2); }
void m68k_write8(uint32_t a,uint8_t v) { g_ram[a&65535]=v; }
void m68k_write16(uint32_t a,uint16_t v) { m68k_write8(a,v>>8);m68k_write8(a+1,v); }
void m68k_write32(uint32_t a,uint32_t v) { m68k_write16(a,v>>16);m68k_write16(a+2,v); }
void recomp_push_return(uint32_t a) { g_cpu.A[7]-=4;m68k_write32(g_cpu.A[7],a); }
void glue_check_vblank(void) { abort(); }
void glue_sr_written(void) {}
void m68k_trap_vector(uint8_t v) { fprintf(stderr,"unexpected trap vector %u\n",v); abort(); }
uint32_t recomp_resolve_ram_trampoline(uint32_t a) { return a; }
int recomp_dispatch_ram_stub(uint32_t a) { (void)a; return 0; }
void genesis_log_dispatch_miss(uint32_t a) {
    if (miss_count == 16) abort();
    misses[miss_count++] = a;
}
#include "../tests/tools/guest_runtime_stubs.h"
void hybrid_jmp_interpret(uint32_t a) { call_by_address(a); }
void hybrid_call_interpret(uint32_t a) { call_by_address(a); }
void genesis_log_interior_label_miss(uint32_t a) { genesis_log_dispatch_miss(a); }
static int check(const char *what, uint32_t got, uint32_t want) {
    if (got == want) return 0;
    fprintf(stderr, "%s: got $%X want $%X\n", what, got, want); return 1;
}
int main(void) {
    int bad = 0;
    g_cpu.A[7] = 0xFFFE00;
    g_cpu.SR = 0x2700;
    recomp_call_addr(0x200);
    bad |= check("end of body: D1", g_cpu.D[1], 6);
    bad |= check("mid body: D2 (the branch target's code must not run)", g_cpu.D[2], 0);
    bad |= check("A7 balanced", g_cpu.A[7], 0xFFFE00);
    call_by_address(0x360);
    static const uint32_t want[] = { 0x304, 0x324, 0x360, 0x360 };
    static const char *const what[] = { "end of body", "mid body", "empty body, static call",
                                        "empty body, call by address" };
    for (int i = 0; i < 4; i++) {
        uint32_t got = i < miss_count ? misses[i] : 0;
        if (got != want[i]) {
            fprintf(stderr, "%s: dispatcher miss %d is $%X, want $%X\n", what[i], i, got, want[i]);
            bad = 1;
        }
    }
    bad |= check("dispatcher misses", (uint32_t)miss_count, 4);
    return bad;
}
'''


def run(cmd, cwd):
    p = subprocess.run([str(x) for x in cmd], cwd=cwd, capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"{cmd[0]} failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
    return p


def build_rom():
    rom = bytearray(b"\xff" * 0x400)
    rom[0:8] = bytes.fromhex("00fffe00 00000200")
    rom[0x100:0x200] = b" " * 256
    rom[0x100:0x104] = b"SEGA"
    code = {
        # main: jsr $300 / jsr $320 / jsr $360 / rts
        0x200: "4eb900000300 4eb900000320 4eb900000360 4e75",
        # end of body: moveq #5,d1 / addq.l #1,d1 / move.b d0,a1 (stop) / moveq #9,d1 / rts
        0x300: "7205 5281 1240 7209 4e75",
        # mid body: moveq #1,d0 / beq.s $326 (not taken) / move.b d0,a1 (stop) / $326: addq.l #1,d2 / rts
        0x320: "7001 6702 1240 5282 4e75",
        # empty body: move.b d0,a1 (stop) / rts
        0x360: "1240 4e75",
    }
    for addr, hexcode in code.items():
        b = bytes.fromhex(hexcode.replace(" ", ""))
        rom[addr:addr + len(b)] = b
    return rom


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path, required=True)
    ap.add_argument("--cc", type=Path, required=True)
    args = ap.parse_args()
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="genesis-fallthrough-exit-") as temp:
        td = Path(temp)
        (td / "game.toml").write_text(CONFIG)
        (td / "harness.c").write_text(HARNESS)
        (td / "test.bin").write_bytes(build_rom())
        run([args.recompiler.resolve(), "test.bin", "--game", "game.toml",
             "--output-dir", "generated"], td)
        parts = sorted((td / "generated").glob("ft_part*.c"))
        exe = td / "test.exe"
        sources = parts + [td / "generated/ft_dispatch.c", td / "harness.c"]
        run([args.cc.resolve(), "-std=c11", "-O1", "-I", root / "runner/include",
             "-I", root / "runner", *sources, "-o", exe], td)
        p = subprocess.run([str(exe)], cwd=td, capture_output=True, text=True)
        if p.returncode:
            raise SystemExit(f"FAIL fall-through exits\n{p.stderr}")
        print("PASS end-of-body, mid-body and empty-body fall-through exits reach the dispatcher")


if __name__ == "__main__":
    main()
