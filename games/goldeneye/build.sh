#!/bin/sh
# Cross-builds the GoldenEye port (GoldenPi) for the Pi Zero 2 W on an x86_64 Ubuntu/Debian PC.
#
#   build.sh --cross OUTDIR            (tools/pc-build.sh goldeneye calls this and packs the result)
#
# 1. fetches GoldenPi at the pinned commit (no history) into OUTDIR/work/GoldenPi
# 2. copies PiDen's overlay (ports/goldeneye/) over it; the overlay wins
# 3. builds with the overlay's build-pi.sh (cmake + aarch64 gcc, GLES 2, -mcpu=cortex-a53)
# Writes OUTDIR/ge007.aarch64, OUTDIR/prepare-assets/ (the ROM converter, a few MB of Python and tables) and
# OUTDIR/features (empty: this GoldenPi does not start its net client yet).
# No ROM is needed to build. Nothing from a ROM goes into the output.
# Output: progress lines on stdout; one line on stderr and exit status 1 on failure.
set -eu

PIN=4400cc882da9f18a257b1d185e218f16d50fdb5a
URL=https://github.com/munden/GoldenPi.git
HERE=$(cd "$(dirname "$0")" && pwd)
OVERLAY=$HERE/../../ports/goldeneye

die() { echo "goldeneye: $*" >&2; exit 1; }
say() { echo "$*"; }

if [ "${1:-}" != --cross ] || [ -z "${2:-}" ]; then
    sed -n 2,5p "$0" >&2
    exit 2
fi
[ "$(uname -m)" = x86_64 ] || die "--cross is for an x86_64 PC"
[ -d "$OVERLAY/work/goldeneye-pc-port/port" ] || die "the overlay $OVERLAY is incomplete"
for t in git cmake make aarch64-linux-gnu-gcc aarch64-linux-gnu-g++ bash; do
    command -v "$t" >/dev/null 2>&1 || die "missing tool: $t (run: sudo tools/host-setup.sh)"
done
for f in /usr/lib/aarch64-linux-gnu/libSDL2.so /usr/lib/aarch64-linux-gnu/libGLESv2.so /usr/lib/aarch64-linux-gnu/libz.so; do
    [ -e "$f" ] || die "missing arm64 development file: $f (run: sudo tools/host-setup.sh)"
done

mkdir -p "$2"
OUT=$(cd "$2" && pwd)
W=$OUT/work/GoldenPi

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
[ -d "$W/work/goldeneye-pc-port/src" ] || die "the GoldenPi checkout does not have work/goldeneye-pc-port"

say "applying the PiDen overlay"
cp -R "$OVERLAY/." "$W/"

say "compiling for aarch64 (GoldenPi takes a while)"
if ! ( cd "$W" && BUILD_DIR="$OUT/work/build" bash ./build-pi.sh ) > "$OUT/build.log" 2>&1; then
    tail -n 15 "$OUT/build.log" >&2
    die "the build failed, see $OUT/build.log"
fi
bin=$OUT/work/build/ge007.aarch64
[ -f "$bin" ] || die "the build finished but $bin is missing, see $OUT/build.log"

say "collecting the package files"
cp "$bin" "$OUT/ge007.aarch64"
aarch64-linux-gnu-strip "$OUT/ge007.aarch64"
rm -rf "$OUT/prepare-assets"
cp -R "$W/bundle/prepare-assets" "$OUT/prepare-assets"
find "$OUT/prepare-assets" -name __pycache__ -type d -exec rm -rf {} + 2>/dev/null || true
cp "$W/work/goldeneye-pc-port/LICENSE" "$OUT/LICENSE"
cp "$W/work/goldeneye-pc-port/NOTICE" "$OUT/NOTICE"
cp "$W/NOTICE.md" "$OUT/NOTICE.md"
: > "$OUT/features"
say "done: $OUT/ge007.aarch64 (GoldenPi $PIN)"
