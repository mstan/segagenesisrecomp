#!/usr/bin/env python3
"""The own backend's 68000 accesses reach the debug trace hooks: glue.c pushes
native interrupt frames only through native_interrupt_frame_write_traced
(runner/mem_trace.h), and each m68k_read8/16/32 reports to g_mem_read_trace_fn
with its size before anything else. No build needed."""
import re
from pathlib import Path

glue = (Path(__file__).resolve().parents[2] / 'runner' / 'glue.c').read_text(encoding='utf8')
untraced = re.findall(r'\bnative_interrupt_frame_write\s*\(', glue)
traced = re.findall(r'\bnative_interrupt_frame_write_traced\s*\(', glue)
assert not untraced, f'{len(untraced)} interrupt frame write(s) bypass g_mem_write_trace_fn'
assert len(traced) >= 3, f'expected the V-int (plain and precise) and H-int frame writes, found {len(traced)}'
print(f'{len(traced)} interrupt frame writes report to g_mem_write_trace_fn', flush=True)
for ret, name, size in (('uint8_t', 'm68k_read8', 1), ('uint16_t', 'm68k_read16', 2), ('uint32_t', 'm68k_read32', 4)):
    head = re.search(ret + r'\s+' + name + r'\s*\(uint32_t byte_addr\)\s*\{\s*byte_addr &= 0xFFFFFFu;\s*(.*?);', glue, re.S)
    assert head, f'{name} definition not found'
    assert head.group(1).replace(' ', '') == f'MEM_READ_TRACE(byte_addr,{size}u)', f'{name} does not report its read first: {head.group(1)!r}'
assert 'g_mem_read_trace_fn((a), (n), g_audio_cycle_counter)' in glue, 'MEM_READ_TRACE does not forward to g_mem_read_trace_fn'
assert re.search(r'#if defined\(GEN_ENABLE_TRACE\) && GEN_ENABLE_TRACE\s*#define MEM_READ_TRACE.*?#else[^\n]*\n#define MEM_READ_TRACE\(a, n\) \(\(void\)0\)\s*#endif', glue, re.S), 'player builds must compile the read trace out'
print('m68k_read8/16/32 report to g_mem_read_trace_fn', flush=True)
