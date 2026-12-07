# Releasing — compliance requirements (READ BEFORE PUBLISHING ANY BINARY)

This checklist describes cartridge-runner packages. For Sega CD, follow
[CD setup and packaging](docs/SEGA_CD_SETUP.md#package-a-standalone-release)
and the consuming game's release process, such as
[Sonic CD's Windows/AppImage packaging](https://github.com/mstan/SonicCDRecomp/blob/main/RELEASING.md).
CD packages require their own runtime notices and external owned BIOS/disc
inputs; Sonic CD's strict native target has no interpreter fallback.

**Release (native) binaries are AGPL-free.** They run the clean-room own
backend: recompiled 68K, own VDP/bus/machine scheduler, ymfm FM (BSD-3),
superzazu Z80 (MIT), clean-room SN76489, SDL2 (zlib), clowncommon helpers
(ISC, vendored). The native target also bundles the shared recomp-ui pre-boot
launcher UI — Dear ImGui (MIT), stb_image / stb_truetype (public domain),
tinyfiledialogs (zlib), Lato font (OFL-1.1), all permissive. As of 2026-07-27
there is no emulator core in the tree at all, so this is true by construction
rather than by enforcement.

Release binaries therefore ship under the project's own license
(**PolyForm Noncommercial 1.0.0**, `LICENSE.md`) plus the permissive
third-party notices — NOT under AGPL.

The retired clownmdemu oracle and cycle-probe targets exist only in Git
history. Current validation uses the clean-room interpreter, synthetic
harnesses, and recomp-vs-interpreter co-simulation.

## Hard checklist — ALL must be true before publishing a binary

1. **Right targets.** A game package contains its declared native game programs
   and content converters, never `GenesisRecomp.exe` or a `*_cosim.exe`. Native
   CPU paths retain the linked, counted interpreter fallback. The recompiler
   has its own separate tool-package contract below.
2. **License.** The project license (`LICENSE.md`, PolyForm Noncommercial
   1.0.0) is inside the zip as `LICENSE`.
3. **Attribution.** `THIRD-PARTY-LICENSES.md` is in the zip (ymfm BSD-3,
   superzazu MIT, clowncommon ISC, minicoro Unlicense/MIT-0 (LuaCoco MIT asm),
   SDL2 zlib, plus the launcher deps —
   Dear ImGui MIT, stb_image/stb_truetype public-domain, tinyfiledialogs zlib,
   Lato OFL-1.1 — full texts ship with the vendored components). The `assets/`
   folder (fonts/ + img/) ships next to the exe so the launcher can load.
   Windows packages also carry `licenses/windows/`: for every bundled DLL and
   the statically linked MinGW-w64 runtime, the owning MSYS2 package's own
   licence files plus `packages.tsv` (package, version, source package). The
   packager reads them from the build toolchain's package database and refuses
   a DLL that is not an unmodified file of an installed MSYS2 package (other
   than engine-owned build products with their own notices, such as libgme).
   Package Windows releases with the MSYS2 MinGW toolchain.
4. **No ROM, no dumps, no junk.** The zip contains **no** `*.bin/*.gen/*.smd`
   (ROM), `ramdump*`, `*_save_*.bin` / `savestate*` / `*.srm` (saves),
   `*.log`, or `*.map`. Users bring their own ROM.
5. **Optimized release profile.** Build with `--profile release` through the
   shared title entry. Quick is the development default and cannot ship.
   The packager verifies both the configured profile and the actual binary's
   optimized/HLE marker with developer tracing, reverse debug and cosim off.
   [Replayable player feedback](docs/PLAYER_FEEDBACK.md) is a production
   feature and stays enabled by default. Never package recordings or their
   sidecars; the packager rejects `*.replay*` and `*.sav`. The guide and
   `tools/replay_diagnostic.py` handle only the Genesis runner's report format,
   so they ship only when a selected program is a Genesis machine program
   (title.json `machine` absent or `genesis`). Companion-machine titles such as
   32X document their own report format in their README; the packager refuses
   the engine's Genesis-only copies for them.
6. **README** states: bring-your-own-ROM, the project license, and where the
   source lives.

## Do it mechanically — never zip a build folder by hand

Build and package from the title's clean recursive default-branch checkout.
The manifest declares programs and resources; the engine assembles the runtime
closure and notices. Never zip a build folder:

```
python segagenesisrecomp/tools/build_title.py --title . \
    --rom /path/to/original.bin --build-dir /path/to/build --profile release
python segagenesisrecomp/tools/package_title.py --title title.json \
    --build-dir /path/to/build --platform windows --output /path/to/Game.zip
```

For multiple programs, provide one original image per manifest program in its
declared order, or use the same `--program` selection for build and package.
Windows ZIPs may contain multiple programs; Linux AppImages select one.
Package on the target host with its pinned converter-build dependencies as
described in [BUILDING.md](docs/BUILDING.md#optimized-windows-and-linux-packages).

Packaging-only fixes do not require rebuilding unchanged game code. A clean
engine default checkout may run its `tools/package_title.py` against the
existing build. `SOURCE.json` records that packaging tool commit separately
from the exact title/engine/UI commits compiled into the program. The original
build source checkouts and their pins must remain clean and unchanged.

## Check a release tree before handing it in

Run the packager's check-only mode before every hand-in of a release tree,
including on the unmerged pull-request heads that produced it:

```
python segagenesisrecomp/tools/package_title.py --title title.json \
    --build-dir /path/to/build --platform windows --check-only \
    --report /path/to/check/package-check.json
```

It runs every check a packaging run performs and reports all failures in one
list (JSON plus a `.txt` summary beside it) instead of stopping at the first.
Commits that are not yet on their default branch are listed separately as
refused until merged; everything else is still checked. It writes no package
and deletes its scratch stage. Exit status: 0 when a packaging run would
succeed apart from those unmerged commits, 2 when anything else fails, 1 when
the check itself cannot finish. A packaging run stays exactly as strict.
`--scratch DIR` puts the stage and verified copies of the originals on a faster
disk.

An exceptions file is review metadata, usually written after a check fails;
it needs no rebuild. `--exceptions-commit SHA` (package or check-only) reads it
from a title commit on the default branch (check-only lists an unmerged one)
that descends from the build's title commit and changes only the exceptions
file or Markdown since; anything else refuses. SOURCE.json names both commits.

The original-content rule "covers assets a program carries and uses; guard/compare values are not findings and never hold a draft" (owner, 2026-12-05).
Every confirmed range is classed identity, guard, reviewed (the title's `release-exceptions.json`: file pattern, matched on the file name unless it holds a `/`, SHA-256 of the exact bytes, length, reason) or original-content, which fails; any range over 64 bytes fails whatever its class.

## Quick pre-publish audit

- Review the packager's source identities, binary-quality check, runtime
  dependency closure, embedded-data report and final archive checksum.
- Cartridge tables and other game assets are read from the player's image.
  Genuine decoded instruction bytes and complete, independently sourced
  numeric library constants have separate attribution in the report.
- Confirm the archive includes the declared title resources, launcher assets,
  README/docs, notices and `SOURCE.json`; it contains no images, saves,
  recordings or private build paths.
- Preserve accepted gameplay and audio results. Archive preparation does not
  create another gameplay or listening gate.

## Standalone Windows recompiler tool

The current `GenesisRecomp` target uses the clean-room timing model and links
no emulator core; the historical AGPL restriction no longer applies (see
`LICENSING.md`). Build `recompiler/CMakeLists.txt` in Release from the tagged
engine source with the pinned `m68k-recomp-core` initialized. Package the
executable separately using `tools/package_release.py --kind recompiler`.
Include its actual non-OS DLL closure, `LICENSE.md` as `LICENSE`,
`THIRD-PARTY-LICENSES.md`, a tool-specific README and exact source/build metadata.
Do not put game runners, ROMs, generated game code or launcher assets into this
tool archive. Verify `GenesisRecomp.exe --help` and regenerate a qualified
private cartridge fixture with the extracted tool before publication.

## Historical licensing

Until 2026-06-10 every release statically linked clownmdemu/clownz80 and was
therefore an AGPL-3.0 combined work (see git history of this file for the
old requirements — past releases published under those terms stay AGPL).
The own-backend migration (engine `dev-genesisrecomp-runners` →
`declown-headers`) replaced every AGPL component in the release path and
then removed the last compiled AGPL headers.
