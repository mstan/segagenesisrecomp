#!/usr/bin/env bash
# build-macos.sh â€” DEFINITIVE macOS build/package script for a recomp game.
#
# macOS counterpart to tools/build-linux.sh and tools/make_release.ps1, with the
# same prod-vs-debug discipline (prod strips the TCP debug server + rings).
#
# Run this ON a Mac (it cannot be built on Linux/Windows). See F:/Recomp/Mac/
# BUILD-ON-MAC.md for prerequisites. It configures + builds with clang, then
# bundles a relocatable <APP_NAME>.app (dylibbundler copies SDL2 in and rewrites
# the install names) and a <APP_NAME>.dmg for distribution.
#
# Usage:
#   bash tools/build-macos.sh                  # prod .app + .dmg (default)
#   bash tools/build-macos.sh --config debug   # debug build (TCP server + rings)
#   bash tools/build-macos.sh --regen          # regen src/gen first
#   bash tools/build-macos.sh --no-package # quick build only
#   bash tools/build-macos.sh --no-dmg         # .app only
#   bash tools/build-macos.sh --arch arm64|x86_64|universal   # default: host arch
#
# Prereqs (Homebrew): cmake, sdl2, dylibbundler, create-dmg (optional).
#   brew install cmake sdl2 dylibbundler create-dmg
set -euo pipefail

# Sourced by a game wrapper after setting its product configuration and REPO.
: "${REPO:?game wrapper must set REPO}"
: "${APP_NAME:?game wrapper must set APP_NAME}"
: "${CMAKE_TARGET:?game wrapper must set CMAKE_TARGET}"
: "${BUNDLE_ID:?game wrapper must set BUNDLE_ID}"
CONFIG="prod"; DO_REGEN=0; DO_DMG=1; DO_PACKAGE=1
ARCH="$(uname -m)"   # arm64 on Apple Silicon, x86_64 on Intel
OUT="$REPO/release-macos"

while [ $# -gt 0 ]; do
  case "$1" in
    --config) CONFIG="$2"; shift 2;;
    --prod) CONFIG="prod"; shift;;
    --debug) CONFIG="debug"; shift;;
    --regen) DO_REGEN=1; shift;;
    --no-dmg) DO_DMG=0; shift;;
    --no-package) DO_PACKAGE=0; shift;;
    --arch) ARCH="$2"; shift 2;;
    --out) OUT="$2"; shift 2;;
    -h|--help) sed -n '2,30p' "$0"; exit 0;;
    *) echo "unknown arg: $1" >&2; exit 2;;
  esac
done
case "$CONFIG" in prod) FLAGS=( "${PROD_CMAKE_FLAGS[@]}" );; debug) FLAGS=( "${DEBUG_CMAKE_FLAGS[@]}" );;
  *) echo "--config must be prod or debug" >&2; exit 2;; esac
if [ "$DO_PACKAGE" = 1 ] && [ "$CONFIG" = debug ]; then
  echo 'Debug builds cannot be packaged; use --no-package for local development.' >&2; exit 2
fi
PROFILE=quick
[ "$DO_PACKAGE" = 0 ] || PROFILE=release
FLAGS+=( -DGENESIS_BUILD_PROFILE="$PROFILE" -DGENESIS_EXECUTION_PROFILE=hle )
[ "$(uname -s)" = "Darwin" ] || { echo "ERROR: run this on macOS." >&2; exit 1; }

case "$ARCH" in
  universal) OSX_ARCHS="x86_64;arm64";;
  arm64|x86_64) OSX_ARCHS="$ARCH";;
  *) echo "--arch must be arm64, x86_64, or universal" >&2; exit 2;;
esac

BUILD="$REPO/build-macos-$CONFIG"
echo "==================== $APP_NAME ($CONFIG, $ARCH) ===================="
cd "$REPO"

RAN_PREBUILD=0
cleanup() { [ "$RAN_PREBUILD" = "1" ] && [ -n "$POSTBUILD_CMD" ] && { echo "[postbuild] $POSTBUILD_CMD"; eval "$POSTBUILD_CMD" || true; }; return 0; }
trap cleanup EXIT

[ "$DO_REGEN" = "1" ] && [ -n "$REGEN_CMD" ] && { echo "[regen] $REGEN_CMD"; eval "$REGEN_CMD"; }
if [ -n "$PREBUILD_CMD" ]; then echo "[prebuild] $PREBUILD_CMD"; RAN_PREBUILD=1; eval "$PREBUILD_CMD"; fi

echo "[1/4] configure"
cmake -S "$REPO" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$OSX_ARCHS" -DGENESIS_RECOMP_ROOT="$ENGINE" "${FLAGS[@]}"
echo "[2/4] build ($CMAKE_TARGET)"
cmake --build "$BUILD" --target "$CMAKE_TARGET" -j"${GENESIS_BUILD_JOBS:-4}"

[ "$DO_PACKAGE" = 1 ] || exit 0
cmake -DGENESIS_RELEASE_BUILD_DIR="$BUILD" -P "$ENGINE/cmake/GenesisRequireRelease.cmake"

BIN="$(find "$BUILD" -maxdepth 3 -type f -name "$CMAKE_TARGET" -perm +111 | head -1)"
[ -n "$BIN" ] || { echo "ERROR: no binary named '$CMAKE_TARGET' under $BUILD" >&2; exit 1; }
echo "      bin: $BIN"

echo "[3/4] bundle $APP_NAME.app"
mkdir -p "$OUT"
APPDIR="$OUT/$APP_NAME.app"
rm -rf "$APPDIR"
# Keep the engine's ROM discovery and launcher arguments outside the packager.
LAUNCHER="$BUILD/genesis-app-launcher.sh"
cat > "$LAUNCHER" <<EOF
#!/bin/sh
DIR="\$(cd "\$(dirname "\$0")" && pwd)"
# Folder the .app sits in (writable, user-facing).
APPDIR="\$(cd "\$DIR/../../.." && pwd)"
export SDL_JOYSTICK_HIDAPI_STEAM=1
cd "\$APPDIR" 2>/dev/null || true
ROM=""
for ext in $ROM_EXTS; do
    [ "\$ext" = "none" ] && break
    for f in "\$APPDIR"/*."\$ext"; do [ -e "\$f" ] && ROM="\$f" && break 2; done
done
if [ "\$#" -eq 0 ]; then
    [ -n "\$ROM" ] && exec "\$DIR/$CMAKE_TARGET" "\$ROM"
    exec "\$DIR/$CMAKE_TARGET" $EXTRA_ARGS
fi
exec "\$DIR/$CMAKE_TARGET" "\$@"
EOF
PACKAGER="$ENGINE/external/shared-cores/recomp-platform-core/macos/package_app.py"
args=(--binary "$BIN" --launcher "$LAUNCHER" --app "$APPDIR"
      --identifier "$BUNDLE_ID" --version "${APP_VERSION:-0.1.0}")
if [ "$DO_DMG" = "1" ]; then
  DMG="$OUT/$APP_NAME-macos-$ARCH.dmg"
  rm -f "$DMG"
  args+=(--dmg "$DMG")
fi
python3 "$PACKAGER" "${args[@]}"
echo "      BUILT: $APPDIR"
if [ "$DO_DMG" = "1" ]; then echo "      BUILT: $DMG"; fi
