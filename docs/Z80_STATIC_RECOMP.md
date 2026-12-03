# Statically recompiled Genesis sound Z80

Cartridge HLE builds use native Z80 by default. The engine owns this policy;
there is no per-title enable switch. The named `lle` execution profile uses
the interpreter. The Genesis scheduler still owns reset, BUSREQ, interrupts,
cycle slices, state snapshots and the YM2612/PSG bus.

## Build inputs

`tools/z80` builds `GenesisZ80Recomp` from the pinned `z80-recomp-core`
decoder and emitter. `tools/z80/prepare.py` reads the original, unmodified
cartridge plus the title's `z80.json` extraction recipe. Recipes specify
accepted SHA-256 identities and raw, Kosinski or Saxman upload ranges. The
engine also accepts separately assembled software and its running-copy
variant when the title provides that input.

Declare every distinct uploaded program, including short startup initializers,
and source-proven runnable self-write variants. Prefer extracting each byte
from the unchanged original input rather than copying program bytes into the
recipe. An omitted startup image still runs through the counted interpreter.

`genesisrecomp_add_generated_sources(Z80_RECIPE ...)` passes the recipe to
the shared runner. Without an explicit recipe path it uses `game-dir/z80.json`.
All RAM images and generated C stay in `build/generated-z80/<prefix>`;
none belongs in Git or a player package. A clean recursive clone plus the
original ROM is sufficient; no emulator capture or separate SMS checkout is
needed. Cross builds first build the same host tool and pass
`GENESIS_Z80_RECOMPILER_EXE`, as `tools/build_title.py --platform android` does.

The output covers the 8 KiB RAM and its mirror with guarded instruction
bodies. Common mutable operands are read live. An unknown or modified
instruction uses the linked interpreter for that instruction, then returns
to native dispatch. Valid image and RAM writes remain supported. Startup
and exit path reports identify the selected backend; exit also reports
`native_steps`, `fallback_steps` and `fallback_unique_pcs`.

The shared cartridge runner also prints one `[NATIVE-SHARE]` exit line for
the M68000 and one for the Z80, with actual native and interpreted guest
instruction totals and the native percentage. These are lifetime host
counters, including work re-executed after rollback; they do not enter game
state or reset with a capsule. A native hook or function dispatch is not
credited as a guest instruction. Z80 HALT refresh slots are excluded. A
processor which executed no instructions reports `native_percent=n/a`.
The M68000 split includes decoded capsule return instructions whose stack
work is completed by the native caller, without changing their cycle budget.

SDK consumers which already own a build-generated catalog may supply
`GENESIS_Z80_AOT_SOURCE` and `GENESIS_Z80_AOT_ENTRY`. They must adapt their
source/data integration when adopting this runner revision; CPU/VDP-only
consumers and existing pinned engines are unchanged.

## Correctness and fallback

The generated output contains a case for every byte address in the captured
image (plus any captured variants) and validates the live opcode bytes for the
selected instruction. Common self-modified immediate, absolute-address, and
indexed-displacement operands are read live while their opcode shape remains
statically decoded. During the initial 68K-to-Z80 RAM upload, or if code does
not match any compiled shape, execution falls back for that instruction to
SuperZazu. Once the live driver matches, execution resumes in generated code
automatically. This avoids running a final captured image prematurely during
boot while keeping runtime opcode decode out of the matching path.

The earlier SMS-produced experiment had the following historical checks.
These are retained evidence, not qualification of the current ROM-recipe producer:

- Sonic the Hedgehog: 1,800 frames, byte-identical WAV output.
- Sonic the Hedgehog 2: 300 frames with byte-identical WAV output, followed by
  a normal-speed listening pass.
- Sonic 3 standalone: byte-identical WAV, chip stream, and final Z80 RAM.
- Sonic 3 & Knuckles lock-on: 7,300 frames with a WAV SHA-256 byte-identical
  to the archived known-good interpreter golden, including its self-modifying
  loop and later attract states.
- Rocket Knight Adventures: 1,800 frames with byte-identical WAV output and
  identical framebuffer hashes.

Sonic 1, Sonic 3, Sonic 3 & Knuckles, and Rocket Knight Adventures used only
seven interpreter fallback instructions during their initial uploads and no
later fallback in the tested windows. Sonic 2 additionally exercised one
recurring self-modified PC through the faithful interpreter fallback.

The first fallback at each PC prints that address and a passive RAM snapshot
(or only the address outside RAM). This never reads a mapped device for
diagnostics and does not produce a log for every interpreted instruction.
Exit totals and the developer `z80_state` command report
`z80_recomp.fallback_steps` and `z80_recomp.fallback_unique_pcs`.

## Native slice ownership and current qualification

The cartridge scheduler now runs the existing scanline ownership interval
inside the adapter. Every instruction still performs live guards, bus access,
its original audio start stamp and IRQ acceptance. The complete legacy
register/flag representation is published at the slice edge and explicitly
before interpreter fallback. `GEN_DEV_TRACE` builds retain publication after
every instruction because trace bus callbacks observe the previous completed
legacy PC. Reset/BUSREQ are settled at the same boundaries as the prior
scheduler; this does not change cartridge CPU interleaving.

The one-instruction API remains available. The internal compile-time
`GENESIS_Z80_STEP_PUBLICATION_REFERENCE` restores the old scheduler loop for
qualification; it is not a runtime backend switch. CD already owns native
continuous intervals and retains its coordinator/WAIT/terminal-miss contract.

Fresh E06 diligence found and repaired missing HALT refresh, premature IRQ
after fallback EI, missing IRQ WZ, Windows64-bit cycle loss through the
32-bit legacy cycle field, and previously absent shared CMake integration.
Real-producer variant tests also exposed missing live-operand WZ updates,
fixed in the SMS/GG producer. See [E06 evidence](ENGINE_Z80_BACKEND.md) for
the actual scope, identities and per-game qualification; the historical
driver checks above are retained as earlier evidence, not rerun claims.
