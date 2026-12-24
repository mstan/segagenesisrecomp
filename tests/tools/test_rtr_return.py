#!/usr/bin/env python3
"""Execute real generated C for RTR returns, in the shapes a game uses.

No game ROM is needed. Pass a built GenesisRecomp and a native C compiler (same shape
as test_trap_call.py). RTR pops the CCR word, then the PC (M68000 PRM, RTR): 6 bytes,
whoever pushed them. So a subroutine that saves its caller's flags with
`move.w sr,-(sp)` and ends in `rtr` returns to its caller like RTS, with the caller's
condition codes; a routine that first drops its own return slot returns one level up;
and an RTR that ends a TRAP handler returns past the TRAP like RTE.

Each shape below is hand-encoded into a synthetic ROM, recompiled, and run for all 32
CCR inputs. The checked caller records A7, calls, then records SR and A7 and sets a
marker. For every input the test checks that the caller ran past the call (marker),
that a continuation the guest skipped did not run (D0 untouched, unless the shape sets
it), the CCR where the shape defines it, A7 equal before and after the call, and A7
balanced with no pending unwind on return to the harness.

The image is run under five configs: the default, `trap_return_detect = true`,
`[[trap_inline]]` vectors 7 and 8 (2 bytes), "interrupt" and "debug-hook". In the
last two the harness enters a generated interrupt handler, the way the runner's
glue does (CPU state and the split stack delta saved, a 6-byte frame pushed below
A7, the pending unwind cleared before and after, CPU state restored): at every
cycle check ("interrupt"), or from the block hook of a `--reverse-debug` build
("debug-hook"; the runner's hook parks the game fiber there, the test runs the
handler instead, to check that nothing the hook reaches can take a call's RTR
token). The handler JSRs a subroutine and counts its return in RAM, and its body
holds an RTR (on a branch never taken), so its entry takes the call token like any
RTR routine's; the test checks the count
after every case. It does not model the runner's separate interrupt stack or the
interrupt mask. A second, small image covers alias entries (`function_aliases = true`).
Besides the CCR, the test checks that the upper SR byte is unchanged by the call
($27, or $07 where the routine cleared S).

Plain returns (the caller continues):
  PLAIN-JSR, PLAIN-BSR, DEEP3 (three nested calls), MOVEM, LINK, LOCALKEEP (caller pops
  a word it pushed before the call), DREG (CCR word pushed from a register), REPUSH
  (return address popped and pushed back), SRDROP, UNCOUNTED (A7 moved by CLR and a
  CCR pop), CAPCOND-PLAIN, TRAPNEST / TRAPNEST-SR (an RTR subroutine called from a TRAP
  handler that ends in RTE), SSW-ANDI (S cleared by ANDI to SR; the generator keeps one
  stack, so this checks the return path, not a user-stack switch), AL-HOST, AL-CALL,
  AL-SPLIT2-HOST (alias image).
Returns one level up or over a TRAP frame (these already worked; they must not change):
  SKIP, MOVEM-SKIP, CAPCOND-CAP, CAPSR, LOCAL-SKIP (callee drops the caller's word local
  too), SPLIT-JMP, SPLIT-BRA, SPLIT-IDX, SSW-SKIP, TRAP-RTR, TRAP3SR, SPLITTRAP,
  TRAPHELP, TRAPSWAP (a TRAP handler pops its frame and a JSR helper stores the saved
  TRAP PC in its own return slot before RTR, which returns past the TRAP), and probes where a split predecessor moves A7 without the generator
  counting it: LEA-SKIP, TST-SKIP, LEA-DYN (through a register JMP),
  TRAPPOP (TRAP handler), TRAPINL (inline-argument TRAP, inline config only),
  AL-SPLIT2 (split edge into an alias entry).
Rewritten return addresses covered (each takes the existing unwind and must keep working):
TRAPSWAP, V-RW-RTS (slot rewritten to an RTS stub), V-INL-RTS (slot advanced past an
inline argument word), V-POPPEA (slot popped, a stub pushed, then a tail jump).
Not covered (outside this generator's call model): a skip of more than one level, a
pointer (JSR (An)) call to an RTR subroutine, a plain RTR in a separate body entered by
a tail jump, a slot rewritten to code that does its own work before returning, and a
slot whose high byte alone is rewritten (it takes the existing unwind; on the 68000's
24-bit bus it would be a plain return).
V-TRAPJMP (a TRAP handler BSRs a plain RTR subroutine, then leaves without RTE) must
stop with trap_frame_mismatch under trap_return_detect and trap_inline: no RTE wrote
the PC, so the RTR subroutine must not leave its PC behind.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

SP_INIT = 0xFFFE00
AFTER = "40c2 264f 7201 4e75"   # move.w sr,d2; movea.l a7,a3; moveq #1,d1; rts
SKIPC = "7002 4e75"             # moveq #2,d0 (a continuation the guest skips); rts
ALL = ("default", "detect", "inline", "interrupt", "debug-hook")


def same(c): return c
def c15(c): return 0x15
def any_(c): return None
def tstz(c): return (c & 0x10) | 0x04   # after moveq #0 / tst of zero: X kept, Z set
def xonly(c): return c & 0x10           # after a MOVE of a nonzero positive value


class Image:
    def __init__(self, extra_game=""):
        self.r, self.cases, self.traps, self.entries, self.extra_game = {}, [], {}, [], extra_game

    def case(self, name, want, routines, call, setup="", d0=0xA5A5A5A5, configs=ALL, sr_hi=0x27, pc_check=False,
             abort_in=()):
        """pc_check: the call is a JSR to a routine whose RTR returns straight to the
        checked caller; in the interrupt run, g_cpu.PC must equal that return address
        at a cycle check (the RTR's own), with A7 already popped, and in every run PC must be
        back to the harness's value after the call. abort_in: configs in which the run must
        stop with trap_frame_mismatch."""
        self.r.update(routines)
        self.r["C_" + name] = ["284f", setup] + call + [AFTER]
        self.entries.append("C_" + name)
        ret = len(bytes.fromhex(("284f" + setup).replace(" ", ""))) + 6 if pc_check else None
        self.cases.append(("C_" + name, name, want, d0, configs, sr_hi, ret, abort_in))

    def layout(self):
        lens = {"jsr": 6, "jmp": 6, "lea_a0": 6, "lea_a1": 6, "lea_a2": 6, "bsr": 4, "bra": 4, "beq": 4}
        addr, self.at = 0x200, {}
        for name, parts in self.r.items():
            self.at[name] = addr
            size = sum(len(bytes.fromhex(p.replace(" ", ""))) if isinstance(p, str) else lens[p[0]] for p in parts)
            addr += (size + 0x0F) & ~0x0F

    def rom(self):
        # interrupt handler for the "interrupt" / "debug-hook" runs: JSR an RTS subroutine,
        # count at $FF9000, RTE; the RTR is on a branch never taken (moveq #0; beq over it)
        self.r.setdefault("isr", [("jsr", "isr_s"), "527900ff9000 7000 6702 4e77 4e73"])
        self.r.setdefault("isr_s", ["4e75"])
        for n in ("isr", "isr_s"):
            if n not in self.entries:
                self.entries.append(n)
        self.layout()
        rom = bytearray(b"\xff" * 0x2000)
        rom[0:8] = bytes.fromhex("00fffe00 00000200")
        for n, h in self.traps.items():
            rom[0x80 + 4 * n:0x84 + 4 * n] = self.at[h].to_bytes(4, "big")
        rom[0x100:0x200] = b" " * 256
        rom[0x100:0x104] = b"SEGA"
        for name, parts in self.r.items():
            a = self.at[name]
            for p in parts:
                if isinstance(p, str):
                    b = bytes.fromhex(p.replace(" ", ""))
                else:
                    op, lab = p
                    t = self.at[lab]
                    if op in ("jsr", "jmp", "lea_a0", "lea_a1", "lea_a2"):
                        b = bytes.fromhex({"jsr": "4eb9", "jmp": "4ef9", "lea_a0": "41f9", "lea_a1": "43f9",
                                           "lea_a2": "45f9"}[op]) + t.to_bytes(4, "big")
                    else:
                        b = bytes.fromhex({"bsr": "6100", "bra": "6000", "beq": "6700"}[op]) \
                            + ((t - (a + 2)) & 0xFFFF).to_bytes(2, "big")
                rom[a:a + len(b)] = b
                a += len(b)
        return rom

    def config(self, mode):
        game = self.extra_game + {"detect": "trap_return_detect = true\n"}.get(mode, "")
        tail = "[[trap_inline]]\nvector = 7\nbytes = 2\n[[trap_inline]]\nvector = 8\nbytes = 2\n" if mode == "inline" else ""
        return ('[game]\noutput_prefix = "rtr"\n' + game + "\n[functions]\nextra = [%s]\n" % ", ".join(
            hex(self.at[n]) for n in self.entries) + RAM_LAYOUT + tail)


RAM_LAYOUT = """[ram_layout]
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


def main_image():
    m = Image()
    e = m.entries
    # ---- plain returns ----
    m.case("PLAIN-JSR", same, {"pj": ["40e7 0a3c001f 4e77"]}, [("jsr", "pj")], pc_check=True)
    m.case("PLAIN-BSR", any_, {"pb_c": [("bsr", "pb"), "7005 4e75"], "pb": ["40e7 0a3c001f 4e77"]},
           [("jsr", "pb_c")], d0=5)
    m.case("DEEP3", any_, {"d3_a": [("jsr", "d3_b"), "5880 4e75"], "d3_b": [("jsr", "d3"), "5280 4e75"],
                           "d3": ["40e7 0a3c001f 4e77"]}, [("jsr", "d3_a")], d0=0xA5A5A5AA)
    m.case("MOVEM", same, {"mp": ["40e7 48e7e000 0a3c001f 4cdf0007 4e77"]}, [("jsr", "mp")], pc_check=True)
    m.case("LINK", same, {"lk": ["4e56fff8 4e5e 40e7 0a3c001f 4e77"]}, [("jsr", "lk")], pc_check=True)
    m.case("LOCALKEEP", any_, {"lc": ["3f00", ("jsr", "lr"), "3a1f 4e75"], "lr": ["40e7 0a3c001f 4e77"]},
           [("jsr", "lc")])
    m.case("DREG", c15, {"dr": ["3a3c0015 3f05 4e77"]}, [("jsr", "dr")], pc_check=True)
    m.case("REPUSH", xonly, {"rp": ["205f 2f08 40e7 0a3c001f 4e77"]}, [("jsr", "rp")], pc_check=True)
    m.case("SRDROP", same, {"sd": ["40e7 40e7 548f 0a3c001f 4e77"]}, [("jsr", "sd")], pc_check=True)
    m.case("UNCOUNTED", any_, {"uc": ["42a7 44df 4e77"]}, [("jsr", "uc")], pc_check=True)
    m.case("SSW-ANDI", same, {"wa": ["40e7 027cdfff 0a3c001f 4e77"]}, [("jsr", "wa")], sr_hi=0x07)
    # conditional: d4 != 0 drops the return address (returns one level up), d4 == 0 is a plain return
    m.case("CAPCOND-CAP", c15, {"cc_c": [("jsr", "cc"), SKIPC], "cc": ["4a44", ("beq", "cc_p"), "205f 3f3c0015 4e77"],
                                "cc_p": ["40e7 0a3c001f 4e77"]}, [("jsr", "cc_c")], setup="7801")
    m.case("CAPCOND-PLAIN", tstz, {}, [("jsr", "cc")], setup="7800", pc_check=True)
    # TRAP #1 / #2 handlers that call an RTR subroutine (BSR / JSR), then RTE
    m.case("TRAPNEST", same, {"tn_h": [("bsr", "tn"), "4e73"], "tn": ["40e7 0a3c001f 4e77"]}, ["4e41"])
    m.traps[1] = "tn_h"
    m.case("TRAPNEST-SR", same, {"tq_h": [("jsr", "tq"), "4e73"], "tq": ["40e7 0a3c001f 4e77"]}, ["4e42"])
    m.traps[2] = "tq_h"
    e.append("tq")
    # ---- one level up ----
    m.case("SKIP", c15, {"sk_c": [("jsr", "sk"), SKIPC], "sk": ["588f 3f3c0015 4e77"]}, [("jsr", "sk_c")])
    m.case("MOVEM-SKIP", c15, {"ms_c": [("jsr", "ms"), SKIPC], "ms": ["48e7e000 4cdf0007 588f 3f3c0015 4e77"]},
           [("jsr", "ms_c")])
    m.case("CAPSR", same, {"cs_c": [("jsr", "cs"), SKIPC], "cs": ["205f 40e7 0a3c001f 4e77"]}, [("jsr", "cs_c")])
    m.case("LOCAL-SKIP", c15, {"ls_c": ["3f00", ("jsr", "ls"), SKIPC], "ls": ["5c8f 3f3c0015 4e77"]},
           [("jsr", "ls_c")])
    m.case("SPLIT-JMP", c15, {"pt_c": [("jsr", "pt"), SKIPC], "pt": ["588f", ("jmp", "pt_t")],
                              "pt_t": ["3f3c0015 4e77"]}, [("jsr", "pt_c")])
    e.append("pt_t")
    m.case("SPLIT-BRA", c15, {"bs_c": [("jsr", "bs"), SKIPC], "bs": ["588f 3f3c0015", ("bra", "bs_t")],
                              "bs_t": ["4e77"]}, [("jsr", "bs_c")])
    e.append("bs_t")
    m.case("SPLIT-IDX", c15, {"ia_c": [("jsr", "ia"), SKIPC], "ia": ["588f 3f3c0015 7600", ("lea_a2", "ia_t"),
                                                                        "4ef2 3000"], "ia_t": ["4e77"]},
           [("jsr", "ia_c")])
    e.append("ia_t")
    m.case("SSW-SKIP", c15, {"wk_c": [("jsr", "wk"), SKIPC], "wk": ["588f 027cdfff 3f3c0015 4e77"]},
           [("jsr", "wk_c")], sr_hi=0x07)
    # split predecessors that move A7 with an operand the generator does not count
    m.case("LEA-SKIP", c15, {"fl_c": [("jsr", "fl"), SKIPC], "fl": ["4fef0004", ("jmp", "fl_t")],
                             "fl_t": ["3f3c0015 4e77"]}, [("jsr", "fl_c")])
    e.append("fl_t")
    m.case("TST-SKIP", c15, {"ft_c": [("jsr", "ft"), SKIPC], "ft": ["4a9f", ("jmp", "ft_t")],
                             "ft_t": ["3f3c0015 4e77"]}, [("jsr", "ft_c")])
    e.append("ft_t")
    m.case("LEA-DYN", c15, {"g_c": [("jsr", "g_d"), SKIPC], "g_d": ["4fef0004", ("jmp", "g_q")],
                            "g_q": ["7a00", ("lea_a0", "g_t"), "4ed0"], "g_t": ["3f3c0015 4e77"]}, [("jsr", "g_c")])
    e += ["g_q", "g_t"]
    # TRAP handlers ending in RTR
    m.case("TRAP-RTR", same, {"tm_h": ["48e7e000 0a3c001f 4cdf0007 4e77"]}, ["4e43"])
    m.traps[3] = "tm_h"
    m.case("TRAP3SR", same, {"t3_h": ["40e7 40e7 40e7 5c8f 4e77"]}, ["4e44"])
    m.traps[4] = "t3_h"
    m.case("SPLITTRAP", same, {"st_h": ["40e7", ("jmp", "st_t")], "st_t": ["548f 0a3c001f 4e77"]}, ["4e45"])
    m.traps[5] = "st_h"
    e.append("st_t")
    m.case("TRAPHELP", same, {"s2_h": [("jsr", "s2_x"), "4e73"], "s2_x": ["205f 4e77"]}, ["4e49"])
    m.traps[9] = "s2_h"
    e.append("s2_x")
    m.case("TRAPSWAP", same, {"tw_h": ["3c1f 2a5f", ("jsr", "tw_x"), "7002 4e75"], "tw_x": ["2e8d 3f06 4e77"]},
           ["4e4b"])
    m.traps[11] = "tw_h"
    e.append("tw_x")
    # rewritten return addresses (independent review shapes): the routine replaces or advances its own
    # return address before RTR. V-RW-RTS: slot -> an RTS stub, so hardware returns two levels;
    # V-INL-RTS: an inline word after the JSR, the callee advances its slot past it;
    # V-POPPEA: pops its own slot, pushes an RTS stub, tail-jumps to an RTR routine
    m.case("V-RW-RTS", any_, {"rw_g": [("jsr", "rw_x"), SKIPC], "rw_x": [("lea_a0", "rw_s"), "2e88 40e7 4e77"],
                              "rw_s": ["4e75"]}, [("jsr", "rw_g")])
    e.append("rw_s")
    m.case("V-INL-RTS", any_, {"ia_g": [("jsr", "ia_x"), "7005 4e75"],
                               "ia_x": ["40e7 206f0002 3018 2f480002 4e77"]}, [("jsr", "ia_g")], d0=0xA5A57005)
    m.case("V-POPPEA", any_, {"pp_g": [("jsr", "pp_x"), SKIPC],
                              "pp_x": ["4a44 6604 40e7 4e77 588f", ("lea_a0", "pp_s"), "2f08", ("jmp", "pp_z")],
                              "pp_z": ["40e7 4e77"], "pp_s": ["4e75"]}, [("jsr", "pp_g")], setup="7801")
    e += ["pp_z", "pp_s"]
    m.case("V-TRAPJMP", any_, {"tj_h": [("bsr", "tj_s"), ("lea_a0", "tj_k"), "5c8f 4ed0"],
                               "tj_s": ["40e7 0a3c001f 4e77"], "tj_k": [AFTER]}, ["4e4d"], abort_in=("detect", "inline"))
    m.traps[13] = "tj_h"
    e.append("tj_k")
    m.case("TRAPPOP", c15, {"fp_h": ["44df", ("jmp", "fp_t")], "fp_t": ["3f3c0015 4e77"]}, ["4e4a"])
    m.traps[10] = "fp_h"
    e.append("fp_t")
    # TRAP #7 with one inline word, after an uncounted pop; the continuation is its own function
    m.case("TRAPINL", c15, {"fi_c": [("jsr", "fi"), SKIPC], "fi": ["4e71 4e71 4e71 4e71 4fef0004 4e47 0000"],
                            "fi_t": ["3f3c0015 4e77"]}, [("jsr", "fi_c")], configs=("inline",))
    m.r["ti_h"] = ["206f0002 3618 2f480002 4e73"]   # moves the stacked PC past the inline word, RTE
    m.traps[7] = m.traps[8] = "ti_h"
    e.append("fi_t")
    m.rom()
    assert m.at["fi_t"] == m.at["fi"] + 0x10   # TRAP+2+2 lands on fi_t
    return m


def alias_image():
    m = Image('function_aliases = true\n')
    e = m.entries
    # x1's body jumps into t1; with aliases on, t1 is an alias entry of x1's body
    m.case("AL-HOST", same, {"x1": ["40e7 7a00", ("jmp", "t1")], "t1": ["0a3c001f 4e77"]}, [("jsr", "x1")])
    e.append("t1")
    m.case("AL-CALL", same, {"x3": ["7a00", ("jmp", "t3")], "t3": ["40e7 0a3c001f 4e77"]}, [("jsr", "t3")])
    e += ["t3", "x3"]
    # a larger host owns t4; a smaller function that dropped its return address jumps into t4
    m.case("AL-SPLIT2", c15, {"x4c": [("jsr", "x4s"), SKIPC], "x4s": ["588f 3f3c0015", ("jmp", "t4")],
                              "x4": ["40e7 7a00 7a00 7a00", ("jmp", "t4")], "t4": ["4e77"]}, [("jsr", "x4c")])
    e += ["t4", "x4"]
    m.case("AL-SPLIT2-HOST", same, {}, [("jsr", "x4")])
    m.rom()
    return m


HARNESS = r'''
#include "genesis_runtime.h"
#include "guest_return.h"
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
/* "interrupt" / "debug-hook" runs: enter the generated handler at isr_addr as the
 * runner's glue does: save the CPU and the split delta, push a 6-byte frame
 * below A7, give the handler its own RTE flag, call, restore. The handler counts at
 * $FF9000 once its own subroutine has returned into it. */
static int irq_mode;   /* 1: at every cycle check, 2: from the block hook */
static uint32_t isr_addr, isr_calls, in_isr, pc_want = 1u, pc_seen;
static void deliver(void) {
    if (in_isr) return;
    if ((g_cpu.PC & 0xFFFFFFu) == pc_want) pc_seen |= (g_cpu.A[7] & 0xFFFFFFu) == 0xFFFE00u ? 1u : 2u;
    in_isr = 1;
    M68KState saved = g_cpu; int split = g_split_sp_popped; g_split_sp_popped = 0;
    g_cpu.A[7] -= 6u; m68k_write16(g_cpu.A[7], g_cpu.SR); m68k_write32(g_cpu.A[7] + 2u, 0x00DEAD00u);
    /* As own_deliver_vint: the handler raises its own flag, so a TRAP it interrupted keeps its. */
    static int isr_pending; int *flag = g_rte_pending_ptr, *mark = genesis_rte_mark(NULL);
    isr_pending = 0; g_rte_pending_ptr = &isr_pending; isr_calls++;
    recomp_call_addr(isr_addr);
    g_rte_pending_ptr = flag; (void)genesis_rte_mark(mark); g_cpu = saved; g_split_sp_popped = split;
    in_isr = 0;
}
void glue_check_vblank(void) { if (irq_mode != 1) abort(); deliver(); }
/* --reverse-debug build: the generated block hook calls these. */
uint32_t g_rdb_current_func; int g_rdb_break_pending, g_rdb_resume_now, g_rdb_insn_pending;
void rdb_on_block_slow(uint32_t id) { (void)id; deliver(); }
void rdb_on_insn_slow(uint32_t pc) { (void)pc; }
void crash_report_record_block(uint32_t a) { (void)a; }
void glue_sr_written(void) {}
void m68k_trap_vector(uint8_t v) { fprintf(stderr,"unexpected trap vector %u\n",v); abort(); }
void m68k_illegal_trap(uint32_t pc, uint16_t op) { fprintf(stderr,"illegal $%X at $%X\n",op,pc); abort(); }
uint32_t recomp_resolve_ram_trampoline(uint32_t a) { return a; }
int recomp_dispatch_ram_stub(uint32_t a) { (void)a; return 0; }
void genesis_log_dispatch_miss(uint32_t a) { fprintf(stderr,"miss %x\n",a); abort(); }
#include "../tests/tools/guest_runtime_stubs.h"
void hybrid_jmp_interpret(uint32_t a) { call_by_address(a); }
void hybrid_call_interpret(uint32_t a) { call_by_address(a); }
void genesis_log_interior_label_miss(uint32_t a) { genesis_log_dispatch_miss(a); }
/* argv: rom entry [irq|hook handler [pc]]. stdin: one ccr per line (hex).
 * stdout per line: "marker sr_after a7_before a7_after a7_end pending d0 handler_ok pc_seen pc_end" (hex);
 * handler_ok: the handler ran at least once and each run's subroutine returned into it;
 * pc_seen: g_cpu.PC equalled pc at a delivery, every time with A7 at $FFFE00 (1 when no pc is given). */
int main(int argc, char **argv) {
    if (argc != 3 && argc != 5 && argc != 6) return 2;
    if (argc == 6) pc_want = (uint32_t)strtoul(argv[5], NULL, 0);
    if (argc >= 5) {
        irq_mode = strcmp(argv[3], "irq") == 0 ? 1 : 2;
        isr_addr = (uint32_t)strtoul(argv[4], NULL, 0);
        if (irq_mode == 1) g_vblank_threshold = 0; else g_rdb_break_pending = 1;
    }
    FILE *rf = fopen(argv[1], "rb");
    if (!rf || fread(g_rom, 1, sizeof g_rom, rf) == 0) return 2;
    fclose(rf);
    uint32_t entry = (uint32_t)strtoul(argv[2], NULL, 0), ccr;
    while (scanf("%x", &ccr) == 1) {
        for (int i = 0; i < 8; i++) g_cpu.D[i] = 0xA5A5A5A5u;
        for (int i = 0; i < 7; i++) g_cpu.A[i] = 0xA5A5A5A5u;
        g_cpu.A[7] = 0xFFFE00u;
        g_cpu.SR = (uint16_t)(0x2700u | ccr);
        g_cpu.PC = 0x00F0F0F0u;
        pending = 0; isr_calls = 0; pc_seen = 0; m68k_write16(0xFF9000u, 0);
        recomp_call_addr(entry);
        printf("%x %x %x %x %x %x %x %x %x %x\n", g_cpu.D[1], g_cpu.D[2], g_cpu.A[4], g_cpu.A[3],
               g_cpu.A[7], pending, g_cpu.D[0],
               (unsigned)(!irq_mode || (isr_calls > 0 && m68k_read16(0xFF9000u) == (isr_calls & 0xFFFFu))),
               (unsigned)(pc_want == 1u || pc_seen == 1u), g_cpu.PC);
    }
    return 0;
}
'''


def executable(value, what):
    """A bare name is looked up on PATH; a value with a '/' is taken against the caller's cwd."""
    path = shutil.which(value) if "/" not in value else os.path.abspath(value)
    if not path or not os.access(path, os.X_OK) or os.path.isdir(path):
        raise SystemExit(f"{what} not found or not executable: {value}")
    return os.path.abspath(path)


def check(lines, n, want_fn, d0_want, sr_hi, pc_end_check):
    bad = []
    if len(lines) != n:
        bad.append(f"short output ({len(lines)} of {n} lines)")
    for ccr, line in zip(range(n), lines):
        marker, sr_after, a7_before, a7_after, a7_end, pend, d0, handler_ok, pc_seen, pc_end = \
            (int(t, 16) for t in line.split())
        want = want_fn(ccr)
        if marker != 1:
            bad.append(f"ccr ${ccr:02X}: the caller did not continue after the call (marker ${marker:X})")
        elif d0 != d0_want:
            bad.append(f"ccr ${ccr:02X}: D0 ${d0:X}, want ${d0_want:X} (a skipped continuation ran, "
                       f"or a continuation did not)")
        elif want is not None and sr_after & 0x1F != want:
            bad.append(f"ccr ${ccr:02X}: CCR after the return ${sr_after & 0x1F:02X}, want ${want:02X}")
        elif (sr_after >> 8) & 0xFF != sr_hi:
            bad.append(f"ccr ${ccr:02X}: upper SR byte after the return ${(sr_after >> 8) & 0xFF:02X}, want ${sr_hi:02X}")
        elif a7_after != a7_before:
            bad.append(f"ccr ${ccr:02X}: caller A7 ${a7_after:X} after the call, ${a7_before:X} before")
        if not handler_ok:
            bad.append(f"ccr ${ccr:02X}: the interrupt handler did not run, or its subroutine did not return into it")
        if not pc_seen:
            bad.append(f"ccr ${ccr:02X}: PC/A7 at the RTR's cycle check: never the return address with A7 popped")
        if pc_end_check and pc_end != 0xF0F0F0:
            bad.append(f"ccr ${ccr:02X}: PC after the call ${pc_end:X}, want the harness's $F0F0F0 back")
        if a7_end != SP_INIT or pend:
            bad.append(f"ccr ${ccr:02X}: on return to the harness A7 ${a7_end:X} (want ${SP_INIT:X}), "
                       f"pending unwind {pend}")
    return bad


def main():
    ap = argparse.ArgumentParser()
    # Keep the raw strings: Path("./cc") would become "cc" and be looked up on PATH.
    ap.add_argument("--recompiler", required=True)
    ap.add_argument("--cc", required=True)
    args = ap.parse_args()
    recompiler = executable(args.recompiler, "--recompiler")
    cc = executable(args.cc, "--cc")
    root = Path(__file__).resolve().parents[2]
    failures, runs = [], 0
    for img_name, img in (("main", main_image()), ("aliases", alias_image())):
        for mode in ALL:
            cases = [c for c in img.cases if mode in c[4]]
            if not cases:
                continue
            with tempfile.TemporaryDirectory(prefix="genesis-rtr-") as temp:
                d = Path(temp)
                (d / "test.bin").write_bytes(img.rom())
                (d / "game.toml").write_text(img.config(mode))
                (d / "harness.c").write_text(HARNESS)
                hook = mode == "debug-hook"
                p = subprocess.run([recompiler, "test.bin", "--game", "game.toml", "--output-dir", "generated"]
                                   + (["--reverse-debug"] if hook else []), cwd=d, capture_output=True, text=True)
                if p.returncode:
                    raise SystemExit(f"recompile failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
                sources = sorted((d / "generated").glob("rtr_part*.c")) + [d / "generated/rtr_dispatch.c",
                                                                          d / "harness.c"]
                c = subprocess.run([cc, "-std=c11", "-O1"] + (["-DSONIC_REVERSE_DEBUG=1"] if hook else [])
                                   + ["-I", str(root / "runner/include"),
                                    "-I", str(root / "runner"), *map(str, sources), "-o", str(d / "test.exe")],
                                   cwd=d, capture_output=True, text=True)
                if c.returncode:
                    raise SystemExit(f"compile failed\n{c.stdout}\n{c.stderr}")
                for entry, name, want_fn, d0_want, _, sr_hi, ret, abort_in in cases:
                    label = f"{name} [{img_name}, {mode}]"
                    r = subprocess.run([str(d / "test.exe"), str(d / "test.bin"), hex(img.at[entry])]
                                       + (["irq" if mode == "interrupt" else "hook", hex(img.at["isr"])]
                                          if mode in ("interrupt", "debug-hook") else [])
                                       + ([hex(img.at[entry] + ret)] if mode == "interrupt" and ret else []),
                                       input="".join(f"{x:x}\n" for x in range(32)), cwd=d,
                                       capture_output=True, text=True)
                    runs += 1
                    if mode in abort_in:
                        bad = [] if r.returncode and "trap_frame_mismatch" in r.stderr else \
                            [f"want a trap_frame_mismatch stop, got exit {r.returncode}: {r.stderr.strip()[:120]}"]
                    else:
                        bad = [f"exit {r.returncode}: {r.stderr.strip()[:160]}"] if r.returncode else \
                            check(r.stdout.splitlines(), 32, want_fn, d0_want, sr_hi, ret is not None)
                    if bad:
                        print(f"FAIL RTR {label}: {len(bad)} mismatch(es); first: {bad[0]}")
                        failures.append(label)
                    else:
                        print(f"PASS RTR {label}: 32 cases")
    if failures:
        print(f"rtr_return: {len(failures)} of {runs} runs failed")
        return 1
    print(f"rtr_return: all {runs} runs passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
