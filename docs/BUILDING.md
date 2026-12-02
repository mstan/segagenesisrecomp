# Build a cartridge title

Windows builds use MinGW GCC/G++ and Ninja. Install those tools, CMake, Python,
Git and SDL2 in the same MinGW installation. Linux and macOS use their native
toolchain, Ninja and SDL2.

The engine owns the build command and profiles. A title supplies its source,
target, generation prefix and original ROM; the command reads that ROM directly
without changing it. For example, from a checkout of this engine:

```sh
python tools/build_title.py --title https://github.com/mstan/RocketKnightAdventuresRecomp --checkout-dir work/rka --rom /path/to/original/rka.bin --prefix rka --target RKARecomp --build-dir work/build/rka
```

This makes a recursive clone and builds `work/build/rka/bin/RKARecomp` (`.exe`
on Windows). To iterate, pass `--title work/rka` to reuse the checkout and the
same build directory. `--engine /path/to/engine` selects a development checkout.
Sibling builds share `work/build/engine-cache`; `--cache-dir` can name another
shared cache. ccache is used when installed. Windows builds stage SDL2 and its
runtime dependencies beside the program using the shared dependency walker.

`--profile quick` is the default for development and review. It uses `-O1`,
without IPO/PGO, and includes diagnostic rings. `--profile release` keeps the
compiler's full optimization and the engine's supported native IPO policy;
diagnostic rings and reverse-debug instrumentation are removed. Distribution
packages must use the release profile. Compiler source, build and toolchain
paths are mapped to portable names in both profiles.

Native 68000 execution is the default. The interpreter remains linked and
counted for unresolved targets. `--execution lle` selects the
whole-program interpreter reference build; `--execution qa-stop` selects a diagnostic build
that stops on interpreted instructions. The default `hle` build has neither
runtime switching nor a stop-on-miss option.

The ROM is a build input and a player-selected runtime input. Do not package it
with a game, and do not package generated C. Game data read by the program comes
from the player's original image at runtime.
