# Visual Remix

Visual Remix is an optional presentation adapter for
[recomp-remix-api](https://github.com/RetroPortingToolKit/recomp-remix-api).
A remix changes the finished picture only. It is off by default twice over: the
adapter is not compiled unless a build asks for it, and a build that has it does
nothing until a player enables a remix package on the Mods page.

## Building

```cmake
set(GENESIS_ENABLE_VISUAL_REMIX ON CACHE BOOL "Visual Remix adapter")
```

or `-DGENESIS_ENABLE_VISUAL_REMIX=ON`.

The option needs the `external/shared-cores/recomp-remix-api` submodule. It is
not needed for any other build. If it is missing, configuring stops with the
command to run:

```sh
git submodule update --init external/shared-cores/recomp-remix-api
```

A build without the option contains none of the adapter and needs no extra
checkout. With the option, `cmake/GenesisVisualRemix.cmake` adds
`runner/video/genesis_remix.c` to each program the shared runner build entry
reconciles, and one of three implementations is linked at build time:

| Setting | Linked | Effect |
| --- | --- | --- |
| (default) | `recomp-remix-api::stub` | No core. An enabled remix package prints one notice and the game runs normally. |
| `GENESIS_REMIX_USE_SAMPLE_CORE=ON` | `recomp-remix-api::sample_core` | Small public CPU sample, for tests. |
| `RECOMP_REMIX_CORE_DIR=<path>` | the core at that path | A separately distributed core. A wrong path stops configuring. |

Configuring prints which one was chosen, for example
`Genesis Visual Remix linked: recomp-remix-api::stub`. There is no runtime
library loading, no search path, no environment variable and no `settings.ini`
key of its own.

## Packages

A remix is a data-only preloaded package (see `PRELOADED_MODS.md`): the usual
`manifest.toml` plus a `remix.json` (and its data files) next to it, as
described in recomp-remix-api's `docs/REMIX_PACKAGE_FORMAT.md`. The manifest
names the trusted plugin `segagenesisrecomp.visual_remix`:

```toml
[[feature]]
id = "visual-remix"
name = "Visual Remix"
group = "Display"
default_enabled = false

[[plugin]]
feature = "visual-remix"
id = "segagenesisrecomp.visual_remix"
```

The usual package rules apply unchanged: the target must match the game ID and
the original cartridge's SHA256, the package carries no code, and the player's
choice is the ordinary `[mods.preloaded/<package>/<feature>]` section written
by the Mods page. It applies at the next game start. An executable built
without the adapter keeps the feature off, shows "This build does not include
the plugin this mod needs." on its Mods row and prints that sentence once at
startup instead of ignoring the package. The remix core checks the `game_id`
inside `remix.json` (the title's `GameSpec.short_name`) again and fails closed
on a malformed file, an unsupported version or a path that leaves the package.
A refused package is one `[genesis_remix]` log line. The mod runtime also
keeps the reason for the Mods page and prints it as its usual `[mods]` line.

## What the adapter does

- With no remix package enabled: nothing is created, logged, allocated or
  observed. There is one null check before a simulation tick chooses its pixel
  sink and one at present time.
- With a package enabled: the finished ARGB picture is copied and handed to
  the core at present time, and the core's picture is shown in place of the
  frame texture. The color model lookup is not applied to a remixed picture;
  fitting, aspect and the scale filter still apply. While the runtime menu is
  open the plain picture is shown.
- For the native picture (320x224, 256x224 and the 240 line modes) the adapter
  also lists what the picture is made of. Each finished row is shown to the
  adapter, read-only, while the VDP still holds the state the row was drawn
  from:
  - sprites, walked with the renderer's rules (link order, the 80 or 64 entry
    table, the per-row sprite and pixel limits unless the player turned them
    off, the X = 0 mask), each with its oriented pixels and the pixel-only
    `hash64` the package format keys on. Depth is link order, and `priority`
    is the sprite's own priority bit;
  - three planes: plane A with the window (layer 0), plane B (layer 1) and the
    composed sprite plane (layer 2), drawn by the renderer's own
    `gvdp_capture_scanline` on a private copy of the VDP. Depth is the fixed
    hardware order; no layer is guessed to be a HUD.

  A picture gets no list when the description would not be exact: a widened
  picture, interlace mode 2, a sprite table, pattern or picture mode that
  changed while the picture was drawn, or a title that draws its own sprites,
  tiles, pattern banks or palette lines. A title with its own scanline hooks
  is compared row by row with the machine's picture: a sprite is listed only
  where every pixel under it is the machine's, and the planes only when the
  whole picture is. The plane list is also left out when
  internal-resolution rendering is on, because that feature owns the same
  capture path. The core then gets the plain frame.
- The VDP and the renderer are not changed. The existing scanline sinks, host
  sprite callbacks and raster job capture keep running exactly as before.

## Limits and safety

- Presentation only. Nothing here writes guest memory, advances a device, or is
  saved in a state. Game logic, saves, frame hashes and diagnostics see the
  unmodified picture.
- Netplay: the frontend never observes or remixes a picture while a network
  session is active, so a match always presents the plain picture.
- Everything runs on the main thread, which also runs the simulation tick and
  presents the picture.
- If the core loses its GPU device, the adapter logs
  `[genesis_remix] Visual Remix disabled after GPU device loss. Running normally.`
  once, drops the remix and keeps presenting the normal picture.
- `genesis_remix_format_build_version` appends the linked core's tag to a
  version text (`1.2.3+<tag>`). With no core it returns the caller's own
  text. The runner shows no build version of its own today, so nothing calls
  it yet.
- The plane list has no per-tile priority, and sprite colors are the normal
  brightness colors at the first row a sprite is drawn on.
- Sega CD is not covered. The Sega CD engine (segacdrecomp) reuses this mod
  catalog but presents its picture through its own path, which has no remix
  hook. Only programs built from this runner's `main.c` have one.
- The adapter is this project's code under its PolyForm Noncommercial license.
  The interface, stub and sample core are MIT. A core named by
  `RECOMP_REMIX_CORE_DIR` is linked into the executable, so a distributed
  build must only use a core whose license allows that.
- Packages are bundled with a title like every other preloaded package. On
  Android a package read from APK assets has no directory, so a remix there is
  refused.

## Tests

`tests/runtime/visual_remix.cmake` adds these when the option is on:

- `visual_remix_capture_0` and `visual_remix_capture_1`: a recording core and
  the real VDP renderer, for both plane implementations. Sprite list and
  planes against the renderer's own picture, the sprite limits, no list for
  other pictures or mid-picture changes, device loss, shutdown order, and that
  the VDP, the input frame, host sprite callbacks and raster jobs are left
  alone.
- `visual_remix_adapter`: the implementation the build links. With the stub:
  the notice path and untouched version text. With the sample core: the public
  sample pack, malformed, missing and mismatched packages. With
  `RECOMP_REMIX_CORE_DIR`: the same adapter against that core.
- `visual_remix_mods_*`: the whole route through the real preloaded mod
  runtime: nothing enabled, enabled, turned off again, an executable that does
  not provide the plugin, another cartridge image and a pack for another game.
