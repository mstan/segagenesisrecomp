# Known issues

A working log of bugs under investigation, kept so another model or session can pick one up where the last left off.
Each entry has the symptom, how to reproduce it, what has been found or ruled out, the current state, and what to do
next. When an issue is fixed and the user has confirmed it in the running game, mark it resolved and point to its
`LOCAL_CHANGES.md` entry.

No ROMs, saves, states or logs go in here; refer to them by where they live on this machine.

## Open

### Alien Storm (World): black screen at startup — fix applied, awaiting user confirmation

- **Symptom:** the port in `.local/ports/Alien-Storm-World` ran (PC moving, sound driver running) but never drew
  anything; VRAM stayed nearly empty and the exit summary showed `ram_calls=0`.
- **Cause:** the V-int calls a DMA routine copied to work RAM (`JSR $C900.W` → `$FFC900`). That routine starts
  `JSR $1F0E`, then writes the DMA registers and ends `JMP $1F04`. `recomp_resolve_ram_trampoline`
  (`runner/glue.c`) treated any leading JSR as a trampoline and ran `$1F0E` instead, so no DMA happened.
- **History:** this was fixed before (see the Alien Storm entry in `LOCAL_CHANGES.md`, commit 4d6505c on
  `snapshot-local`), but the fix was lost when local work was carried onto the new upstream (2157bc4).
- **State (2026-12-20):** the guard (a JSR counts as a trampoline only when an RTS follows it) is back in
  `runner/glue.c`. The port is rebuilt; the old exe is kept as `b/Release/GenesisPort.before-fix.exe`. A
  scripted run shows the SEGA logo at frame 300 and the title menu by frame 900, with `ram_calls=1304`,
  `ram_failures=0` and an empty `dispatch_misses.toml`. Committed in 23b7559 ("Restore two fixes lost in the
  carry-over to upstream") on `local-changes`, pushed to `origin` 2026-12-20.
- **Next:** user confirms in the running game. Other ports built since 2157bc4 that call RAM routines starting
  with a JSR need a rebuild to pick this up.

### Double Dragon V (USA): no text on the title screen — fix applied, awaiting user confirmation

- **Symptom:** the title showed the Shadow Boss art but not the DOUBLE DRAGON V logo or "The Shadow Falls" (both
  sprites). The interpreter-only (LLE) build did the same, so it was not a recompilation bug.
- **Cause:** the reveal loop at `$3BE92` builds the sprite list at `$FF0A4A` and uploads it with `$3A0BC`, after
  `$39232` polls the status port until the vblank flag is set. `$3A0BC` writes the DMA command as two words. The
  machine loop (`runner/video/genesis_machine.c`, `machine_run_frame_ex`) set the vblank flag at line 224 but
  delivered the V-int only after that line's whole 68K chunk (488 cycles), so the game got past its wait and wrote the
  first command word before the handler ran. The handler's first control write (`$8F02`) completed the command as a
  plain VRAM write to `$B800` without the DMA bit (VDP event ring: CMD code 1, value `$8F02`), and the sprite table
  stayed empty. On hardware the V-int follows the flag by 788 master cycles (~112 68K cycles).
- **State (2026-12-20):** line 224 now runs 112 cycles, delivers the V-int, then runs the rest of the line. The port
  shows the logo, then the menu, character select, map and Quest Mode gameplay. Old exe:
  `b/Release/GenesisPort.before-fix.exe`. Regression check: 18 ports (Thunder Force III and IV, Landstalker, Gunstar
  Heroes, Golden Axe, Alien Storm, Earthworm Jim, Sol-Deace, Devil Crash, Darius II (LLE), Sonic 1, 2 and 3&K, Streets
  of Rage 2, Castlevania Bloodlines, Contra Hard Corps, Battletoads & Double Dragon, Phantasy Star IV) give screenshots
  identical to their previous exes (`GenesisPort.before-vint.exe`) at frames 400, 800, 1400 and 2060. Committed in
  4be38f7 on `local-changes`, pushed to `origin` 2026-12-20.
- **Next:** user plays it. Other ports pick this up when rebuilt.

### Devil Crash MD (Japan): black screen after the SEGA logo — fix applied, awaiting user confirmation

- **Symptom:** the port in `.local/ports/Devil-Crash-MD-Japan` showed the SEGA logo, then nothing. Log: `[FLOOR][UNSAFE]
  miss $009BCA ... declined`, then `[GAME] GENERIC entry point returned unexpectedly!` (frame 86-222).
- **Cause:** the routine at `$9A2C` calls a text printer, `BSR $3D88` at `$9B5E`, with the string stored right after
  the BSR. `$3D88` reads it and stores the address past it (`$9BCA`) over its return address at `$18(SP)`. The
  generated call site saw the rewritten return and tail-called `$9BCA`, which is no function entry; the dispatch
  floor ran it as a capsule, stopped at its first BSR's return, declined it, and the main program ended. A second
  bug: the game's SSP is 0, so after that pop A7 = `$000000`, and the interpreter's "back at the entry frame" test
  (`A7 >= entry_sp`) held for every RTS.
- **State (2026-12-20):** the generator now calls `genesis_continue_after_call` at rewritten-return sites
  (`external/m68k-recomp-core/profiles/genesis/code_generator.c`, both sites): a function entry is still a tail
  call; code inside a routine runs in the interpreter to the routine's own return (`m68k_interp_run_resume`, calls
  to recompiled functions native). `runner/m68k_interp.c` compares stack addresses with `sp_order`, which counts an
  empty stack at the top of memory as `$1000000`. The port reaches SEGA, Tecno Soft, the intro, the title, PLAY MODE
  SELECT, NEW GAME and the pinball table (flippers respond). Real time: 0.17 ms of 68000 time per frame. Old exe:
  `b/Release/GenesisPort.before-fix.exe`. Regression check: Thunder Force III and IV, Landstalker, Gunstar Heroes,
  Golden Axe, Alien Storm, Earthworm Jim and Sol-Deace regenerated; screenshots at frames 400, 800, 1400 and 2060
  are pixel-identical to their previous exes (kept as `GenesisPort.before-devil.exe`). Committed in 8c5e9af on
  `local-changes`, pushed to `origin` 2026-12-20; check that the `external/m68k-recomp-core` submodule commit it
  points to was pushed to that submodule's own remote.
- **Next:** user plays it. Other ports pick this up only when regenerated (`cmake --build` in the port's `b`).

### Timed H-blank flag: other ports not re-checked (2026-12-20)

- **What changed:** commit 60f108c (Double Dragon II) replaced the status register's phantom H-blank toggle with a
  flag timed from the 68K's position in the line, and every V-int now starts that timing 112 cycles into the line
  (`gbus_hblank_mark_line`, `runner/video/genesis_bus.c`; `own_deliver_vint_sliced`, `runner/glue.c`).
- **Risk:** games that poll the H-blank bit. Sonic 1's SEGA chant feeds its DAC by polling bit 2 between samples; the
  old toggle was added for it. A read with no 68K time since the previous read in the same line still falls back to
  the toggle.
- **Next:** rebuild the 18 ports of the Double Dragon V regression set and compare screenshots at frames 400, 800,
  1400 and 2060 with their current exes. Ports pick up the change only when rebuilt. Sonic 1 (USA, Europe) has
  been rebuilt with it and its SEGA chant checked by the user (2026-12-20).

### Snapshot fixes lost in the carry-over to upstream (audit, 2026-12-20)

Commit 2157bc4 moved the snapshot's local work (`snapshot-local`, 4d6505c on base 031e5b1) onto upstream and
kept upstream's code where both had changed `glue.c` / `m68k_interp.c`. Every snapshot "Local change" note in
`runner/glue.c`, `runner/m68k_interp.c`, `runner/m68k_interp.h`, `runner/include/genesis_runtime.h` and
`runner/game_spec.h` was checked against the current tree by symbol. The affected ports were rebuilt on the
current engine (old exes kept as `b/Release/GenesisPort.before-audit.exe`) and boot-tested with the same
script: START at frames 400, 800 and 1100, then C and RIGHT, with screenshots to frame 2060.

**Dropped and still broken:**

- **`GameSpec.force_interp`** (fix applied 2026-12-20, awaiting user confirmation): Darius II (Japan) and DJ Boy
  (Japan) run their whole game in interrupt handlers and only work fully interpreted. The field is gone;
  upstream's LLE build replaces it, but that build ran handlers atomically and never yielded on `BRA *`.
  Was: Darius II black screen then a watchdog crash at frame 1600; DJ Boy (Japan) crashed at frame 1155 after
  START. Now the LLE build takes interrupts inside the interpreter (see `LOCAL_CHANGES.md`, "Restored: two
  snapshot fixes"), both ports are LLE builds, and the drag-and-drop tool builds them that way. Darius II reaches
  zone A gameplay, DJ Boy round 1. Old exes: `b/Release/GenesisPort.before-audit.exe` (DJ Boy only; the Darius II
  folder was regenerated). Committed in 23b7559, pushed. Next: the user plays both.
- **RAM JSR trampoline guard**: Alien Storm; restored, see the entry above.

**Missing by name but covered or not reproducing:**

- `genesis_sr_changed` (take a latched V-int when the mask drops; Golden Axe): upstream's `glue_sr_written`
  ends the chunk at the mask-lowering instruction. Golden Axe reaches gameplay.
- `g_m68ki_rte_any_level` (Thunder Force III START): replaced by the real exception frame (3aa29a7). Thunder
  Force III reaches stage select and gameplay.
- `s_native_slot` (Musha Aleste (Japan) decompressor MOVEM frame): not present, but the game reaches
  gameplay in this script. Watch for it if that port misbehaves later.
- Nested interrupts on the game fiber: replaced by b81675e (nest V-ints inside long V-int handlers).
- Preempted-job resume (frame sentinel `$FFFFFF`, Ristar): no longer needed. Interrupt frames now hold the real
  interrupted PC: after START, `$FFE6CE` held `$004C44`, inside the decompression job. The audit's "START does
  nothing" was the test script: its first START lands in the intro and skips it, so the third press only opens the
  menu. With START at frames 1200, 1500 and 1800, Ristar reaches Round 1 Planet Flora and is playable (checked
  2026-12-20). The `[IRQ] handler returned to $006C74` lines are the game pausing its decompression job each
  V-int, which is normal.

Not audited: the snapshot's `external/m68k-recomp-core` changes beyond the symbols above, and ports other than
those named here.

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
