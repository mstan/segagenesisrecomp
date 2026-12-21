<p align="center">
  <img src="logo.png" alt="Genesis Recomp" width="640" />
</p>

# Genesis Recomp

Game runners include default-on [replayable player feedback](docs/PLAYER_FEEDBACK.md)
for bug reports, including settings, active mods, inputs, and state checks.

**[Windows x64 recompiler tool v0.1.2](https://github.com/mstan/segagenesisrecomp/releases/tag/v0.1.2)**
includes `GenesisRecomp.exe`, its license/notices and usage instructions. Game
runners and their launcher assets are distributed by the title projects below.

**A beta static-recompilation framework for the Sega Genesis / Mega Drive.**
The cartridge pipeline translates 68000 code into
native C and supplies a shared VDP, audio, bus, scheduler and Z80 runtime,
with an interpreter fallback for unresolved cartridge targets. Each game
owns its input identity and integration.

See [building a cartridge title](docs/BUILDING.md) for the shared build command,
MinGW setup, quick/release profiles and named execution builds.

**Sega CD / Mega-CD support lives in [segacdrecomp](https://github.com/mstan/segacdrecomp).**
That separate engine pins this repository for shared Genesis hardware and host
code. Start there for Sega CD engine builds and game integration.

The Sonic trilogy, Sonic CD and Rocket Knight Adventures show what that enables:
**adaptive ultrawide stages, modern controls, mods, multiplayer, save states
and rewind**, with different feature limits for each game.

**[Choose a game](#games)** · **[Start a cartridge integration](docs/GETTING_STARTED.md)** · **[Set up a Sega CD recomp](https://github.com/mstan/segacdrecomp#build-and-use)**
— command-line tools and source code, with no AI required.

## Games

These public projects use the shared framework. Beta describes the framework;
the widescreen renderers and imported campaigns remain experimental. This
snapshot was checked against public source/release notes on **21 October
2026**, with development-only work labeled separately.

| Game | Project / downloads | Features and scope |
|---|---|---|
| *Sonic the Hedgehog* | [SonicTheHedgehogRecomp](https://github.com/mstan/SonicTheHedgehogRecomp) · [downloads](https://github.com/mstan/SonicTheHedgehogRecomp/releases) | Optional adaptive/16:9/21:9/32:9 stage renderer, expanded objects/HUD, save states and rewind. |
| *Sonic the Hedgehog 2* | [SonicTheHedgehog2Recomp](https://github.com/mstan/SonicTheHedgehog2Recomp) · [downloads](https://github.com/mstan/SonicTheHedgehog2Recomp/releases) | Adaptive ultrawide, character/party mods, rollback netplay and experimental independent online cameras. Version 0.9.0 adds six local/online campaign seats; direct LAN remains two peers. |
| *Sonic CD* | [SonicCDRecomp](https://github.com/mstan/SonicCDRecomp) · [0.0.1 downloads](https://github.com/mstan/SonicCDRecomp/releases/tag/v0.0.1) | Original US CD programs, strict native Main/Sub 68000 and Z80, recomp-ui, adaptive stage widescreen, FM/PSG/PCM/CD audio and backup-RAM saves. Windows/Linux x64; users supply the qualified disc and BIOS. |
| *Sonic 3*, *Sonic & Knuckles*, *Sonic 3 & Knuckles* | [Sonic3AndKnucklesRecomp](https://github.com/mstan/Sonic3AndKnucklesRecomp) · [downloads](https://github.com/mstan/Sonic3AndKnucklesRecomp/releases) | Three cartridge targets, custom adaptive/ultrawide renderer; the combined target adds optional Sonic 1/2/Megamix campaigns and Mighty/Shadow. |
| *Rocket Knight Adventures* | [RocketKnightAdventuresRecomp](https://github.com/mstan/RocketKnightAdventuresRecomp) · [downloads](https://github.com/mstan/RocketKnightAdventuresRecomp/releases) | Adaptive scenery/actors across seven stages, remappable input, visual save browser and rewind. |

### Sonic 1–3 in widescreen

The game-owned renderers expand stage scenery, object visibility and HUD
placement. **Adaptive** follows the live window; fixed 16:9, 21:9 and 32:9
views are also available. They do not establish whole-game correctness at
every width. Enable Widescreen in each game's **Mods** page.

<table>
  <tr><td><img src="docs/assets/games/sonic-1-ultrawide.png" alt="Sonic 1 Green Hill in 32:9, with expanded terrain and visible enemies" width="100%"><br><sub><b>Sonic the Hedgehog</b> — Green Hill at 32:9.</sub></td></tr>
  <tr><td><img src="docs/assets/games/sonic-3-ultrawide.png" alt="Sonic 3 and Knuckles Angel Island in 32:9, with additional stage scenery" width="100%"><br><sub><b>Sonic 3 &amp; Knuckles</b> — Angel Island at 32:9.</sub></td></tr>
</table>

### Sonic 2: a party of six

Version 0.9.0 extends party play to **six actors**:
Sonic, Tails, Knuckles, Amy, Mighty and Shadow. Optional imported characters
need the exact source ROMs or converted packs described by the game; no donor
assets are distributed. This screenshot is from the development build used to
validate that work. See the game's release notes for the qualification limits.

<p align="center">
  <img src="docs/assets/games/sonic-2-six-player.png" alt="Sonic 2 development party with Sonic, Tails, Knuckles, Amy, Mighty and Shadow enabled in Emerald Hill" width="800">
  <br><sub><b>Six-character Sonic 2 party.</b> Development validation screenshot for the version 0.9.0 campaign work.</sub>
</p>

### Sonic 3: Sonic 1 + 2 + 3, then Megamix

The combined S3K target offers independent, default-off **Sonic 1 stages**,
**Sonic 2 stages**, **Sonic Megamix stages**, **Mighty** and **Shadow** mods.
Enabled Sonic 1/2 campaigns precede native S3K, with Megamix last. Characters
can be enabled separately from their stage pack. Supply and convert the
required source ROMs locally; Megamix content uses the supported v3 donor.

Progress retains native-compatible SRAM and an addon journal. Imported
campaign state currently excludes quickstates, rewind and netplay. See
[stage-pack setup and credits](https://github.com/mstan/Sonic3AndKnucklesRecomp/blob/main/docs/STAGE_PACKS.md)
and [Megamix gameplay and validation](https://github.com/mstan/Sonic3AndKnucklesRecomp/blob/main/docs/MEGAMIX_STAGE_PACK.md)
for what has actually been exercised.

### Sonic CD: original programs on the Sega CD backend

<p align="center">
  <img src="docs/assets/games/sonic-cd-wide.png" alt="Sonic CD Palmtree Panic with original HUD and expanded stage scenery" width="800">
  <br><sub><b>Sonic CD</b> — Palmtree Panic with adaptive stage widescreen.</sub>
</p>

[Sonic CD 0.0.1](https://github.com/mstan/SonicCDRecomp/releases/tag/v0.0.1)
ships a Windows ZIP and Linux AppImage. Supply your own **US Sonic CD disc**
and **US Model 1 v1.10 Sega CD BIOS**; the launcher remembers their paths.
The game opens windowed with normal audio. F1/Esc opens recomp-ui; supported
normal stages expand with the window, while special stages keep their
original centered projection. Saves use original backup RAM. This release
does not include the cartridge runner's save-state/rewind UI or netplay.

The [validation ledger](https://github.com/mstan/SonicCDRecomp/blob/main/docs/VALIDATION.md)
records 70 stage/time variants, seven boss completions, eight special stages,
ending/credits, save boundaries and independent visual comparisons, with
explicit coverage limits. See [CD setup](docs/SEGA_CD_SETUP.md) for supported
inputs, a source build and the reusable backend's integration boundaries.

### Rocket Knight Adventures: Sparkster across a wider world

<p align="center">
  <img src="docs/assets/games/rocket-knight-wide.png" alt="Sparkster fights the tank boss on a suspension bridge in adaptive widescreen" width="800">
  <br><sub><b>Rocket Knight Adventures</b> — adaptive bridge battle.</sub>
</p>

The Widescreen mod offers **Adaptive (fit window)** and fixed views, with a
choice between original and viewport-based enemy activation. The original
view remains available when the mod is off. Stage and boss coverage is
documented by the game project.

Screenshot provenance and version boundaries are recorded in
[the showcase sources](docs/SHOWCASE_SOURCES.md).

## Status

| Feature | Status | Notes |
|---------|--------|-------|
| 68K frontend | Active | Shared decoder, validator, discovery, and emitter from `m68k-recomp-core` |
| Runtime fallback | Cartridge runner | Clean-room Tier-3 interpreter handles supported cartridge static-dispatch misses; Sonic CD's native runner stops on misses |
| Runtime hardware | Active | Own VDP, bus, scheduler, YM2612, SN76489, and Z80 integration |
| Function discovery | Evidence-driven | Static analysis plus disassembly and runtime evidence declared by `game.toml` |
| Validation | Local | Synthetic harnesses, boot/regression scripts, and recomp-vs-interpreter cosim |
| Cartridge Z80 static recompilation | Default for HLE | Engine-generated guarded cartridge programs with counted interpreter fallback; see [docs/Z80_STATIC_RECOMP.md](docs/Z80_STATIC_RECOMP.md) |
| Widescreen injection | Per game | Current status and remaining conversions are in [WIDESCREEN_ISSUES.md](WIDESCREEN_ISSUES.md) |
| Local rewind | Active | rbengine snapshots of the complete machine, with a paused filmstrip and branch trimming |
| Sega CD hardware/runtime | Separate engine | [segacdrecomp](https://github.com/mstan/segacdrecomp) owns Main/Sub coordination, Word RAM, CDD/CDC/DMA, stamp graphics, PCM/CDDA and backup RAM. |
| Sega CD native execution | Released consumer | Sonic CD 0.0.1 executes Main/Sub 68000 and Z80 natively; see [CD setup and scope](docs/SEGA_CD_SETUP.md) |

The save-state and rewind controls below apply to the cartridge runner.
Sonic CD 0.0.1 uses original backup-RAM saves and its own recomp-ui controls.

The in-game save-state browser opens with **F7** or **Back/View + RB**; use
arrows or the D-pad to select a slot, **Enter/A** to load, **S/X** to save,
and **Esc/B** to cancel. **F8** or **Back/View + right-stick click** opens
rewind. In its filmstrip, Left goes back, Right moves toward the present,
Enter/A restores, and Esc/B cancels. The guest and audio pause while either
overlay is open. Save-state files remain `native_save_1.bin` through
`native_save_9.bin`; thumbnail sidecars are optional. Shift+F1–F9 still
saves directly. Hold F1–F6 or F9 for 1.5 seconds (set by `load_hold`, below) to load; Ctrl+F7/F8 uses
the same hold for slots 7/8. On a 3-button controller, LB saves slot 1 and
holding RB loads it. A “Loading State...” notice and progress bar appear
during the hold. Releasing early, losing focus or opening a menu cancels it;
each completed press loads once and requires release before another load.
A small message in the bottom left corner reports each save and load for two
seconds (“Saved slot 1”, “Nothing saved in slot 3”).
Both overlays are unavailable during netplay.

![Save-state browser in Air Diver](docs/assets/save-state-browser-airdiver.png)

The launcher's Rewind settings control whether snapshots are kept, ring
depth, and capture interval. `settings.ini` also accepts `[rewind]` keys
`enabled`, `depth` (4–240 slots), and `interval` (1–60 guest frames).
Defaults are 60 slots every 6 frames, about six seconds at 60 Hz.

### Settings file and rapid fire

The cartridge runner keeps its settings in `settings.ini`, a plain
`[section]` / `key = value` file next to the executable (or in the folder
`GENESIS_USER_DIR` names). The launcher and the in-game **Esc** menu write it
when they close; a missing file or key keeps the default. Edit it while the
game is closed, because a running game rewrites it from its own settings.

![Esc menu in Air Diver — the rows whose values settings.ini keeps](docs/assets/esc-menu-airdiver.png)

| Section | Holds |
|---------|-------|
| `[video]`, `[audio]` | Window scale, fullscreen, filtering, internal resolution, widescreen, frame pacing, performance overlay; volume and output rate |
| `[menu]` | Esc menu dimming and opacity, the cheats master switch, fullscreen cursor hide delay |
| `[launcher]`, `[rewind]` | Skip-launcher; rewind on/off, depth and interval |
| `[controller.states]` | Hotkeys: save/load state, state browser, rewind, fast forward, menu, fullscreen; `load_hold`; `slot` (the STATE SLOT, 1-9, that save/load and the F7 browser use) |
| `[rapid_fire]` | Rapid-fire rate per button |
| `[input.p1]` … `[input.p6]` | Per player: device, pad type, deadzone, key and controller bindings, rapid-fire switches |

Keys are stored as SDL scancode numbers and controller bindings as
`button:N` or `axis:N:+/-`.

**Load-state hold time.** `load_hold` in `[controller.states]` is how long, in
seconds, a load-state key or button must be held before the "Loading
State..." bar fills and the state loads. It takes a decimal number from 0 to
10 (0 loads at once), default 1.5:

```ini
[controller.states]
load_hold = 0.75
```

**Rapid fire.** The Esc menu's **Controls** section has **RAPID FIRE A**,
**B**, **C**, **X**, **Y** and **Z** under the Z binding. Each switch belongs
to the player chosen at the top of the section. While a button with rapid
fire on is held, it reads pressed from the first frame, then alternates
released and pressed. It works with both keyboard and controller. X, Y and Z
need the 6-button pad type. A switch that is on is saved as
`rapid.<Button> = 1` in that player's `[input.pN]` section. The rates are
presses per second, 1–30, default 10, one per button and shared by all
players:

```ini
[rapid_fire]
A = 10
B = 10
C = 10
X = 10
Y = 10
Z = 10

[input.p1]
rapid.B = 1
```

At 60 frames per second, 30 alternates every frame and 10 holds 3 frames on
and 3 off. Input scripts and debugger (TCP) input are not repeated.

### Frame pacing and the performance overlay

**GRAPHICS > FRAME PACING** in the Esc menu (settings.ini `[video]`
`pacing_mode`) chooses how frames reach the display. A change applies at
once.

| Mode | What it does | Best for |
|------|--------------|----------|
| `vrr` (default) | The high-resolution timer paces the game at its own rate (59.94 fps NTSC) with vsync on | G-Sync / FreeSync displays. On a fixed-rate display vsync bounds it, as before |
| `vsync` | Each game frame is shown for a whole number of refreshes (1 at 60 Hz, 2 at 120 Hz, 4 at 240 Hz) when the refresh is within 2% of a multiple of the game's rate; the game then runs on the display's clock (60.00 instead of 59.94 fps) and the audio rate control absorbs the difference. Any other refresh is paced as `vrr` | Fixed-rate 60/120/240 Hz displays |
| `timer` | The timer alone, vsync off | Lowest latency; may tear |

The log says what was chosen, for example `[frame pacing] display 120 Hz:
vsync lock, 2 refreshes per frame`. If vsync turns out not to block, the lock
is dropped and the timer takes over. `presentation_rate` interpolation is not
used while a vsync lock is active.

While a game is paced, its main thread runs at Windows priority 15. Controller
software such as BetterJoy runs at 14 and would otherwise push the game off its
core while the pad is in use. Fast forward uses the normal priority.

**F10** or **GRAPHICS > PERFORMANCE OVERLAY** (`perf_overlay`) shows a card
in the corner set by **OVERLAY POSITION** (`perf_overlay_position`: 0 top
left, 1 top right, 2 bottom left, 3 bottom right). It shows:

- FPS and frame time
- the 1% and 0.1% lows and hitches per minute, over the last 3600 frames
- game speed
- milliseconds of sound buffered (and how often it ran dry)
- the pacing mode
- a graph of the last 300 frame times (0-50 ms, lines at 16.7 and 33.3 ms)
- a log-scale histogram of the last minute

![Performance overlay in Air Diver](docs/assets/perf-overlay-airdiver.png)

A frame over 1.5 frame periods (25 ms) is a hitch. Whether or not the card is
shown, each hitch is written to `console.log` with that frame's stages, for
example `[perf] hitch: 31.8 ms at frame 1773 (events 1.6, emulate 0.4, audio
0.0, host 0.0, wait 12.0, present 17.7) sound 34 ms buffered`. A summary line
is written at exit.

**F12** saves the current picture as the port's title screen: a PNG in a
`.titlescreen` folder inside the port's own folder, named after that folder.
Each press overwrites the file. **Ctrl+F12** dumps the
sound and chip trace rings (`chip_ring.txt`, `snd_ring.txt`) for debugging.

```ini
[video]
pacing_mode = vrr
perf_overlay = 1
perf_overlay_position = 1
```

## What's In This Repo

| Directory | Purpose |
|-----------|---------|
| `recompiler/` | Genesis-specific CLI, ROM parser, and TOML configuration loader |
| `external/m68k-recomp-core/` | Shared 68000 decoder, validator, discovery, and code-emission profiles |
| `external/z80-recomp-core/` | [Shared Z80 generated-code ABI and verified instruction semantics](https://github.com/mstan/z80-recomp-core) — pinned submodule shared with SMS/GG Recomp |
| `runner/` | Clean-room runtime, debugger, audio, video, input, and netplay integration |
| `tests/` | Synthetic framework fixtures and optional decoder tools with explicit inputs |
| `components/sonic/` | Opt-in Sonic-family diagnostic frame format shared by title adapters |
| `<game build>/generated/<prefix>/` | Ignored output regenerated from the ROM, config, and current recompiler |

Game-specific adapters, ROM addresses/layouts, mods, campaign formats, assets,
disassembly pins and game tests belong in the consuming game repository.
These live in the Sonic 1, Sonic 2, Sonic 3 family, Rocket Knight Adventures
and Puyo Puyo title repositories. Each title declares its source files and
resources in `title.json` and calls the engine's `genesisrecomp_add_title`
function. The shared engine provides reusable opt-in interfaces.
`genesisrecomp_add_generated_sources` accepts an absolute caller-owned game
directory; legacy engine-relative paths remain supported for other consumers.

## How It Works

### Cartridge games

The Genesis CLI loads a ROM and `game.toml`, then invokes the Genesis profile in
`m68k-recomp-core`. Discovered 68K routines become C functions operating on the
shared `M68KState` and runtime bus. Generated dispatch code falls back to the
clean-room interpreter for supported dynamic targets that were not statically
materialized.

Key recompiler features:
- **`addq.l #4,sp` early-exit detection**: Pre-scans each function for stack pointer adjustments. Emits local `_sp_popped` counter so `rts` propagates returns through the caller's post-JSR check via `g_rte_pending`.
- **Dispatch table accessor generation**: `game_dispatch_table_size()` and `game_dispatch_table_addr()` enable runtime interior label detection.
- **Per-instruction cycle estimation**: Emitted costs come from the clean-room
  MC68000 timing model in the shared Genesis profile, so generation has no
  emulator dependency.

### Sega CD games

The CD pipeline generates native catalogs for the original BIOS, Main/Sub
program loads and Z80 code variants. Instruction-byte guards distinguish
overlays and modified code at the same address. The native machine runs
those programs against coordinated CPU/device clocks, Word RAM ownership,
raw-sector/CD audio delivery and backup RAM. Missing executed variants stop
the native runner; separately named diagnostic probes support offline
discovery. The consuming game owns its supported inputs, program recipe,
presentation and packaging. See [CD setup](docs/SEGA_CD_SETUP.md).

## Cloning

```bash
git clone --recursive https://github.com/mstan/segagenesisrecomp.git
```

The recursive clone checks out the shared 68000, Z80, netplay, and Sonic
disassembly submodules. See [DISASSEMBLIES.md](docs/DISASSEMBLIES.md) for
ROM-verified annotation regeneration and headless Ghidra imports.
There is no emulator-core or AGPL dependency in the repository.

For Sega CD, follow [segacdrecomp's build and integration instructions](https://github.com/mstan/segacdrecomp#build-and-use).
The Sega CD engine pins its Genesis dependency and required CPU cores. The
Genesis CLI and `game.toml` workflow above describe cartridge integration.

## Platform Support

The cartridge runner builds and runs natively on **Windows (MinGW)**, **macOS (Apple
Silicon & Intel)**, and **Linux**. The cooperative game-fiber scheduler is
backed by the shared minicoro assembly context switch via
`runner/fiber_compat.{h,c}`; SDL2 handles windowing, rendering, audio, and
`SDL_GameController` gamepads on all platforms. See the
[SonicTheHedgehogRecomp](https://github.com/mstan/SonicTheHedgehogRecomp)
README for per-platform build steps. Android packaging and runtime support
are shared by the engine; see [Android builds](docs/ANDROID.md).

Sonic CD 0.0.1 is qualified on **Windows x64** and **Linux x86_64**. Its Linux
AppImage requires glibc 2.39+ (Ubuntu 24.04 baseline) and Python 3. CD macOS
builds and other BIOS/disc revisions are not qualified by that release.

## Building the Recompiler

The recompiler is C11 and builds with CMake and a C toolchain.

```bash
cd recompiler

# Windows (MinGW GCC/G++ and Ninja on PATH)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 3

# macOS / Linux (Ninja)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
```

## Running Framework Tests

The ROM-independent harnesses can be configured directly:

```bash
cmake -S tests -B build/tests
cmake --build build/tests --config Release
ctest --test-dir build/tests -C Release --output-on-failure
```

`l1_decoder_test` is built but not registered with CTest. It accepts explicit
instruction-fixture and image inputs; its default fixture is the handwritten
three-instruction example under `tests/fixtures/neutral/`. Its `--help` output
documents the arguments.

## Regenerating Output

From the engine checkout root:

```bash
recompiler/build/GenesisRecomp /path/to/original/game.bin --game /path/to/title/game/game.toml --output-dir build/generated
```

On Windows the compiler has the `.exe` suffix. The manual command writes
ignored files under `build/generated/`. Normal game CMake
builds isolate them under that build tree's `generated/<prefix>/` directory
and rebuild whenever the ROM, game config, discovery inputs, annotations,
recompiler, or generation options change. Generated C is deliberately not
tracked in Git.

## Building and Running the Game

See **[SonicTheHedgehogRecomp](https://github.com/mstan/SonicTheHedgehogRecomp)** for build instructions, controls, and known issues.

## Audio & Video Enhancements (opt-in)

The runner ships an optional **verified-enhancement shadow** layer: quality-of-life
audio/video improvements that run *alongside* the authentic hardware emulation
without ever replacing it as ground truth. The governing rule (see
[`docs/SHADOW_ENHANCEMENTS.md`](docs/SHADOW_ENHANCEMENTS.md)):

- The authentic (canon) path stays the authoritative output **and** the verify
  oracle — the shadow is never ground truth.
- The shadow is continuously diff-checked against canon and substitutes **only
  after a proven correlation window**.
- It **reverts loudly** (logs `[AUDIO-SHADOW] DEGRADED …`) the instant it stops
  matching.
- It is **off by default**. With it off, output is byte-identical to the raw
  hardware emulation (the `[FBHASH]` framebuffer hash, PNG dumps, and WAV capture
  all stay on the raw canon). Worst case when on is "you see/hear authentic
  hardware output," and it cannot mask a recompiler bug because the canon path it
  shadows is still the thing being diffed.

All options are environment variables, default OFF:

| Variable | Values | Effect |
|----------|--------|--------|
| `GENESIS_SCREEN` | `raw` (default), `crt`, `trinitron`, `composite`, `linear` | Present-time color model. `raw` reproduces the existing 9-bit→ARGB8888 expansion bit-identically. The others map the Genesis 9-bit (BGR 3-3-3) gamut through a CIE color core (panel primaries → sRGB via Bradford + sRGB OETF): `crt` = generic SMPTE-C phosphor + γ≈2.4 + lifted black, `trinitron` = Sony P22-ish primaries, `composite` = gentler γ + higher black floor, `linear` = clean linear-light reference. Per-pixel color only — it does **not** synthesize composite/RF spatial artifacts (dot crawl, cross-color, NTSC blur). |
| `GENESIS_AUDIO_SHADOW` | `0` (default) / `1` | Arms the YM2612 FM shadow. A second `ymfm` chip is fed the identical register-write stream as the canon chip but rendered with a **relaxed output low-pass** (near-passthrough) instead of the aggressive filter canon uses to match the reference — preserving the cleaner, less-aliased high end. Gain is identical; the verifier substitutes the FM stereo samples only once proven. The SN76489 (PSG) path is untouched. |
| `GENESIS_FM_LADDER` | unset (default) / `off` | When `off`, the FM shadow renders through ymfm's **`ym3438`** chip — the same FM engine without the YM2612's DAC "ladder" discontinuity (the ~7-LSB crossover gap around zero, i.e. the audible low-level crunch). This is the later CMOS Genesis FM revision that fixed it; no hand-rolled correction curve. Requires `GENESIS_AUDIO_SHADOW=1`. Verifier-policed like any other enhancement. |

Example (all on):

```bash
GENESIS_AUDIO_SHADOW=1 GENESIS_FM_LADDER=off GENESIS_SCREEN=crt \
    ./Sonic3KRecomp sonic3k.bin
```

These are present-time/runtime only and link no clownmdemu — they are part of
the AGPL-free native runtime and safe to ship. To wire them into a game build,
add `runner/audio/audio_shadow.c`, `runner/audio/fm_shadow.cpp`, and
`runner/video/color_lut.c` to that game's source list (the `video/` and
`external/ymfm/src` include dirs are already present). See
[`docs/SHADOW_ENHANCEMENTS.md`](docs/SHADOW_ENHANCEMENTS.md) for the full design,
verifier algorithm, and integration points.

### Widescreen integration

Current public games expose game-owned widescreen mods with adaptive and
fixed aspect choices. The old `GENESIS_WIDESCREEN` column-expansion path is
a development interface, not a description of every current renderer.
Each game owns its streaming, visibility, camera and HUD policies; menus
and special screens can use different presentation rules.

See the [game list](#games) and per-title renderer guides for current
behavior. [WIDESCREEN_ISSUES.md](WIDESCREEN_ISSUES.md) retains the migration
history and older injection work. The shared plane-batching experiment is
documented separately in [ENGINE_VDP_BATCHING.md](docs/ENGINE_VDP_BATCHING.md).

#### Disassembly sources

The optional widescreen builds are produced from these community Sega Genesis
disassemblies (build-time sources only — the shipped binaries are recompiled C,
and the 4:3 path reassembles byte-identically to the canonical ROMs):

- **Sonic the Hedgehog** — [Sonic Retro `s1disasm`](https://github.com/sonicretro/s1disasm)
- **Sonic the Hedgehog 2** — [Sonic Retro `s2disasm`](https://github.com/sonicretro/s2disasm)
- **Sonic 3 & Knuckles** — [Sonic Retro `skdisasm`](https://github.com/sonicretro/skdisasm)

With thanks to the Sonic Retro community for maintaining these disassemblies.

## Headless capture

Any game built on the runner can record exactly what its window presents, with
no visible window, audio device or desktop input:

```text
Game.exe rom.bin --input-script in.txt --capture-out frames --capture-size 1920x1080     --capture-from 600 --capture-to 3299 --capture-wav out.wav --exit-at-frame 3300
```

- `--capture-out DIR` writes `frame_%06u.png` (numbered from 0) for game frames
  `--capture-from`..`--capture-to`, every `--capture-every` frames. The hidden window's
  drawable is `--capture-size WxH`, so widescreen, HD and presentation mods render as in a window.
- `--capture-wav FILE` writes the mixed output (raw ~223.7 kHz PCM, rate in the header) from
  `--capture-from`; resample to 48 kHz when packing video.
- `--input-script FILE` accepts frame-indexed lines `<frame> [P<n>:]BUTTONS` (`-` releases;
  `RIGHT+A`); each line replaces that player's held buttons. The `WAIT/HOLD/PRESS` forms still work.
- `--load-state FILE` starts from a saved state. The run is unpaced; `--exit-at-frame N` stops it
  and a `[capture]` summary line is printed on exit.

## Key Files

| File | Purpose |
|------|---------|
| `external/m68k-recomp-core/profiles/genesis/code_generator.c` | Genesis 68K → C emitter and timing profile |
| `external/m68k-recomp-core/common/m68k_decoder.c` | Shared 68K instruction decoder |
| `recompiler/src/game_config.c` | Genesis `game.toml` loader and validation |
| `runner/include/genesis_runtime.h` | Shared interface: `M68KState`, `g_rte_pending`, `g_early_return`, bus access |
| `<game build>/generated/<prefix>/*_partNN.c` | Ignored build output containing generated functions |
| `<game build>/generated/<prefix>/*_dispatch.c` | Ignored build output containing the dispatch table |
| `<title>/game/game.toml` | Title-owned configuration, discovery inputs and optional transforms |
| `<title>/title.json` | Programs, source files, opt-in components and distribution resources |

## License

For this project's code covered by the [PolyForm Noncommercial License](LICENSE.md),
[PERMISSIONS.md](PERMISSIONS.md) grants standing permission for voluntary
donations, sponsorships, and advertising revenue, including support for broader
development initiatives. Payment must not buy access to the software, games
built with it, or their updates, features, or game content, including early access.

Matthew Stanley has authority from the relevant copyright holders to grant
these permissions for the project's PolyForm-covered code. Third-party
components and code explicitly licensed under other terms retain those terms.

[PolyForm Noncommercial 1.0.0](LICENSE.md) — free for non-commercial use.
Third-party notices are collected in
[THIRD-PARTY-LICENSES.md](THIRD-PARTY-LICENSES.md).

---

<p align="center">
  <sub><b>R.A.I.D. — Retro AI Development</b> · a Discord for AI-assisted retro reverse-engineering, decomp &amp; recomp</sub>
</p>

<p align="center">
  <a href="https://discord.gg/Ad9BwSzctP"><img src=".github/raid-discord.png" alt="Join the Retro AI Development (R.A.I.D.) Discord" width="200"></a>
</p>
