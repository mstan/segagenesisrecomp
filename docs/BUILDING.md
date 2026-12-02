# Build and package a cartridge title

The engine owns the build, generation and packaging commands. A title supplies
`title.json`: its programs, original ROM identities, source files, features and
release resources. Its CMake file calls `genesisrecomp_add_title` once.

Install CMake 3.24+, Python 3.11+, Git and Ninja. Windows uses MinGW GCC/G++;
put its tools and SDL2 development installation on PATH. Linux uses Clang or
GCC, `pkg-config`, SDL2 and OpenGL development packages. macOS uses Apple Clang
and SDL2. On Windows, select a non-system drive for checkout, build and cache
directories.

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

`--profile quick` is the default for development and review. It uses `-O1`,
without IPO/PGO, and includes diagnostic rings. `--profile release` uses full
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
