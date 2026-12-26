# Start a Genesis game integration

This guide is for a developer creating a port with the framework. The tools
are ordinary command-line programs; no AI assistant is required. To play an
existing port, choose it from the [game list](../README.md#games) and follow
that game's release instructions.

This page covers the cartridge pipeline. For Sega CD / Mega-CD, start with
[Set up a Sega CD recomp](SEGA_CD_SETUP.md): it covers the released Sonic CD
reference project, owned BIOS/disc inputs, Main/Sub 68000 and Z80 catalogs,
and the work required to integrate another CD title. Sega CD's released native
runner has a separate build and stops on missing generated instructions.

## 1. Set up one toolchain

For Windows x64, install Git for Windows and the MSYS2 MinGW64 GCC/G++,
CMake, Ninja and SDL2 packages. Put the MinGW64 bin directory on PATH in
PowerShell; check `git --version`, `cmake --version` and `gcc --version`.

Keep the workspace, generated output and temporary files on your development
drive. Replace the paths below with yours:

```powershell
New-Item -ItemType Directory -Force D:\GenesisDev\Temp | Out-Null
$env:TEMP = 'D:\GenesisDev\Temp'
$env:TMP = $env:TEMP
Set-Location D:\GenesisDev
git clone --recurse-submodules https://github.com/RetroPortingToolKit/segagenesisrecomp.git
Set-Location segagenesisrecomp
cmake -S recompiler -B build/recompiler -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/recompiler --parallel 3
```

The compiler is `build\recompiler\GenesisRecomp.exe`.

## 2. Start with a separate game project

Use your own unmodified cartridge dump. Check whether a port already exists
before creating another. Keep game-specific configuration, source and assets
in that game's repository, with the framework pinned as a submodule.

Declare the programs, sources and resources in `title.json`, then call the
engine's `genesisrecomp_add_title` function from the title's CMake file. The
[shared build guide](BUILDING.md) describes the tracked build command.
Your new `game.toml` must describe your game's ROM identity, discovered routines,
dispatch and bank/data behavior. A Sonic configuration does not automatically
describe another 68000 game. The
[disassembly guide](DISASSEMBLIES.md) explains how verified labels and
annotations feed that analysis.


## Describe the game project

In the separate game's repository root, write its community metadata with the
engine's small metadata command. Supply the game's actual name rather than
guessing it from a filename:

```powershell
python segagenesisrecomp/tools/write_recomp_json.py .recomp.json `
  --game "My Game" --project MyGameRecomp --rom 'D:/ROMs/My Game.bin'
```

Commit `.recomp.json` with the game project. This uses the open
[recomp.board specification](https://recomp.fyi/spec): it records the original
system, toolchain, game name and input SHA-1, without copying ROM data or local
paths. Add `--region` or `--serial` only when you know that release's values.
New files start at `exploring`; update the status and other metadata as the
project progresses. Running the command again only fills missing fields and
keeps maintainer-written values, including supported revisions.

## 3. Generate and integrate the host

From your game folder, run the compiler you built, pointing it at your ROM
and configuration:

```powershell
& D:\GenesisDev\segagenesisrecomp\build\recompiler\GenesisRecomp.exe `
  'D:\ROMs\My Game.bin' --game game.toml --output-dir generated
```

Generated C is one part of the port. The consuming game's CMake and adapter
must connect it to the runner, define frame execution, provide ROM checking
and handle the title's runtime integration. Current game repositories show
the complete builds. Keep generated files in ignored output directories;
fix analysis or runtime behavior instead of hand-editing emitted functions.

## 4. Validate the stock game first

Choose one short route: cold boot, title selection, first gameplay scene.
Compare input, scenery, collision, scrolling, audio and transitions against
the original game in a trusted emulator. Record passed, failed and untested
checks. A title screen is not a campaign validation.

Keep the interpreter fallback available for unresolved targets while you
establish correct behavior. Read the [framework test instructions](../README.md#running-framework-tests)
and current game-specific test scripts for repeatable checks.

Add widescreen, party play or imported campaigns only after that baseline.
Each needs its own visibility, state and compatibility rules. Imported ROM
content requires explicit converters and verified source identities; a
different ROM filename is not a supported content variant. The player's
ROMs, converted packs, saves and generated assets stay local.

For multiplayer, use the [netplay contract](NETPLAY.md). For shipping, read
[RELEASING.md](../RELEASING.md) and include the required third-party notices.
The framework is beta, while each game's feature and platform coverage must
be stated separately.
