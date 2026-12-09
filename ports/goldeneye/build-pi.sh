#!/usr/bin/env bash
# build-pi.sh - cross-build the GoldenEye port for Raspberry Pi Zero 2 W
# (Cortex-A53, AArch64, SDL2 + OpenGL ES). See PI-BUILD.md for host setup.
#
#   ./build-pi.sh                       configure + build into ./build/pi-arm64
#   BUILD_DIR=/some/dir ./build-pi.sh   override the build dir
#   BUILD_TYPE=RelWithDebInfo ./build-pi.sh
#   EXTRA_CFLAGS="-DFOO=1" ./build-pi.sh
#   ./build-pi.sh clean                 remove the build dir
#
# Output: $BUILD_DIR/ge007.aarch64
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$(pwd)"

SRC_DIR="${SRC_DIR:-$ROOT/work/goldeneye-pc-port}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/pi-arm64}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(nproc)}"
TRIPLE=aarch64-linux-gnu
LIBDIR="/usr/lib/$TRIPLE"
CPU_FLAGS="-mcpu=cortex-a53"

if [ "${1:-}" = "clean" ]; then
  rm -rf "$BUILD_DIR"; echo "cleaned $BUILD_DIR"; exit 0
fi

for t in cmake $TRIPLE-gcc $TRIPLE-g++; do
  command -v "$t" >/dev/null || { echo "missing tool: $t (see PI-BUILD.md)" >&2; exit 1; }
done
for f in "$LIBDIR/libSDL2.so" "$LIBDIR/libGLESv2.so" "$LIBDIR/libz.so" /usr/include/SDL2/SDL.h; do
  [ -e "$f" ] || { echo "missing arm64 dev file: $f (see PI-BUILD.md)" >&2; exit 1; }
done

# -O2 matches the project's own default (RelWithDebInfo minus -g); no -DNDEBUG
# so any assert() in the shims behaves like the reference builds.
FLAGS="-DUSE_GLES=1 $CPU_FLAGS -I/usr/include/$TRIPLE/SDL2 -I/usr/include/$TRIPLE ${EXTRA_CFLAGS:-}"

mkdir -p "$(dirname "$BUILD_DIR")"   # the configure log lives next to BUILD_DIR

export PKG_CONFIG_LIBDIR="$LIBDIR/pkgconfig:/usr/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR=/

cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DCMAKE_C_COMPILER=$TRIPLE-gcc \
  -DCMAKE_CXX_COMPILER=$TRIPLE-g++ \
  -DCMAKE_ASM_COMPILER=$TRIPLE-gcc \
  -DCMAKE_C_COMPILER_TARGET=aarch64 \
  -DCMAKE_CXX_COMPILER_TARGET=aarch64 \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DROMID=ntsc-final \
  -DSDL2_INCLUDE_DIR=/usr/include/SDL2 \
  -DSDL2_LIBRARY="$LIBDIR/libSDL2.so" \
  -DZLIB_INCLUDE_DIR=/usr/include \
  -DZLIB_LIBRARY="$LIBDIR/libz.so" \
  -DGL_LIBRARY="$LIBDIR/libGLESv2.so" \
  -DCMAKE_C_FLAGS="$FLAGS" \
  -DCMAKE_CXX_FLAGS="$FLAGS" \
  -DCMAKE_C_FLAGS_RELEASE="-O2" \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2" \
  2>&1 | tee "$BUILD_DIR.configure.log"
grep -q "Target arch: aarch64 (64bit=TRUE)" "$BUILD_DIR.configure.log"

cmake --build "$BUILD_DIR" -j"$JOBS"
file "$BUILD_DIR/ge007.aarch64"
