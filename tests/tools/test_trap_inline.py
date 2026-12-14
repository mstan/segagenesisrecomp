#!/usr/bin/env python3
"""Execute real generated C for TRAP #n handlers that skip inline argument bytes.

No game ROM is needed. Pass a built GenesisRecomp and a native GCC-compatible
C compiler (same shape as test_trap_call.py). Every expectation below is
derived from 68000 semantics: TRAP pushes PC = TRAP+2 and SR, a handler that
advances the stacked PC past N argument bytes resumes at TRAP+2+N, `rte` pops
SR and PC, and `addq.l #2,sp; rts` drops SR and returns through the stacked
PC. A7 is therefore balanced after every TRAP and the argument bytes never
execute. The synthetic ROM checks:

  * an `addq.l #2,sp; rts` handler and an `rte` handler that each skip one
    inline word, with `[[trap_inline]] bytes = 2`: A7 balanced, the inline
    words are not decoded or executed, the handlers read their arguments;
  * `bytes = 0` behaves like no entry for handlers that do not skip;
  * a length that disagrees with the handler aborts with
    trap_resume_mismatch instead of running data;
  * with `[game] trap_return_detect = true` and no table, A7 is balanced
    after both handler shapes (return detection); the inline words then run
    as code, as before;
  * with neither, every TRAP site is generated as before (no return
    detection), and invalid trap_return_detect settings stop the recompile;
  * malformed [[trap_inline]] entries (odd, missing or wrongly typed
    lengths, unknown keys, a vector listed twice, a single [trap_inline]
    table) stop the recompile;
  * a handler whose helper drops its own return address and executes the
    `rte` returns to TRAP+2, with and without return detection;
  * (selector form) `selector = "u16"` picks the length from the word at
    TRAP+2; an out-of-range selector fails the recompile at a site that
    code_addrs_file lists, and aborts at run time elsewhere; wrongly typed
    selector keys stop the recompile.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

CONFIG_BASE = """[game]
output_prefix = "ti"
{game}
[functions]
extra = [0x200, 0x240, 0x280, 0x2C0]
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

FIXED = """
[[trap_inline]]
vector = 1
bytes = 2
[[trap_inline]]
vector = 2
bytes = 2
[[trap_inline]]
vector = 3
bytes = 0
[[trap_inline]]
vector = 4
bytes = 0
"""

MISMATCH = """
[[trap_inline]]
vector = 1
bytes = 4
"""

SELECTOR = """
[[trap_inline]]
vector = 5
selector = "u16"
selector_bytes = [2, 4]
"""

SELECTOR_SHORT = """
[[trap_inline]]
vector = 5
selector = "u16"
selector_bytes = [2]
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
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *rf = fopen(argv[1], "rb");
    if (!rf || fread(g_rom, 1, sizeof g_rom, rf) == 0) return 2;
    fclose(rf);
    g_cpu.A[7] = 0xFFFE00;
    g_cpu.SR = 0x2700;
    recomp_call_addr((uint32_t)strtoul(argv[2], NULL, 0));
    printf("a7=%06X d2=%X d3=%X d4=%X d5=%X d6=%X pending=%d\n",
           g_cpu.A[7] & 0xFFFFFFu, g_cpu.D[2], g_cpu.D[3], g_cpu.D[4],
           g_cpu.D[5], g_cpu.D[6], pending);
    return 0;
}
'''


def build_rom():
    rom = bytearray(b"\xff" * 0x400)
    rom[0:8] = bytes.fromhex("00fffe00 00000200")
    rom[0x100:0x200] = b" " * 256
    rom[0x100:0x104] = b"SEGA"
    for vec, handler in ((1, 0x300), (2, 0x320), (3, 0x340), (4, 0x360), (5, 0x380), (6, 0x3A0)):
        rom[0x80 + 4 * vec:0x84 + 4 * vec] = handler.to_bytes(4, "big")
    code = {
        # inline words: moveq #0,d5 / moveq #0,d6 /
        #   $204 trap #1 / $206 dc.w $5285 (addq.l #1,d5 if run) / addq.l #1,d6 /
        #   $20A trap #2 / $20C dc.w $5485 (addq.l #2,d5 if run) / addq.l #1,d6 / rts
        0x200: "7a00 7c00 4e41 5285 5286 4e42 5485 5286 4e75",
        # no inline bytes: moveq #0,d6 / trap #3 / addq.l #1,d6 /
        #   trap #4 / addq.l #1,d6 / rts
        0x240: "7c00 4e43 5286 4e44 5286 4e75",
        # selector: moveq #0,d5 / moveq #0,d6 /
        #   $284 trap #5 / dc.w 0 / addq.l #1,d6 /
        #   $28A trap #5 / dc.w 1 / dc.w $5285 (argument) / addq.l #1,d6 / rts
        0x280: "7a00 7c00 4e45 0000 5286 4e45 0001 5285 5286 4e75",
        # helper unwinds the handler: moveq #0,d6 / trap #6 / addq.l #1,d6 / rts
        0x2C0: "7c00 4e46 5286 4e75",
        # trap #6: jsr $3C0 / rte (not reached: the helper returns for it)
        0x3A0: "4eb9000003c0 4e73",
        # helper: addq.l #4,sp (drop its return address) / rte
        0x3C0: "588f 4e73",
        # trap #1, skip one word, return with rts after dropping SR:
        #   movea.l 2(sp),a0 / move.w (a0)+,d2 / move.l a0,2(sp) /
        #   addq.l #2,sp / rts
        0x300: "206f0002 3418 2f480002 548f 4e75",
        # trap #2, skip one word, rte:
        #   movea.l 2(sp),a0 / move.w (a0)+,d3 / move.l a0,2(sp) / rte
        0x320: "206f0002 3618 2f480002 4e73",
        # trap #3: rte
        0x340: "4e73",
        # trap #4: addq.l #2,sp / rts
        0x360: "548f 4e75",
        # trap #5, selector word then one more word when it is nonzero:
        #   movea.l 2(sp),a0 / move.w (a0)+,d0 / beq.s +2 / move.w (a0)+,d4 /
        #   move.l a0,2(sp) / rte
        0x380: "206f0002 3018 6702 3818 2f480002 4e73",
    }
    for addr, hexcode in code.items():
        b = bytes.fromhex(hexcode.replace(" ", ""))
        rom[addr:addr + len(b)] = b
    return rom


class Case:
    def __init__(self, args, root, td):
        self.args, self.root, self.td = args, root, td
        self.failures = []

    def recompile(self, name, table, game="", files=None):
        d = self.td / name
        d.mkdir()
        (d / "game.toml").write_text(CONFIG_BASE.format(game=game) + table)
        for fname, text in (files or {}).items():
            (d / fname).write_text(text)
        (d / "test.bin").write_bytes(build_rom())
        p = subprocess.run([str(self.args.recompiler.resolve()), "test.bin", "--game",
                            "game.toml", "--output-dir", "generated"],
                           cwd=d, capture_output=True, text=True)
        return d, p

    def build(self, name, table, game="", files=None):
        d, p = self.recompile(name, table, game, files)
        if p.returncode:
            raise AssertionError(f"recompile failed ({p.returncode})\n{p.stdout}\n{p.stderr}")
        parts = sorted((d / "generated").glob("ti_part*.c"))
        (d / "harness.c").write_text(HARNESS)
        sources = parts + [d / "generated/ti_dispatch.c", d / "harness.c"]
        c = subprocess.run([str(self.args.cc.resolve()), "-std=c11", "-O1",
                            "-I", str(self.root / "runner/include"),
                            "-I", str(self.root / "runner"),
                            *map(str, sources), "-o", str(d / "test.exe")],
                           cwd=d, capture_output=True, text=True)
        if c.returncode:
            raise AssertionError(f"compile failed\n{c.stdout}\n{c.stderr}")
        return d, "".join(x.read_text() for x in parts), p.stdout

    def execute(self, d, entry):
        p = subprocess.run([str(d / "test.exe"), str(d / "test.bin"), hex(entry)],
                           cwd=d, capture_output=True, text=True)
        state = dict(re.findall(r"(\w+)=(-?\w+)", p.stdout))
        return p, state

    def expect(self, what, got, want):
        if got != want:
            raise AssertionError(f"{what}: got {got} want {want}")

    def run(self, label, fn):
        try:
            fn()
            print(f"PASS {label}")
        except AssertionError as e:
            print(f"FAIL {label}: {e}")
            self.failures.append(label)


def fixed_cases(c):
    d, text, out = c.build("fixed", FIXED)
    c.expect("loader line", "[[trap_inline]] loaded: 4 vectors" in out, True)
    for addr in ("000206", "00020C"):
        c.expect(f"inline word ${addr} emitted as an instruction",
                 f"/* ${addr} */" in text, False)
    p, s = c.execute(d, 0x200)
    c.expect("exit", p.returncode, 0)
    c.expect("A7", s.get("a7"), "FFFE00")
    c.expect("rts handler read its argument (d2)", s.get("d2"), "5285")
    c.expect("rte handler read its argument (d3)", s.get("d3"), "5485")
    c.expect("inline words executed (d5)", s.get("d5"), "0")
    c.expect("continuations ran (d6)", s.get("d6"), "2")
    c.expect("RTE signal consumed", s.get("pending"), "0")
    p, s = c.execute(d, 0x240)
    c.expect("bytes = 0: exit", p.returncode, 0)
    c.expect("bytes = 0: A7", s.get("a7"), "FFFE00")
    c.expect("bytes = 0: continuations ran (d6)", s.get("d6"), "2")


def mismatch_case(c):
    d, _, _ = c.build("mismatch", MISMATCH)
    p, _ = c.execute(d, 0x200)
    c.expect("aborts", p.returncode != 0, True)
    c.expect("reason", "trap_resume_mismatch at $000204: handler resumes at $000208"
             in p.stderr, True)


def no_table_case(c):
    d, text, out = c.build("notable", "", "trap_return_detect = true")
    c.expect("loader line", "trap_return_detect: on ([game] trap_return_detect)" in out, True)
    c.expect("inline word decoded as before", "/* $000206 */" in text, True)
    p, s = c.execute(d, 0x200)
    c.expect("exit", p.returncode, 0)
    c.expect("A7", s.get("a7"), "FFFE00")
    c.expect("inline words still run without a table (d5)", s.get("d5"), "3")
    c.expect("RTE signal consumed", s.get("pending"), "0")
    p, s = c.execute(d, 0x240)
    c.expect("plain handlers: exit", p.returncode, 0)
    c.expect("plain handlers: A7", s.get("a7"), "FFFE00")
    c.expect("plain handlers: continuations ran (d6)", s.get("d6"), "2")


def helper_rte_case(c):
    # A handler whose helper drops its own return address and executes the
    # rte: on the 68000 this returns straight to TRAP+2.
    for name, game in (("helper-off", ""), ("helper-detect", "trap_return_detect = true")):
        d, _, _ = c.build(name, "", game)
        p, s = c.execute(d, 0x2C0)
        c.expect(f"{name}: exit", p.returncode, 0)
        c.expect(f"{name}: A7", s.get("a7"), "FFFE00")
        c.expect(f"{name}: continuation ran (d6)", s.get("d6"), "1")
        c.expect(f"{name}: RTE signal consumed", s.get("pending"), "0")


def off_cases(c):
    d, text, out = c.build("off", "")
    c.expect("loader line", "trap_return_detect: on" in out, False)
    c.expect("return detection emitted", "_trap_sp0" in text or "trap_frame_mismatch" in text, False)
    c.expect("site consumes the RTE as before",
             "if (g_rte_pending) --g_rte_pending; /* consume the handler's RTE */" in text, True)
    _, p = c.recompile("bad-value", "", 'trap_return_detect = "yes"')
    c.expect("non-boolean reported", "trap_return_detect must be true or false" in p.stderr, True)
    c.expect("non-boolean: recompile fails", p.returncode != 0, True)
    _, p = c.recompile("conflict", FIXED, "trap_return_detect = false")
    c.expect("false with a table reported",
             "trap_return_detect = false conflicts with [[trap_inline]]" in p.stderr, True)
    c.expect("false with a table: recompile fails", p.returncode != 0, True)


def invalid_table_cases(c):
    # Every malformed entry fails the load, and the recompile stops.
    bad = {
        "bytes-odd": ("bytes = 3", "expected"),
        "bytes-string": ('bytes = "2"', "expected"),
        "bytes-missing": ("", "expected"),
        "unknown-key": ("bytes = 2\nbyte = 2", "unknown key 'byte'"),
    }
    for name, (body, msg) in bad.items():
        _, p = c.recompile(name, f"\n[[trap_inline]]\nvector = 1\n{body}\n")
        c.expect(f"{name}: reported", msg in p.stderr, True)
        c.expect(f"{name}: recompile fails", p.returncode != 0, True)
    _, p = c.recompile("single-table", "\n[trap_inline]\nvector = 1\nbytes = 2\n")
    c.expect("single table: reported", "must be an array of tables" in p.stderr, True)
    c.expect("single table: recompile fails", p.returncode != 0, True)
    _, p = c.recompile("vector-twice", FIXED + "\n[[trap_inline]]\nvector = 1\nbytes = 2\n")
    c.expect("vector twice: reported", "vector 1 listed twice" in p.stderr, True)
    c.expect("vector twice: recompile fails", p.returncode != 0, True)


def selector_cases(c):
    d, text, out = c.build("selector", SELECTOR)
    c.expect("loader line", "[[trap_inline]] loaded: 1 vectors" in out, True)
    for addr in ("000286", "00028C", "00028E"):
        c.expect(f"inline word ${addr} emitted as an instruction",
                 f"/* ${addr} */" in text, False)
    p, s = c.execute(d, 0x280)
    c.expect("exit", p.returncode, 0)
    c.expect("A7", s.get("a7"), "FFFE00")
    c.expect("handler read its argument (d4)", s.get("d4"), "5285")
    c.expect("inline words executed (d5)", s.get("d5"), "0")
    c.expect("continuations ran (d6)", s.get("d6"), "2")
    # Out-of-range selector at $28A: fatal where code_addrs_file lists the
    # site; elsewhere (no code_addrs_file) a run-time abort at that site.
    _, p = c.recompile("selector-short", SELECTOR_SHORT, 'code_addrs_file = "code.txt"',
                       {"code.txt": "000280\n000282\n000284\n000288\n00028A\n"})
    c.expect("listed site: recompile fails", p.returncode != 0, True)
    c.expect("listed site: reason", "inline selector $0001 out of range" in p.stderr, True)
    d, text, _ = c.build("selector-short-unlisted", SELECTOR_SHORT)
    c.expect("unlisted site: abort emitted",
             "trap_inline_bad_selector(0x00028Au, 5u)" in text, True)
    p, _ = c.execute(d, 0x280)
    c.expect("unlisted site: aborts when run", p.returncode != 0, True)
    c.expect("unlisted site: reason", "trap_inline_bad_selector at $00028A" in p.stderr, True)
    for name, body in (("selector-int", 'selector = 123\nbytes = 2'),
                       ("selector-bytes-string", 'selector_bytes = "bad"\nbytes = 2'),
                       ("selector-and-bytes", 'selector = "u16"\nselector_bytes = [2]\nbytes = 2')):
        _, p = c.recompile(name, f"\n[[trap_inline]]\nvector = 5\n{body}\n")
        c.expect(f"{name}: reported", "expected" in p.stderr, True)
        c.expect(f"{name}: recompile fails", p.returncode != 0, True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", type=Path, required=True)
    ap.add_argument("--cc", type=Path, required=True)
    args = ap.parse_args()
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="genesis-trap-inline-") as temp:
        c = Case(args, root, Path(temp))
        c.run("inline bytes: rts and rte handlers, bytes = 0", lambda: fixed_cases(c))
        c.run("length mismatch aborts", lambda: mismatch_case(c))
        c.run("trap_return_detect, no table: return detection only", lambda: no_table_case(c))
        c.run("no opt-in: TRAP sites as before", lambda: off_cases(c))
        c.run("helper returns for the handler with addq.l #4,sp; rte", lambda: helper_rte_case(c))
        c.run("malformed [[trap_inline]] entries stop the recompile", lambda: invalid_table_cases(c))
        c.run("selector form", lambda: selector_cases(c))
    if c.failures:
        sys.exit(1)


if __name__ == "__main__":
    main()
