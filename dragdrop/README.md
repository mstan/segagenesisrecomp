# Drag-and-drop Genesis recompiler

Turn a Sega Genesis / Mega Drive **cartridge** ROM into a native Windows
executable with one drag and drop.

> **On this branch** the tool builds against current upstream with most of
> the engine fixes described below ported to it (see "Branch `local-changes`"
> in `LOCAL_CHANGES.md`). Not ported yet: the `force_interp` flag (used by the
> Darius II and DJ Boy ports) and a few interrupt details. `engine-changes.patch`
> is the snapshot's change set against the 28 Nov engine, kept as the reference
> for porting.

```
dragdrop\
  Recompile Genesis ROM.bat   <- drop .bin / .md / .gen / .smd files on this
  genesis_dragdrop.py         <- the pipeline the batch file runs
  boot_test.py                <- optional headless boot check of a port
  engine-changes.patch        <- the snapshot's engine changes (28 Nov engine; reference)
  README.md                   <- this file
```

## Usage

1. Drag one or more ROMs onto **`Recompile Genesis ROM.bat`** in Explorer.
2. Each ROM takes about 20 seconds and shows three steps:
   1. **Project.** The script reads the cartridge header and the 68000
      vector table, then writes a generic game project:
      - a `game.toml`
      - a minimal `GameSpec`, with the console region taken from the file
        name's region tag (`(Japan)`, `(USA)`...) when it names one market
      - a CMake file that links the framework's shared runner
   2. **Recompile and build.** CMake runs the framework's static recompiler
      (`GenesisRecomp`) on the ROM. It emits C for every function its
      heuristic discovery finds, split across 32 files, then compiles that C
      with the runner using MinGW GCC, Ninja and up to 16 parallel jobs.
   3. **Refine.** The script runs the new port headless (no window), using
      a short scripted boot of about 1,200 frames: attract mode, Start
      through the menus, then C and Right. The runner records every entry
      point its interpreter fallback had to run because discovery missed it.
      Those addresses go into `game\refine.discovery.toml`, which `game.toml`
      lists under `discovery_files`, and the game is rebuilt with them
      recompiled. Pass `--no-refine` to skip this step.
3. When it says `Done`, open the port folder and double-click **`Play.bat`**.

Dropping the same ROM again **replaces** its port folder.

```
.local\ports\<Game-Name>\
  Play.bat                    <- double-click to play
  .titlescreen\               <- empty folder for the port's title screen image
  game\game.toml              <- generated configuration (vector seeds, stack)
  game\game_spec.c            <- generated GameSpec (entry / V-int / H-int)
  game\refine.discovery.toml  <- executed entry points found by the refine run
  game\rom.bin                <- private copy of the ROM (a build input)
  CMakeLists.txt              <- generated consumer project
  b\Release\GenesisPort.exe   <- the native game (+ SDL2.dll, rom.bin)
  b\Release\console.log       <- the game's console output from the last Play.bat run
  b\Release\last_error.log    <- crash reports, if any (appended)
  b\generated\game\           <- the recompiled C
  build.log                   <- full configure/build log
  genesis-dragdrop-port.json  <- summary: header, CRC, seeds, warnings
```

`Play.bat` saves everything the game prints to `b\Release\console.log` and
keeps the run before as `console.previous.log`. Its console window starts
minimised, since the messages go to the file. Extra arguments are passed on
to the game (for example `Play.bat --turbo`).

In fullscreen (F11, Alt+Enter or Ctrl+F) the mouse cursor hides after 10
seconds without mouse movement, clicks or wheel input. Moving the mouse brings
it back, and it always shows in a window.

`.local\` is git-ignored. Generated C and ROM copies contain the game's code,
so never publish them.

## How "native" is it?

These generic projects use the framework's documented minimal bring-up
posture, the one its Puyo Puyo and Rocket Knight Adventures bring-ups used:

- **Heuristic discovery:** function discovery is seeded from the vector table,
  then walks calls and branches. Jump tables are walked automatically, gated
  by the recompiler's validator.
- **Interpreter fallback:** the **Tier-3 interpreter floor** is always on. Any
  routine discovery missed runs correctly on the runner's 68000 interpreter
  instead of failing. Those routines are listed in `floor_coverage.toml`
  beside the executable.
- **No guessed RAM addresses:** none are invented for the game. Only the
  stack fields come from the vector table.

Results from `boot_test.py` (scripted boot, about 1,000 frames, after refine):

| Game | Functions recompiled | Interpreter-floor entries | Result |
|---|---|---|---|
| Sonic The Hedgehog | 1,522 | 0 | Green Hill Zone: Sonic runs, scrolls, enemies appear |
| Gunstar Heroes | 858 | 0 | SEGA logo, title, menu, weapon select |
| The Revenge of Shinobi | 297 | 2 | Stage 1 gameplay |
| Landstalker | 2,364 | 25 | Climax logo, title, save select; a new game starts the intro scenes |

Before refine, the same routes ran with 1,410 / 760 / 191 / 2,243 functions
and the same screens. (Landstalker's new-game scenes used to show garbage tiles
before refine; the fallback-exit change below fixed that.)

More functions means more native code. Games with little recompiled code
(like Shinobi here) still run correctly; more of them just runs on the
interpreter.

The refine step only learns from what its short scripted route executes. Code
first reached later in a game still runs on the interpreter fallback and is
listed in `floor_coverage.toml` beside the executable.

**How refine chooses addresses:**
- **Floor coverage:** used, except entries the runner marks as interior labels
  (seeding those splits the containing function).
- **Floor-unsafe:** used even when interior. The runner skipped those routines
  as no-ops, which is already wrong behaviour. Since the fallback-exit change
  below, none of the tested games produces any.

The framework's own guidance is to check feedback addresses against a
disassembly. Refine relies on the runner's execution evidence instead, which
suits a generic tool but is not a manual audit. For a game you care about,
review `game\refine.discovery.toml`. Further manual tuning is also possible:
`[functions].extra` seeds, jump tables and `vblank_yield_addr`.

## Engine changes

Testing these games turned up forty-two gaps in the shared engine, all fixed.
All thirty-eight changes are in `engine-changes.patch`. Up to the twenty-ninth,
Sonic 1 and Target Earth produced sample-identical audio before and after
them. The thirtieth (V-blank handlers on the game fiber, below) moves
interrupt timing against the raster, so audio and later screens now shift by
a few frames in most games; the boot tests reach the same screens with the
same music. Phelios also differs because its refine run now executes code
that used to be skipped (a skip-return, and code reached from an interrupt
during a fallback run; see below), so it compiles a slightly different set
of routines.

- **`STOP`:** the recompiler emitted a call to `genesis_stop_until_interrupt`,
  which the runner only declared, then ended the function. It now loads SR,
  and the game fiber yields scanline by scanline until an interrupt handler
  has run. Execution then continues at the next instruction, as on hardware.
  Discovery no longer treats `STOP` as the end of a code path. Gunstar Heroes
  uses this.
- **`TRAP #n`:** the runner used to abort. It now raises a real 68000
  exception (`m68k_trap_exception`): push PC and SR, set supervisor mode, run
  the vector's handler to its `RTE`, then continue inline. A handler that
  returns elsewhere becomes a tail call. The interpreter fallback got the same
  `TRAP` and `STOP` semantics. Landstalker uses this.
- **HV counter during interrupts:** an interrupt handler that the scheduler
  runs atomically froze the raster, so a handler polling `$C00008` for a
  scanline spun until the watchdog stopped the game, as Landstalker's does.
  HV reads inside atomic interrupt service now come from the handler's elapsed
  68000 cycles (NTSC: 488 per line, 262 lines). Elsewhere the VDP model is
  unchanged.
- **Where the interpreter fallback returns:** the interpreter runs a missed
  routine until its own return. It used to find that return by counting
  `JSR`/`BSR` against `RTS`, which code that calls or dispatches through `RTS`
  in other ways throws off. Gunstar Heroes' RAM routines did this: the
  fallback ended at an inner return, the runner skipped the routine, and the
  attract sequence stayed black after the SEGA logo. It now ends at the `RTS`
  that pops the stack slot it started with, `A7` back at the entry stack
  pointer. Well-behaved code returns at the same instruction as before.
- **Interpreter fallback guard:** the fallback gave up on any routine after 50
  million instructions, about 49 seconds of game time, treating it as a
  runaway. A missed routine that legitimately waits a long time was cut off
  and skipped, and the game stopped. In The Revenge of Shinobi that was a
  story-screen loop that waits on the pad and timers. The guard now counts
  only instructions since the last frame, so code that keeps letting frames
  pass can run as long as it needs. Code that never lets a frame pass is
  still stopped.
- **Registers after an interrupt:** the runner restored every CPU register
  after each V-int/H-int handler. A real 68000's `RTE` restores only PC and
  SR; whatever else the handler changes stays changed. Gunstar Heroes' title
  screen relies on that: its per-line H-int handler writes vertical scroll with
  `MOVE.W (A6)+`, walking a table through A6. Because A6 was reset after every
  line, the raster effect never advanced, and flat blocks covered the title's
  fire background. Handlers now keep their D0–D7/A0–A6 changes; SR, PC and the
  stack pointers are restored as before. Handlers that save and restore their
  own registers, which is most of them, behave exactly as before.
- **Header signature:** the recompiler required `SEGA` at `$100`. Some early
  cartridges, such as Phelios and Target Earth, write the field as
  `" SEGA ..."`, putting the signature at `$101`. The console's own TMSS check
  accepts either, and so does the recompiler now.
- **YM2612 Timer A:** the runner modelled only the sound chip's Timer B,
  which is what the engine's original games use. Some Z80 sound drivers pace
  their music on Timer A's overflow flag instead. Target Earth's driver polls
  it, so it initialised the chips and then never played a note. Timer A is
  now modelled the same way: period `(1024 - N) × 144` YM clocks, with N from
  registers `$24`/`$25`. It starts when its load bit goes from 0 to 1,
  reloads on overflow, and sets status bit 0 when enabled. Games that don't
  use Timer A produce identical audio; Phelios was checked sample for
  sample.
- **Z80 bus-release polling:** some sound-driver handshakes loop like this:
  request the Z80 bus, read a "busy" flag in Z80 RAM, and if it's set,
  release the bus and immediately try again. On hardware the Z80 runs during
  that brief release. Here the Z80 only advances between scheduler slices,
  so it never ran and the flag never cleared. Thunder Force II hung at boot
  this way. When the 68000 now releases the bus right after reading the same
  Z80 RAM address at least three times in a frame, the runner yields once so
  the Z80 gets a scanline. Ordinary once-per-frame bus use is unaffected; the
  audio of Target Earth, Phelios and Sonic was checked sample for sample.
- **`RTE` in the interpreter fallback:** an interrupt handler reached through
  a missed dispatch, for example V-blank jumping through a RAM vector to code
  the recompiler didn't find, ran on the interpreter. The interpreter ran past
  the handler's `RTE` and halted, so the handler was skipped every frame.
  Thunder Force II's V-blank handler works like this and its game loop waited
  forever. An `RTE` at the run's entry stack level now ends the run the way
  compiled code does: it pops SR and PC and raises the "return pending" flag.
- **YM2612 Timer B restarts:** the runner restarted Timer B on every write
  to register `$27` with its load bit set. Thunder Force II and III rewrite
  `$27` on every Timer A tick, which kept resetting Timer B, their tempo
  timer, before it could overflow. Their music played a few notes and stopped.
  Timer B now starts only when its load bit goes from 0 to 1, like Timer A
  and the real chip.
- **Region:** the version register at `$A10001` always reported an overseas
  console. Thunder Force IV is Japan-only and showed its region lockout screen.
  A cartridge whose header region field (`$1F0`) lists Japan and no overseas
  market now sees a Japanese console. Headers can be wrong, so the ROM file
  name's region tag comes first: `(Japan)` gives a Japanese console, and
  `(USA)`, `(Europe)` or `(World)` an overseas one. A name that lists both
  markets, or none, leaves the choice to the header. Atomic Robo-Kid (Japan)
  says USA in its header, and on an overseas console its intro showed the
  burning city with no story text. Alien Soldier (Japan) has the new-style
  code `B` (Japan and Europe), which the engine read as Brazil; it showed its
  lock-out screen.
- **`RTE` in the main program:** generated code treated every `RTE` as the
  end of an interrupt handler and unwound the whole C call chain. Outside an
  interrupt or `TRAP` it now does what the 68000 does with the popped PC:
  - if the PC directly follows a `JSR`/`BSR`, it is a return; a routine that
    saves SR itself and ends in `RTE` works this way
  - otherwise it is a jump, dispatched like a computed `JMP`
  Thunder Force IV's boot uses both; before this its entry point returned and
  the screen stayed black.
- **Rewritten return addresses:** a routine can change its own return
  address before `RTS`. A common case is a print routine that reads text
  stored inline after the `BSR` and returns past it. Generated code always
  resumed right after the call, so it ran the text as code. After each call it
  now peeks at the return slot (a host-side read the scheduler doesn't see);
  if the address changed, execution continues there. Thunder Force IV prints
  its screens this way.
- **Interpreter fallback exits at another stack level:** the fallback checks
  that a run returns to the address that was on top of the stack when it
  started; otherwise it rolls the run back and skips it. Two legitimate shapes
  failed that check:
  - **Entered mid-routine:** Landstalker calls `TRAP #0` with a parameter word
    stored inline after it, and the code after the parameter continues on the
    interpreter. At that point the stack top holds the routine's local
    variables, not a return address. The run was skipped, and depending on
    timing the new-game screens showed garbage or the game hung. Such a run is
    now accepted when the address it returns to directly follows a
    `JSR`/`BSR`.
  - **Skip-return:** Phelios has a routine reached by `JSR` that discards that
    return and returns to the `BSR` one level up. This is now accepted under
    the same test, and the skipped C callers unwind through the engine's
    existing skip-return flag, as compiled code does.

  The number of callers skipped is the number of return addresses in the
  popped stack range (see below), not the byte distance.
- **End of a fallback run:** a run ends at the first `RTS` that pops at or
  above its starting stack level. A run entered mid-routine can break that.
  Landstalker's code after a `TRAP #0` parameter at `$007140` restores two
  saved words, rising above its starting level, and then calls `$10370`,
  whose return address lands exactly at that level. That subroutine's `RTS`
  ended the run halfway, and the run was rolled back. The fallback now
  remembers the return addresses its own `JSR`/`BSR`s pushed; an `RTS` that
  pops one of those is internal and the run continues.
- **A `TRAP` inside a fallback run:** when the fallback runs a routine for an
  exception handler, an `RTE` normally ends the run. Phantasy Star IV's battle
  menu reaches `$004974` through its `TRAP #2` jump table (`JSR (A0)` at
  `$00021C`), and that routine does `TRAP #0` at its top level. The `TRAP #0`
  handler's `RTE` ended the run as if it were `TRAP #2`'s own, so the game
  stopped with "returned without RTE". The fallback now remembers the
  exception frames its own `TRAP`s push, the same way as its return
  addresses; an `RTE` that pops one of those is internal.
- **Data writes in read mode:** a write to the VDP data port while the VDP
  is set up for a read went into VRAM anyway; the console discards it. A
  register write leaves the VDP in VRAM-read mode, and Alien Soldier then
  writes `$8F02` to the data port. It landed in tile 0, the tile behind
  every empty part of the screen, and covered its intro with a grid of red
  and blue dots.
- **Work RAM mirrors:** the console answers work RAM at every 64 KB from
  `$E00000` to `$FFFFFF`; the engine only answered at `$FF0000`. Alex Kidd in
  the Enchanted Castle copies its title-screen maps from `$FE0000` by DMA, got
  `$FF` bytes, and showed only an orange screen with sound. The mirrors now
  read and write the same RAM.
- **Interrupt handlers that resume the main program elsewhere:** the runner
  ran each handler on a separate stack without a 68000 exception frame, and
  afterwards always resumed the interrupted code. Some games use the handler
  to jump the main program somewhere new instead. Thunder Force III does it
  twice when Start is pressed:
  - **Title screen:** the handler rewrites the return address in its
    exception frame (`MOVE.L A0,$3E(A7)`), so `RTE` resumes at the game-start
    code. With no frame, Start did nothing.
  - **Demo:** the handler loads a saved stack pointer, pushes a new return
    address and returns to `$31DA`, abandoning the demo.

  Delivery now pushes a real exception frame (status, then a placeholder
  return address that can never be valid). If, after the handler's `RTE`,
  the return address was rewritten or the stack pointer ended elsewhere, the
  main program is restarted at that address, with that stack and the
  handler's registers. When the restarted code returns, execution continues
  at the return addresses already on the game's stack. Each redirect is
  logged as an `[IRQ]` line.
- **Fallback during an interrupt:** the main program can spend a long time
  inside a fallback run, and interrupt handlers still fire meanwhile. When a
  handler also reached code the recompiler had missed, the fallback refused
  a second run, so that part of the handler was skipped, and the log showed
  `interior-label miss` lines. The Revenge of Shinobi's V-blank handler
  dispatches through a jump table (`$00C674` to `$00C6B4`/`$00C6D4`) and hit
  this. A handler may now start one nested fallback run; the interpreter's
  state is saved around it, so the outer run carries on unchanged.
- **A routine that takes back its popped return address:** the generator
  compiles a call specially when the callee always pops its own return
  address ("callee captures return": it never continues after the call). The
  Revenge of Shinobi's sound driver pops its return address at `$078BFE`, but
  on one path takes it back (`MOVE.L -(SP),D0` at `$078C4A`) and returns
  normally. The call was compiled as a capture and left a longword on the
  stack inside the V-blank handler. The handler's register restore then
  came back shifted by one register, corrupting the main program's A6, so
  the intro's opening scene restarted every frame: a frozen picture with a
  repeating sound effect. A capture now has to hold on every path, and a read
  through `-(SP)` is counted as moving the stack down.
- **Stack pushes the accounting missed:** compiled code spots skip-returns
  by counting what each routine pushes and pops. Two gaps made it see skips
  that weren't there, both in Marble Madness:
  - **Single-operand pushes:** an argument pushed with `CLR.L -(SP)` (and
    likewise `NEG`, `NOT`, `TST`, `Scc`, `MOVE SR` and similar on `-(SP)` or
    `(SP)+`) wasn't counted, but its removal with `ADDQ.L #4,SP` was. The
    `RTS` then unwound the main loop and the game's entry point returned
    after the second Start press.
  - **Jump tables:** a computed `JMP` through a table didn't pass on the
    routine's push count. Marble Madness's dispatcher at `$0024B0` saves D7,
    jumps through a table and restores D7 before returning; the restore
    looked like a skipped return, a resource table was never registered, and
    the game stopped in its own error handler (`TRAP #0`).
- **Save states:** a save state stored the CPU, RAM and chips but not where
  the recompiled code was in its call chain. Ports for specific games
  configure a resume point for that; these generic ports have none. After a
  load, the compiled code carried on from wherever it was, with the saved
  moment's registers and stack, so returns landed in the wrong places
  (Landstalker: fallback runs at bogus addresses such as `$017BD4`, which is
  inside an instruction). In ports without a resume point a save state
  (`native_save_N.bin`) is now the full rewind image, including the
  recompiled code's position, and restores exactly. Those positions are
  memory addresses, so on Windows the runner keeps them the same in every
  run: the executable is linked at a fixed address (no ASLR), and the game's
  stack is mapped at a
  fixed address. A state therefore loads in a later session of the same
  build. A state saved while the game waited inside a `TRAP` handler (as
  Phantasy Star IV's battle menu does) also restores which `TRAP` the
  pending return belongs to. See the limit below.
- **`MOVEP` in the interpreter fallback:** the interpreter decoded `MOVEP` but
  couldn't execute it. Any fallback run reaching Landstalker's VDP transfer
  routine at `$000DEE` (`MOVEP.W D0,(-3,A6)`) stopped as "not runnable code"
  and was skipped, so the save-select screen never appeared. It now does the
  same alternate-byte accesses as compiled code.
- **Counting skipped returns:** compiled code models a skip-return (a routine
  that pops its caller's return address and returns further up) by counting
  bytes popped beyond its frame. At the final `RTS`, every 4 bytes became one
  C caller to unwind. Two flaws, both hit by Landstalker's dialogue code:
  - **Saved registers counted as returns:** Landstalker's text routine at
    `$023080` pops its own return address *and* 60 bytes of registers its
    caller saved, then returns past both. That counted as 16 skipped callers,
    unwound the whole game, and the top-level routine returned. The count is
    now the number of return addresses actually in the popped range (ROM
    addresses directly after a `JSR`/`BSR`), falling back to bytes ÷ 4 if
    there are none.
  - **Skips lost across calls:** each call wrapper saves the caller's popped
    count and zeroes it for the callee. If a skip-return then unwound
    through that wrapper, the caller's own count was restored but never acted
    on. Landstalker's glyph decoder pops its return address and branches back
    into its caller's row loop on blank rows; two such rows in one character
    restarted the loop with D7 = `$FFFF`. The dialogue box stayed empty while
    the game drew off the end of RAM. A wrapper that passes a skip on now adds
    its function's own popped count to it.
- **Interrupts on the game's own stack:** interrupts were delivered on a fixed
  stack (`intr_stack`, the cartridge's SSP), and the 256 bytes under it were
  saved and restored around each handler. Sonic 3 & Knuckles has an SSP of 0
  and sets its stack to `$FFFE00` in code, so its handlers ran at the top of
  RAM, where it keeps variables. The V-blank handler's pushes overwrote them,
  one of its routines returned to an odd address, and the game hung on the
  SEGA screen. Interrupts now use the interrupted code's A7, as on a 68000;
  `intr_stack` is the fallback when A7 is outside work RAM.
- **24-bit stack clamp:** the runner's A7 clamp (see below) compared all 32
  bits. Sonic 3 & Knuckles sets its stack with `LEA $FE00.W,A7`, which
  sign-extends to `$FFFFFE00`; the 68000 puts `$FFFE00` on the bus. The clamp
  read it as above the top of RAM and moved the stack to `$FFFFFC`. The game
  then wrote its lock-on signature over a return address there, and the
  entry point returned after five frames. The clamp now compares the 24-bit
  address.
- **Calls through a pushed return address:** Gunstar Heroes' sprite loop
  calls a routine with `PEA $1C94(PC)` then `BRA $1DE4`, so the routine's
  `RTS` comes back into the loop. The generator compiled the `BRA` as a plain
  jump: the loop ended after that routine and the stack was 4 bytes off.
  When a stage started, the V-blank handler's `RTE` resumed garbage and the
  game's entry point returned. A `PEA` of a label in the same function
  followed by `BRA`/`JMP` out of it is now compiled as a call that returns to
  that label.
- **`RTS` to a pushed address:** an `RTS` pops whatever is on top of the
  stack. Golden Axe's menu routines push a code address with `PEA $3CD8.l`
  and then leave through any of several `RTS`s, so every exit runs `$3CD8`
  (redraw the menu, then a common tail whose own `RTS` returns to the
  caller). Generated code treated each `RTS` as a plain return. `$3CD8`
  never ran, and every frame on the menus left 4 more bytes on the stack. By
  stage 1 the stack had crept down from `$FFFD00` to `$FFF8F0`, into memory
  the game uses for other data. The V-blank handler's `RTE` then returned to
  garbage (`$002000`, later `$0000C0` and `$00F8E0`), the main program was
  restarted there, and stage 1 never started: only its HUD appeared. When
  the routine's own stack count shows it has pushed a longword more than it
  popped, `RTS` now pops that longword and jumps there. It does so only for
  an even ROM address that does not follow a `JSR`/`BSR`, so a real return
  address left on top by a miscount still returns as before.
- **Several pushed continuations:** Golden Axe's player routine at `$7028`
  pushes `$7B1E` with `PEA`, on some paths also `$707C` (later dropped with
  `ADDQ.L #4,SP`), then `$7570`. Branches from those stages meet at shared
  `RTS`es, so a routine's stack count is right for only one path. On a 68000
  each `RTS` pops the next continuation. Here `$7570` ran, but `$7B1E` was
  left on the stack: 8 bytes per frame in the attract demo. At about 47
  seconds the stack reached the RAM routine at `$FFF400` that the V-blank
  handler calls. The game then crashed (instruction watchdog) or showed a
  black screen. When a called routine now returns with code addresses still
  above its return slot (each an even ROM address that does not follow a
  `JSR`/`BSR`), they run in order, as the chain of `RTS`es would, before the
  call returns. Anything else left there is untouched.
- **Continuations run when they are popped:** those leftover code addresses
  were handed on as deferred tail calls, which run only when the calling
  function itself returns, and only the last one is kept. M.U.S.H.A.'s
  main loop never returns: its loader calls a routine that reads
  parameters stored after the call and returns past them, the address it
  returns to was handed on that way, and so it never ran. The loader
  started over every frame with interrupts off, and the screen stayed black
  after the SEGA logo. Each continuation now runs at once, in order, as the
  68000's `RTS` does; M.U.S.H.A. reaches its intro, title and stage 1.
- **Saved registers mistaken for return addresses:** when a fallback run
  returns past part of the stack, the runner counts the return addresses in
  that part to know how many recompiled callers to skip. It took any value
  that pointed just after a call instruction. The Japanese M.U.S.H.A.
  (Musha Aleste) saves a register holding `$2400` there, which happens to
  follow a call, so one caller too many was skipped: its loader restarted
  forever and the screen stayed black after the SEGA logo, with music
  playing. A value now counts only if it is still exactly the return
  address that recompiled code pushed at that spot.
- **Sound chip reset:** on the console, resetting the Z80 sound CPU also
  resets the YM2612 FM chip, which stops every note. Marble Madness
  reloads its sound driver between scenes and counts on that to end the
  old song; the runner reset only the Z80, so the last chord held through
  the menus until the next song started. The FM chip is now reset at the
  same moment.
- **User mode:** the 68000 has two stack pointers, one for supervisor mode
  and one for user mode, and switches between them when it changes mode.
  The runner had only one. Sol-Deace runs its game as a task in user mode
  on the task's own stack: each frame its main loop enters the task with
  `RTE`, and the task hands control back with `TRAP #0`. The runner
  stopped at that `TRAP`, so the game showed a black screen. Mode changes
  now switch stacks (through `RTE`, `TRAP` and interrupts), and user-mode
  code runs on the 68000 interpreter, which can follow the task's way back:
  the `TRAP #0` handler drops its frame and returns to the code that
  started the task. Sol-Deace now boots to its title and plays.
- **A stack thrown away:** the runner turns each 68000 call into a C call,
  so a routine's caller is still waiting on the host stack. Landstalker's
  quit to title sets its stack pointer back to the top (`LEA $0.W,SP`) and
  starts the title over, abandoning every routine it was inside. On the
  runner those C calls stayed open underneath, and a later return went
  through one of them: the stack pointer jumped to the wrong place and the
  game froze on the opening logo. When the main program now loads the stack
  pointer with a value at or above the stack's starting point, from
  anything but the stack pointer itself, the game's thread restarts at the
  next instruction with that stack, as if the old calls had never happened.
- **Save RAM past the end of the ROM:** a cartridge's battery save RAM is
  only switched in and out by the `$A130F1` register when it shares
  addresses with the ROM. Where it sits past the end of the ROM it is
  always there, and games such as Landstalker and Phantasy Star II never
  touch the register. The runner mapped save RAM only after that register
  was set, so their saves went nowhere: the priest's save in Landstalker
  looked fine, but no `.srm` file was written and the file screen still
  showed "New Game". Save RAM that starts at or past the end of the
  loaded ROM is now always mapped; save RAM over ROM (the Sonic 3 &
  Knuckles lock-on) still follows the register.
- **DMA time follows the raster:** while a 68K-to-VDP DMA runs, the 68000
  is frozen, and the VDP moves about 18 words per line during active
  display but about 205 in vblank or with the display off. The runner
  charged the whole transfer at the rate in force when it started.
  Landstalker opens its text box from an H-int at line 160: it switches
  the window plane on for the rest of the frame and DMAs the text box
  ($D80 words) with the display on. At the active rate throughout, the
  68000 stayed frozen until line 90 of the next frame, so the V-blank that
  switches the window off ran late and the top of the screen showed a
  band of window tiles while text typed. The charge is now worked out line
  by line, and the transfer ends around line 235, as on hardware.
- **Interrupts taken when the mask drops:** a 68000 takes a pending interrupt
  at the instruction right after the one that lowers its mask. The runner
  checked for a latched V-blank only once per scanline, so the game ran on
  for up to a line first. During a scene load in its attract mode, Golden
  Axe lowers its mask while the previous frame's V-blank is pending, sets a
  VRAM write address and streams tiles. The V-blank handler, taken in the
  middle of that, starts a palette DMA, and the VDP stayed set to CRAM. The
  rest of the tiles went into the palette, and with the display off the
  screen showed palette entry 0 as a solid yellow for about a second (the
  next scene's tiles were also missing). Generated code now calls
  `genesis_sr_changed` after `ANDI`, `EORI` or `MOVE` to SR, which takes such
  a V-blank at once on the game fiber. This moves some games' timing by
  about a frame. Thunder Force III, for example, now accepts Start in its
  opening a frame or two later.
- **Long V-blank handlers, and nested V-blanks:** the runner used to run
  each interrupt handler to completion in one go, then hold the main program
  back for as many cycles as the handler took. Gunstar Heroes' V-blank
  handler lowers its mask and runs the intro's scene script, which
  decompresses a whole scene's art: about 22 million cycles, some 170 frames.
  On a 68000, the V-blanks during that load interrupt the handler and take its
  short path (music and DMA), and the main program runs again as soon as the
  load ends. Here the load finished in one frame and the main program, which
  uploads the next scene's tiles, was then frozen for about 300 frames while
  full V-blanks kept the intro going: about 25 seconds in, the sky behind
  Colonel Red showed stale tiles. V-blank handlers now run on the game fiber,
  in real raster time, whenever the fiber can take them. A V-blank arriving
  while a handler has lowered its mask nests, as on a 68000. H-blank handlers
  still run in one go, because per-line effects must land before the line is
  drawn. With the sound update now running on the fiber, a mailbox poll made
  while the 68000 holds the Z80 bus no longer parks the fiber there, which
  would stall forever because the Z80 cannot run. The poll yields when it
  releases the bus instead.

The generator also accepts an initial stack pointer of `$00000000`, which
Thunder Force III and IV use. The first push wraps to `$FFFFFC`, the top of
work RAM. Before, it was replaced with a default stack.

The generated `game.toml` also sets `initial_ssp` to the top of work RAM
(`$01000000`), not the cartridge's SSP. The runner clamps A7 down to
`initial_ssp` on every call and V-blank wait, a workaround from the engine's
original games. Thunder Force II runs each game session on its own stack at
`$FFC000`, above its SSP of `$FFB000`. The clamp moved that stack, so Start
on the title screen and the end of each attract demo hung. A 68000 has no
such clamp. `vbla_stack` and `intr_stack` are the cartridge's SSP; interrupts
use `intr_stack` only when the interrupted code's A7 is outside work RAM.

## Engine limits

- **User mode:** user-mode code always runs on the interpreter. Leaving
  supervisor mode with `MOVE`/`ANDI`/`EORI` to SR (instead of `RTE`) does
  not switch stacks.
- **`STOP` inside an interrupt handler:** only loads SR. A handler run in one
  go cannot let the scanline scheduler run, and nested delivery does not wake
  a `STOP` inside a handler.
- **HV counter:** outside atomic interrupt service it is still the engine's
  approximation (scanline-granular V, two-valued H).
- **Cartridge only:** the ROM needs a `SEGA` header at `$100` (or `" SEGA"`
  at `$101`) and at most
  4 MiB. Super Street Fighter II's bank mapper, 32X, Sega CD and Master System
  images are not supported.
- **Vectors:** the entry point must be in ROM. V-int and H-int may point into
  ROM or work RAM; a jump the game writes into RAM is dispatched at run time.
  A vector pointing into the header/vector-table region below `$200` (Desert
  Strike's H-int points at an `RTE` stub at `$80`) is called too — the
  interpreter floor runs whatever the cartridge's vectors point at, as the
  console does. A vector outside both the ROM and work RAM leaves that hook
  NULL, so the runner skips the interrupt instead of the build failing.
- **Save states belong to one build:** a save state holds the recompiled
  code's position as memory addresses. On Windows these are fixed, so a
  state loads in any later run of the same executable. Rebuilding the port
  (or recompiling it after an engine change) makes its old save states
  unloadable; they are refused with a message, not misloaded. If Windows
  cannot give the game's stack its fixed address, states from that run load
  only in that run. Other platforms keep the one-run rule. The game's own
  saves (battery RAM, `rom.srm`) are unaffected and carry across builds. The
  replay tool (`tools\replay_diagnostic.py`) stops at a recorded state load
  from a different run.

## Testing a port without a window

```powershell
python dragdrop\boot_test.py "C:\path\game.bin"               # build + boot check
python dragdrop\boot_test.py "C:\path\game.bin" --skip-build  # boot check only
```

It runs with SDL's dummy video and audio drivers and the software renderer.
Scripted runs (this and the refine step) ignore connected gamepads, so only
the script's input reaches the game.
Screenshots are written to `.local\boot_<name>.png`. Runner input scripts
support `WAIT`, `PRESS`, `HOLD`, `SCREENSHOT` and `EXIT`; see
`runner\input_script.h`.

## Requirements

- Python 3.
- CMake on `PATH`.
- MinGW-w64 GCC/G++ and Ninja on `PATH`, the engine's supported Windows
  toolchain (for example the WinLibs UCRT build:
  `winget install BrechtSanders.WinLibs.POSIX.UCRT`).
- SDL2 2.28.5 for MinGW (`SDL2-devel-2.28.5-mingw.tar.gz` from
  libsdl-org/SDL's GitHub releases). The script looks for its
  `x86_64-w64-mingw32` folder in `$GENESIS_MINGW_ROOT`, then in
  `.local\mingw-sdl2`, then in the compiler's own prefix. Put
  `libgcc_s_seh-1.dll`, `libstdc++-6.dll` and `libwinpthread-1.dll` from the
  compiler's `bin` in that folder's `bin` too, so they are copied beside each
  port.
- The engine's submodules: `git submodule update --init --recursive`.
