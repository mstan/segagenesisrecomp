# Local changes to this Genesis Recomp snapshot

## Branch `local-changes`: local work on current upstream (6 Dec 2026)

This branch puts the local snapshot's work on top of upstream
`mstan/segagenesisrecomp` master `be03bcf` (5 Dec 2026). The snapshot was
built on the 28 Nov engine. Since then upstream has rewritten interrupt
delivery, the interpreter fallback ("floor", now always on), the 68K/Z80
handshakes and the build itself. Where both sides changed the same core code,
this branch takes upstream's version.

**Kept from the snapshot** (each marked "Local change" in the source):

- in-game ESC menu (`runner/pause_menu.c`), cheats (`runner/cheats.c`), the
  `[menu]` and audio `enabled` settings in `app_config`. Since 6 Dec 2026 the
  menu has no Pause in menu, Return to launcher, Color correction or Edge HUD
  rows; Enable cheats starts off; and Controls has SAVE STATE / LOAD STATE
  rows: a keyboard key each (settings.ini `[controller.states]` `save_key`,
  `load_key`, SDL scancodes) plus player 1's controller state shortcut, both
  using the STATE SLOT (saving is instant, loading a 1.5 s hold). Display has
  MOUSE HIDE (1-10 s before the fullscreen cursor hides, `[menu] mouse_hide`,
  default 8) and Controls has FAST FORWARD, the hold-for-turbo key and
  player 1 button that were fixed to Tab and Back (`ff_key`, `ff`, same
  defaults). Controls also binds OPEN MENU (Esc, no button; a cleared key
  goes back to Esc), STATE BROWSER (F7, Back+RB), REWIND (F8, Back+R3) and
  FULLSCREEN (F11, no button; Alt+Enter and Ctrl+F stay): settings.ini
  `menu_key`/`menu`, `states_key`/`states`, `rewind_key`/`rewind`,
  `fullscreen_key`/`fullscreen`
- controller names in the menu (`runner/main.c` `pm_pad_button_name`, `pm_pad_bind_name`): the set every port and
  PortBox share (D-PAD UP, PADDLE 1, LS LEFT...) (17 Dec 2026)
- face buttons by position (`runner/main.c`: `SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS` 0, SDL3's rule): a
  Nintendo controller's right-hand button is button 1 as on an Xbox pad, so the controls and PortBox's positional
  binds agree (17 Dec 2026)
- the drag-and-drop recompiler (`dragdrop/`), switched to MinGW and Ninja
- console region from the ROM file name (`GameSpec.console_region`,
  `machine_apply_header_region`)
- work RAM mirrors at `$E00000-$FFFFFF` (Alex Kidd in the Enchanted Castle)
- `$A11100` open-bus bits (Double Dragon)
- YM2612 reset with the Z80 reset line (Marble Madness's held chord)
- the Z80's vblank interrupt regardless of the 68K's V-int enable
  (Battletoads & Double Dragon)
- the gamepad retry for pads refused at startup, now matched by joystick
  instance id
- cursor auto-hide in fullscreen; `GENESIS_VDP_DEBUG` screenshot details
- portable save states: a fixed image base, now also for MinGW
  (`-Wl,--disable-dynamicbase`)
- `genesis_stop_until_interrupt` (the 68000 `STOP` instruction). Upstream's
  recompiler emits calls to it and `genesis_runtime.h` declares it, but no
  file defines it, so any port whose code uses `STOP` failed to link
  (Gunstar Heroes, Thunder Force IV).
- core fixes ported to upstream's design (6 Dec 2026):
  - Z80 poll yield on bus release (`z80ram_poll_note`,
    `z80_bus_release_poll_yield`): Thunder Force II's driver handshake
  - interpreter handler runs may execute work-RAM code
    (`m68k_interp_run_handler`): Thunder Force II and III
  - 24-bit A7 compares in the stack clamps: Sonic 3 & Knuckles
  - interrupts delivered on the interrupted code's stack
    (`irq_delivery_stack`): Sonic 3 & Knuckles
  - the recompiler changes, on branch `local-changes` of
    `external/m68k-recomp-core`, with their runtime half at the end of
    `runner/glue.c`: `RTE` outside interrupts (`genesis_rte_signal`), TRAP
    as an exception (`m68k_trap_exception`), RTS that counts the return
    slots it skips or jumps to pushed code, pushed continuations after
    calls, and rewritten return slots (followed only to a code address,
    `genesis_code_addr`: Thunder Force III's task frame overlaps the main
    program's slot)
  - after a call through a pointer, upstream's "callee popped extra
    slots" check leaves alone a skip count the callee already set:
    Earthworm Jim's `$24C7EA` pops 8 bytes of saved data with its return,
    and recounting them as return slots ended the main program
  - the interpreter fallback accepts a run that rewrote its own return slot
    in place (A7 back at the slot, slot now another code address): Earthworm
    Jim's `$24974A` returns to `$249228` instead of `$249222`, and declining
    it broke gameplay
  - a TRAP handler that returns past inline parameters, inside the calling
    routine, runs the rest of that routine in the interpreter
    (`trap_continue_at`): Landstalker's TRAP #0 at `$0399DC`
  - main-program stack resets restart the game fiber
    (`genesis_sp_reload_from`)
  - `STOP` and `MOVEP` in the interpreter: Thunder Force IV, Landstalker
  - interrupt handler redirects (`irq_redirected`, 6 Dec 2026): a handler
    whose RTE returns on a stack of its own to other code abandons the
    interrupted code, and the main program restarts there. Elemental
    Master's V-int handler does this when START is pressed in the intro;
    resuming the interrupted palette fade overwrote the handler's JMP in RAM
    and the game ignored the controller from then on
  - a restarted main program continues return addresses inside functions in
    the interpreter, with calls to recompiled functions made natively and
    no run limit (`m68k_interp_run_resume`): Elemental Master's main loop at
    `$000C18`, reached after START on the title
- fixes for the user's ports (6 Dec 2026, `runner/glue.c` and
  `runner/m68k_interp.c`):
  - the HV counter during atomic interrupt service advances with the
    handler's cycles (`service_hv_read`): Gaiares' V-int handler waits for a
    line change and froze the game
  - the interpreter fallback accepts a run that pops saved registers and
    returns through the routine's own slot above its entry level, when the
    entry word is not a return address and the exit is one
    (`returned_above`): the decompressor jump table at `$01238C` in Golden
    Axe III (and `$004514` in M.U.S.H.A.)
  - interrupt delivery restores the RTE flag pointer it found instead of
    the main program's: a V-int inside a TRAP handler made the TRAP's RTE
    look like a main-program RTE, and QuackShot aborted at boot ("handler
    returned without RTE")
  - 68000 user mode: the stacks swap whenever S changes (interpreter
    `interp_set_sr`, interrupt entry `irq_enter_supervisor`, TRAP), and a
    main-program RTE into user mode runs the task in the interpreter
    (`run_user_task`) until its supervisor-mode return: Sol-Deace runs its
    game task in user mode and yields with TRAP #0
  - pushed continuations may be return addresses of a faked call: Sword of
    Vermilion's sound driver pushes `$092A74` and branches into the body of
    `$092A84`; the leaked push broke its channel loop counter and the sound
    driver ran away
  - one nested interpreter run from interrupt context, with the outer run's
    state saved around it: Panorama Cotton's main program waits in the
    interpreter for its V-int handler (`$001EF2`, through a RAM vector),
    which was skipped every frame (black screen)
  - RTE inside interpreter runs that are part of an exception handler ends
    the run like a generated RTE (`g_m68ki_rte_exit`): ESWAT's V-int handler
    jumps through a table into handler code the recompiler did not reach;
    the run went on past the RTE into data (stuck on the START/OPTIONS
    screen, garbled intro)
  - register keep on interrupt exit: when a handler's own RTE returns to its
    entry frame, D0-D7/A0-A6 keep the handler's values (RTE restores only
    SR and PC). Gunstar Heroes' and Panorama Cotton's H-int handlers step A6
    through a per-line scroll table that their V-int handler sets; with the
    full restore every line read the same entry (Gunstar's title logo in a
    black box, Cotton's story picture replaced by leftover VRAM). An
    interpreted handler that stops at its own RTE back at its entry stack
    level counts as such a return, and so does the RTE of a handler run from
    RAM (`recomp_dispatch_ram_stub`): Gunstar's H-int handler is copied to
    `$FFEE00`, and without that the keep never applied to it
  - H-int delivery checks the VDP's H-int enable (reg 0 bit 4) when it
    delivers, not only when the line counter expired; a request made while
    it is off stays pending until it is on again
  - TAS writes bit 7 back only to a data register, as on the Genesis bus,
    in both the code generator and the interpreter: Gargoyles returns its
    damage result with TAS on two RAM flags, and the write-back killed the
    player on the first hit (black level, no control)
  - sprite Y is 9 bits outside interlace mode 2 (`runner/video/
    genesis_vdp.c`): Fire Shark and Hellfire leave bit 9 set and their
    sprites were drawn below the screen

**Not carried over yet**: nested interrupts on the game fiber, the
snapshot's interrupted-PC tracking for handler redirects (Ristar), and the
`force_interp` spec flag (upstream has an interpreter-only build profile
instead; the Darius II and DJ Boy ports use the flag). They are listed in
the sections below, which describe the snapshot, and in
`dragdrop/engine-changes.patch` (against the 28 Nov engine), and need porting
to upstream's new design one at a time.

**Building**: Windows builds now require MinGW GCC/G++ and Ninja (upstream
refuses Visual Studio), plus SDL2 2.28.5 for MinGW; see `dragdrop/README.md`.

**Regression set** (13 generic ports, the scripted boot, screenshot colour
counts against the snapshot):

| Result | Games |
|---|---|
| Same as the snapshot | Sonic 1, Sonic 3 & Knuckles, Shinobi, Phelios, Target Earth, Gunstar Heroes, Golden Axe, Marble Madness, Landstalker, Thunder Force II and IV |
| Runs, timing differs | Rocket Knight Adventures (in gameplay), Thunder Force III (title and demo reached at other moments) |

Every game that was broken before the ported fixes failed the same way on
unmodified upstream.

The rest of this file describes the snapshot as it was before this branch.

This folder is a downloaded snapshot of the framework, not a git checkout.
Changes made locally in Nov 2026:

## Identified engine revision

The snapshot is the engine that `mstan/RocketKnightAdventuresRecomp` pinned on
28 Nov 2026: `mstan/segagenesisrecomp` commit
`e906e80953fd`. 478 of 479 files are byte-identical; the extra file is the
local `backup.bat`.

## Added: submodules (30 Nov 2026)

The five empty `external\` submodules were filled from public GitHub source
zips, at the commits that engine revision pins:

| Path | Repository | Commit | Zip SHA-256 |
|---|---|---|---|
| `external/m68k-recomp-core` | mstan/m68k-recomp-core | `03ba2787da829369bbc2d958621b10330885c8f8` | `8a5286c688ed2ba3064f77704b8efce5f61dd85300711ff4ba348c14af3ce0be` |
| `external/z80-recomp-core` | mstan/z80-recomp-core | `4dfc5fc29fd67d23714126348e678e45952e9462` | `f4dee6836477bb7793bab7120679e16bd7fa30bc3aaa385ea4c9fd1f7c0def12` |
| `external/recomp-net` | RetroPortingToolKit/recomp-net | `2103d5eef111ce98846f017fb12d90f5cbe763e6` | `e8335433d774f6b6b8f35c8fd09e2a89a09eb87b519b0798aa8a97b0c8b8412f` |
| `external/rbengine` | RetroPortingToolKit/rbengine | `b29bdde642bc087f21303b827fadba40496b502d` | `bf499931287d311f9be1e3ee42841db7125d0768830d82243364241c01e5f903` |
| `external/shared-cores/recomp-presentation-core` | mstan/recomp-presentation-core | `eae407186c43f9a3796f459ad151e33eb128f77f` | `2ecf1a1e42069dc990e22e87ec11409bdba6ead828fefc4bd944fb803bd64899` |

`m68k-recomp-core` was first taken from upstream `b82c38c`'s pin
(`6f705f2`). That revision emits `glue_sr_written()`, which this snapshot's
runner lacks, so it was replaced with the engine's own pin above. None of the
submodules has nested submodules.

## Added: drag-and-drop recompiler (`dragdrop\`)

- `Recompile Genesis ROM.bat`: drop `.bin`/`.md`/`.gen`/`.smd` files on it.
- `genesis_dragdrop.py`: writes a generic consumer project per ROM (header +
  vector table → `game.toml`, `GameSpec`, CMake) under `.local\ports\`. It
  builds with Visual Studio 2022, 16 jobs, and makes a `Play.bat` that saves
  the game's console output to `b\Release\console.log`. A refine
  pass then boots the port headless, feeds the runner's executed-code
  evidence back through `discovery_files`, and rebuilds.
  Console messages replace characters the console can't show, so a header
  with unprintable bytes (Golden Axe's) doesn't stop the build.
- `boot_test.py`: a headless scripted boot check.
- `README.md`: usage, results, engine limits.

`.gitignore` now also ignores `.local/`.

## Modified: engine (TRAP, STOP, HV counter, interpreter fallback, interrupt registers, YM2612 timers, region, RTE, return addresses, nested V-blanks, DMA timing, SRAM mapping, stack resets, user mode, inline-parameter returns, YM2612 reset)

The full diff is in `dragdrop\engine-changes.patch`. It covers fourteen files:

- `runner/include/genesis_runtime.h`: declares `m68k_trap_exception`,
  `genesis_rte_signal`, `genesis_skipped_return_slots`,
  `genesis_rts_to_pushed_code`, `genesis_run_pushed_continuations`,
  `genesis_sr_changed` and `genesis_sp_reload`.
- `runner/glue.c`:
  - models 68000 user mode: the inactive stack pointer is kept in
    `g_cpu.USP`. A generated `RTE` to an SR without S swaps A7 and USP; in
    the main program the user-mode code then runs on the interpreter floor
    (`genesis_log_dispatch_miss`), since it can only leave through an
    exception whose handler need not `RTE`. Interrupts taken in user mode use
    the supervisor stack and set S (`irq_delivery_stack`, `irq_push_frame`).
    The floor reads its expected return and entry level from the supervisor
    stack. Sol-Deace runs its game task in user mode (`RTE` at `$00082A`,
    `JSR`-ed from `$002E24`); its `TRAP #0` handler at `$000890` saves the
    task, drops the frame and `RTS`-es back to `$002E2A`. Before, the
    user-mode `TRAP` stopped the fallback run and the screen stayed black.
  - `genesis_sp_reload`: when the main program loads A7 from somewhere other
    than A7 itself (`LEA`/`MOVEA`) and the new value is at or above the stack
    base the game fiber started with, the whole stack has been discarded.
    The fiber restarts at the next instruction with A7 kept exactly (the
    redirect path, without unwinding). Before, the native call frames of the
    abandoned code stayed live under the new stack, and a later return
    popped through them. Landstalker's quit to title (`JMP $4BE(PC)`, then
    `LEA $0.W,SP`) reloaded the title logo from inside those frames; A7 then
    jumped from `$FFFFD2` to `$000068` and the game hung on the logo.
    If the restarted code returns while return addresses are still on the
    guest stack, it continues at them, as after an interrupt redirect
    (Landstalker's unrefined first build returns from `$0399CC` with
    `$039942` pending on a fresh boot).
    Restarting the fiber now also leaves the floor (`s_in_floor`,
    `g_m68ki_rte_any_level`), which an abandoned floor run left set.
  - implements `genesis_stop_until_interrupt` (before, it was declared but
    never defined)
  - adds `m68k_trap_exception` and an interrupt-delivery counter
  - derives HV-counter reads inside atomically delivered interrupt handlers
    from the handler's elapsed cycles
  - leaves interrupt handlers like the 68000's `RTE` does (`irq_leave`):
    restores SR, PC and the stack pointers, and keeps the handler's
    D0–D7/A0–A6 changes, instead of restoring the whole register file. This
    fixes Gunstar Heroes' title screen, whose H-int walks a scroll table
    through A6.
  - yields once when the 68000 releases the Z80 bus right after repeatedly
    reading the same Z80 RAM address within a frame, so the Z80 runs. Thunder
    Force II's sound-driver handshake hung at boot without it.
  - treats a fallback run that ended in `RTE` at its entry frame like a
    generated `RTE` (raises `g_rte_pending`), so an interrupt handler reached
    through a missed dispatch is not skipped. This was Thunder Force II's
    V-blank handler.
  - adds `genesis_rte_signal`, called for every `RTE`. Inside an interrupt or
    `TRAP` it raises `g_rte_pending` as before. In the main program it treats
    the `RTE` as a return when the popped PC follows a `JSR`/`BSR`, and
    otherwise as a jump to it. Thunder Force IV's boot uses both forms.
  - delivers interrupts on the interrupted code's stack (A7), as the 68000
    does, falling back to `intr_stack` when A7 is outside work RAM
    (`irq_delivery_stack`). Sonic 3 & Knuckles keeps variables at the top of
    RAM, where the fixed stack was; its V-blank handler corrupted them and
    the game hung on the SEGA screen.
  - compares the 24-bit address in the A7 clamps (`recomp_push_return`,
    `glue_yield_for_vblank`). Sonic 3 & Knuckles' `LEA $FE00.W,A7` leaves
    A7 = `$FFFFFE00`; the 32-bit compare moved its stack to `$FFFFFC`, where
    it writes its lock-on signature, and the entry point returned.
  - delivers interrupts with a real exception frame below the stack top
    (status register and a sentinel return address). After the handler's
    `RTE`, a rewritten return address or a switched stack pointer restarts
    the main program there (`irq_redirect_check`, applied in
    `glue_run_game_chunk` through `glue_restart_game_fiber` with the
    handler's registers and stack). The restarted code continues at the
    return addresses on the guest stack when it returns. Thunder Force III's
    title and demo use this on Start; before, Start was ignored.
  - an interpreter-fallback run started inside an exception handler ends at
    an `RTE` even after a stack switch (`g_m68ki_rte_any_level` in
    `m68k_interp.c/.h`).
  - allows one nested interpreter-fallback run from interrupt context while
    the main program is inside a fallback run, saving and restoring the
    interpreter's run state around it. Before, the handler's missed code was
    skipped (The Revenge of Shinobi's V-blank jump table at `$00C674`).
  - accepts an interpreter-fallback run that returns at a different stack
    level than it started, when the address it returns to follows a
    `JSR`/`BSR`. Before, it was rolled back and skipped.
    - If the entry stack top was local data (Landstalker's code after a
      `TRAP #0` with an inline parameter), the run simply continues.
    - If the entry stack top was a real return address that the run skipped
      (Phelios), it also raises `g_rte_pending` once per skipped slot.

    Landstalker's new-game screens no longer show garbage or hang, even
    without refine.
  - adds `genesis_skipped_return_slots`: for an RTS whose routine popped
    bytes beyond its frame, the number of native callers to unwind is the
    number of return addresses in that popped range (falling back to bytes ÷
    4 if there are none). The fallback rule above counts the same way, but
    only longwords that still hold what generated code pushed at that
    address (`recomp_push_return` records each push in `s_native_slot`). A
    saved register can hold an address that happens to follow a call: the
    Japanese M.U.S.H.A. Aleste's decompressor saves `$00002400` in its
    `MOVEM` frame, the fallback run for its `JMP (A3)` target `$00439C` pops
    that frame, and counting it unwound one native caller too many. The
    loader at `$000894` restarted forever, the stack grew 4 bytes each time,
    and the screen stayed black after the SEGA logo. The US release saves
    other values there and was not affected.
    Landstalker's `$023080` text exit pops one return address plus 60 bytes of
    its caller's saved registers; bytes ÷ 4 unwound 16 callers and ended the
    game.
  - adds `genesis_rts_to_pushed_code`, for an `RTS` reached while its
    routine has pushed at least a longword more than it popped: it pops the
    top longword and tail-jumps there, as the 68000's `RTS` does, if it is an
    even ROM address that does not follow a `JSR`/`BSR`. Otherwise the `RTS`
    stays a plain return. Golden Axe's menus push `$3CD8` with `PEA` and
    leave through `RTS`; as plain returns, `$3CD8` never ran and each frame
    leaked 4 bytes of stack. By stage 1 the stack was down at `$FFF8F0`
    (from `$FFFD00`), the V-blank handler's `RTE` returned to garbage
    (`$002000`), and stage 1 never started.
  - runs V-blank handlers on the game fiber, in real raster time, whenever
    the fiber is parked at an ordinary yield (`irq_fiber_can_take`). The
    handler is queued and runs when the fiber resumes (`yield_to_main`, the
    V-blank wait). Before, this was opt-in (`GENESIS_INTERLEAVE_IRQ`) and
    only at a recognised V-blank wait. A V-blank nests when the running
    handler has lowered its mask, as on a 68000: `s_irq_in_progress` is a
    depth, and each delivery saves and restores the `RTE` flag pointer it
    found. The handler sees the VDP's real vblank flag. A handler that
    redirects the main program yields at once so the restart happens first.
    H-blank handlers stay atomic. Gunstar Heroes' V-blank handler
    decompresses a scene's art (about 22 million cycles) with its mask
    lowered. Atomically, the main program was then frozen for about 300
    frames of raster debt, and the intro's sky showed stale tiles at about
    25 s.
  - reads the Z80 mailbox (`$A01FFD`/`$A01FFF`) without yielding while the
    68000 holds the Z80 bus, and counts it for the bus-release yield
    instead. A yield with the bus held cannot let the Z80 clear it, and the
    bus-request reads in between reset the fallback streak. Gunstar Heroes'
    V-blank sound update, now on the fiber, hung there.
- `runner/m68k_interp.h`: declares `g_m68ki_exit_rte`.
- `runner/m68k_interp.c`:
  - user mode: `RTE` to an SR without S and `TRAP` from user mode swap A7
    and USP (`interp_set_sr`); `TRAP` pushes its frame on the supervisor
    stack instead of stopping. A run's entry level is on the supervisor
    stack, and its own return, `RTE` exit and call slots are only checked in
    supervisor mode.
  - `LEA`/`MOVEA` to A7 from an address not based on A7 call
    `genesis_sp_reload`, as generated code does (Landstalker's `LEA $0.W,SP`
    at `$0004BE` runs in the fallback).
  - executes `MOVEP` (it was decoded and costed only). Fallback runs reaching
    Landstalker's VDP transfer routine at `$000DEE` were skipped, so the
    save-select screen never appeared.
  - ends a fallback run at an `RTE` at its entry stack level, popping SR and
    PC as generated code does, instead of running past it and halting.
  - adds `TRAP` and `STOP` to the interpreter fallback
  - ends a fallback run at the `RTS` that pops its entry stack slot, instead
    of counting `JSR`/`BSR` against `RTS`. The counter ended Gunstar Heroes'
    RAM routines early, so the runner skipped the intro's scene setup and
    the attract sequence stayed black. An `RTS` that pops a return slot the
    run pushed itself with `JSR`/`BSR` is internal, even at or above the
    entry level: Landstalker's code at `$007140` (after a `TRAP #0`
    parameter) pops two saved words and then calls `$10370`, whose slot lands
    at the entry level. The run ended there and was rolled back.
  - treats an exception frame the run pushed itself with `TRAP` like its own
    `JSR` slots: the handler's `RTE` popping it is internal and does not end
    the run. Phantasy Star IV's battle menu runs `$004974` (a `TRAP #2`
    jump-table target) in the fallback; its `TRAP #0` handler's `RTE` ended the
    run as `TRAP #2`'s own, and the game stopped with "returned without RTE".
  - counts the fallback's runaway guard (50 million instructions) only since
    the last frame. The Revenge of Shinobi has a missed story-screen routine
    that waits on the pad for longer than 49 seconds of game time; it was cut
    off and skipped, which stopped the game.
- `external/m68k-recomp-core/profiles/genesis/code_generator.c`, in the
  downloaded submodule:
  - `TRAP` and `STOP` continue inline, and `STOP` no longer ends a code path.
  - `LEA`/`MOVEA` to A7 from an address not based on A7 are followed by a
    call to `genesis_sp_reload` with the next instruction's address.
  - `RTE` calls `genesis_rte_signal` instead of always unwinding.
  - after a `JSR`/`BSR` returns, a return slot the callee rewrote (for
    example, a print routine returning past inline text) is followed as a
    tail transfer. The check reads the slot with `glue_peek32`, so it does
    not change scheduling.
  - an RTS's skip count comes from `genesis_skipped_return_slots` instead of
    popped bytes ÷ 4.
  - a call wrapper that passes a skip-return on also adds the popped count of
    its own function, which it had saved and restored around the call.
    Before, that count was dropped. Landstalker's glyph decoder skips back
    into its caller's row loop on blank rows; two in one character restarted
    the loop with D7 = `$FFFF` and the dialogue box stayed empty.
  - a read through `-(SP)` (`MOVE`/`MOVEA` source) counts as moving the
    stack down, like a push.
  - `PEA label(PC)` followed by `BRA`/`JMP` to a routine outside the
    function, with the label inside it, is compiled as a call that returns
    to the label (`pea_call_idiom`). Gunstar Heroes' sprite loop at `$001CB2`
    calls this way; as a plain jump it left the loop and the stack 4 bytes
    off, and starting a stage ended the game.
  - `CLR`, `NEG`, `NEGX`, `NOT`, `TST`, `TAS`, `Scc`, `NBCD` and
    `MOVE SR`/`CCR` with an `-(SP)` or `(SP)+` operand are counted as pushes
    and pops. Marble Madness passes an argument with `CLR.L -(SP)` and
    removes it with `ADDQ.L #4,SP`; only the removal was counted, so its
    `RTS` unwound the main loop and the game's entry point returned.
  - a computed `JMP` through a table (`hybrid_jmp_interpret`) carries the
    function's stack count into the target, as other tail transfers do.
    Marble Madness's dispatcher at `$0024B0` saves D7, jumps through a table
    and restores D7 before `RTS`; the lost push made that restore look like
    a skipped return, a resource table was never registered, and the game
    aborted through its `TRAP #0` error hook.
  - an `RTS` whose routine's stack count (`_sp_popped`, plus a count carried
    in through a split tail call) shows a net push of a longword or more
    calls `genesis_rts_to_pushed_code`. If that jumps, the rest of the net
    push is carried to the jumped-to code like a split tail call. This is
    Golden Axe's `PEA $3CD8.l` … `RTS` (see `runner/glue.c` above).
  - every call epilogue (`JSR`/`BSR`, and a `PEA` + `BRA`/`JMP` call)
    calls `genesis_run_pushed_continuations` when the callee returned with
    A7 neither at nor one longword above its return slot. If every longword
    between A7 and the slot is an even ROM code address that does not follow
    a `JSR`/`BSR`, they are run in order (pop, then call), as the 68000's
    chain of `RTS`es would. The usual return-slot handling follows. Each one
    runs at once (`recomp_call_addr`); a deferred tail call kept only the
    last of several and never ran in a caller that does not return:
    M.U.S.H.A.'s `$004472` takes inline parameters and returns past them to
    `$0009CA`, the call site at `$0009BE` leaves that to its caller, and the
    main loop's `JSR` at `$0003AC` (a loop that never returns) re-ran the
    loader at `$00097E` forever with interrupts off: black screen after the
    SEGA logo.
    Golden Axe's player routine at `$7028` stacks continuations with `PEA`
    (`$7B1E`, `$7570`) on paths that meet at shared `RTS`es; only one was
    run, `$7B1E` leaked 8 bytes per frame in the attract demo, and the stack
    overwrote the RAM routine at `$FFF400` that its V-blank handler calls
    (instruction-watchdog crash at frame 2811, or a black screen).
  - `ANDI #imm,SR`, `EORI #imm,SR` and `MOVE <ea>,SR` are followed by a
    call to `genesis_sr_changed` (in `runner/glue.c`). If a V-blank is
    latched and the new mask allows it, it runs there, on the game fiber,
    as a 68000 takes a pending interrupt at the next instruction. The
    scheduler only checked the latch once per scanline. Golden Axe lowers
    its mask during a scene load with a V-blank pending and streams tiles
    to the VDP; the handler, taken mid-stream, left the VDP set to CRAM
    after its palette DMA, the rest of the tiles went into the palette, and
    the blanked screen showed entry 0 as solid yellow for about a second.
    Some games' timing moves by about a frame (Thunder Force III's opening
    accepts Start a frame or two later).
- `external/m68k-recomp-core/profiles/genesis/return_capture.c`, in the
  downloaded submodule: a routine that pops its return address counts as
  capturing it only if no later path takes the slot back with a `-(SP)`
  read. The Revenge of Shinobi's sound driver pops its return address at
  `$078BFE` and on one path re-takes it at `$078C4A` (`MOVE.L -(SP),D0`)
  and returns normally. The call at `$078B32` was compiled as "callee
  captures return" (never continue after the call) and left a longword on
  the stack inside the V-blank handler. The handler's register restore then
  came back shifted by one register, so the intro's scene pointer in A6 was
  lost and the opening scene restarted every frame.
- `recompiler/src/rom_parser.c`: accepts the header signature as `SEGA` at
  `$100` or `" SEGA"` at `$101`, as the console does. Phelios and Target
  Earth use the second form and were refused before.
- `runner/video/genesis_bus.h`, `runner/video/genesis_bus.c`:
  - model the YM2612's Timer A, not just Timer B. Target Earth's Z80 sound
    driver paces its music on Timer A and was silent without it.
  - Timer B restarts only when its load bit goes from 0 to 1. Thunder Force
    II and III rewrite `$27` on every Timer A tick, so their music stopped
    after a few notes.
  - battery SRAM that starts at or past the end of the loaded ROM is mapped
    whether or not the game sets the `$A130F1` enable bit
    (`gbus_set_rom_length`, called from `runner/main.c`). Before, SRAM was
    mapped only after that bit was set. Landstalker (2 MB, SRAM
    `$200001-$203FFF`) and Phantasy Star II never write `$A130F1`, so every
    save write was dropped and no `.srm` was written: the church save
    looked successful but the file screen showed "New Game" afterwards.
    SRAM that overlaps ROM (the S3&K lock-on) still follows the bit.
  - asserting the Z80 reset line (`$A11200` bit 8 going to 0) resets the
    YM2612 as well, as on the console, where the same line drives the
    chip's /IC pin: the timer state on the bus is cleared and a new
    `AUDIO_PORT_FM_RESET` event (`runner/audio/event_queue.h`) is queued at
    that cycle. `runner/audio/mixer.c` passes it to `ym2612_write` (and the
    optional FM shadow), which reset the ymfm chip
    (`runner/audio/ym2612_ymfm.cpp`, `runner/audio/fm_shadow.cpp`); the
    queue's state loaders accept the new port. Marble Madness re-uploads
    its Z80 driver when a scene ends, cutting its 32-frame music fade after
    26 frames; without the chip reset the last chord kept sounding through
    the menus and loading (about nine seconds) until the next song started.
- `runner/video/genesis_machine.h`, `runner/video/genesis_machine.c`,
  `runner/main.c`: `machine_apply_header_region` sets the version register to
  a Japanese console when the cartridge header's region field lists only
  Japan. Thunder Force IV refused to run on the overseas default.
- `runner/game_spec.h`, `runner/video/genesis_machine.c`,
  `dragdrop/genesis_dragdrop.py`: `GameSpec.console_region` ('J', 'U' or 0)
  overrides the header region in `machine_apply_header_region`. The
  drag-and-drop tool sets it from the ROM file name's region tag
  (`console_region`: Japan only gives 'J'; USA, Europe, World and similar
  with no Japan give 'U'; both or none give 0) and prints it as "Console:".
  Atomic Robo-Kid (Japan) has "U" in its header; on an overseas console its
  story routine adds two-byte Japanese text to an overseas tile base, so the
  intro showed the burning city with no text. Alien Soldier (Japan) has the
  new-style code "B" (Japan and Europe), read as Brazil, and showed its
  lock-out screen. Both now see a Japanese console.
- `runner/main.c`: save states for games without a resume point (no
  `resume_main_loop_pc` / `save_resume_pc`, as in every generic port) are
  the full rewind image (`genesis_rb_save`, including the game fiber's stack)
  in a new `GROWNS3` container, tagged with a random per-run token. They load
  only in the run that saved them; others, and older `GROWNS2` states, are
  refused with a message. The old container restored CPU, RAM and chips but
  not the recompiled code's call chain, so a load continued the current
  native chain with the saved guest state (Landstalker: fallback runs at
  bogus addresses such as `$017BD4`). Games with a resume point keep
  `GROWNS2`.
- Cross-session save states (a feature request): on Windows the token is the
  executable fingerprint instead of a random value when every host address
  in the image is the same in each run (`state_layout_portable` in
  `runner/main.c`):
  - `cmake/GenesisRecompRunner.cmake` links runner executables with
    `/DYNAMICBASE:NO` (fixed image base) and compiles them with `/GS-` (no
    per-process stack cookies in saved frames).
  - `runner/fiber_compat.c`, `runner/fiber_compat.h`: the first fiber mapping
    goes to a fixed address (`FIBER_FIXED_BASE`, `0x6E0000000000`) when free,
    falling back to an OS-chosen one; `fiber_stack_is_fixed` reports it.
  - `runner/glue.c`: `glue_game_fiber_stack_fixed`; the scheduler section
    saves `g_rte_pending_ptr` as an offset into the fiber stack when it
    points at a `TRAP`'s flag there (it was restored as the real or dummy
    flag, so a state saved inside Phantasy Star IV's battle-menu `TRAP #2`
    would have stopped the game at its `RTE`), and saves
    `g_m68ki_rte_any_level`.
  - A state from another build is still refused.
- `runner/main.c`: in fullscreen the mouse cursor hides after 8 seconds
  without mouse motion, button or wheel input (`cursor_autohide_update`,
  fed each polled event and called once per frame). Mouse input or leaving
  fullscreen shows it again. A feature request, not a fix.
- `runner/video/genesis_vdp.c`: `gvdp_write_data` discards a data-port
  write whose code is not VRAM, CRAM or VSRAM write (only the address
  advances), as on hardware. Before, the `default` case wrote VRAM. Alien
  Soldier writes `$8F02` to the data port after register writes (code 0),
  which put stray pixels in tile 0 and a dot grid over its intro screens.
- `runner/video/genesis_bus.c`: work RAM answers at `$E00000`-`$FFFFFF`,
  mirrored every 64 KB (`gbus_read16`, `gbus_peek16`, `gbus_write16`,
  `gbus_write8`), as on hardware. Alex Kidd in the Enchanted Castle DMAs its
  title-screen maps from `$FE0000`; the reads returned `$FF`, so both planes
  filled with `$FFFF` and the screen stayed orange.
- `runner/video/genesis_vdp.c`: the 68K freeze for a 68K-to-VDP DMA is
  charged line by line from the current raster line, at the active-display
  rate (18 words per line in H40) while the beam is in the active area with
  the display on, and at the blanking rate (205) once it enters vblank.
  Before, the rate in force when the DMA started applied to the whole
  transfer. Landstalker's line-160 H-int opens the window plane for the
  text box and DMAs the $D80-word text box with the display on: charged
  at the active rate throughout (about 192 lines), the freeze ran into line
  90 of the next frame and held off the V-blank that closes the window, so
  a band of window tiles showed at the top of the screen while text typed.
  Now it ends around line 235, as on hardware.
- `runner/rb_state.c`: the bus and machine size checks for the rewind state
  image, which grew by the 16 bytes of Timer A state.

Sonic 1 and Target Earth produced sample-identical audio with these changes up
to the V-blank-on-fiber one. That change shifts interrupt timing against the
raster, so audio and later boot-test screens now shift by a few frames in
most games (same scenes, same music). Phelios differs very slightly: its refine run now handles the
skip-return above instead of skipping the routine. The boot tests show the
same screens; Landstalker refines to more functions (2,364, was 2,253) because
fallback runs that were declined now complete. (The return-slot check adds a
few lines after every call, so generated C is no longer byte-identical to the
original generator's output.) The changes let these games build and run:
- **Gunstar Heroes:** `STOP`, RAM routines in its attract sequence, and
  register state kept by its title screen's H-int handler; nested V-blanks
  during its intro's scene loads.
- **Landstalker:** `TRAP`, and an HV-counter wait inside an interrupt
  handler; then `MOVEP` in the fallback, fallback exits at another stack
  level, and skip-return counting for its save menu, opening and dialogue.
  Then DMA timing that follows the raster, for the garbage band at the top
  of the screen while dialogue text types.
  Then save RAM mapped without the `$A130F1` bit, for its church saves,
  and a restart when it discards its stack, for its quit to title.
- **M.U.S.H.A.:** continuations run at once, for its loader's
  inline-parameter return (black screen after the SEGA logo before). The
  Japanese release (Musha Aleste) also needs the native-slot check when
  counting skipped returns.
- **Marble Madness:** the YM2612 reset with the Z80, for the chord left
  sounding between scenes.
- **Sol-Deace:** user mode, for its game task (black screen before).
- **Earthworm Jim, Earthworm Jim 2:** built before the DMA, save RAM and
  stack-reset changes, they stopped early in boot; with them they reach the
  SEGA logo and beyond (the stack-reset restart fires early in both boots).
- **Phelios, Target Earth:** the `" SEGA"` header signature; Target Earth's
  sound also needs Timer A.
- **Thunder Force II:** the Z80 bus-release yield and the fallback `RTE`,
  then Timer B for its music.
- **Thunder Force III:** Timer B for its music.
- **Thunder Force IV:** region, main-program `RTE`, and rewritten return
  addresses.
- **Golden Axe:** an `RTS` that jumps to an address its routine pushed, for
  its menus; without it the stack leaked and stage 1 never started. Then
  stacked `PEA` continuations run in order after a call, for its attract
  demo, which otherwise leaked the stack into a RAM routine and crashed.
  And a pending V-blank taken as soon as the mask drops, for the yellow
  screen between its attract scenes.

`dragdrop\genesis_dragdrop.py` also keeps an initial SSP of `$00000000`
(Thunder Force III and IV), whose first push wraps to the top of work RAM,
instead of replacing it with a default stack. It writes `initial_ssp` as
the top of work RAM, which turns off the runner's clamp of A7 to
`initial_ssp`. Thunder Force II runs its game on a stack above its initial
SSP and hung at Start and after attract demos while the clamp applied.
Its scripted runs (refine, and `boot_test.py`) set
`SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=0`, so a connected gamepad can't steer
them.

The fallback-guard change fixes a stop in The Revenge of Shinobi. It was
verified by replaying the player's recorded session: the routine now
completes, and the session runs to its end.

Remaining limits:
- User-mode code runs only on the interpreter; a `TRAP` from generated code
  in user mode still stops, and `MOVE`/`ANDI`/`EORI` to SR do not switch
  stacks.
- `STOP` inside an interrupt handler only loads SR.
- Outside atomic interrupt service the HV counter is the engine's original
  approximation.

## Added: in-game ESC menu (5 Dec 2026)

Modelled on the Super Dodge Ball recomp 1.0.0's Escape menu (the recomp-ui
runtime menu: Display, Graphics, Audio, System, plus Assist Tools / Cheats).
That build ships no source, so the item list was taken from its executable.

- `runner/pause_menu.c/.h` (new, added to `cmake/GenesisRecompRunner.cmake`):
  item list, navigation and a software-drawn 640x448 panel (bitmap font of
  `overlay_draw.c`), so it needs neither ImGui nor recomp-ui.
- `runner/main.c`: in builds without `RECOMP_LAUNCHER` (the drag-and-drop
  ports) ESC now opens the menu instead of quitting; Quit game is in the
  menu (press twice). During netplay ESC still quits, since a held menu would
  stall the peers. `RECOMP_LAUNCHER` builds keep recomp-ui's own menu.
  Keyboard: arrows, Enter/Space, Esc/Backspace. Pad (while open): D-pad, A, B.
  The host side is `pause_menu_host_*` and `pause_menu_modal`.
- `runner/app_config.c/.h`: new settings.ini keys `[video] integer_scale`,
  `[audio] enabled`, `[menu] dim / opacity / pause_in_menu / edge_hud`.
  Settings are saved whenever the menu closes.
- Working: Fullscreen, Window scale, View mode (Native / 16:9 fixed; Adaptive
  only for custom-renderer games), Game dimming, Menu opacity, Integer
  scaling, Linear filter, Resolution scale (next launch), Audio on/off,
  Volume, Resume, State slot, Save/Load state, Save states... (F7 browser),
  Rewind... (F8), Reset game (cold reset, press twice), Quit game.
- Stubs (value kept, nothing acts on it; marked "(STUB)" in the menu):
  Edge HUD, Color correction, Pause in menu (the game is always held),
  Return to launcher. (Cheats were stubs at first; see "Cheats from a text
  file" below.)


## Fixed: TRAP handlers that return with RTS (5 Dec 2026)

- `runner/glue.c` (`m68k_trap_exception`): a TRAP handler that drops the
  saved SR (`ADDQ.L #2,A7`) and ends with RTS now returns to the TRAP's
  return address, keeping the SR the handler set, as a 68000 does. Before,
  any handler without RTE aborted with "returned without RTE". Aero Blasters
  (Japan) uses TRAP #2 (`$07EE0C`: `ANDI #$F8FF,SR; ADDQ.L #2,A7 ... RTS`)
  as a subroutine call and aborted at boot. Handlers that leave the stack in
  any other shape abort; the 10 Dec 2026 fix at the end of this file
  replaces the shape check with faithful 68000 RTS emulation.

## Added: Controls section in the ESC menu (5 Dec 2026)

- `runner/pause_menu.c/.h`, `runner/main.c`: a CONTROLS section edits
  `g_input_map` live for Player 1 or 2: input device (none / keyboard /
  controller / both), pad type (3/6-button), stick deadzone, one row per
  Genesis button (Up..Mode) showing "key / pad" bindings, and Reset controls
  (that player's defaults, press twice). Enter/A on a button row waits for
  the next key, controller button, or stick/trigger push; Del clears both
  bindings, Esc cancels. Binding an input takes it off that player's other
  buttons. Saved to settings.ini `[input.pN]` when the menu closes.
  Device, pad type and reset are disabled during netplay.
- PgUp/PgDn jump between menu sections.

## Added: cheats from a text file (5 Dec 2026)

- `runner/cheats.c/.h` (new, in `cmake/GenesisRecompRunner.cmake`): cheats
  are read at run time from `cheats\<name>.cht` next to the executable,
  nothing is compiled in. Lookup order: ROM file stem, game name from the
  header (e.g. `AERO BLASTERS.cht`), `game.cht`. With no file, a commented
  template named after the game is written there on first launch.
- Format: RetroArch `.cht` (`cheats = N`, `cheatN_desc`, `cheatN_code`,
  `cheatN_enable`), so libretro-database Genesis files work unchanged. Codes:
  `AAAAAA:VV` / `AAAAAA:VVVV` (RAM `$E00000+`: written every frame; ROM
  `<$400000`: data patch), `AAAAAAVVVV` (Action Replay), `XXXX-XXXX` (Game
  Genie, decoded as Genesis Plus GX's libretro.c does). Several codes per
  entry, joined by `+ , ;` or spaces. A ROM patch cannot change recompiled
  instructions, only data the game reads.
- ESC menu, Assist tools / cheats: Enable cheats (master switch, settings.ini
  `[menu] cheats`, default on), Reload cheats, then one `<name>  ON/OFF` row
  per entry; unusable entries show BAD CODE. The switches are written back
  to the entries' `cheatN_enable` lines when the menu closes.
- `runner/main.c`: `genesis_cheats_frame()` runs before every game tick;
  cheats are off (and ROM patches undone) during netplay. Feedback replays
  recorded with cheats on do not include them.


## Added: custom cheat file and LOCK codes (5 Dec 2026)

- `runner/cheats.c/.h`: two files are read from `cheats\`: the database
  file `<name>.cht` (as before; a libretro-database file dropped in) and a
  local custom file `<name>.custom.cht` in the same format, listed after it.
  The custom file is the one created as a commented template when missing;
  the database file is no longer created. Each entry's ON/OFF is written
  back to the file it came from.
- New code form `AAAAAA:LOCK`: keeps a RAM byte counter at the value it has.
  When it drops by exactly one (a lost life) the previous value is written
  back; any other change (new game, extra life, title-screen resets) stands,
  so a lives counter stays at whatever the game started with.
- Aero Blasters (Japan): `.local\ports\Aero-Blasters-Japan\b\Release\cheats\
  AERO BLASTERS.custom.cht` has "P1 ships never run out" (`FFC016:LOCK`) and
  "P2 ships never run out" (`FFC216:LOCK`), shipped OFF. The counters were
  found from RAM dumps of scripted runs and the routine at `$02596A`, which
  points A6 at `$FFC016` for P1 and `$FFC216` for P2. They count the ship in
  play (3 at the start, HUD shows 2); the HUD has one digit, so values above
  10 show a blank tile.
- `runner/cheats.c`: at startup the log shows where the Genesis work RAM is
  in the process (`[cheats] work RAM $FF0000-$FFFFFF is at ...`, also as
  `"GenesisPort.exe"+offset`), for finding new cheats with a memory scanner.
  Aero Blasters' `b\Release\cheats\README.md` explains the cheat files,
  code types, and how to turn a Cheat Engine hit into a `$FFxxxx` address.

## Fixed: Ristar froze after START on the title screen (5 Dec 2026)

Three engine gaps, all hit by Ristar (USA, Europe):

- **Stack reload to the same value.** Ristar's main loop does
  `MOVEA.L #$FFFE00,A7` at `$0004EC` on every pass, at its starting stack.
  `genesis_sp_reload` (the Landstalker fix) took that as "the game discarded
  its stack" and restarted the game fiber at `$0004F2` every frame, running
  the loop through the floor interpreter. The generator now emits
  `genesis_sp_reload_from(next_pc, old_A7)` (`profiles/genesis/code_generator.c`,
  MOVEA and LEA to A7), and the interpreter does the same
  (`runner/m68k_interp.c`); `runner/glue.c` ignores a reload to the value A7
  already had. Landstalker's `LEA $0.W,SP` from deep inside a call chain
  still restarts.
- **Returning into a main loop.** On START, Ristar's V-int handler sends the
  main program to its V-blank wait (`$006C74`) on the same stack. When that
  wait returns, the runner continues at the return address on the stack,
  `$000508`, inside the boot function's endless main loop. That was an
  interior label: the floor interpreter cannot run a loop that never returns,
  declined it, and the game halted ("resume/dispatch returned
  unexpectedly"). The generator now finds loop heads that reload A7 from an
  absolute source (the "reset the stack and run the main loop" idiom) and
  adds the head and every JSR/BSR return site after it in the same function
  as entries (`$0004EC`, `$000500`, `$000508`, `$00050E` here). They are always
  aliases of their host (`s_forced_alias`, applied in `build_entry_owners`
  even with `function_aliases` off), so the function stays whole and each
  entry is a `goto` into it.
- **Preempted background jobs.** Ristar decompresses graphics while waiting
  for V-blank: `$004C24` queues a job, the wait routine jumps into it, and
  while `$E5BC` is negative the V-int handler saves the interrupted PC and
  registers from its frame (`$0042EA`) and sends the main program back to the
  wait loop; the next wait resumes the job with `JMP (A3)`. The runner pushes
  a sentinel PC (`$FFFFFF`) because native code has none, so the job jumped
  to `$FFFFFF`, never finished, and the title stayed up with garbled tiles.
  Generated code now calls `glue_check_vblank_at(next_pc)` at every
  fall-through boundary and in-function branch (the interpreter passes its
  PC too). The frame still holds the sentinel. When a handler redirects
  the main program, the real PC it interrupted is kept, and a jump to the
  sentinel resumes there (`recomp_dispatch_ram_stub`). Pushing the real PC
  in the frame was tried first and broke Aero Blasters: its task scheduler
  reads frame words and compares them with `$FFFF`.
- Checked: Ristar boots, the title draws cleanly, and START reaches the first
  stage, with 101 preemptions handled in the test run. Aero Blasters, Alex Kidd
  in the Enchanted Castle and Columns III produce screenshots identical to
  their previous builds at 12 points over 2,400 frames of the same input
  script.

## Fixed: seven ports that did not boot, showed nothing or played silently (5 Dec 2026)

The ports under `.local/ports/_NO_BOOT`, `_NO_VISUALS`, `_NO_SOUND` and
`_MISSING_BG`. The new exes are installed in each port's `b/Release`. The
previous exe is kept beside each one as `GenesisPort.before-fix.exe`
(Ristar's as `GenesisPort.before-engine-update.exe`).

- **Double Dragon (USA, Europe) (Unl): black screen.** It requests the Z80
  bus and then loops `TST.B $A11100` / `BEQ` until the byte is non-zero.
  Only bit 8 of `$A11100` is driven; the other bits are the 68000's open
  bus (the prefetched `BEQ` opcode), so on hardware the loop ends at once.
  The bus returned zeros there. `runner/video/genesis_bus.c` now fills the
  unused bits with `$66` (read and peek).
- **Alien Storm (World): black screen.** Its V-int calls a DMA routine it
  copies to work RAM (`JSR $C900.W`), which starts `JSR $1F0E` (stop the Z80),
  writes the DMA registers and ends `JMP $1F04`.
  `recomp_resolve_ram_trampoline` (`runner/glue.c`) followed any leading JSR
  as a trampoline and ran `$1F0E` instead, so no palette, sprite or scroll
  DMA ever happened. A JSR is now followed only when an RTS comes right after
  it.
- **Interpreter handler runs** (`m68k_interp_run_handler`,
  `runner/m68k_interp.c`, used when the whole game is interpreted). It halted
  as soon as a handler called code in work RAM (Darius II's `JSR $80(A5)`,
  Alien Storm's `JSR $C900.W`), and it ended a handler at a JSR/RTS depth of 0,
  which a handler that switches stacks breaks. Delivery has pushed a real
  exception frame since the RTE change, so the run now executes the handler's
  RTE like generated code does and ends at the first RTE not paired with a
  TRAP taken inside it. Its runaway guard counts per game frame.
- **Darius II (Japan), DJ Boy (Japan) and DJ Boy (USA): black screen.** The
  main program is `BRA *`, and the whole game runs in the interrupt handlers.
  Darius II's V-int is a task scheduler: it saves A7, loads a task's stack and
  RTSes into the task, and the task switches back the same way. DJ Boy's
  handlers resume tasks by rewriting the exception frame. Recompiled code
  keeps its own native call stack and cannot follow either. Both run correctly
  on the interpreter, so `GameSpec` has a new field, `force_interp`
  (`runner/game_spec.h`). It does what `GENESIS_FORCE_INTERP=1` does, and the
  variable still overrides it (`=0` turns it off). The three ports'
  `game/game_spec.c` set it. `dragdrop/genesis_dragdrop.py` does not write
  this field: add it by hand when regenerating these ports.
- **Battletoads & Double Dragon (USA): no sound.** The game keeps the 68K's
  V-int off (VDP reg 1 = `$44`), and its Z80 driver idles in `JR $` and does
  all its work from `RST $38`. The engine asserted the Z80's vblank interrupt
  only together with the 68K's V-int, so the driver never ran. The VDP now
  reports a separate `GVDP_IRQ_Z80` at every vblank (`runner/video/genesis_vdp.c`
  and `.h`), and `runner/video/genesis_machine.c` and `runner/cd/machine.c`
  assert the Z80 interrupt from it. Music starts at the title logo; the
  Tradewest/Rare intro before it is silent, because the game sends no sound
  command until then.
- **Altered Beast (USA, Europe): missing background.** No new change was
  needed. A build with the current engine draws the graveyard and temple
  background where the old exe showed a flat blue screen.
- **Debug aid:** with `GENESIS_VDP_DEBUG=1`, each input-script screenshot also
  prints the VDP registers, the non-zero CRAM and VRAM counts, the CRAM
  writes and VDP commands so far, the 68K PC/SP/SR, the number of interrupts
  delivered, and sound counters: the Z80 PC, 68K writes to Z80 RAM, PSG
  values, and YM2612 writes from the 68K and the Z80 (`runner/main.c`,
  `runner/glue.c`, `runner/video/genesis_vdp.c`,
  `runner/video/genesis_bus.c`).
- Checked: with the same input script, all seven ports reach gameplay and
  produce audio. Aero Blasters, Alex Kidd in the Enchanted Castle, Columns III
  and Ristar produce screenshots identical to their previous builds at 12
  points.

## Fixed: a gamepad refused at startup stayed dead all session (5 Dec 2026)

- Symptom in `.local\ports\_CONTROLS_NOT_WORKING\Columns-III-USA`: every
  `b\Release\console.log` begins with
  `[gamepad] SDL_GameControllerOpen(0): Couldn't setup USB mode` and has no
  `[gamepad] P1: ...` line, so the Switch Pro Controller never became an input
  source and only the keyboard worked.
- Cause: SDL 2.28.5's HIDAPI Switch driver has to write the HID feature report
  that switches the pad from Bluetooth to USB protocol before
  `SDL_GameControllerOpen()` can return a controller. That write fails when the
  pad has just woken up, and `runner/gamepad.c` gave up on the device for the
  whole session - no retry, no generic-joystick fallback. The same pad opens
  normally in a later run on the same machine, so the failure is transient.
- `runner/gamepad.c`: `open_pad_index()` now records the joystick index when
  `SDL_GameControllerOpen()` fails and prints one hint line ("keyboard input
  (arrows, Z/X/C, Return) still works. Retrying shortly."). New
  `gamepad_retry_open()` (declared in `runner/gamepad.h`) re-tries those
  indexes from the main loop, rate-limited to one pass per 500 ms and capped at
  12 passes; it drops an index when the device is unplugged or when its GUID
  already belongs to an assigned pad, so a reshuffled device list is safe.
  `s_pad_guid[]` is stored on open for that check. `gamepad_init_players()` and
  `gamepad_shutdown()` clear the retry state.
- `runner/main.c`: `gamepad_retry_open()` is called once per main-loop
  iteration, right after the SDL event drain, so a pad that wakes up mid-game
  becomes usable without restarting the port.
- Checked: the three hunks appended to `dragdrop\engine-changes.patch` apply
  cleanly; the runner rebuilds (MSBuild, Release) and the headless per-button
  test still shows every button at the joypad mirror byte `$E0E00C` (up 01,
  down 02, left 04, right 08, B 10, C 20, A 40, START 80) with
  `[gamepad] P1: Nintendo Switch Pro Controller`. The retry path itself cannot
  be exercised here because the pad opens on the first try in this harness.
- `.local\` is git-ignored, so the regenerated Columns III executable is not
  published; the engine fix is the deliverable.

## Corrected: Strider audio - the Z80 runs at master/15 (228/line); reverted the wrong 488 "fix" (8 Dec 2026)

- An earlier local change (git `a545ee7`) set `Z80_PER_LINE = 488`
  (= 3420/7), claiming the Mega Drive Z80 is clocked from the same master/7 as
  the 68000 (7.67 MHz) and so owes the same per-line budget as
  `M68K_PER_LINE`. That premise is false and the change made Strider's audio
  worse, not better.
- Hardware fact: the Z80 on Mega Drive runs at 3.58 MHz = master/15, not the
  68K's 7.6 MHz. The correct budget is `3420/15 = 228` master cycles per Z80
  cycle, i.e. `Z80_PER_LINE = 228` - the value the port shipped with. The
  engine's own timing confirms it: 228 cyc/line x 15,734 lines/s = 3.58 MHz,
  while 488 would be 7.68 MHz (the 68K rate). The earlier note's "measured
  56,226 Z80 cycles/frame vs 127,856 on hardware" used the wrong hardware
  budget (127,856 = 488 x 262); the true budget at the real rate is
  228 x 262 = 59,736, and 56,226 is ~94% of it, so the Z80 was never behind.
- What 488 did: it ran every Z80-driven sound driver at 2.14x real speed
  (488/228), so real-time YM2612+PSG write streams played ~2x too fast -
  music and SFX sped up and went high-pitched, which is the "garbled" sound.
  Proven from captures of the two rates: the 488 build's spectral peaks sit
  exactly 2.14x above the 228 build's (e.g. 1471 Hz vs 686 Hz) and its music
  tempo period shrank from 0.250 s to 0.150 s.
- Fix: reverted `Z80_PER_LINE` 488 -> 228 in `runner/video/genesis_machine.c`
  (one hunk). 228 is the correct master/15 rate.
- Verification (228, scripted gameplay via `refine.input`, START ~frame 600,
  music from ~frame 787; the title is silent by design so title-only captures
  show nothing):
  - Pre-bridge (`--wav`, internal mix ~223.7 kHz): `tools/wav_boop_scan.py`
    reports CLEAN - no clicks or isolated bursts; spectrum tonal, no clipping.
  - Determinism: two independent 228 runs are byte-identical over their
    overlap (corr 1.0000 at lag 0), so the audio path is stable.
  - Post-bridge (`GENESIS_AUDIO_POSTDUMP`, the 48 kHz stream the device
    actually receives): also CLEAN.
  - Bridge health: `[audio bridge]` stats show fill ~102 ms with 0 conceals,
    0 underruns, 0 overflows.
- So the "too fast" + garbled audio reported against the 488 build is
  resolved, and at the correct 228 rate the captures are clean. If garbling is
  still heard at 228 it is not reproduced by artifact-scan or spectral
  analysis and would need a timestamp or recording to chase further.
- Dead end worth remembering (unchanged): title-screen runs show the Z80
  spinning at $004E with zero mailbox writes - that is correct game behaviour
  (no sound commands are issued before START), not a handshake bug. Diagnose
  driver games with an input script that reaches gameplay, not headless title
  runs.

## Fixed: Strider's music lost its pitch every frame; reverted the YM part-II "fix" (10 Dec 2026)

- Reverted an uncommitted change to `runner/video/genesis_bus.c` that
  dropped 68K writes to `$A04002`/`$A04003`. Those are the YM2612's part-II
  address/data ports (FM channels 4-6), not a mirror. Strider's write
  routine at `$0B0BE6` sends a channel there when bit 2 of its channel byte
  is set. ymfm's YM2612 has a $200-entry register file, so the writes never
  overflowed. With the change, channels 4-6 (bass and the echo voice) were
  silent.
- Root cause of the garbled music: the driver's per-channel update at
  `$0B0196` calls `$0B0314` (note timer), `$0B032E` (vibrato) and
  `$0B0396` (frequency write). `$0B032E` pops its own return address
  (`MOVE.L (SP)+,D0`), so its RTS returns past the caller and skips the
  frequency write. Only the vibrato path takes the slot back
  (`MOVE.L -(SP),D0` at `$0B0386`) and returns normally with D4 set.
  `$0B0314` likewise calls the key-off routine and then pops its slot.
  The generated RTS honours a popped slot only when
  `m68k_return_capture_has_capturing_exit` proves the routine. That proof
  gave up at the `-(SP)` read and at the call, so the skip was dropped. Every
  frame, all six channels got frequency `$0003` (about 0 Hz) one frame after
  each key-on.
- Fix in `external/m68k-recomp-core/profiles/genesis/return_capture.c`:
  the counted-unwind proof (plain exits allowed) now follows `MOVE -(SP)`
  reads that restore bytes the same path popped, and calls, which the call
  wrapper balances. Code generation already tracks both in `_sp_popped`.
  The single-slot proof used for call-site tail transfer is unchanged, so
  The Revenge of Shinobi's `$078C4A` case above still refuses "callee
  captures return". Six cases added to `tests/genesis/return_capture_test.c`
  (70 checks, 0 failures).
- Check: Strider regenerated and rebuilt; scripted run to frame 1861, 0
  dispatch misses. In the applied YM stream after frame 1100, frequency-low
  writes fell from 3,760 (2,932 of them `$03`) to 300 (none `$03`). Notes
  keep their pitch until key-off, and the spectrogram shows sustained pitched
  notes instead of short broadband blips. Not yet confirmed by listening.
- The same routine is in Shadow Dancer (`$062E50`) and The Revenge of
  Shinobi (`$078BFE`). Those ports have not been rebuilt.

## Fixed: Panorama Cotton's stage 1 sky streaked; H-int expiries with IE1 off were dropped (10 Dec 2026)

- Symptom: in stage 1 gameplay, vertical streaks over the left part of the
  sky, red tile fragments near the horizon, and no bottom status bar
  (EXP / COTTON / SPEED / MAGIC).
- Not the renderer and not the CPU: the all-interpreter LLE build produced
  the same per-line VSRAM writes and the same picture. A separate Python
  renderer fed the same VRAM dump and VSRAM log also reproduced it.
- Cause: the game drives the playfield with a chain of H-int handlers through
  its RAM trampoline at `$FF880C`. The V-int (`$5520`) loads A6 with a
  per-line scroll table and skips to entry 24. The first H-int (`$5690`) only
  advances the chain. The second (`$569C`) writes reg 10 = 0, and from then on
  `$56B0` writes one table entry to VSRAM per line, so entry N lands on line N.
  At the end of the playfield the handler writes `$8004` (IE1 off) with reg
  10 still 0, so the counter keeps expiring on every remaining active line.
  On hardware that request stays pending. When the V-int writes `$8014`, the
  first H-int is taken during vblank, the second at line 11, and the per-line
  writes start at line 24. The runner raised the H-int only if IE1 was on at
  the moment of expiry. That dropped the pending request, so the chain started
  one H-int late (lines 11, 23, 35), and the table was applied 11 lines low.
  Plane B's "stretch" default then showed a cloud row instead of its blank
  row 8. The object bands sampled pattern data at plane B rows 29+ (the red
  fragments), and the chain never reached the bottom status bar.
- Fix: `gvdp_begin_scanline` (`runner/video/genesis_vdp.c`) now reports an
  expiry with IE1 off as `GVDP_IRQ_HBLANK_PENDING`. `machine_run_frame_ex`
  (`runner/video/genesis_machine.c`) passes it to `glue_own_interrupt(4)`,
  which already latches a request while IE1 is off and delivers it through
  `glue_own_hint_service_latched` once IE1 and the SR mask allow. This matches
  Genesis Plus GX's `hint_pending`. The Sega CD machine (`runner/cd/machine.c`)
  ignores the new bit, so its behaviour is unchanged. `sizeof(GVDP)` is
  unchanged.
- Check: Panorama Cotton rebuilt; scripted run to frame 1801, 0 dispatch
  misses. Captures from frame 920 on show a clean sky, the horizon, enemies
  and the bottom status bar, in both the native and the LLE builds. Not yet
  confirmed in play by the user, and other H-int games have not been re-run.

## Fixed: a long pause froze Panorama Cotton for good; interpreter guard now counts since the last frame (10 Dec 2026)

- Symptom: a long pause in gameplay (it tripped within 8,000 frames, about
  two minutes) left the game
  frozen on "PAUSE" after unpausing.
- Cause: the main loop calls its state routine `$004F5E` through the RAM
  trampoline at `$FF8800`. The routine has no generated function, so it runs
  on the interpreter floor, and the pause loop (`$000918`-`$000926`) spins
  inside that run. The floor run yields frames through `glue_check_vblank` as
  generated code does, so the game kept running, but `M68KI_INSN_GUARD`
  (50,000,000) counted every instruction since the start of the run. After
  that many instructions the run stopped with `M68KI_HALT_GUARD`, and
  `$004F5E` was declined and blacklisted. Every later call was a no-op.
- Fix in `runner/m68k_interp.c`: the guard counts instructions since the last
  presented frame (`g_frame_count`, advanced by the scheduler). Every run
  entry resets it. A loop that stops the frames still trips after 50,000,000
  instructions. `g_m68ki_insn_count` still counts the whole run for the
  floor statistics.
- Check: Panorama Cotton rebuilt; a script paused for 8,000 frames, then
  unpaused. The unfixed build declined `$004F5E` (status 2 at `$000926`) and
  stayed on "PAUSE". The fixed build declined nothing and resumed play (score
  600 to 1,200 over the next 300 frames), with 0 dispatch misses.

## Fixed: a black bar across Sol-Deace's attract-mode planet; 68K data-port writes now wait for the VDP write FIFO (10 Dec 2026)

- Symptom: in Sol-Deace's attract story, a black bar crossed the planet
  (plane B tile row 9, columns 5-31 left empty).
- Cause: the runner charged no time for 68K writes to the VDP data port. On
  hardware they queue in a four-entry FIFO that drains only at the VDP's
  external access slots: 16 (H32) or 18 (H40) per active line, two per VRAM
  word. A CPU loop that writes faster waits on the FIFO, so a VRAM upload in
  active display runs at about 8 words per line in H32. Sol-Deace uploads
  6,144 pattern words (guarded from its H-int by `$9F66`), then fills the
  planet map without that guard. At CPU speed the upload ended early, so the
  fill ran across line 112. There the H-int (`$000A36`) writes a VDP register
  through the control port, which resets the address/code latch, and the
  rest of row 9 was lost.
- Fix in `runner/video/genesis_vdp.c` (`gvdp_cpu_data_write_timing`), called
  from the data-port branch of `gbus_write16` (`runner/video/genesis_bus.c`):
  a backlog of queued work in 68K cycles, drained by elapsed cycles. Past
  four entries the write waits, and the wait is charged through the same
  path as 68K-to-VDP DMA (`gvdp_consume_68k_stall`). In blanking (166/205
  slots per line) the FIFO never fills. The state lives outside `GVDP`
  (the save-state layout is unchanged), resets with the VDP, and travels in
  the rollback tail (`runner/video/genesis_machine.c`).
- Check: Sol-Deace rebuilt; attract frames 0-7700, 0 dispatch misses. The
  planet is whole from the story through the title and demo. Thunder Force
  III and IV attract loops (to frame 5400) look normal, with 0 misses.
  Panorama Cotton was not re-run: its port folder is no longer under
  `.local/ports`. Not yet confirmed by the user.

## Fixed: Landstalker hung on a black screen after saving and declining to continue; the interpreter now honours main-program stack resets (10 Dec 2026)

- Symptom: after saving at a church and answering "No" to "Are you going to
  continue your adventure?", the screen went black and the title never came
  back.
- Cause: quitting to the title is a soft reset. The priest's script handler
  `$024FE0` (reached through the jump table at `$02540E`, no generated
  function) jumps to `$0004BE`, which does `LEA $0.W,SP` and re-runs the boot
  sequence. Generated code reports such a reload through
  `genesis_sp_reload_from`, which restarts the game fiber at the next
  instruction. The handler runs on the interpreter floor, and the
  interpreter's `LEA`/`MOVEA` did not make that call. The framed run then
  ended on a return that did not match its caller (`$000B62`, A7 `$FFFFF2`),
  so the floor rolled it back and blacklisted `$024FE0`. The game was left
  half-way through the script, then dispatched to `$010000` (not code).
- Fix in `runner/m68k_interp.c`: `LEA` and `MOVEA` to A7 from a source
  other than A7 call `genesis_sp_reload_from`, as generated code does
  (`code_generator.c`, `ea_uses_a7`). It decides as before: only a main
  program reload to a new value at or above the stack base restarts the
  fiber, never in an interrupt handler. `runner/glue.c` clears `s_in_floor`
  and `g_m68ki_rte_exit` on that restart, since the interpreter run is
  abandoned with the old stack. `tests/segacd/floor_divide_test.c` gets a
  stub for the new call.
- Check: the user's recorded session (`logs/GENERIC-feedback.replay`)
  replayed on the fixed build, with the build-match and checkpoint checks
  disabled in a temporary edit (reverted). At frame 10842 the runner logs
  the stack reset and restarts at `$0004C2`; the SEGA and Climax logos and the
  title screen follow. 0 dispatch misses. Phantasy Star II and III, Sword of
  Vermilion and Thunder Force III and IV boot and play their attract loops
  to frame 4200 with 0 misses and no stack-reset restarts. Not yet confirmed
  in play by the user.

## Fixed: stale tiles in the sky over Gunstar Heroes' red ninja; V-ints now nest inside long V-int handlers (10 Dec 2026)

- Symptom: in the attract intro, when the view scrolls up to the red ninja on
  the rooftop, the sky showed blocks of old building tiles for about 20
  frames before they cleared.
- Cause: Gunstar Heroes runs its game logic from the V-int handler (`$000BB2`):
  with its busy flag `$F704` set it clears it, lowers the mask with
  `MOVE #$2300,SR` and runs the logic. The main program is only a loop at
  `$000434` that runs the background art loader (`$002506`). Loading a scene
  inside the logic unpacks art for millions of cycles (22.4M at frame 524,
  21.6M at frame 1181). On a 68000 the V-ints that come due meanwhile are taken
  inside the handler and, finding `$F704` clear, only update the display and
  sound. The runner ran the handler atomically: no V-int was taken during it,
  the logic resumed on the next wall frame, and the main program stayed
  blocked about 170 frames by the raster debt. The intro script ran that far
  ahead of the background loader, which only started unpacking the sky art
  (16 tiles per batch from `$FFB600`) at frame 1487, after the sky had
  scrolled into view.
- Fix in `runner/glue.c`: during an atomic V-int service, once the handler's
  elapsed cycles reach the next V-int point and its mask is below 6,
  `glue_check_vblank` delivers a nested V-int there
  (`own_deliver_nested_vint`: frame area below A7 saved and restored, the
  generated RTE raises only a local flag, registers kept as after a normal
  RTE). Each nested V-int adds one to `s_nested_vint_credit`, and the
  scheduler skips that many later wall-frame V-ints, since their time was
  spent inside the handler. The credit clears when the debt is paid, on a
  fiber restart, and travels in the rollback scheduler state. Not done from
  an interpreter run or in the LLE profile. Handlers that keep the mask at 6
  behave as before.
- Check: Gunstar Heroes rebuilt; attract intro to frame 2700, 0 dispatch
  misses. The intro now holds on black during its loads, and the sky is
  clean through the scroll to the ninja. The intro music plays without gaps
  from the end of the logos.

## Fixed: Thunder Force III ignored START on the title; interrupt deliveries now write a real exception frame (10 Dec 2026)

- Symptom: START on the title screen did nothing and the game fell into demo
  mode, so it could not be started.
- Cause: TF3's V-int routine ($060240, via the RAM JMP at $FFF1DC) polls the
  pad while $FF8E54 is set; on START it clears it and writes the address from
  $FF8E58 ($060FA2) over its own return PC at $3E(SP). The runner's plain
  (non-precise) V-int and H-int delivery set A7 to the stack without writing
  an exception frame, so the RTE popped stack data and `irq_redirected` had
  to ignore any same-stack PC change. The title loop resumed.
- Fix in `runner/glue.c`: both atomic deliveries write the frame (SR and the
  interrupted PC) 6 bytes below the delivery stack, inside the area already
  saved and restored. An RTE back through that frame to a different PC is
  now a redirect (game fiber restarted there with the handler's registers).
  The precise and interleaved paths keep the old rule.
- Check: TF3 rebuilt; scripted START reaches Stage Select, the mission
  screen and gameplay, one `[IRQ]` redirect to $060FA2, 0 dispatch misses.
  Thunder Force IV booted to frame 2700: 0 misses, no redirects.

## Fixed: Aero Blasters (Japan) aborted at boot: TRAP handlers return with RTS on any stack shape (10 Dec 2026)

- Symptom: Aero Blasters (Japan) aborted at boot: `[TRAP] handler $07EDDE
  for vector 33 returned without RTE - abort`. The 5 Dec fix covered the
  TRAP #2 shape ($07EE0C), but the game's task scheduler yields with TRAP #1,
  which leaves the stack differently.
- Cause: the cooperative task scheduler's TRAP #1 handler ($07EDDE) stashes
  the return PC in the current task frame (read via $FFF408), consumes the
  caller's argument long, walks the tasks on the scheduler stack ($FFF000)
  and ends with RTS at A7 = frame_sp+10. `m68k_trap_exception` accepted a
  handler without RTE only when A7 was back at the return slot (frame_sp+2);
  any other shape aborted. The interpreter floor does no shape check - its
  TRAP pushes [pc][SR] and its RTS pops [A7], as a 68000 does - so the same
  code survived interpreted (the refine run reached frame 1201) and aborted
  natively.
- Fix in `runner/glue.c` (`m68k_trap_exception`): a handler that returns
  without RTE now emulates the 68000 for any stack shape: pop the long at A7
  (24-bit), advance A7 past it, resume natively when it is the TRAP's return
  address and otherwise continue at it (`trap_continue_at`). This subsumes
  the 5 Dec TRAP #2 case and changes only paths that aborted before, so the
  native and interpreted paths agree.
- Check: Aero Blasters (Japan) rebuilt; boot passes the old abort point and
  keeps running (free run 863 log lines vs 210 before, no TRAP messages),
  and the refine input script completes with `[input_script] EXIT 0 at
  frame 1201` as the pre-fix interpreted run did, now 87% native. One
  dispatch miss ($000000, frame 16) was taken by the floor in every run of
  this build; the game continued and completed.

## Fixed: Aero Blasters (Japan) task scheduler ran the V-int tail twice; TRAP handlers that return through an outer RTS (10 Dec 2026)

- Symptom: the old build logged a dispatch miss to $000000 at frame 16
  (return slot $000462), and more than two thirds of the 68000 code ran
  in the interpreter.
- Cause: the V-int ($0003F8) runs a cooperative task scheduler
  (`JSR $07ED9A`). It resumes a task by pushing the PC that task's
  TRAP #1 yield saved and doing RTS. The TRAP #1 handler ($07EDDE) pops
  SR, PC and an argument, finishes the scheduler loop and leaves through
  the scheduler's RTS to $000462. Natively this went wrong three ways:
  `genesis_rts_to_pushed_code` refused a pushed PC that follows a TRAP (it
  took it for a return address), so the task went to the interpreter from
  inside the TRAP's native call; the handler's RTS past its own frame set
  a skipped-return count through `g_rte_pending`, which during a TRAP
  points at the TRAP's own RTE flag, so it was taken for an RTE at a stale
  PC; and the RTS to $000462 was handed to the interpreter while the
  native callers were still live, so the V-int's MOVEM/RTE tail ran twice.
- Fix in `runner/glue.c`, `runner/m68k_interp.c` and
  `runner/include/genesis_runtime.h`:
  - an RTS to a pushed address that follows a TRAP jumps there
    (`pc_follows_trap`);
  - a real RTE records the flag it raised (`genesis_rte_raised`, also
    called from the interpreter's RTE), and `m68k_trap_exception` ignores
    a raised flag that no RTE set;
  - a TRAP handler's RTS to a different real return address (after a
    JSR/BSR) leaves the slot and unwinds to the native caller that owns
    it. Returns past inline data (Landstalker's TRAP #0) keep the
    interpreter path.
- Check: Aero Blasters rebuilt. 0 dispatch misses in attract mode to
  frame 7200 and in a hands-off game to frame 5300 (game over, title, new
  game); about 72-79% native (was 68%). Returning to the SEGA screen
  after the attract demo is the game's own loop: the demo task (mode 3,
  $001DB0) runs $700 frames and branches back to task 0 at $001B1A. Not
  regression-checked on other ports (they were not in the ports folder).

## Fixed: Aero Blasters (Japan) pilots' portrait missing before the stage; long masked V-int handlers now span frames (10 Dec 2026)

Symptom: between the Start press (and the title in attract mode) and the
stage, the original shows a black screen, then the five pilots' portrait with
"AERO BLASTERS" for about six seconds, then black, then the stage (checked
in ares). The port went straight from the title to the stage.

Cause: Aero Blasters runs its task scheduler inside the V-int handler. The
stage loader ($0035C2, called from task 0) sets the mask to 7, draws the
portrait, turns the display on ($003AA2) and decompresses the stage for
several seconds behind it. The runner delivered the V-int atomically: the
VDP stood still for the whole handler and the handler's time became raster
debt. Debt only holds back the main program, so the V-ints that followed ran
the scheduler (and the demo) over the loader's time, and the portrait was
never in a rendered frame.

Fix (runner/glue.c): the V-int service (own_deliver_vint) runs on its own
fiber. When the handler's elapsed cycles reach the next V-int line while its
mask is 6 or above, svc_slice_check returns to the scanline scheduler, which
runs one frame of raster (rendering and Z80, no main program, scheduler
V-ints dropped as a masked 68000 would latch them) and resumes the handler
from glue_run_game_chunk. The cycle counter's moves while the handler waits
are excluded from its elapsed time, the audio stamp base is taken again at
resume, and the frames already run are not charged again as debt. Handlers
that end within a frame or lower their mask run as before. A handler left
waiting is dropped on game restart; rollback snapshots are refused while one
waits.

Checked: Aero Blasters attract (title, black, portrait, black, demo) and
Start (black, portrait, black, stage) match ares; 0 dispatch misses.
Thunder Force III (Start into stage 1) and Alex Kidd in the Enchanted Castle
(boot to Rookietown) captures look normal with 0 misses. Other ports not
regression-checked.

## Added: rapid fire per button in the ESC menu (10 Dec 2026)

- ESC menu, Controls: six rows under Z, RAPID FIRE A / B / C / X / Y / Z,
  ON/OFF for the player selected at the top of the section
  (`runner/pause_menu.c`, ids `PM_RAPID_FIRST..PM_RAPID_LAST` in
  `pause_menu.h`, host get/set in `runner/main.c`).
- Saved per player in settings.ini as `rapid.<Button> = 1` under
  `[input.pN]`. Rates are in a new `[rapid_fire]` section, one line per
  button (`A = 10` ... `Z = 10`), presses per second, 1..30, default 10
  (`runner/app_config.c`, `InputMap.rapid_rate` in `runner/input_map.h`).
- Applied in `input_current_mask()` (`runner/input_map.c`), so keyboard and
  controller both get it, and netplay publishes the already repeated pad.
  `input_rapid_fire_tick()` advances a guest-frame clock once per emulated
  frame (both frame paths in `main.c`). A held button reads pressed from the
  frame it went down for the first half of each period, released for the
  rest. Input scripts and TCP input are not affected.

Checked in The Revenge of Shinobi: holding B (keyboard X) for 2 seconds
threw 7 shurikens at 10/s and 4 at 2/s; the rows show and toggle, and the
switches and rates are written to settings.ini when the menu closes. Other
ports not checked.

## Added: load-state hold time in settings.ini (10 Dec 2026)

- `[controller.states] load_hold = <seconds>` (decimal, 0..10, default
  1.5) sets how long a load-state key or button must be held before the
  "Loading State..." bar fills and the state loads. 0 loads at once.
- `runner/load_hold.c/.h`: `genesis_load_hold_set_duration_ms()` replaces
  the fixed `GENESIS_LOAD_HOLD_MS` in the timer and the bar (the constant
  stays as the default, so the existing tests are unchanged).
  `runner/main.c` sets it from `g_app_config.load_hold` every frame;
  `runner/app_config.c/.h` read, clamp and write the value. README updated.

Checked: `tests/runtime/load_hold_test.c` passes; a scratch check of 3 s
and 0 s holds passes; a scratch Arrow Flash run read `load_hold = 3.0` and
wrote `3.00` back when the Esc menu closed. The hold itself was not tried
in a game.

## Added: frame pacing modes and the performance overlay (11 Dec 2026)

Ported from capcomcps1recomp's runner. That work had four parts. Three of them
already existed here, so they were not ported:

- the high-resolution waitable timer (`runner/host_wait.c`)
- the dynamic-rate-control audio bridge (recomp-audio-core, ±0.5%)
- the hitch history (`runner/host_timing.h`)

The new parts:

- **GRAPHICS > FRAME PACING:** VRR / VSYNC / TIMER (`PM_FRAME_PACING`), saved
  as settings.ini `[video] pacing_mode = vrr|vsync|timer`, default `vrr`.
  - VRR is the runner's previous behaviour: the frame pacer with vsync on.
  - TIMER turns vsync off (`SDL_RenderSetVSync`, applied live).
  - VSYNC locks to the display. `pacing_update()` in `runner/main.c` picks
    n = round(refresh / guest rate), 1..4, when within 2%. The frame pacer is
    reset each frame, and the frame is presented n times, so the game follows
    the display clock. `presentation_rate` interpolation is off while locked.
    `pacing_check()` drops the lock if 120 locked frames come in under 80% of
    the expected time (vsync not blocking).
  - The display refresh is re-read every 120 frames. Turbo and uncapped runs
    never lock. Log lines are tagged `[frame pacing]`.
- **Performance overlay:** `runner/perf_overlay.c/.h`, new, a C port of the
  CPS-1 card, drawn with `overlay_draw`'s bitmap font.
  - Shows FPS, frame time, 1%/0.1% lows and hitches per minute (from a
    3600-frame, 0.1 ms-bin histogram), speed, sound buffered (DRC fill), dry
    count (conceal events + underruns) and the pacing mode, plus a 300-frame
    graph and a log-scale histogram.
  - F10 or GRAPHICS > PERFORMANCE OVERLAY / OVERLAY POSITION
    (`PM_PERF_OVERLAY`, `PM_PERF_POSITION`; `[video] perf_overlay`,
    `perf_overlay_position`).
  - Drawn in output pixels: the logical size is lifted around the copy.
  - Hitches over 1.5 frame periods are logged as `[perf] hitch:` with the
    frame's stages, taken from the existing `phase_us[]` plus the timer wait,
    at most 10 lines a second. A summary line is written at exit.
  - Menus, browsers and pauses reset the interval, so they are not counted.
- Added to both source lists in `cmake/GenesisRecompRunner.cmake`.
- The new menu ids are appended before `PM_ID_COUNT`.

Checked on a scratch 128 KB homebrew cartridge (VDP on, V-int, idle loop)
built through `dragdrop/genesis_dragdrop.py --no-refine`, on a 120 Hz
display:

- Every mode starts with the expected log line. VSYNC locked at 2 refreshes
  per frame.
- 1800 frames took 30.4-30.5 s in both VSYNC and VRR, start-up included.
- The only hitches came in the first 10 frames (window and D3D11 start-up),
  plus one 31.8 ms hitch at frame 1773 in VRR.
- A screenshot shows the card in the top-right corner.
- `tools/audit_runner_purity.py` reports no new hits.

Not checked:

- a real game
- switching modes live from the menu
- G-Sync engaging
- the vsync-not-blocking fallback

## Fixed: Gunstar Heroes stopped by the watchdog, Z80 held at the IRQ cap (11 Dec 2026)

- **Symptom.** About 25 s into play (frame 1480), Gunstar Heroes stopped with
  `instruction watchdog: 20000000 native insns without yielding`. Before that,
  `[Z80-SYNC] no-progress poll bound fired; answering $00` repeated with
  `service=1`, `z80pc=$00E4`, `busreq=1`.
- **The loop.** The game's game logic runs inside its V-int handler for many
  frames with the mask lowered (nested V-ints are delivered, see
  `s_nested_vint_credit`). There it waits on the Z80 sound driver at
  `$06639E`:
  1. request the bus;
  2. test bit 7 of Z80 RAM `$1FFD`;
  3. if set, release the bus, do 5 NOPs, and retry.
- **Cause.** `machine_z80_sync_to` runs the Z80 for the handler's elapsed
  time, but caps it at the next Z80 vblank-IRQ point the scheduler has not
  reached. Once the handler passed that point, the running Z80 stopped there.
  It never cleared the flag, and each wait spent 4096 reads before the
  no-progress bound answered `$00`. The game calls the wait for every YM
  write, so the 20M-instruction watchdog fired.
- **Fix** (`runner/video/genesis_machine.c`). When a running Z80 reaches the
  cap inside a handler:
  - the vblank IRQ is asserted there, as the VDP does on hardware, and the
    cap moves a frame on (at most 64 frames per call). The cap starts at the
    scheduler's next IRQ point plus one frame per IRQ already asserted early
    (`s_z80_irq_early`).
    The first version started from the scheduler's point alone. After a
    handler ran 8 frames, each sync re-asserted IRQs the Z80 had already had,
    then stopped without running it, and the same stall came back at frame
    1603 of a longer session;
  - `s_z80_irq_early` counts those, and `machine_run_frame_ex` skips that
    many of its own assertions later.
  A halted Z80 (bus held or reset, e.g. Sonic 1's SEGA PCM) keeps the old
  clamp, and a Z80 that is not at the cap runs exactly as before.
- **State.** The count is guest state: it is saved and restored with glue's
  scheduler state (`GlueRbSched.z80_irq_early`) and cleared on reset. Save
  states and replays from earlier builds do not match this one.
- **Log.** The first four early assertions are logged as `[Z80-SYNC] vblank
  IRQ asserted inside a long handler`.

Checked by replaying the session that crashed (its feedback replay, with
checkpoint mismatches allowed in a scratch build only):

- No watchdog and no no-progress answers through the end of the recording
  (frame 1481).
- Work RAM and game state hashes match the original recording on all 1480
  frames. Only the machine/audio hash differs, from frame 110: the Z80 now
  takes vblank IRQs inside long handlers.
- The same replay on a build without the fix stops at frame 1480 as before.
- The longer session that hit the first version's stall at frame 1603
  replays to its end (frame 1604) with the corrected cap: no watchdog, no
  no-progress answers, game state hash equal throughout.

Other ports, each built with the corrected fix and run through the
drag-and-drop scripted boot (1200 frames):

- Thunder Force II, Thunder Force III and Gaiares never reach the new path,
  so their behaviour is unchanged.
- Sonic 1, Rocket Knight Adventures and Aero Blasters do reach it. All three
  finish the boot with no crash, no watchdog and no no-progress answers.

Not checked by ear, and no game past these routes.

## Fixed: Gunstar Heroes intro slowed after the Z80 fix; long V-int handlers ran ahead of the raster (11 Dec 2026)

- **Symptom.** With the Z80 fix above, the intro no longer stopped at frame
  1480 but slowed down there, picture and music.
- **Cause** (`runner/glue.c`). A V-int handler that runs past a frame is
  sliced: at each frame it reaches, it hands the frame to the raster
  (rendering, Z80, sound) and waits (`svc_slice_check`). That happened only
  with the mask at 6 or above. Gunstar runs its scenes in the V-int handler
  at mask 3, where the nested-V-int path took every frame instead.
  - The handler ran up to 18 frames ahead of the raster, and the Z80, synced
    to it for every bus poll, went with it. Then both waited while the raster
    caught up, so the game and its music stopped and started.
  - Before the Z80 fix, the Z80 was held at the frame instead, which is the
    stall that stopped the game.
- **Fix.**
  - Long V-int handlers are sliced at any mask. The nested-V-int path slices
    first when it can.
  - The V-int of a sliced frame stays pending (`s_svc_vint_latched`). It is
    taken nested as soon as the mask is below 6, or after RTE if the handler
    never lowers it, as on hardware. Previously a frame sliced at mask 6 or
    above lost its V-int: 42 of 178 frames in the intro's first scene.
  - A pending V-int taken this way earns no scheduler credit
    (`s_nested_vint_credit`), since the raster already ran that frame and
    dropped its own V-int.
  - The pending flag lives only inside one sliced handler, which a snapshot
    never splits, so no save state change was needed.
- **Result** (3600-frame intro, turbo):
  - the Z80 stays within a frame of the raster, except in one stretch run by
    the interpreter fallback (no slicing there) during the Treasure logo;
  - the gap after the Treasure logo is about 90 frames shorter (the loader
    is no longer held up by handler debt), and the scenes keep their length;
  - no crash, no no-progress answers.
- **Not checked by ear.** The sound around frame 1480 still needs listening.

## Fixed: Thunder Force IV hung at the first boss, stack scan wrapped at the top of memory (11 Dec 2026)

- **Symptom.** At the first boss the game froze with one core at 100%, and
  there was no crash report. In fullscreen it looked like the system had
  locked up.
- **Cause** (`runner/glue.c`, `count_return_slots`). When a routine returns
  past its own frame, the engine scans the popped stack range for return
  addresses. Its loop test was `a + 4u <= hi`.
  - Thunder Force IV's decompressor at `$000F66` returns that way with A7 at
    `$FFFFFFFC` (A7 holds 32 bits).
  - After a return slot at `$FFFFFFF8` the scan stepped to `$FFFFFFFC`,
    `a + 4` wrapped to 0, and it went on through the whole address space
    without yielding.
- **Found** by replaying the session's feedback replay and attaching gdb
  during the spin. The instruction counter had stopped, the main thread was
  inside `genesis_skipped_return_slots`, and A7 was `$FFFFFFFC`.
- **Fix.** The loop tests `hi - a >= 4u`. A standalone test of both loops
  over that stack range: the old one did not end, the new one stops after
  one slot, and the counts are unchanged everywhere else.
- **Not replayed past the hang.** The session's save states are bound to the
  build that made them, so the replay stops at its first state load
  (frame 3528) on any rebuilt executable.

## Fixed: stutter while a controller is in use (11 Dec 2026)

- **Symptom.** Late frames during play, mostly in `wait` (Thunder Force IV:
  280 hitches in 16161 frames).
- **Cause**, found in a Windows scheduler trace of the PC Engine port, which had
  the same stutter: BetterJoy's priority-14 thread preempts the game (10) while
  the pad is in use. With idle cores parked by the power plan, Windows can
  leave the game queued for up to 15 ms.
- **Fix** (`runner/host_wait.c`, `genesis_host_frame_priority`): the main thread
  runs at priority 15 while frames are paced, and at normal priority for turbo,
  uncapped runs and exit. Nothing in the simulation changes.
- **Evidence.** Thunder Force IV for 60 s, held to two cores beside an imitation
  of the driver and other programs: 26 hitches before, 2 after (both at
  startup). Eight quick saves caused none. Not yet played with the real pad.
- **States** belong to the build that made them, so ones saved before this
  rebuild do not load in it.

## Added: a message for saved and loaded states (12 Dec 2026)

- Saving or loading a state shows a line in the bottom left corner for two
  seconds, also in fullscreen: `Saved slot 1`, `Loaded slot 1`,
  `Could not load slot 1`, `Nothing saved in slot 1`. The log still has the
  reason for a failure.
- `runner/main.c`: `runner_notice` and `draw_notice`, called where the
  performance overlay is drawn, so captures do not contain it.
  `runner_save_state_file` and `runner_load_state_file` report every route
  (keys, controller, ESC menu, state browser).
- `runner/host_state.h`: games with their own state format show their existing
  window-title messages there as well.
- `runner/overlay_draw.c`: `gen_ovl_draw_notice`. The same code is in
  capcomcps1recomp, and the idea is pcenginerecomp's.

## STATE SLOT follows the menu (2026-12-19)

The pause menu's STATE SLOT is kept in settings.ini (`[controller.states] slot = 1-9`) instead of starting at 1 on each
launch; the runtime UI's "states.slot" is the same setting (the two slot variables are one, `g_app_config.state_slot`).
The state browser (F7 / Back+RB) opens on it (`genesis_local_states_select`) and the last slot chosen there becomes the
STATE SLOT (`genesis_local_states_menu_slot`; settings.ini is written when it changes). The pause menu's STATE SLOT,
SAVE STATE, LOAD STATE and SAVE STATES rows were also greyed out on builds without a fixed-size state (`state_size` 0,
execution-image states) while the keys and buttons saved fine, which left the slot stuck at 1: `pm_states_ok` now
decides as the keys do (netplay and the game's `state_unavailable_reason` only).

## Mouse in the state browser and rewind (19 Dec 2026)

Local change (marked in the source): the F7 save state browser and F8 rewind take the mouse, as the sibling recompilers'
copies of this runner do (`runner/local_states.c`/`.h` `genesis_local_states_mouse`, `runner/main.c` `states_mouse`,
`runner/overlay_draw.c`). Hovering a slot selects it (it becomes the STATE SLOT); each slot has LOAD and SAVE buttons, a
click on the picture loads; the wheel steps through slots or rewind moments; BACK or a right click closes; in rewind a
click picks a picture and a click on the picked one restores it. The font draws '|'.

Compiled (`local_states.c`, `main.c`, no new warnings); not tried in a window, as no title builds against this checkout here.

## ESC menu in the save state browser's colours (2026-12-20)

`runner/pause_menu.c` already drew in the browser's bitmap font; its colours are now the F7 save state browser's
(`runner/local_states.c`): navy panel, an orange strip along the top, gold title, section names and chosen row, white
text, the chosen row filled 0x3E5A88 with a gold outline, rules 0x556481. Same look as every sibling runner's ESC menu.
Compiled and checked as an offline render of `pause_menu_render`; no title builds against this checkout here.

## Restored: two snapshot fixes lost when local work moved to upstream (2026-12-20)

An audit of the snapshot's "Local change" notes against the current tree (see `KNOWN_ISSUES.md`) found fixes that
2157bc4 dropped:

- **Alien Storm (World): black screen again.** The JSR guard in `recomp_resolve_ram_trampoline` (`runner/glue.c`)
  is back: a leading JSR in a RAM routine counts as a trampoline only when an RTS follows it. Its V-int calls a DMA
  routine at `$FFC900` that starts `JSR $1F0E`; following that JSR skipped every DMA. See the snapshot's entry above.
- **Interrupts in the interpreter-only build.** Darius II (Japan) and DJ Boy (Japan) run their whole game in
  interrupt handlers that switch tasks, so they need the whole program interpreted. The snapshot's
  `GameSpec.force_interp` is gone; upstream's equivalent is the LLE build (`GENESIS_EXECUTION_PROFILE=lle`). That
  build ran each handler atomically to an RTE at its entry frame, which these handlers never reach, and its driver
  loop never yielded on an idle `BRA *`: the watchdog stopped Darius II at frame 15. In the LLE build
  (`runner/glue.c`, `s_lle_irq_pending`) the scheduler now only marks V-int/H-int pending
  (`glue_own_interrupt`); `interp_drive_mainloop` takes a pending interrupt at the next instruction boundary when
  the mask allows (push PC and SR on the supervisor stack, mask to the level, jump to the autovector, 44 cycles),
  and checks the cycle budget every instruction so the raster runs. H-int also needs IE1 at that moment. `STOP`
  waits for a takeable interrupt. HLE builds do not reach any of this (`genesis_force_interp()` is 0 there).
  `dragdrop/genesis_dragdrop.py` builds the cartridges in its `INTERPRETED_GAMES` table (by CRC32: these two) with
  `-DGENESIS_EXECUTION_PROFILE=lle` and says so.
- Checked with a scripted boot (START at frames 400, 800 and 1100, then C and RIGHT, screenshots to frame 2060):
  Alien Storm reaches its title menu; Darius II reaches zone A gameplay (also after regenerating the port with the
  drag-and-drop tool); DJ Boy reaches round 1. Darius II in real time: 0.4 ms of 68000 time per frame. Not yet
  confirmed by the user in play.

## Fixed: Devil Crash MD (Japan) black after the SEGA logo; returns past inline data, stacks at the top of memory (2026-12-20)

- **Returns past inline data into a routine.** Devil Crash's text printer (`$3D88`) reads the string stored after its
  BSR and rewrites its return address to the end of it; the BSR at `$9B5E` returns to `$9BCA`, inside the calling
  routine. Generated call sites already followed a rewritten return address, as a tail call. That address is no
  function entry, so the dispatch floor ran it as a capsule, which ended at its first nested return and was declined;
  the main program then ended. The code generator (`external/m68k-recomp-core/profiles/genesis/code_generator.c`,
  the JSR/BSR wrapper and the PEA+JMP pseudo-call) now emits `genesis_continue_after_call` there
  (`runner/glue.c`, declared in `runner/include/genesis_runtime.h`): a function entry is still a tail call, and code
  inside a routine runs on the interpreter to that routine's own return (`m68k_interp_run_resume`, recompiled callees
  called natively, no run limit), leaving the caller's slot for the native caller to pop. Ports pick this up when
  their generated code is rebuilt.
- **Stacks at the top of memory in interpreter runs.** Devil Crash's SSP is 0. With A7 = `$000000` at a run's entry,
  `m68k_interp_run_framed` and `m68k_interp_run_resume` (`runner/m68k_interp.c`) took every RTS for the run's own
  return. Their stack comparisons now use `sp_order` (24-bit, an empty stack counted as `$1000000`), as the stack scan
  does since the Thunder Force IV fix.
- Checked: Devil Crash MD reaches the pinball table from NEW GAME; 0.17 ms of 68000 time per frame. Thunder Force III
  and IV, Landstalker, Gunstar Heroes, Golden Axe, Alien Storm, Earthworm Jim and Sol-Deace, regenerated, give
  screenshots identical to their previous builds at frames 400, 800, 1400 and 2060 of the same input script.

## Fixed: Double Dragon V (USA) title text missing; V-int 112 cycles into the first vblank line (2026-12-20)

- `machine_run_frame_ex` (`runner/video/genesis_machine.c`) set the vblank status flag at line 224 and delivered the
  V-int after that line's whole 68K chunk. Line 224 now runs `M68K_VINT_DELAY` (112) cycles, delivers the V-int, then
  runs the rest of the line: on hardware the V-int follows the flag by 788 master cycles. Double Dragon V polls the
  flag (`$39232`) and then writes a two-word DMA command; the handler arrived between the words, its `$8F02` register
  write completed the command without the DMA bit, and the title's sprite table (logo and subtitle) was never uploaded.
- Checked: Double Dragon V shows its title logo and plays through the menus into Quest Mode. Eighteen other ports
  (including Darius II in its LLE build) give screenshots identical to their previous builds at frames 400, 800, 1400
  and 2060 of the same input script.

## Fixed: Double Dragon II (Japan) did not boot, then went black after START; timed status H-blank (2026-12-20)

- The VDP status register's H-blank bit was a phantom flag that flipped on every read (`gvdp_read_control`). Double
  Dragon II's V-int (`$416`) reads the status twice and returns if either read shows H-blank, so the two reads always
  disagreed, the handler never cleared `$FFF810`, and the main loop's wait at `$F86` never ended.
- The 68K's status read (`vdp_status_read`, `runner/video/genesis_bus.c`) now takes H-blank from the 68K's position in
  the line: set for the first 84 of 488 cycles (588 master cycles, as in Genesis Plus GX), on the
  `g_audio_cycle_counter` axis. `machine_run_frame_ex` marks each line start and the V-int point
  (`gbus_hblank_mark_line`); `own_deliver_vint_sliced` (`runner/glue.c`) marks the V-int point for every delivery,
  latched ones included. A read with no 68K time since the previous read in that line falls back to the old toggle.
  New `gvdp_read_control_hblank` (`runner/video/genesis_vdp.c`/`.h`).
- The second mark fixes the black screen after START: the state-`$0C` loop masks IRQs during its pad read (`$100C`),
  its V-int was delivered when the mask dropped at a point that repeated every frame, and timed from there one of
  the handler's reads always showed H-blank, so the fade-in at `$FF4886` never stepped.
- Checked by the user: the port boots, START leads into the game. The other ports have not been re-checked against
  this change.

## Fixed: Earth Defense (Unl) froze on its intro; boot-ROM RAM for drag-and-drop ports (2026-12-20)

- Earth Defense is a Realtec cartridge: the console starts in the boot block at ROM `$7E000`, which writes
  `$0031`/`$0025`/`$008C` at `$E09000` (the `$FF9000` mirror) and `$FFF800-$FFF807`, sets the mapper to the whole
  512 KB linear and jumps to the game at `$300`. The port starts at `$300` and never ran the block. The game clears
  only `$FF0000-$FF6BFF`, and its intro turns on the V-int's START check only when `$FF9000`/`$FF9002` hold
  `$0031`/`$0025` (`$D4A0`, `$D88E`), so it waited forever on the ship picture.
- `dragdrop/genesis_dragdrop.py`: a `BOOT_RAM` table (by CRC32, like `INTERPRETED_GAMES`) of work RAM a cartridge's
  own boot ROM leaves behind; the generated GameSpec writes it as its entry point runs (`game_boot_ram`).
  `GameSpec.on_post_reset` is declared but this engine never calls it. Earth Defense is the one entry.
- Checked by the user: START reaches the game.

## Fixed: Sonic 1's SEGA voice sounded static; no nested V-int from the end-of-frame force-fire (2026-12-20)

- Sonic 1 plays the SEGA voice from its V-int: the 68K driver (`$71FAC`) starts the Z80's PCM loop and busy-waits
  about 2 s inside the handler. The handler is given to the raster a frame at a time (`svc_slice_check`), and while
  it was parked `glue_end_of_wall_frame`'s force-fire called `glue_check_vblank` on the main fiber, which took the
  latched V-int there (`own_deliver_nested_vint`; the non-precise delivery leaves the interrupted mask, 3). The
  nested handler's sound driver (`$71B4C`) touched `$A11100` with the parked handler's stale stamp base, so
  `machine_z80_sync_to` ran the Z80 from line 261 to its IRQ cap, about 225 lines ahead. The mixer deferred those
  DAC writes a frame, so every frame about 2.4 ms of the voice played one frame late, out of order (the
  WAV showed the next frame's audio, correlation 0.99; all 27,000 samples were right and in order in the dump).
- `runner/glue.c` (`glue_check_vblank`): the nested-V-int branch also needs `!s_svc_sliced`. The latched V-int is
  taken on the handler's own fiber after it resumes, at the raster position it resumes at.
- Checked by the user: the voice sounds like the original.

## Mouse in the ESC menu (2026-12-21)

Local change (marked in the source): the in-game ESC menu takes the mouse, as every sibling runner's ESC menu does (the
CPS-1 runner's `menu_mouse` / recomp-common `Menu::Mouse`). Until now only the F7 save state browser and F8 rewind did,
so the newest ports showed a cursor the menu ignored.

- `runner/pause_menu.c`/`.h`: `pause_menu_mouse(PauseMenuMouse, x, y)`, in the panel's 640x448 pixels. Hovering a row
  chooses it (headers can't be chosen); a left click does what Enter does there, and on a value's `<` or `>` what Left
  or Right does; a right click is Esc; the wheel is Up/Down. A press away from the rows does nothing, and a click does
  not scroll the list under the pointer. Ignored while a binding is being captured.
- `runner/main.c`: `menu_panel_rect` (where the panel is drawn; the drawing and the mouse both use it) and `menu_mouse`
  (window point to panel pixels, as `states_mouse` does), called from `pause_menu_modal` for motion, button and wheel
  events.

Checked here: `pause_menu.c` compiles without warnings (`-Wall -Wextra`), `main.c` passes a syntax check with the same
warning count as before, and a stub-host test of hover, click, `<`/`>`, off-panel clicks and right click behaves as
described. Not rebuilt or tried in a window: the ports need rebuilding to get it.

## Window titles from Shift-JIS headers (2026-12-21)

Local change: `dragdrop/genesis_dragdrop.py` (`header_text`) decodes a ROM header's name fields ($120 and $150) as
Shift-JIS when they are valid Shift-JIS with no control characters, and folds the result to ASCII (NFKC: full-width
letters and the ideographic space become plain ones; kana and kanji drop out). Before, the fields were read a byte at
a time and kept only the printable ASCII bytes, which left each two-byte character's second byte: Columns (USA,
Europe) showed `bnktlmr@@@@@@@@@` in its window title instead of `COLUMNS`. Other fields keep the old byte filter.

Titles that change, from every port in `.local/ports` (the other 74 are the same as before):

- Columns (USA, Europe): `bnktlmr@@@@@@@@@` → `COLUMNS`
- Golden Axe (World): `fnkcdm@`wd@@@@@@` → `GOLDEN AXE` (the old comment called this field binary; it is Shift-JIS)
- Alien Storm (World): `` `khdmrsnqlTM@@@@@ `` → `ALIENSTORMTM` (the header reads `ＡＬＩＥＮＳＴＯＲＭTM`)
- Shadow Dancer (World): `SHADOW DANCER e` → `SHADOW DANCER` (the header ends in kanji)

The title is written into each port's `game/game_spec.c`, `game.toml` and `genesis-dragdrop-port.json` when its ROM is
dropped, so these four ports show the new title once their ROMs are dropped again; rebuilding a port's `b` tree alone
keeps the old one. Not tried in a window.

## Fixed: Desert Strike's H-int vector failed the generic port's check; interrupt hooks now follow the cartridge (2026-12-21)

- Desert Strike - Return to the Gulf (USA, Europe), the No-Intro dump (CRC32 `67A9860B`), fills its unused IRQ
  vector slots (ROM `$60`-`$70` and `$7C`) with `$00000080`, the address of an `RTE` stub the cartridge itself
  places there - a no-op handler - and keeps its H-int (IRQ4) vector at `$80` too. The drag-and-drop tool refused
  the image ("points neither into the ROM nor into work RAM"), although the dump is genuine and the console would
  simply execute the stub.
- `dragdrop/genesis_dragdrop.py` (`write_project`): the V-int/H-int check no longer fails the build. A vector into
  the seeded ROM region or into work RAM is called as before; a vector anywhere else in the ROM (the
  header/vector-table region below `$200`) is called too - the Tier-3 interpreter floor executes what the
  cartridge's own vectors point at, as the console does; a vector outside both the ROM and work RAM leaves that
  hook NULL (`game_spec.h` NULL-checks every hook), so the runner skips that interrupt and the tool prints a NOTE
  naming the vector. The entry-point check is unchanged, and vectors that took the old path are unaffected.
- Checked: Desert Strike regenerated (seeds `$000200` entry and `$0089B8` V-int), rebuilt, and its scripted
  headless boot ran to frame 1201 with the refine pass adding 25 executed entries (573 functions recompiled). A
  screenshot run shows the title passing into the MAIN MENU on START. Not played further in a window.

## The family's menu look: ESC menu, F7 browser and F8 rewind (2026-12-23)

Local change (owner: the Genesis ports "do not have the correct menu look, title bar, font size"). The three panels now
follow `C:\agent\RUNNER_MENUS.md`, the look every other C:\agent port's runner has, written here in this runner's own
code and font (`overlay_draw.c`, the same 8x8 capitals); no code of the family's GPL runner was copied in.

- `runner/pause_menu.c` (ESC menu): a first page (Resume; Save state, Load state, Slot; Display, Graphics, Audio,
  States, Cheats, Controls; Reset game, Quit game) and one page per subject; Controls opens Buttons, Rapid fire and
  Hotkeys. Each page is a 576-wide box in the 640x448 panel, sized to the page and centred: an 8-pixel orange bar, the
  heading (the game's title on the first page) in scale-2 gold capitals, rows of scale-2 capitals 22 pixels apart, the
  chosen row filled and ringed in gold, values right-aligned (gold when set, grey when off or at their first choice),
  a page's row showing how many of its settings are on and a `>`, lines between the first page's groups, a three-line
  description (a status line in gold above it) and the key hint at the foot. Esc/B on a page goes back to the page
  above; on the first page it closes. A long page (the cheats) scrolls, "MORE ABOVE / BELOW" on its heading line.
  Menu opacity now steps by 5 (the default is 75) and blends the whole box, letters too, over the dimmed game, as the
  family's menus do; outside the box the panel is transparent. `pause_menu.h` (the API main.c uses) is unchanged;
  every setting, action, binding capture, cheat and the mouse work as before.
- `runner/local_states.c` (F7 / F8): the browser is the family's 576x404 box at (32, 22) with the 8-pixel bar, nine
  cells 177x98 (a 108x81 picture, the slot's name, LOAD and SAVE 50x18), BACK 60x20 at its top right and the status at
  its foot; outside the box the game shows. The rewind band's top is the same 8-pixel orange bar (it was a 3-pixel gold
  line). The help lines name A, B and X as the family's do.
- `runner/main.c`: `panel_fit` places both panels as the family does, the largest 640x448 the window holds, centred
  (they filled the window's height before, and squeezed in a narrow window); the drawing and the mouse share it.
- Checked here: the ESC menu rendered by a harness beside the family menu (the fork's `rh_menu.cpp`) at the same
  size: the box, bar, heading, rows, lines, description and hint fall on the same pixels; only the letters E and F of
  the two fonts differ. The browser against the family's `rh_states.c`: 322 pixels differ, all in E and F. Not yet
  seen in a window: rebuild with UPDATE_RUNNERS.bat (settings and states are kept).

## Fixed: Fantasia (World, Rev A) did not link: `genesis_reset_devices` (2026-12-23)

Local change. The port's build stopped at the link since it was made (2026-12-22): `undefined reference to
genesis_reset_devices` from its generated code. The code generator emits that call for the 68000's RESET instruction
(`code_generator.c`), and `runner/include/genesis_runtime.h` declares it, but nothing defined it; Fantasia Rev A is the
first port whose code executes RESET. `runner/glue.c` now defines it, empty, as the header describes: runtime_init()
has already brought up the Z80, YM2612 and PSG before the game can execute RESET, so the pulse re-initialises nothing.
Only build-checked here (the hook compiles; the port is rebuilt on the PC by UPDATE_RUNNERS.bat). Whether Fantasia
then boots and plays is the owner's check.

