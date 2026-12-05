# CLAUDE.md — segagenesisrecomp

This file is the entry point for any Claude Code session working on the
Genesis static recompiler. It assumes you've also read `PRINCIPLES.md` and
`DEBUG.md` in this directory.

## What this repo is

The shared Genesis engine translates original cartridge instructions into
native C and provides the common bus, VDP, sound, input, launcher and packaging
interfaces. Native 68000 and guarded native Z80 execution are the defaults.
Their counted interpreters remain linked: a missing or changed instruction
runs through the fallback and is reported. LLE is a deliberate build profile,
not a title-specific default or a second private runner.

Quick/development builds include debug tooling. Player release builds use the
engine's release profile and strip it. See [docs/BUILDING.md](docs/BUILDING.md).

## Repo topology

A title is a separate repository. Its thin CMake call and title.json declare
programs, original input identities, source files, covers, optional shared
components and distribution resources. Game hooks, memory layouts, mod bodies,
format-specific converters and disassembly inputs stay with that title.

```text
<title>/
    CMakeLists.txt
    title.json
    game/                 title data and game hooks
    sound/                declared sound profiles and recipes
    tools/                title-format converters and source metadata
    segagenesisrecomp/     pinned shared engine
    recomp-ui/            pinned shared front end

<title-build>/generated/<prefix>/
                          generated instructions, never source-controlled
```

The engine owns runner/, recompiler/, cmake/ and shared tools. Opt-in family
packages such as components/sonic and runner/sound/smps serve several programs;
per-game addresses and policy remain title data. The former engine-local game
directories are gone. New titles come from the engine template, not copies of
another title's launcher or build scripts.

The shared CD media/program-area interfaces also serve separately maintained
CD consumers. The Sega CD machine, its runners and its device checks live only
in mstan/segacdrecomp, which consumes this engine as a submodule. This repository
retains the media/program-area tools used by cartridge titles' donor-content
imports; it does not carry a second Sega CD machine. Cartridge title integration
does not change those consumers' pins or machine implementations.

The selected engine is the title's pinned submodule or an explicit
GENESIS_RECOMP_ROOT development override. Confirm it from configured source
metadata rather than assuming another game's checkout supplies it.

## Per-game contract

Shared runner code reads two tables:

### `g_game_spec` (function-pointer hooks)

Defined in `runner/game_spec.h`. Each game project provides exactly one
TU defining `const GameSpec g_game_spec` (e.g.
`SonicTheHedgehogRecomp/game/sonic1_spec.c`, `SonicTheHedgehog2Recomp/game/sonic2_spec.c`).
Fields include identity (name, CRC32, ROM size), entry/IRQ/periodic
callbacks, lifecycle hooks (`on_post_reset`, `on_frame_pre/post`), CLI
handler, dispatch override, frame-record packer, per-game TCP commands,
and per-game TCP commands.

### `g_game_layout` (WRAM addresses)

Defined in `runner/game_layout.h`. Populated from `[ram_layout]` in
`game.toml` by the recompiler, emitted as `<prefix>_layout.c` per game. Current fields: `game_mode_addr`,
`vint_runcount_addr`, `vint_routine_addr`, `plc_pending_addr`,
`initial_ssp`, `vbla_stack`, `intr_stack`, `player_object_addr`,
`level_modes[]`.

**Adding a new layout field** (until Wave 1B's X-macro lands):
1. Add to `GameRamLayoutCfg` in `recompiler/src/game_config.h`.
2. Parse in `recompiler/src/game_config.c`.
3. Emit in `recompiler/src/game_config_emit_layout()`.
4. Add to `GameRamLayout` in `runner/game_layout.h`.
5. Set in every per-game `game.toml`.
6. Make the recompiler hard-fail if the field is missing.

## The dispatch-miss loop

After EVERY game run, check `dispatch_misses.toml` next to the executable.

```bash
cat /f/Projects/segagenesisrecomp-release/SonicTheHedgehog2Recomp/build/Release/dispatch_misses.toml
```

Empty file → done. Non-empty → resolve via the disasm-driven pipeline
(NOT by hand-adding extra_func entries from the log alone — see
PRINCIPLES.md #16).

The file accumulates across every launch of the same build (exe + ROM) and
says so in its header: `sessions`, `frames` and a per-entry `session N frame
F` comment, so an empty list after "12 sessions, 480000 frames" means what it
says. A rebuild starts a fresh file (the old one becomes
`dispatch_misses.prev.toml`); `--fresh-evidence` / `GENESIS_EVIDENCE_FRESH=1`
forces that for one launch. `floor_coverage.toml`,
`interior_label_misses.toml` and `floor_unsafe.toml` follow the same
lifecycle — see `runner/runtime_evidence.h`.

## The always-on ring philosophy

See `DEBUG.md` for the full ring inventory. The short version:

- bus_ring captures every M68K bus access.
- frame_record captures full per-frame state.
- reverse_debug Tier-1 captures every WRAM write with frame + caller.
- oracle_trace Tier-3 captures per-instruction CPU state (oracle build).
- crash_report captures recent function entries.

Probes connect → query backward → analyze. **Do NOT arm-then-record.** See
PRINCIPLES.md #17.

## Build commands

Use the engine's tracked title builder from a title checkout:

```sh
python segagenesisrecomp/tools/build_title.py --title . --rom /path/to/original.bin --build-dir ../build/title
```

The manifest selects program names, sources and generation inputs. Quick is
the local development profile; player packages require the release profile.
Windows uses MinGW and Ninja, not private Visual Studio batch wrappers. Reuse
the existing build tree while iterating. The full commands, multiple-program
selection and packaging interface are in [docs/BUILDING.md](docs/BUILDING.md).

For recompiler-only work from this engine checkout:

```sh
cmake -S recompiler -B build/recompiler -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/recompiler --target GenesisRecomp --parallel 3
```

Original images stay unchanged. Generated code belongs in the build tree.
Launch the selected program through its launcher with its image prefilled;
use a distinct debug port when a development check needs one.

## Hard rules (PRINCIPLES.md cheat sheet)

- Disasm is ground truth (#16). Function discovery via `gen_disasm_*`,
  not `dispatch_misses.toml` feedback.
- Quick/development rings capture without arming (#17); player releases strip tooling.
- No printf telemetry in hot paths (#18).
- Never edit generated C (#19). It is ignored build output; fix the
  recompiler/config and let CMake regenerate it from the supplied ROM.
- Submodule commit order: this submodule first → release repos second
  (#20).
- Per-game data through `g_game_spec` / `g_game_layout`, never literal
  hex in shared runner (#21).
- Free-running differ over pause/step (#22).
- Check the affected behavior and retain its source/binary identity (#23).
- Keep runtime ownership explicit and preserve other active instances (#24).
- User verifies end-to-end (#25). Don't claim "fixed" without their
  confirmation.
- **Never commit without explicit user instruction.** The user runs
  `git status` themselves and asks for commits when ready.
- **Never publish a binary release without following `RELEASING.md`.** Release
  (native) binaries are AGPL-free by construction — there is no emulator core
  in the tree at all. They ship under the project license
  (PolyForm Noncommercial 1.0.0) + `THIRD-PARTY-LICENSES.md` (ymfm BSD-3,
  superzazu MIT, clowncommon ISC, SDL2 zlib) and contain NO ROM / dumps /
  saves / logs. Never ship `GenesisRecomp.exe` — it is a build tool, not a
  release artifact. Package with
  `tools/package_release.py` (it refuses if a ROM/junk slips in) — never zip
  a build folder by hand.

## Pointers

- `PRINCIPLES.md` — full rule set (25 principles).
- `DEBUG.md` — always-on ring inventory + TCP commands.
- `tools/audit_runner_purity.py` — greps shared runner for forbidden
  literals and per-game leakage.
