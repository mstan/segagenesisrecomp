# Build and package a cartridge title

The engine owns the build, generation and packaging commands. A title supplies
`title.json`: its programs, original ROM identities, source files, features and
release resources. Its CMake file calls `genesisrecomp_add_title` once.

Install CMake 3.24+, Python 3.11+, Git and Ninja. Windows uses MinGW GCC/G++;
put its tools and SDL2 development installation on PATH. Linux uses Clang or
GCC, `pkg-config`, SDL2 and OpenGL development packages. macOS uses Apple Clang
and SDL2. On Windows, select a non-system drive for checkout, build and cache
directories.

### SDL backend

SDL2 is the default backend. `GENESIS_SDL_BACKEND` selects it explicitly
(`-DGENESIS_SDL_BACKEND=SDL2` or `SDL3`); Android and Switch always use SDL2.
The runner and its tests build on both backends. SDL3 needs 3.2.0 or newer;
with no installed package and `GENESIS_SDL3_FETCH` on (the default), CMake
builds the pinned SDL3 release from source, or the source tree in
`GENESIS_SDL3_SOURCE_DIR`. To fetch another release, set both
`GENESIS_SDL3_FETCH_VERSION` and the matching `GENESIS_SDL3_FETCH_SHA256`.
Building SDL3 from source on macOS needs CMake 3.24 or newer.

Runner and test sources include SDL only through `runner/sdl_compat.h`, and
CMake targets link it only through `genesisrecomp_target_sdl()`
(`cmake/GenesisSDL.cmake`). With CMake 3.19 or newer, configure checks what
each target links and stops if it finds one that links both SDL2 and SDL3. The
check does not see imported targets defined in a subdirectory, and it ignores
conditional generator expressions such as `$<$<CONFIG:Debug>:...>`. CMake older
than 3.19 skips the check.

`package_title.py` adds SDL3's licence text to every package of an SDL3 build,
also when SDL3 is linked statically. It takes the text from the source tree
CMake built or from the installed package, and stops if it finds none.

### Compressed inputs

Install stable Rust and Cargo for recipes with Kosinski or Saxman Z80
segments. The preparation tool builds the host binding in the build directory.
Programs declaring `"compression": true` in `title.json` also link the pinned
decoder statically. For MinGW builds install the `x86_64-pc-windows-gnu`
Rust target. No Rust tools are needed to play.

## One tracked build command

From this engine checkout, the command can create a recursive title clone and
build it using the original ROM you provide:

```sh
python tools/build_title.py --title https://github.com/mstan/RocketKnightAdventuresRecomp.git --checkout-dir work/rka --rom "/path/to/original/rka.bin" --build-dir work/build/rka
```

The result is `work/build/rka/bin/RKARecomp` (`.exe` on Windows). The target and
generation prefix come from the title manifest. Open the program, select the
original ROM in the launcher and choose **PLAY**.

To iterate, pass `--title work/rka` and reuse the same build directory. From
inside an existing title checkout, the equivalent command is:

```sh
python segagenesisrecomp/tools/build_title.py --title . --rom "/path/to/original/rka.bin" --build-dir ../build/rka
```

The ROM is read without modification or a source-tree copy. Generated C,
instruction maps and other generated build inputs stay in the build directory.
Changes to the ROM, configuration or recompiler regenerate the affected output
automatically. No title-specific build or regeneration script is needed.

Sibling builds share an engine/compiler cache. `--cache-dir` can select another
shared cache, and ccache is used when installed. `--jobs` defaults to three.

## Several programs in one title

`--program` selects a manifest target. For example, from the Sonic 3 & Knuckles
checkout:

```sh
python segagenesisrecomp/tools/build_title.py --title . --program Sonic3KRecomp --rom "/path/to/original/sonic3k.bin" --build-dir ../build/sonic3k
```

To build all three programs, omit `--program` and repeat `--rom` in manifest
order: Sonic 3, Sonic 3 & Knuckles, Sonic & Knuckles.

```sh
python segagenesisrecomp/tools/build_title.py --title . --rom "/path/to/original/sonic3.bin" --rom "/path/to/original/sonic3k.bin" --rom "/path/to/original/sandk.bin" --build-dir ../build/sonic3-family
```

## Profiles and dependencies

`--profile quick` is the default for development. It uses `-O1`,
without IPO/PGO, and includes diagnostic rings. `--profile review` uses normal
Release optimization with diagnostic rings off. It exposes the narrow
`GENESIS_REVIEW_INTERFACE` capability for companion engines' existing loopback
review controls. Its profile and compiled capability stamp are rejected by
player packaging, including after a cache-only reconfiguration to release.
`--profile release` uses full
optimization and the supported native IPO policy, with diagnostic rings and
reverse-debug instrumentation removed. `CMAKE_BUILD_TYPE=Release` alone does
not select the engine's release profile.

Native 68000 and Z80 execution are the defaults, with their counted interpreters
linked as fallbacks. An explicitly selected `--execution lle` creates the
interpreter reference build. `--execution qa-stop` creates a diagnostic build
that stops on interpreted instructions. The default `hle` build has neither
runtime switching nor stop-on-miss behavior.

`--engine /path/to/segagenesisrecomp` selects a development checkout for
qualification. Distribution builds use the title's committed engine and UI
pins on their default branches, with all source dependencies initialized and
clean.

A program's `netplay: true` enables desktop netplay. Android also requires
`netplay_android: true` in that program's manifest; it defaults to off.
Setting `GENESISRECOMP_NETPLAY=ON` alone cannot enable an Android program
without that declared capability.

Custom VGM playback uses Game_Music_Emu as a replaceable dynamic library. The
owned fork's committed revision must include the source correction that routes
PCM/DAC writes through Nuked YM2612 channel 6, so its enable, stereo and mute
controls apply. The engine must pin that default-branch revision before an
optimized release is built. `GENESIS_GME_SOURCE_DIR` is a development
qualification override; it does not replace the committed release dependency.

## Optimized Windows and Linux packages

Fetch the source repositories' current default branches before preparing a
release. Build the clean title checkout with its committed dependency pins and
the named release profile. From the Rocket Knight Adventures checkout:

```sh
python segagenesisrecomp/tools/build_title.py --title . --rom "/path/to/original/rka.bin" --build-dir ../build/rka-release --profile release
python segagenesisrecomp/tools/package_title.py --title title.json --build-dir ../build/rka-release --platform windows --output ../packages/RocketKnightAdventuresRecomp-windows-x64.zip
```

Run the corresponding Linux build and package on a Linux host:

```sh
python segagenesisrecomp/tools/build_title.py --title . --rom "/path/to/original/rka.bin" --build-dir ../build/rka-release --profile release
python segagenesisrecomp/tools/package_title.py --title title.json --build-dir ../build/rka-release --platform linux --format appimage --output ../packages/RocketKnightAdventuresRecomp-linux-x86_64.AppImage
```

`--format tar` creates a portable Linux tarball with a `run.sh` entrypoint.
For a multi-program title, pass the same `--program` selection to both commands;
an AppImage contains exactly one selected program.

Use a build-only Python environment containing the pinned
[release requirements](../tools/release/requirements.txt). Titles declaring
Python content converters build native helpers from their entrypoints and
explicit resource lists. Players need neither Python nor a compiler. If those
build dependencies live in another interpreter, pass
`--tools-python /path/to/build-python` to the packager. Linux AppImage cover
conversion also uses Pillow in the packaging interpreter.

Packaging refuses quick, diagnostic and LLE trees. It checks the clean source
identities, exact engine/UI pins and default-branch lineage. The payload comes
from explicit manifest resources plus shared launcher assets, notices and the
native runtime dependency closure. A decoded instruction map distinguishes
compiled game instruction bytes from embedded cartridge data; asset files and
converter binaries receive no instruction-code exemption. Known build/input
paths, ROMs, BIOS images, saves, recordings and build junk cannot be release
resources.

Entries in `distribution.resources` declare `source` and `destination` paths.
For curated text such as a release README, `substitute_version: true` replaces
`@VERSION@` with the manifest version. An optional `programs` list limits a
resource to the named program targets.

Archive contents are read back and checked before replacing an existing output
when `--replace` is requested. Private audit results and checksums stay under
`build/package-reports`; the archive's `SOURCE.json` contains source identities
and hashes without build-machine paths. The command creates the package and
does not publish a GitHub release.

## Companion machine providers

`genesisrecomp_add_title` also hosts engines which reuse Genesis hardware.
Existing manifests default to `"machine": "genesis"` and keep their current
source/generation path. A companion title declares an engine-owned CMake
provider in the top-level `machine_providers` array, its UI dependency in `ui`
(default `recomp-ui`), and a `machine` name on each program. Providers contain
mechanism in the companion engine; title repositories declare data and hooks.
Providers live in the engine's `cmake` directory. A companion engine must
contain the configured Genesis checkout and be a pinned title submodule; an
arbitrary title dependency or a title-owned provider is rejected. Recursive
Git builds require a tracked provider. Source archives may configure without
Git metadata, but release packaging requires clean Git checkouts and verifies
every link from the title through the companion to Genesis on default history.
The Genesis `state` block is rejected for companion machines, which own their
build-bound state identity; this also keeps their input scan inside the engine.

For machine `NAME`, the provider registers two functions:

- `genesisrecomp_machine_NAME(program_json original_rom)` returns `runner`,
  `generated`, `generated_DIR`, `generated_TARGET`, `generated_ROM` and
  `generated_CODE_MAP` in its parent scope. The last value identifies the
  machine's input/code description for packaging; its format belongs to the
  machine's release-image adapter.
- `genesisrecomp_machine_NAME_target(target program_json)` adds that machine's
  includes, libraries and source properties. It runs before the shared runner
  requirements, so a board can declare a Z80 recipe while using its own bus.

The standard function still creates the target, applies the shared build and
execution profiles, attaches recomp-ui and its Mods page, stages cover/brand
and declared resources, records source provenance and stages Windows runtime
libraries. A program may declare `brand` alongside its required `cover`.
Companion native Z80 catalogs use the existing `CATALOG_ONLY` path; the
companion bus must supply the runtime ABI and counted fallback. No second
launcher builder or packaging command is needed.

`build_title.py --input NAME=PATH` passes an original companion input as
`GENESIS_BUILD_INPUT_NAME`. For example, the 32X provider consumes `BIOS`, a
directory or archive of original firmware images. Inputs are never modified.
Machine providers must validate their declared input identities and put all
splits and generated catalogs in the build tree. `--rom` still selects the
original cartridge. The quick/release and hle/lle/qa-stop selections remain
shared engine properties.
Named `--input` paths are validated before configuration. They are currently
supported by desktop machine providers only; Android rejects this argument
instead of silently ignoring it.

`runner/app_launcher.*` is the common settings/bindings bridge used by
`runner/main.c` and companion applications. Machines supply GameInfo identity,
input checks and supported capabilities, call the real window launcher, then
finish preferences after their own Play/session handling. Fixed controller
capabilities disable the per-player pad selector. `app_config_machine_mods`
composes the same built-in controls with the preloaded-mod host; callers pass
only supported widescreen/interpolation capabilities. Companions which lack
unfiltered output or the controller state-menu flow use
`app_config_machine_mods_supported` to omit those controls too. Existing Genesis
callers retain their original controls and order.

Development machines share `runner/frame_history.*` and `FrameRecord`; a board
fills the common snapshot fields and its CPU data in the existing game-data
tail. The build profile includes the store in development and leaves it out
of release builds. Genesis keeps its existing query protocol and snapshots.

`CMAKE_RUNTIME_OUTPUT_DIRECTORY` can select another output folder for incremental review builds while a prior application remains open.

Companion providers emit a build-tree `machine-instructions` JSON manifest as
`generated_CODE_MAP`: original input paths, sizes, SHA-256 identities and roles
(cartridge/BIOS), plus emitted per-processor instruction maps. Map lines bind
an original input name and byte offset to the exact instruction guard bytes;
they are derived from generated catalogs, never whole image ranges.

Generated step modules no longer embed expected instruction words. Call each
`PREFIX_bind_image(bytes, size)` once with its verified original input slice,
before applying mods or constructing the first machine. Expected words live in
independent mutable guard storage; restarts and state loads must not refresh it
from a patched image. Until binding, a null entry pointer makes nonempty modules invalid.
Instruction lengths stay in the existing entry metadata, without parallel
flat arrays. Existing per-step exact-word comparisons remain unchanged.

Packaging does not scan package contents for original bytes. It refuses only
a staged member that is an original input (whole-file SHA-256) or has a
cartridge/disc image file type, and any build-machine path.
The Windows packager strips staged PE images and records both packaged and
unstripped build hashes; build outputs are not changed by packaging.
It never strips a PE that carries data past its sections and COFF symbol
table (a frozen converter's archive, an installer payload, a signature):
strip would drop it. Every bundled helper program must then match its
build output byte for byte, a frozen converter's embedded archive must be
whole, and a converter whose `python_tools` entry lists `self_check`
arguments (for example `["--help"]`) must answer them with exit status 0.
