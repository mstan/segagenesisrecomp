#!/usr/bin/env python3
"""Execute real generated C for NEGX and compare the condition codes with the M68000 PRM.

No game ROM is needed. Pass a built GenesisRecomp and a native C compiler (same shape
as test_trap_call.py). NEGX computes 0 - D - X. Per the PRM: N is the result MSB; Z is
cleared by a nonzero result and unchanged otherwise; V = Dm & Rm; C = X = Dm | Rm,
where Dm and Rm are the operand and result MSBs. The expectations below are computed
from those formulas, not from the generator.

For NEGX.B, .W and .L on a data register and on (A0), every operand in {0, 1, sign,
sign-1, all ones} is run with every CCR input (32 values), and both the result and the
five low CCR bits are compared.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

CONFIG = """[game]
output_prefix = "ng"

[functions]
extra = [0x200, 0x220, 0x240, 0x260, 0x280, 0x2A0]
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

# (entry, size in bits, memory operand)
FUNCS = [(0x200, 8, False), (0x220, 16, False), (0x240, 32, False),
         (0x260, 8, True), (0x280, 16, True), (0x2A0, 32, True)]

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
#include "../tests/tools/guest_runtime_stubs.h"
void hybrid_jmp_interpret(uint32_t a) { call_by_address(a); }
void hybrid_call_interpret(uint32_t a) { call_by_address(a); }
void genesis_log_interior_label_miss(uint32_t a) { genesis_log_dispatch_miss(a); }
/* argv: rom entry. stdin: "operand ccr" lines (hex). stdout: "ccr d0 mem" per line. */
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *rf = fopen(argv[1], "rb");
    if (!rf || fread(g_rom, 1, sizeof g_rom, rf) == 0) return 2;
    fclose(rf);
    uint32_t entry = (uint32_t)strtoul(argv[2], NULL, 0), operand, ccr;
    while (scanf("%x %x", &operand, &ccr) == 2) {
        for (int i = 0; i < 8; i++) g_cpu.D[i] = 0xA5A5A5A5u;
        g_cpu.D[0] = operand;
        g_cpu.A[0] = 0xFF8000u;
        g_cpu.A[7] = 0xFFFE00u;
        m68k_write32(0xFF8000u, operand);   /* memory form: operand in the top bytes */
        m68k_write32(0xFF8004u, 0x5A5A5A5Au);
        g_cpu.SR = (uint16_t)(0x2700u | ccr);
        recomp_call_addr(entry);
        printf("%x %x %x\n", g_cpu.SR & 0x1Fu, g_cpu.D[0], m68k_read32(0xFF8000u));
    }
    return 0;
}
'''


def build_rom():
    rom = bytearray(b"\xff" * 0x400)
    rom[0:8] = bytes.fromhex("00fffe00 00000200")
    rom[0x100:0x200] = b" " * 256
    rom[0x100:0x104] = b"SEGA"
    for (entry, bits, mem) in FUNCS:
        op = {8: 0x4000, 16: 0x4040, 32: 0x4080}[bits] | (0x10 if mem else 0)  # NEGX.<sz> D0 / (A0)
        rom[entry:entry + 4] = op.to_bytes(2, "big") + bytes.fromhex("4e75")   # NEGX; RTS
    return rom


def model(bits, operand, ccr):
    """PRM NEGX: returns (ccr, result), result masked to the operand size."""
    mask = (1 << bits) - 1
    x = (ccr >> 4) & 1
    z = (ccr >> 2) & 1
    d = operand & mask
    r = (0 - d - x) & mask
    dm, rm = (d >> (bits - 1)) & 1, (r >> (bits - 1)) & 1
    n = rm
    z = z if r == 0 else 0
    v = dm & rm
    c = dm | rm
    return (c << 4) | (n << 3) | (z << 2) | (v << 1) | c, r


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
    with tempfile.TemporaryDirectory(prefix="genesis-negx-") as temp:
        d = Path(temp)
        (d / "test.bin").write_bytes(build_rom())
        (d / "game.toml").write_text(CONFIG)
        (d / "harness.c").write_text(HARNESS)
        p = subprocess.run([recompiler, "test.bin", "--game", "game.toml",
                            "--output-dir", "generated"], cwd=d, capture_output=True, text=True)
        if p.returncode:
            raise SystemExit(f"recompile failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
        sources = sorted((d / "generated").glob("ng_part*.c")) + [d / "generated/ng_dispatch.c", d / "harness.c"]
        c = subprocess.run([cc, "-std=c11", "-O1", "-I", str(root / "runner/include"),
                            "-I", str(root / "runner"), *map(str, sources), "-o", str(d / "test.exe")],
                           cwd=d, capture_output=True, text=True)
        if c.returncode:
            raise SystemExit(f"compile failed\n{c.stdout}\n{c.stderr}")
        for entry, bits, mem in FUNCS:
            sign = 1 << (bits - 1)
            operands = [0, 1, sign, sign - 1, (1 << bits) - 1]
            cases = [(op << (32 - bits) if mem else op, ccr) for op in operands for ccr in range(32)]
            stdin = "".join(f"{o:x} {ccr:x}\n" for o, ccr in cases)
            r = subprocess.run([str(d / "test.exe"), str(d / "test.bin"), hex(entry)], input=stdin,
                               cwd=d, capture_output=True, text=True)
            if r.returncode:
                raise SystemExit(f"run failed ({r.returncode})\n{r.stderr}")
            bad = []
            for (o, ccr), line in zip(cases, r.stdout.splitlines()):
                got_ccr, got_d0, got_mem = (int(t, 16) for t in line.split())
                operand = (o >> (32 - bits)) if mem else (o & ((1 << bits) - 1))
                want_ccr, want_r = model(bits, operand, ccr)
                got_r = (got_mem >> (32 - bits)) if mem else (got_d0 & ((1 << bits) - 1))
                if (got_ccr, got_r) != (want_ccr, want_r):
                    bad.append(f"operand ${operand:X} ccr ${ccr:02X}: got ccr ${got_ccr:02X} result ${got_r:X}, "
                               f"want ccr ${want_ccr:02X} result ${want_r:X}")
            label = f"NEGX.{ {8: 'B', 16: 'W', 32: 'L'}[bits] } {'(A0)' if mem else 'D0'}"
            if len(r.stdout.splitlines()) != len(cases):
                bad.append("short output")
            if bad:
                print(f"FAIL {label}: {len(bad)} of {len(cases)} mismatch; first: {bad[0]}")
                failures.append(label)
            else:
                print(f"PASS {label}: {len(cases)} cases")
    if failures:
        print(f"negx_flags: {len(failures)} failed")
        return 1
    print("negx_flags: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
