# DEBUG.md — Always-on rings + TCP commands

This document inventories the runner's quick/development observability
primitives. When compiled in, rings capture without being armed; probes
connect, query and analyze. Player release builds strip this tooling.
See PRINCIPLES.md #17 and [docs/BUILDING.md](docs/BUILDING.md).

The runner exposes a TCP debug server (line-based JSON, default port 4378
for native and 4379 for oracle). All commands respond with a JSON object
keyed to the `id` field of the request.

## Ring buffer inventory

| Ring | File | Capacity | Always-on? | Purpose |
|---|---|---|---|---|
| **bus_ring** | `glue.c:182` | 64 entries | Quick/development | Last 64 M68K bus accesses; dumped by watchdog for stall diagnosis. NOT a Tier-1. |
| **frame_record (Tier-2 frame)** | `frame_record.h:177`, `cmd_server.c:288` | 600 frames (~84 MB) | Yes | Per-frame full M68K + Z80 + VDP + FM + PSG + WRAM snapshot + 256-byte game-specific tail packed by `g_game_spec.fill_frame_record`. |
| **reverse_debug Tier-1 (rdb)** | `reverse_debug.c:44` | 1,048,576 entries | When compiled in | Every WRAM bus write (frame, vint_runcount, addr, val, func, caller). |
| **rdb fire ring (vbla)** | `reverse_debug.c:457` | 65,536 entries | Yes | VBlank fire events with reason classification (THRESHOLD vs SUPPRESSED). |
| **oracle Tier-3 (t3)** | `oracle_trace.c:31` | 1,048,576 entries | Oracle build only | Per-instruction CPU state (pc, frame, D0-D7, A0-A7, SR). |
| **oracle snap ring** | `oracle_trace.c:136` | 64 snapshots | Oracle build only | Periodic full-state oracle snapshots for `rdb_oracle_step_back`. |
| **crash_report block ring** | `crash_report.c:30` | 64 entries | Yes | Recent function entries; dumped on watchdog timeout / fatal trap. |
| **audio event queue** | `audio/event_queue.c:12` | 4096 events | Yes | YM2612 / SN76489 register writes for audio probes. |
| **audio delivery rings** | `audio.c` (`s_depth_ring` / `s_evt_ring`) | 4096 depths (~68 s) + 256 events | Yes | SDL queue depth at every realtime flush + drop/underrun anomaly events. The WAV and [BOOP] detector tap the *generated* stream; these rings are the only view of what the *speaker* got. Dump via `audio_delivery_dump`. |

**Always-on counters (exit summary).** `[Z80-SYNC]` is printed on every
normal exit, including an input-script `EXIT`: `service_syncs/runs/z80_cycles`
(Z80 advanced to the 68K's clock inside atomic V-int/H-int handlers,
`machine_z80_sync_to`), `halted_advances`/`halted_z80_cycles` (time that
passed inside handlers while the 68K held the Z80 bus or reset — the Z80
executes nothing then, as on hardware), `irq_caps` (a running Z80 was held at the next Z80 vblank
IRQ, short of a handler that outran it), and
three counters that must stay 0 — `yield_fallbacks` (256-poll bound in the
main-loop Z80 poll), `service_fallbacks` (no-progress bound inside a handler)
and `unscheduled_reads` (Z80 RAM read with no chunk or handler running). Each
fallback hit is also logged on stderr (first 16) with address and Z80 PC.

**Capacity gaps to fix in Wave 2** (see `humming-wibbling-hammock.md`):
- No Tier-2 *block* ring — frame_record is per-*frame*, not per-block.
  Block-trace ring + monotonic block counter is the headline Wave 2
  unlock.
- Existing rings are stack-allocated as static arrays. Wave 2 moves them
  to heap allocation sized via env var, escaping the Windows PE 2 GB BSS
  ceiling.

## TCP commands

Reference for probe authors. All commands take a JSON request like
`{"id": 1, "cmd": "<name>", ...args}` and return JSON.

### Lifecycle / control
- `ping` — sanity check.
- `pause`, `continue` — suspend / resume the game thread.
- `run_frames N` — single-step N frames forward.
- `ws_set {"on":0|1}` — arm/disarm the user widescreen request at runtime
  (engine state only, same as the runtime-overlay view toggle; the per-frame
  eligibility gates still apply). Lets probes script the mid-level 16:9 arm
  transition without a relaunch.

### State queries (current)
- `get_registers` — current M68K + Z80 + cycle counters.
- `crash_trail` — the crash_report block ring (last 64 block entries,
  oldest first, with symbols) without waiting for a crash dump. Populated
  only by reverse-debug codegen (`-DSONIC_REVERSE_DEBUG=ON`); the way to see
  where a live game is spinning.
- `read_memory <addr> <len>` — generic 24-bit read.
- `write_memory <addr> <len> <hex>` — generic write (use sparingly; not
  state-history-aware).
- `read_ram <off> <len>` — WRAM read.
- `read_vram <off> <len>`, `read_cram <off> <len>`, `read_vsram` — VDP
  memory reads.
- `read_z80_ram <off> <len>` — Z80 internal RAM.
- `vdp_state`, `fm_state`, `psg_state`, `z80_state` — subsystem snapshots.
- `dump_vram` — full VRAM bin.
- `audio_stats`, `audio_wav` — audio subsystem state. `audio_stats` includes
  delivery health: `dropped_flushes` / `underrun_flushes` (realtime splices
  the speaker heard but the WAV never shows), `turbo_dropped_flushes`
  (expected, not an anomaly), `min_queued_bytes` low-water, live
  `queued_bytes`.
- `audio_delivery_dump {"path":"x.txt"}` — dump the always-on delivery
  rings: per-flush SDL queue depth (last ~68 s) + drop/underrun events
  with wall-frame stamps. The post-hoc probe for "I just heard a boop".
- `read_joypad_port` — current port latch.

### Frame ring (Tier-2 frame)
- `get_frame <frame_idx>` — single-frame snapshot.
- `frame_info` — current frame index + ring health.
- `frame_performance` — last 600 frames of host phase durations in microseconds,
  with named columns for input, simulation, chip audio, bookkeeping, device
  audio, persistence, presentation and VBlank bookkeeping. Recorded alongside
  the debug ring in trace builds; query retrospectively without arming a probe.
- `frame_range <lo> <hi>` — bulk-fetch a range.
- `frame_timeseries <field> <lo> <hi>` — extract one field across frames
  (e.g., Vint_runcount per wall frame).

The legacy synchronous frame text stream is off by default. Set
`GENESIS_FRAME_LOG=<output path>` before launch only when that old format is
specifically needed. Its per-frame flush can itself stall gameplay on a busy
disk; use the retrospective rings for normal diagnosis.

### Tier-1 reverse-debug ring
- `rdb_range <addr_lo> <addr_hi>` — set capture filter (legacy; the ring
  is always-on and captures all WRAM writes, but range filters select
  which reach client tools).
- `rdb_dump` — dump current capture window.
- `rdb_count` — entries available.
- `rdb_reset` — clear.
- `rdb_vbla_dump` — dump the VBlank-fire ring.
- `rdb_insn_counts` — per-instruction execution counters (gated).

### Tier 2.5 — breakpoints + step (existing!)
- `rdb_break <pc>` — function-entry breakpoint.
- `rdb_break_clear`, `rdb_break_list` — manage breakpoints.
- `rdb_step`, `rdb_step_over`, `rdb_continue` — step control.
- `rdb_insn_break <pc>` — per-instruction breakpoint.
- `rdb_insn_break_clear`, `rdb_step_insn` — instruction-level stepping.
- `rdb_get_state` — full register dump at break.

(These existed before Wave 0A. The Wave 5 plan to "port NES Tier 2.5"
is mostly a *generalization* of these primitives, not net-new
functionality.)

### Oracle-side (oracle build)
- `t3_range <lo> <hi>`, `t3_reset`, `t3_dump` — Tier-3 instruction trace.
- `rdb_oracle_break <pc>`, `rdb_oracle_break_clear` — oracle-side
  breakpoint.
- `rdb_oracle_step_insn`, `rdb_oracle_continue` — oracle stepping.
- `rdb_oracle_step_back` — reverse-step via oracle snap ring.
- `rdb_oracle_state` — oracle register dump.

### Watch / dispatch
- `watch <addr>`, `unwatch <addr>` — bus-access watchpoint.
- `dispatch_miss_info` — current dispatch-miss log summary.
- `addr_history <addr>` — recent activity at one address.
- `memory_write_log` — memory-write log dump (Tier-1 in human-readable form).

### Coverage / audio
- `coverage_dump` — function-execution coverage map.
- `fm_trace` — FM register-write trace dump.

### Per-game commands
- `g_game_spec.commands[]` is consulted before built-ins fall through to
  the generic dispatcher. Each game registers its own per-game TCP commands
  (see `sonic1_spec.c`, `sonic2_spec.c` `commands[]` arrays).

## Probe authoring rules

1. **Query the ring; do not arm it.** Ranges and filters bias *which
   results reach you*, not *whether the ring captured*. The ring is always
   on.
2. **Tolerate eviction.** Free-running rings advance during your query
   loop. Skip + continue rather than hard-failing.
3. **No printf telemetry on the runner side.** If you need a value the
   probe can't read, extend the ring shape or add a TCP command — never
   `fprintf(stderr, ...)` in a hot path.
4. **No pause/step lockstep across binaries.** For native-vs-oracle work,
   free-run both and use the eventual `oracle_block_diff.py` (Wave 3) or
   the existing `divergence_diff.py` as a fallback.
5. **Use a distinct port per runtime.** Close only the instance you own;
   preserve other active games and sessions.

## Current tooling

The engine owns generic recompiler, annotation and debug interfaces. A title
owns its memory layout, game hooks, discovery inputs and game-specific tools.
Use the title manifest and the engine's tracked build command in
[docs/BUILDING.md](docs/BUILDING.md); start the resulting program through its
launcher. Select a quick/development build when the TCP commands above are
needed. A player release is not a debug-server build.

The old per-game snapshot/framebuffer comparison workflows have been retired.
They are not a required check before a source or packaging change. Match a
check to the affected behavior, retain its source/binary identity, and avoid
repeating accepted gameplay for changes to docs or packaging declarations.

## Reading and writing guest memory

Use the runtime's bus and memory interfaces when a write must be visible to
guest execution, debug snapshots or mods. A runner-only shadow array is not
necessarily the authoritative guest RAM. Keep address/layout knowledge in the
title and use its registered commands or the shared memory commands above.
