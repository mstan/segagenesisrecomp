# Android builds

Android uses the shared SDL runner and recomp-ui launcher. A title provides
`android/game.gradle` metadata, artwork and its own content-converter hooks.
The engine supplies the Genesis import converter, activity setup, button map
and host translators. The pinned recomp-platform-core supplies the Android
application module, touch overlay, system Back, document picker and SDL host.
SDL2 is a pinned submodule.

Install Java 17+, CMake 3.24+, Ninja, a host C compiler, Android platform/build
tools 35 and NDK 27.1.12297006. The compression library requires Rust with
the matching target installed (aarch64-linux-android for arm64-v8a). Windows host tools use MinGW. Clone the title
recursively. Supply its original supported BIN cartridge; no ROM is packaged.

```sh
python segagenesisrecomp/tools/build_title.py \
  --title . --platform android --rom /path/to/original.bin \
  --prefix sonic2 --target SonicTheHedgehog2Recomp \
  --build-dir /path/to/build/android-sonic2 --android-sdk "$ANDROID_HOME" \
  --android-abi arm64-v8a --jobs 3
```

For the Sonic 3 family choose `--android-mode sonic3`, `sandk` or `sonic3k`,
with the corresponding prefix, original cartridge and program target.
Only that cartridge is configured; other cartridge images are unnecessary.
Other declared ABIs are `armeabi-v7a` and `x86_64`. Platform qualification
must be stated per built artifact; declaring an ABI is not a device Pass.

The command builds all host translators, downloads checksum-verified Gradle
8.11.1 into its shared cache and emits an APK under
`<build-dir>/gradle/outputs/apk`. The default quick/debug app uses a separate
`.qa` application ID. It preserves the installed player application's data. Use
`--profile release --android-qa` for optimized device review. This keeps
a separate .platformqa ID and uses local test signing with Release native code.
Set build, cache and temporary directories to the desired non-system drive.
Java, Gradle, Android, Python and compiler outputs use those task directories.

`--profile release` selects optimized native code with debug rings off. The
release packaging task verifies the actual native CMake caches and refuses
quick, development, LLE or missing caches. Production signing is optional for
local assembly: set `GENESIS_SIGNING_PROPERTIES` to a private properties file
containing `storeFile`, `storePassword`, `keyAlias` and `keyPassword` when
signing is authorized. Keep credentials outside source control. An unsigned
or locally built APK does not authorize release publication.

On the device, select the original cartridge once and open the launcher.
Mods which need donor media use the Android document picker and convert it
inside the application. Select a CUE and its BIN files together, or one
self-contained supported disc archive. Touch gameplay controls yield to the
launcher and runtime menu; system Back opens or leaves that menu.

Build success does not establish device input, sound, picker or import
behavior. Use the owner's individual review results for acceptance.
