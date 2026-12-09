#!/bin/sh
# Builds the GoldenEye port (GoldenPi + PiDen overlay) on an x86_64 Ubuntu/Debian PC.
#
#   build.sh --cross  OUTDIR [ROM]     aarch64 program for the Pi Zero 2 W (tools/pc-build.sh goldeneye calls this
#                                      and packs the result)
#   build.sh --native OUTDIR           x86_64 program with the same OpenGL ES 2 code path, for fast iteration and
#                                      tests on the PC (run it with --gl-version 2.0es and
#                                      MESA_GLES_VERSION_OVERRIDE=2.0 under xvfb-run; see ports/goldeneye/PIDEN-OVERLAY.md)
#
# 1. fetches GoldenPi at the pinned commit (no history) into OUTDIR/work/GoldenPi
#    (GOLDENPI_URL overrides the repository, e.g. a local checkout at the pin)
# 2. copies PiDen's overlay (ports/goldeneye/) over it; the overlay wins. Then the PiDen bridge (bridge/), the
#    overlay's piden.cmake hook and the overlay's small patches to GoldenPi's src/ (ports/goldeneye/patches/)
# 3. builds (cmake; --cross with the overlay's build-pi.sh, GLES 2, -mcpu=cortex-a53)
# Writes OUTDIR/ge007.aarch64 (--native: OUTDIR/ge007.x86_64), OUTDIR/prepare-assets/ (the ROM converter) and
# OUTDIR/features (the word `net` when the online code is built in, see ports/goldeneye/features).
# No ROM is needed to build. Nothing from a ROM goes into the output. JOBS (default 3) limits the compile jobs.
# Output: progress lines on stdout; one line on stderr and exit status 1 on failure.
set -eu

PIN=4400cc882da9f18a257b1d185e218f16d50fdb5a
URL=${GOLDENPI_URL:-https://github.com/munden/GoldenPi.git}
HERE=$(cd "$(dirname "$0")" && pwd)
OVERLAY=$HERE/../../ports/goldeneye
BRIDGE=$HERE/../../bridge
JOBS=${JOBS:-3}

die() { echo "goldeneye: $*" >&2; exit 1; }
say() { echo "$*"; }

MODE=${1:-}
case "$MODE" in --cross|--native) ;; *) sed -n 2,7p "$0" >&2; exit 2 ;; esac
[ -n "${2:-}" ] || { sed -n 2,7p "$0" >&2; exit 2; }
[ "$(uname -m)" = x86_64 ] || die "$MODE is for an x86_64 PC"
[ -d "$OVERLAY/work/goldeneye-pc-port/port" ] || die "the overlay $OVERLAY is incomplete"
[ -f "$BRIDGE/piden_bridge.c" ] || die "the bridge $BRIDGE is missing"
for t in git cmake make patch bash; do
    command -v "$t" >/dev/null 2>&1 || die "missing tool: $t (run: sudo tools/host-setup.sh)"
done
if [ "$MODE" = --cross ]; then
    for t in aarch64-linux-gnu-gcc aarch64-linux-gnu-g++; do
        command -v "$t" >/dev/null 2>&1 || die "missing tool: $t (run: sudo tools/host-setup.sh)"
    done
    for f in /usr/lib/aarch64-linux-gnu/libSDL2.so /usr/lib/aarch64-linux-gnu/libGLESv2.so /usr/lib/aarch64-linux-gnu/libz.so; do
        [ -e "$f" ] || die "missing arm64 development file: $f (run: sudo tools/host-setup.sh)"
    done
else
    for f in /usr/lib/x86_64-linux-gnu/libSDL2.so /usr/lib/x86_64-linux-gnu/libGLESv2.so /usr/lib/x86_64-linux-gnu/libz.so /usr/include/GLES2/gl2.h; do
        [ -e "$f" ] || die "missing x86_64 development file: $f (sudo apt install libsdl2-dev libgles-dev zlib1g-dev)"
    done
fi

mkdir -p "$2"
OUT=$(cd "$2" && pwd)
W=$OUT/work/GoldenPi
P=$W/work/goldeneye-pc-port

if [ "$(git -C "$W" rev-parse HEAD 2>/dev/null || true)" != "$PIN" ]; then
    rm -rf "$W"
    mkdir -p "$W"
    say "downloading GoldenPi ($PIN)"
    git -C "$W" init -q
    git -C "$W" remote add origin "$URL"
    git -C "$W" fetch -q --depth 1 origin "$PIN" || die "cannot download GoldenPi from $URL"
    git -C "$W" checkout -q FETCH_HEAD || die "git checkout failed"
    [ "$(git -C "$W" rev-parse HEAD)" = "$PIN" ] || die "downloaded the wrong GoldenPi commit"
fi
[ -d "$P/src" ] || die "the GoldenPi checkout does not have work/goldeneye-pc-port"

# copy a tree, touching only files whose content differs (keeps the incremental build incremental)
sync_tree() {
    ( cd "$1" && find . -type f ) | while IFS= read -r f; do
        if ! cmp -s "$1/$f" "$2/$f" 2>/dev/null; then
            mkdir -p "$(dirname "$2/$f")"
            cp -p "$1/$f" "$2/$f"
        fi
    done
}

say "applying the PiDen overlay"
sync_tree "$OVERLAY" "$W"
mkdir -p "$P/port/piden"
for f in piden_bridge.c piden_bridge.h; do
    cmp -s "$BRIDGE/$f" "$P/port/piden/$f" 2>/dev/null || cp -p "$BRIDGE/$f" "$P/port/piden/$f"
done
# the bridge is compiled by the overlay's piden.cmake (a separate target: GoldenPi's include path shadows libc headers)
grep -q 'piden.cmake' "$P/CMakeLists.txt" || printf '\ninclude("${CMAKE_SOURCE_DIR}/port/piden/piden.cmake")\n' >> "$P/CMakeLists.txt"
if [ -d "$OVERLAY/patches" ]; then
    for pf in "$OVERLAY"/patches/*.patch; do
        [ -f "$pf" ] || continue
        if patch -p1 -R --dry-run -s -d "$P" < "$pf" >/dev/null 2>&1; then continue; fi   # already applied
        patch -p1 -N -s -d "$P" < "$pf" || die "patch $(basename "$pf") does not apply to the pinned GoldenPi"
    done
fi

if [ "$MODE" = --cross ]; then
    say "compiling for aarch64 (GoldenPi takes a while)"
    if ! ( cd "$W" && JOBS=$JOBS BUILD_DIR="$OUT/work/build" bash ./build-pi.sh ) > "$OUT/build.log" 2>&1; then
        tail -n 15 "$OUT/build.log" >&2
        die "the build failed, see $OUT/build.log"
    fi
    bin=$OUT/work/build/ge007.aarch64
    name=ge007.aarch64
else
    say "compiling for x86_64 with the OpenGL ES 2 path"
    L=/usr/lib/x86_64-linux-gnu
    FLAGS="-DUSE_GLES=1"
    if ! ( cmake -S "$P" -B "$OUT/work/build-native" -DCMAKE_BUILD_TYPE=Release \
            -DROMID=ntsc-final -DGL_LIBRARY="$L/libGLESv2.so" \
            -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" \
            -DCMAKE_C_FLAGS_RELEASE="-O2" -DCMAKE_CXX_FLAGS_RELEASE="-O2" \
        && cmake --build "$OUT/work/build-native" -j"$JOBS" ) > "$OUT/build.log" 2>&1; then
        tail -n 15 "$OUT/build.log" >&2
        die "the build failed, see $OUT/build.log"
    fi
    bin=$(ls "$OUT"/work/build-native/ge007.x86_64 2>/dev/null || true)
    name=ge007.x86_64
fi
[ -f "$bin" ] || die "the build finished but $bin is missing, see $OUT/build.log"

say "collecting the package files"
cp "$bin" "$OUT/$name"
if [ "$MODE" = --cross ]; then aarch64-linux-gnu-strip "$OUT/$name"; fi
rm -rf "$OUT/prepare-assets"
cp -R "$W/bundle/prepare-assets" "$OUT/prepare-assets"
find "$OUT/prepare-assets" -name __pycache__ -type d -exec rm -rf {} + 2>/dev/null || true
cp "$P/LICENSE" "$OUT/LICENSE"
cp "$P/NOTICE" "$OUT/NOTICE"
cp "$W/NOTICE.md" "$OUT/NOTICE.md"
# `net` is listed only when the online code is built in AND it has been seen to work (the overlay's `features` file)
if [ -f "$OVERLAY/features" ]; then grep -v '^#' "$OVERLAY/features" | tr -s ' \t' '\n\n' | grep -v '^$' > "$OUT/features" || : > "$OUT/features"
else : > "$OUT/features"; fi
say "done: $OUT/$name (GoldenPi $PIN)"
