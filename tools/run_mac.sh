#!/bin/sh
# Build and launch the macOS desktop build (used for testing the UI without a Switch).
#   tools/run_mac.sh            real Rust core (rust/)
#   YOMI_STUB=1 tools/run_mac.sh   C++ stub core with canned data and local test images
# Extra arguments go to the app (see src/app/main.cpp: -d, --reader, --mode).
set -e
cd "$(dirname "$0")/.."
PKG_CONFIG_PATH="$(brew --prefix libarchive 2>/dev/null)/lib/pkgconfig:$PKG_CONFIG_PATH"
export PKG_CONFIG_PATH
# Desktop keyboard -> gamepad mapping (X/Y/A/D/Z/C/-/=), kept as a patch on the borealis submodule.
if git -C library/borealis apply --check ../../patches/borealis-desktop-keys.patch 2>/dev/null; then
    git -C library/borealis apply ../../patches/borealis-desktop-keys.patch
fi
if [ -n "$YOMI_STUB" ]; then BUILD=build-mac-stub; OPTS="-DYOMI_STUB_CORE=ON"; else BUILD=build-mac; OPTS="-DYOMI_STUB_CORE=OFF"; fi
[ -f $BUILD/CMakeCache.txt ] || cmake -B $BUILD -DPLATFORM_DESKTOP=ON -DCMAKE_BUILD_TYPE=Debug $OPTS
cmake --build $BUILD -j10
A=$BUILD/Comicat.app/Contents
mkdir -p "$A/MacOS"
cp tools/mac/Info.plist "$A/Info.plist"
cp $BUILD/Comicat "$A/MacOS/Comicat"
cd $BUILD && exec ./Comicat.app/Contents/MacOS/Comicat "$@"
