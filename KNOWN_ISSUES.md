# Known issues

A working log of bugs under investigation, kept so another model or session can pick one up where the last left off.
Each entry has the symptom, how to reproduce it, what has been found or ruled out, the current state, and what to do
next. When an issue is fixed and the user has confirmed it in the running game, mark it resolved and point to its
`LOCAL_CHANGES.md` entry.

No ROMs, saves, states or logs go in here; refer to them by where they live on this machine.

## Open

### Dynamite Headdy (USA, Europe): freezes on the TREASURE logo, watchdog crash at frame 1270 — HLE only; LLE boots; root cause open

- **Symptom:** the generic drag-and-drop port in `.local/ports/Dynamite-Headdy-USA-Europe` (No-Intro dump, CRC32
  `3DFEEB77`) boots to the TREASURE logo (by ~frame 300) and then freezes; the title never appears. Scripted
  screenshots at frames 400 and 700 are pixel-identical (`b/Release/test/hle_a.png`, `hle_b.png`). The HLE build
  dies at frame 1270 with `watchdog: 10000000 bus accesses without yield`, last access `READ $FF97CC` —
  deterministic across runs (`b/Release/last_error.log`).
- **Ruled out:** not the ROM, not the interpreter. An LLE build of the same port
  (`cmake -B b -DGENESIS_EXECUTION_PROFILE=lle`) boots: TREASURE at frame 400, the title screen at frame 700
  (`lle_a.png`, `lle_b.png`), clean through frame 1250 with no crash. The failure is specific to the HLE native
  execution path. The dispatch audit is clean too (`interior_unresolved=0`, empty `dispatch_misses.toml`).
- **Findings:** at crash time the M68K spins in a work-RAM routine at `$FF5160` — a byte-identical copy of ROM
  `$598B2-$59962`, an index-driven block-OR merge whose loop is `dbra d7` at `$59958`. D7 (the loop counter) reads
  `$7FF9xxxx`, host-pointer-shaped and non-monotonic between samples, while the routine's own prologue
  (`$598AA: move.w $9124,d7; sub.w a0,d7; asr.w #1,d7`) computes the counter from `$9124`/`$9122` (seeded
  `$8f00`/`$8f80` by the outer loop at `$5986E`/`$59874`) and cannot produce `$7FF9xxxx`. The control block
  `$FF9000-$FF912F` reads back all-zero, inconsistent with the live pointers A0/A1 walking `$FF97xx`/`$FFA5xx`.
  The range `$0598B2-$059962` is not among the port's 723 recompiled functions (a discovery gap between `$0597A4`
  and `$059B3E`), so it runs on the interpreter floor even in the HLE build — the corruption must come from the
  native side feeding it. The reverse-debug build's crash trail (last 64 block transitions) shows the V-int handler
  (`$011A04`) and the `$05B3CC` table iteration running natively right up to the stall.
- **State (2026-12-22):** LLE confirmed booting; HLE root cause open. The port's `CMakeLists.txt` currently carries
  `REVERSE_DEBUG ON` + `SONIC_REVERSE_DEBUG=1` for diagnostics (original kept as `CMakeLists.txt.hle-backup`; the
  drag-and-drop tool rewrites it when the ROM is dropped again). `b/Release/debug.ini` enables the TCP debug server,
  and `b` is configured HLE with reverse-debug codegen.
- **Next:** find why the work-RAM routine receives a garbage D7 / state only under native execution — suspect the
  native→interpreter register handoff or the dispatch into this routine (compare HLE vs LLE execution around the
  call; `rdb_break` at the caller). Fix, regenerate, rebuild HLE and verify boot + play with the standard script.
  Fallback if the bug proves game-specific and stubborn: add CRC32 `3DFEEB77` to `INTERPRETED_GAMES` in
  `dragdrop/genesis_dragdrop.py` and ship it as LLE (precedent: Darius II, DJ Boy).

## Resolved

### Sonic The Hedgehog (USA, Europe): SEGA voice sounded static

- Fixed: the end-of-frame forced V-int no longer runs a nested V-int while the long SEGA V-int handler is parked;
  confirmed by the user in the running game (2026-12-20). See the `LOCAL_CHANGES.md` entry "Fixed: Sonic 1's
  SEGA voice sounded static".

### Earth Defense (USA, Asia) (Unl): title froze on the ship picture, START did nothing

- Fixed by seeding the work RAM its Realtec boot block leaves behind; confirmed by the user in the running game
  (2026-12-20). See the `LOCAL_CHANGES.md` entry "Fixed: Earth Defense (Unl) froze on its intro". Commit 08f876a,
  pushed.

### Double Dragon II - The Revenge (Japan) (En): did not boot, then black screen after START

- Fixed with a timed status H-blank flag; confirmed by the user in the running game (2026-12-20). See the
  `LOCAL_CHANGES.md` entry "Fixed: Double Dragon II (Japan) did not boot, then went black after START". The other
  ports have not been re-checked against this change; see "Timed H-blank flag" under Open. Commit 60f108c,
  pushed.

### Alien Storm (World): black screen at startup

- Fixed: `recomp_resolve_ram_trampoline` (`runner/glue.c`) counts a leading JSR in a RAM routine as a trampoline
  only when an RTS follows it, so the V-int's DMA routine at `$FFC900` runs its DMA instead of jumping to
  `$1F0E`. The fix was lost when local work moved to upstream (2157bc4) and restored in 23b7559; confirmed by the
  user in the running game (2026-12-22). See the `LOCAL_CHANGES.md` entry "Restored: two snapshot fixes lost when
  local work moved to upstream". Other ports built since 2157bc4 that call RAM routines starting with a JSR need
  a rebuild to pick this up.

### Devil Crash MD (Japan): black screen after the SEGA logo

- Fixed: the generator calls `genesis_continue_after_call` at rewritten-return sites and `m68k_interp` orders stack
  addresses with `sp_order` (an empty stack counts as `$1000000`), so the `$9A2C` text printer's string-past-the-BSR
  overwrite no longer ends the main program and the SSP-0 game keeps a sane A7; confirmed by the user in the running
  game (2026-12-22). See the `LOCAL_CHANGES.md` entry "Fixed: Devil Crash MD (Japan) black after the SEGA logo;
  returns past inline data, stacks at the top of memory". Commit 8c5e9af, pushed; other ports pick this up only when
  regenerated (`cmake --build` in the port's `b`).

### Snapshot fixes lost in the carry-over to upstream (audit, 2026-12-20)

- Resolved (2026-12-22): the carry-over (2157bc4) had dropped two local fixes; both are restored —
  `GameSpec.force_interp` (Darius II / DJ Boy run as interpreter-only LLE builds, reaching zone A gameplay and
  round 1) and the RAM JSR trampoline guard (Alien Storm, confirmed in the running game 2026-12-22). The remaining
  named symbols (`genesis_sr_changed`, `g_m68ki_rte_any_level`, `s_native_slot`, nested interrupts, preempted-job
  resume) were covered by later upstream work or not reproducing. See the `LOCAL_CHANGES.md` entry "Restored: two
  snapshot fixes lost when local work moved to upstream". Not audited: the snapshot's
  `external/m68k-recomp-core` changes beyond those symbols.

### Double Dragon V (USA): no text on the title screen

- Fixed: `machine_run_frame_ex` (`runner/video/genesis_machine.c`) now runs 112 cycles into the first vblank line
  before delivering the V-int, so the reveal loop's two-word DMA command at `$3A0BC` completes with the DMA bit and
  the sprite table uploads; confirmed by the user in the running game (2026-12-22). See the `LOCAL_CHANGES.md` entry
  "Fixed: Double Dragon V (USA) title text missing; V-int 112 cycles into the first vblank line". Commit 4be38f7,
  pushed; other ports pick this up when rebuilt.

### Timed H-blank flag: other ports not re-checked (2026-12-20)

- Closed as resolved (2026-12-22): the timed status H-blank flag (60f108c) stands as shipped; the outstanding
  screenshot re-check of the other ports is closed per the user. The one known H-blank poller, Sonic 1's SEGA chant,
  was already confirmed by the user in the running game (2026-12-20). Reopen here if a port that polls the H-blank
  bit misbehaves.
