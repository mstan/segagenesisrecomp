# Switch development builds

The engine uses the title manifest and the original cartridge image to build
one program at a time. The developer machine runs the same M68K and Z80
translators used for Android. The Switch runs the compiled program.

Install devkitPro with devkitA64, libnx, switch-sdl2, switch-glad and
switch-mesa, plus CMake, Ninja, Python and a native C/C++ toolchain.
Use Rust with the aarch64-unknown-none target for games that use shared
compression. On Windows use devkitPro MSYS2 CMake and Ninja with a native
Windows Python interpreter for host tools. Set DEVKITPRO to the SDK directory for nonstandard installs.
Initialize the engine submodules and use a title with Switch-capable recomp-ui.

From the engine checkout, substitute the desired title, program, ROM and build
directory in this example.

```sh
python tools/build_title.py --platform switch --title ../SonicTheHedgehog2Recomp \
  --engine . --program SonicTheHedgehog2Recomp --rom /path/to/sonic2.bin \
  --profile release --execution hle --build-dir /path/to/build --jobs 5
```

The build prints the staged folder under `sd-*/switch/<program>`.
Copy the program directory and its contents into the SD card's `switch`
folder. Keep the original ROM separate and select it in the launcher.
Use a separate SD folder for review to preserve existing saves and settings.
Switch packaging excludes desktop tools and the desktop netplay transport.
