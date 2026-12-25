#!/usr/bin/env python3
"""Every 68000 write the own backend makes on the 68000's behalf reaches the
debug write-trace hook: glue.c pushes native interrupt frames only through
native_interrupt_frame_write_traced (runner/mem_trace.h). No build needed."""
import re
from pathlib import Path

glue = (Path(__file__).resolve().parents[2] / 'runner' / 'glue.c').read_text(encoding='utf8')
untraced = re.findall(r'\bnative_interrupt_frame_write\s*\(', glue)
traced = re.findall(r'\bnative_interrupt_frame_write_traced\s*\(', glue)
assert not untraced, f'{len(untraced)} interrupt frame write(s) bypass g_mem_write_trace_fn'
assert len(traced) >= 3, f'expected the V-int (plain and precise) and H-int frame writes, found {len(traced)}'
print(f'{len(traced)} interrupt frame writes report to g_mem_write_trace_fn', flush=True)
