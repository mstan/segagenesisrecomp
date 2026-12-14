#!/usr/bin/env python3
"""Execute real generated C for RTR used as a subroutine return.

No game ROM is needed. Pass a built GenesisRecomp and a native C compiler (same shape
as test_trap_call.py). RTR pops the CCR from the stack, then the PC (M68000 PRM, RTR).
A subroutine that saves the caller's flags with `move.w sr,-(sp)` and ends in `rtr`
therefore returns to its caller with the caller's condition codes, like RTS.

The synthetic ROM has one such subroutine and two callers, one reaching it with
JSR (xxx).L and one with BSR.W. Each caller records A7 before the call, then after
the return records SR and A7 and sets a marker (MOVEA and MOVE from SR leave the
flags alone, so the CCR at the call is the input CCR). For every CCR input (32 values) the
test checks that the caller ran past the call (marker set), that the CCR equals the
input (the subroutine flipped all five flags before its rtr), that A7 is the same
before and after the call, and that A7 is balanced on return to the harness.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

CONFIG = """[game]
output_prefix = "rtr"

[functions]
extra = [0x200, 0x220, 0x240]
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

CALLERS = [(0x200, "JSR"), (0x240, "BSR")]
SP_INIT = 0xFFFE00

HARNESS = r'''
#include "genesis_runtime.h"
#include "game_spec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
M68KState g_cpu;
uint8_t g_rom[0x400000], g_ram[0x10000];
const GameSpec g_game_spec = {0};
uint64_t g_native_insn_count, g_native_span_count, g_frame_count;
uint64_t g_native_direct_calls, g_native_direct_tails;
GenesisNativeRegisterBudget g_native_register_budget={0,0,0,1,0,0};
uint32_t g_cycle_accumulator, g_audio_cycle_counter, g_vblank_threshold = 0xFFFFFFFFu;
int pending, *g_rte_pending_ptr = &pending, g_early_return, g_ws_margin;
uint8_t m68k_read8(uint32_t a) {
    a &= 0xFFFFFFu;
    return a < 0x400000u ? g_rom[a] : g_ram[a & 65535];
}
uint16_t m68k_read16(uint32_t a) { return (m68k_read8(a)<<8)|m68k_read8(a+1); }
uint32_t m68k_read32(uint32_t a) { return ((uint32_t)m68k_read16(a)<<16)|m68k_read16(a+2); }
void m68k_write8(uint32_t a,uint8_t v) { if ((a & 0xFFFFFFu) >= 0x400000u) g_ram[a&65535]=v; }
void m68k_write16(uint32_t a,uint16_t v) { m68k_write8(a,v>>8);m68k_write8(a+1,v); }
void m68k_write32(uint32_t a,uint32_t v) { m68k_write16(a,v>>16);m68k_write16(a+2,v); }
void recomp_push_return(uint32_t a) { g_cpu.A[7]-=4;m68k_write32(g_cpu.A[7],a); }
void glue_check_vblank(void) { abort(); }
void glue_sr_written(void) {}
void m68k_trap_vector(uint8_t v) { fprintf(stderr,"unexpected trap vector %u\n",v); abort(); }
uint32_t recomp_resolve_ram_trampoline(uint32_t a) { return a; }
int recomp_dispatch_ram_stub(uint32_t a) { (void)a; return 0; }
void genesis_log_dispatch_miss(uint32_t a) { fprintf(stderr,"miss %x\n",a); abort(); }
void hybrid_jmp_interpret(uint32_t a) { call_by_address(a); }
void hybrid_call_interpret(uint32_t a) { call_by_address(a); }
void genesis_log_interior_label_miss(uint32_t a) { genesis_log_dispatch_miss(a); }
/* argv: rom entry. stdin: one ccr per line (hex).
 * stdout per line: "marker sr_after a7_before a7_after a7_end pending" (hex). */
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *rf = fopen(argv[1], "rb");
    if (!rf || fread(g_rom, 1, sizeof g_rom, rf) == 0) return 2;
    fclose(rf);
    uint32_t entry = (uint32_t)strtoul(argv[2], NULL, 0), ccr;
    while (scanf("%x", &ccr) == 1) {
        for (int i = 0; i < 8; i++) g_cpu.D[i] = 0xA5A5A5A5u;
        for (int i = 0; i < 7; i++) g_cpu.A[i] = 0xA5A5A5A5u;
        g_cpu.A[7] = 0xFFFE00u;
        g_cpu.SR = (uint16_t)(0x2700u | ccr);
        pending = 0;
        recomp_call_addr(entry);
        printf("%x %x %x %x %x %x\n", g_cpu.D[1], g_cpu.D[2], g_cpu.A[4], g_cpu.A[3],
               g_cpu.A[7], pending);
    }
    return 0;
}
'''


def build_rom():
    rom = bytearray(b"\xff" * 0x400)
    rom[0:8] = bytes.fromhex("00fffe00 00000200")
    rom[0x100:0x200] = b" " * 256
    rom[0x100:0x104] = b"SEGA"
    after = bytes.fromhex(
        "40c2"      # move.w sr,d2    (SR after the return)
        "264f"      # movea.l a7,a3   (A7 after the return)
        "7201"      # moveq  #1,d1    (marker: the caller ran past the call)
        "4e75")     # rts
    # $200: caller through JSR (xxx).L
    rom[0x200:0x200 + 14] = bytes.fromhex("284f" "4eb9 00000220") + after   # movea.l a7,a4; jsr $220
    # $220: subroutine that saves the caller's flags and returns with RTR
    rom[0x220:0x228] = bytes.fromhex(
        "40e7"      # move.w sr,-(sp)
        "0a3c 001f" # eori.b #$1F,ccr (flip every flag)
        "4e77")     # rtr
    # $240: caller through BSR.W
    disp = (0x220 - 0x244) & 0xFFFF
    rom[0x240:0x240 + 14] = bytes.fromhex("284f" "6100") + disp.to_bytes(2, "big") + after
    return rom


def executable(value, what):
    """A bare name is looked up on PATH; a value with a '/' is taken against the caller's cwd."""
    path = shutil.which(value) if "/" not in value else os.path.abspath(value)
    if not path or not os.access(path, os.X_OK) or os.path.isdir(path):
        raise SystemExit(f"{what} not found or not executable: {value}")
    return os.path.abspath(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path, required=True)
    ap.add_argument("--cc", type=Path, required=True)
    args = ap.parse_args()
    recompiler = executable(str(args.recompiler), "--recompiler")
    cc = executable(str(args.cc), "--cc")
    root = Path(__file__).resolve().parents[2]
    failures = []
    with tempfile.TemporaryDirectory(prefix="genesis-rtr-") as temp:
        d = Path(temp)
        (d / "test.bin").write_bytes(build_rom())
        (d / "game.toml").write_text(CONFIG)
        (d / "harness.c").write_text(HARNESS)
        p = subprocess.run([recompiler, "test.bin", "--game", "game.toml",
                            "--output-dir", "generated"], cwd=d, capture_output=True, text=True)
        if p.returncode:
            raise SystemExit(f"recompile failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
        sources = sorted((d / "generated").glob("rtr_part*.c")) + [d / "generated/rtr_dispatch.c", d / "harness.c"]
        c = subprocess.run([cc, "-std=c11", "-O1", "-I", str(root / "runner/include"),
                            "-I", str(root / "runner"), *map(str, sources), "-o", str(d / "test.exe")],
                           cwd=d, capture_output=True, text=True)
        if c.returncode:
            raise SystemExit(f"compile failed\n{c.stdout}\n{c.stderr}")
        for entry, label in CALLERS:
            cases = list(range(32))
            stdin = "".join(f"{ccr:x}\n" for ccr in cases)
            r = subprocess.run([str(d / "test.exe"), str(d / "test.bin"), hex(entry)], input=stdin,
                               cwd=d, capture_output=True, text=True)
            if r.returncode:
                raise SystemExit(f"run failed ({r.returncode})\n{r.stderr}")
            lines = r.stdout.splitlines()
            bad = []
            if len(lines) != len(cases):
                bad.append(f"short output ({len(lines)} of {len(cases)} lines)")
            for ccr, line in zip(cases, lines):
                marker, sr_after, a7_before, a7_after, a7_end, pending = (int(t, 16) for t in line.split())
                if marker != 1:
                    bad.append(f"ccr ${ccr:02X}: the caller did not continue after the {label} "
                               f"(marker ${marker:X}, want $1)")
                elif sr_after & 0x1F != ccr:
                    bad.append(f"ccr ${ccr:02X}: CCR after the return ${sr_after & 0x1F:02X}, want ${ccr:02X}")
                elif a7_after != a7_before:
                    bad.append(f"ccr ${ccr:02X}: caller A7 ${a7_after:X} after the call, ${a7_before:X} before")
                if a7_end != SP_INIT or pending:
                    bad.append(f"ccr ${ccr:02X}: on return to the harness A7 ${a7_end:X} (want ${SP_INIT:X}), "
                               f"pending unwind {pending}")
            if bad:
                print(f"FAIL RTR via {label}: {len(bad)} mismatch(es) in {len(cases)} cases; first: {bad[0]}")
                failures.append(label)
            else:
                print(f"PASS RTR via {label}: {len(cases)} cases")
    if failures:
        print(f"rtr_return: {len(failures)} failed")
        return 1
    print("rtr_return: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
