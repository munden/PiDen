#!/bin/sh
# Builds the Conker's Bad Fur Day port (CBFD-Recompiled + our OpenGL ES 2 host) on an x86_64 Debian/Ubuntu PC.
#
#   build.sh --cross  OUTDIR ROM     aarch64 program for the Pi Zero 2 W (-mcpu=cortex-a53, -O2), OUTDIR/conker-pi.arm64
#   build.sh --native OUTDIR ROM     x86_64 program, same OpenGL ES 2 code path, OUTDIR/conker-pi.x86_64
#                                    (test it under xvfb-run with MESA_GLES_VERSION_OVERRIDE=2.0)
#
# ROM is YOUR Conker's Bad Fur Day (USA) .z64 (big-endian, SHA-1 4cbadd3c4e0729dec46af64ad018050eada4f47a). It is
# needed at BUILD time because the game's code is statically recompiled from it, and again at run time.
# The ROM, and everything derived from it (recompiled C, the program), stays inside OUTDIR/work and OUTDIR; OUTDIR
# must not be inside the PiDen checkout (the script refuses). The resulting program contains recompiled game code:
# for the owner's personal use only, never redistribute it.
#
# Steps: fetch CBFD-Recompiled at the pinned commit (+ its N64Recomp and N64ModernRuntime submodules), apply upstream's
# two patches and ours (patches/), build N64Recomp + RSPRecomp natively, recompile the ROM, build the game with
# host/CMakeLists.txt. Writes OUTDIR/conker-pi.<arch>, OUTDIR/mods/*.nrm, OUTDIR/features and OUTDIR/build-report.txt (time, peak RAM).
# JOBS (default 3) limits compile jobs. CBFD_URL overrides the repository (e.g. a local checkout at the pin).
set -eu

PIN=d5818e0fcd23803ad0fac6a46e439c5da3255696
URL=${CBFD_URL:-https://github.com/sciaschi/CBFD-Recompiled.git}
HERE=$(cd "$(dirname "$0")" && pwd)
PIDEN=$(cd "$HERE/../.." && pwd)
JOBS=${JOBS:-3}

die() { echo "conker: $*" >&2; exit 1; }
say() { echo "$*"; }

MODE=${1:-}
case "$MODE" in --cross|--native) ;; *) sed -n 2,5p "$0" >&2; exit 2 ;; esac
[ -n "${2:-}" ] && [ -n "${3:-}" ] || { sed -n 2,5p "$0" >&2; exit 2; }
[ "$(uname -m)" = x86_64 ] || die "$MODE is for an x86_64 PC"
ROM=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
[ -f "$ROM" ] || die "ROM not found: $3"
mkdir -p "$2"
OUT=$(cd "$2" && pwd)
case "$OUT/" in "$PIDEN"/*) die "OUTDIR must be outside the PiDen checkout (the build holds ROM-derived files)";; esac
[ -f "$PIDEN/bridge/piden_bridge.c" ] || die "the bridge $PIDEN/bridge is missing"
for t in git cmake ninja python3 patch clang clang++ pkg-config; do
    command -v "$t" >/dev/null 2>&1 || die "missing tool: $t (sudo apt install git cmake ninja-build python3 patch clang lld pkg-config)"
done
if [ "$MODE" = --cross ]; then
    command -v ld.lld >/dev/null 2>&1 || die "missing lld (sudo apt install lld)"
    for f in /usr/lib/aarch64-linux-gnu/libSDL2.so /usr/aarch64-linux-gnu/include/stdio.h /usr/lib/gcc-cross/aarch64-linux-gnu; do
        [ -e "$f" ] || die "missing arm64 development file: $f (sudo tools/host-setup.sh, or see ports/conker/README.md)"
    done
else
    pkg-config --exists sdl2 || die "missing libsdl2-dev"
fi
say "compiler: $(clang --version | head -n 1)"
python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3,8) else 1)' || die "python3 >= 3.8 needed"

W=$OUT/work/CBFD
if [ "$(git -C "$W" rev-parse HEAD 2>/dev/null || true)" != "$PIN" ]; then
    rm -rf "$W"; mkdir -p "$W"
    say "downloading CBFD-Recompiled ($PIN)"
    git -C "$W" init -q
    git -C "$W" remote add origin "$URL"
    git -C "$W" fetch -q --depth 1 origin "$PIN" || die "cannot download $URL"
    git -C "$W" checkout -q FETCH_HEAD
    [ "$(git -C "$W" rev-parse HEAD)" = "$PIN" ] || die "downloaded the wrong commit"
fi
say "fetching the N64Recomp and N64ModernRuntime submodules (pinned by the commit)"
git -C "$W" submodule update -q --init --recursive tools/N64Recomp tools/N64ModernRuntime \
    || die "submodule download failed"

# apply a patch unless already applied
apply_patch() {  # dir patch
    if git -C "$1" apply --reverse --check "$2" 2>/dev/null; then return 0; fi
    git -C "$1" apply "$2" || die "$(basename "$2") does not apply to $1"
    say "  patched $1 with $(basename "$2")"
}
apply_patch "$W/tools/N64Recomp" "$W/recomp/n64recomp.patch"
apply_patch "$W/tools/N64ModernRuntime" "$W/recomp/n64modernruntime.patch"
apply_patch "$W/tools/N64ModernRuntime" "$HERE/patches/n64modernruntime-piden.patch"
apply_patch "$W" "$HERE/patches/cbfd-piden.patch"

TIMES=$OUT/build-report.txt
: > "$TIMES"
RP="python3 $HERE/tools/runpeak.py"

say "building N64Recomp and RSPRecomp (native)"
[ -f "$W/tools/N64Recomp/build/build.ninja" ] || \
    cmake -S "$W/tools/N64Recomp" -B "$W/tools/N64Recomp/build" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
$RP "N64Recomp tools" cmake --build "$W/tools/N64Recomp/build" --target N64RecompCLI RSPRecomp RecompModTool -j"$JOBS" \
    > "$OUT/tools.log" 2>&1 || { tail -n 15 "$OUT/tools.log" >&2; die "tools build failed, see $OUT/tools.log"; }
tail -n 1 "$OUT/tools.log" | tee -a "$TIMES"

if [ ! -f "$W/RecompiledFuncs/inputs.sha256" ]; then
    say "recompiling the ROM (needs the ROM; output stays in $W)"
    cp "$ROM" "$W/conker/baserom.us.z64"
    ( cd "$W" && $RP "recompile ROM" python3 recomp/recompile.py ) > "$OUT/recompile.log" 2>&1 \
        || { tail -n 15 "$OUT/recompile.log" >&2; die "recompile failed, see $OUT/recompile.log"; }
    tail -n 1 "$OUT/recompile.log" | tee -a "$TIMES"
fi

# the bundled mods (upstream's own sources: skip_intro, skip_cutscenes, cheats), MIPS code built with clang + lld and
# packed by RecompModTool. No ROM data in them. Install them in <game dir>/mods/ (see README.md).
say "building the bundled mods"
mkdir -p "$OUT/mods"
for m in skip_intro skip_cutscenes cheats; do
    if ( cd "$W" && sh mods/build_mod.sh mods/$m ) > "$OUT/mod-$m.log" 2>&1; then
        cp "$W"/mods/$m/build/*.nrm "$OUT/mods/"
    else
        echo "conker: warning: mod $m did not build, see $OUT/mod-$m.log (the program itself is not affected)" >&2
    fi
done

if [ "$MODE" = --cross ]; then
    B=$OUT/work/build-arm; NAME=conker-pi.arm64
    CFG="-DCMAKE_TOOLCHAIN_FILE=$HERE/cmake/aarch64-pi.cmake"
    say "compiling for aarch64 (-O2 -mcpu=cortex-a53 -ffp-contract=off; 258 compile units, takes a while)"
else
    B=$OUT/work/build-x86; NAME=conker-pi.x86_64
    CFG="-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++"
    say "compiling for x86_64"
fi
cmake -S "$HERE/host" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release $CFG -DCBFD_ROOT="$W" -DPIDEN_HOME="$PIDEN" \
    -DCONKER_GLES2=ON > "$OUT/build.log" 2>&1 || { tail -n 15 "$OUT/build.log" >&2; die "cmake failed, see $OUT/build.log"; }
$RP "game ($MODE, -j$JOBS)" cmake --build "$B" -j"$JOBS" >> "$OUT/build.log" 2>&1 \
    || { tail -n 15 "$OUT/build.log" >&2; die "the build failed, see $OUT/build.log"; }
tail -n 1 "$OUT/build.log" | tee -a "$TIMES"
[ -f "$B/conker" ] || die "the build finished but $B/conker is missing"

cp "$B/conker" "$OUT/$NAME"
if [ "$MODE" = --cross ]; then llvm-strip "$OUT/$NAME" 2>/dev/null || aarch64-linux-gnu-strip "$OUT/$NAME" 2>/dev/null || :
else strip "$OUT/$NAME" || :; fi
# no optional features (no netplay, no launcher, no mods loader)
: > "$OUT/features"
say "done: $OUT/$NAME ($(du -h "$OUT/$NAME" | cut -f1)); times and peak RAM in $TIMES"
say "NOTE: the program contains recompiled game code (owner's personal use only) and reads the ROM at run time (PIDEN_ROM)."
