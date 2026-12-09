#!/bin/sh
# Builds the sm64ex program (OpenGL ES 2, PiDen bridge) from the owner's own US ROM.
#
#   build.sh --on-pi                     on the Pi Zero 2 W (64-bit Raspberry Pi OS), run by `pidenctl build sm64`.
#                                        Needs PIDEN_GAME_DIR, PIDEN_ROM, PIDEN_BIN (set by pidenctl).
#   build.sh --cross OUTDIR ROM          on an x86_64 Ubuntu/Debian PC with the aarch64 toolchain (tools/host-setup.sh).
#                                        Writes OUTDIR/sm64.us.arm64 and OUTDIR/features. Used by tools/pc-build.sh.
#
# PIDEN_MODS (comma list of enabled mod ids) is read for the mods that change the program itself:
#   no_draw_distance  ->  NODRAWINGDISTANCE=1, feature "nodrawdist"
# The program always has the analog camera compiled in (feature "bettercam"); run.sh switches it on and off.
# The program contains the game's data, taken from your ROM: it is for your own use. Never share it.
# Output: progress lines on stdout; one line on stderr and exit status 1 on failure.
set -eu

PIN=d7ca2c04364a6dd0dac58b47151e04e26887e6f0          # sm64ex nightly, "skyconv fix"
URL=https://github.com/sm64pc/sm64ex.git
US_SHA1=9bef1128717f958171a4afac3ed78ee2bb4e86ce
HERE=$(cd "$(dirname "$0")" && pwd)

die() { echo "sm64: $*" >&2; exit 1; }
say() { echo "$*"; }
has_mod() { case ",${PIDEN_MODS:-}," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }

usage() { sed -n '2,13p' "$0" >&2; exit 2; }

make_opts() {
    opts="VERSION=us TARGET_RPI=1 BETTERCAMERA=1"
    features="bettercam"
    if has_mod no_draw_distance; then opts="$opts NODRAWINGDISTANCE=1"; features="$features nodrawdist"; fi
}

# fetch_src DIR: the pinned sm64ex commit, nothing else (no history)
fetch_src() {
    if [ -d "$1/.git" ] && [ "$(git -C "$1" rev-parse HEAD 2>/dev/null || true)" = "$PIN" ]; then
        say "using the sm64ex checkout in $1"
        return 0
    fi
    rm -rf "$1"
    mkdir -p "$1"
    say "downloading sm64ex ($PIN)"
    git -C "$1" init -q || die "git init failed"
    git -C "$1" remote add origin "$URL"
    git -C "$1" fetch -q --depth 1 origin "$PIN" || die "cannot download sm64ex from $URL"
    git -C "$1" checkout -q FETCH_HEAD || die "git checkout failed"
    [ "$(git -C "$1" rev-parse HEAD)" = "$PIN" ] || die "downloaded the wrong sm64ex commit"
}

# prepare_src DIR ROM: ROM check, ROM copy, PiDen port
prepare_src() {
    got=$(sha1sum "$2" | cut -d' ' -f1)
    [ "$got" = "$US_SHA1" ] || die "the ROM is not Super Mario 64 (USA): SHA-1 $got"
    cp "$2" "$1/baserom.us.z64"
    say "adding the PiDen bridge"
    sh "$HERE/port/apply.sh" "$1" >/dev/null || die "could not apply the PiDen port to sm64ex"
}

# run_make DIR LOG ARGS...: make in the background with a progress line every 15 s
run_make() {
    dir=$1; log=$2; shift 2
    ( cd "$dir" && exec make "$@" ) > "$log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        sleep 15
        kill -0 "$pid" 2>/dev/null || break
        n=$(find "$dir/build" -name '*.o' 2>/dev/null | wc -l)
        say "building: $n object files so far"
    done
    if ! wait "$pid"; then
        tail -n 15 "$log" >&2
        die "the build failed, see $log"
    fi
}

case "${1:-}" in
--on-pi)
    [ "$(uname -m)" = aarch64 ] || die "the on-device build needs the 64-bit Raspberry Pi OS (this is $(uname -m))"
    : "${PIDEN_GAME_DIR:?PIDEN_GAME_DIR is not set}" "${PIDEN_BIN:?PIDEN_BIN is not set}"
    if [ ! -f "${PIDEN_ROM:-/nonexistent}" ]; then die "the Super Mario 64 (USA) ROM is not in your ROM folder yet"; fi
    say "[1/6] checking this machine"
    # build dependencies; installed here when sudo works without a password, else named
    need=""
    for p in build-essential git python3 pkg-config libsdl2-dev libaudiofile-dev bsdextrautils libgles-dev libegl-dev; do
        dpkg -s "$p" >/dev/null 2>&1 || need="$need $p"
    done
    if [ -n "$need" ]; then
        say "missing build packages:$need"
        if command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
            say "installing them (apt)"
            # shellcheck disable=SC2086
            sudo -n env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends $need >&2 || die "apt could not install:$need"
        else
            die "install the missing packages first: sudo apt install$need   (sudo is not available without a password here)"
        fi
    fi
    # memory: the big level files need a lot; RAM + free swap must reach 1 GB with -j2
    avail=$(awk '/^MemAvailable:/ { a = $2 } /^SwapFree:/ { s = $2 } END { print int((a + s) / 1024) }' /proc/meminfo)
    say "free memory plus swap: $avail MB"
    if [ "$avail" -lt 1000 ]; then
        die "not enough memory to build ($avail MB free, 1000 needed): add swap, for example sudo fallocate -l 1G /swapfile && sudo chmod 600 /swapfile && sudo mkswap /swapfile && sudo swapon /swapfile"
    fi
    free_mb=$(df -Pk "$PIDEN_GAME_DIR" | awk 'NR == 2 { print int($4 / 1024) }')
    [ "$free_mb" -ge 600 ] || die "not enough disk space in $PIDEN_GAME_DIR ($free_mb MB free, 600 needed)"

    SRC=$PIDEN_GAME_DIR/src
    say "[2/6] getting sm64ex"
    fetch_src "$SRC"
    say "[3/6] preparing the source (your ROM is copied into the build folder only)"
    prepare_src "$SRC" "$PIDEN_ROM"
    make_opts
    rm -rf "$SRC/build"
    say "[4/6] building the tools and extracting the game data from your ROM"
    run_make "$SRC" "$PIDEN_GAME_DIR/build.log" -C tools -j2
    say "[5/6] compiling (about an hour on a Zero 2 W)"
    # shellcheck disable=SC2086
    run_make "$SRC" "$PIDEN_GAME_DIR/build.log" $opts machine=aarch64 model="Raspberry Pi 3" -j2
    out=$SRC/build/us_pc/sm64.us.f3dex2e.arm
    [ -f "$out" ] || die "the build finished but $out is missing, see $PIDEN_GAME_DIR/build.log"
    say "[6/6] installing"
    mkdir -p "$(dirname "$PIDEN_BIN")"
    cp "$out" "$PIDEN_BIN.new"
    strip "$PIDEN_BIN.new" 2>/dev/null || true
    chmod +x "$PIDEN_BIN.new"
    mv -f "$PIDEN_BIN.new" "$PIDEN_BIN"
    echo "$features" > "$PIDEN_GAME_DIR/features"
    rm -rf "$SRC/build"
    rm -f "$SRC/baserom.us.z64"
    free_mb=$(df -Pk "$PIDEN_GAME_DIR" | awk 'NR == 2 { print int($4 / 1024) }')
    if [ "$free_mb" -lt 1000 ]; then
        rm -rf "$SRC"
        say "removed the source folder to save space ($free_mb MB were left)"
    else
        say "kept the source folder $SRC for faster rebuilds ($free_mb MB free)"
    fi
    say "done: $PIDEN_BIN (features: $features)"
    ;;
--cross)
    OUT=${2:-}; ROM=${3:-}
    if [ -z "$OUT" ] || [ -z "$ROM" ]; then usage; fi
    [ -f "$ROM" ] || die "ROM not found: $ROM"
    [ "$(uname -m)" = x86_64 ] || die "--cross is for an x86_64 PC; on the Pi use --on-pi"
    for t in aarch64-linux-gnu-gcc make git python3 hexdump; do
        command -v "$t" >/dev/null 2>&1 || die "missing tool: $t (run: sudo tools/host-setup.sh)"
    done
    for f in /usr/lib/aarch64-linux-gnu/libSDL2.so /usr/lib/aarch64-linux-gnu/libGLESv2.so; do
        [ -e "$f" ] || die "missing arm64 development file: $f (run: sudo tools/host-setup.sh)"
    done
    mkdir -p "$OUT"
    OUT=$(cd "$OUT" && pwd)
    SRC=$OUT/work/sm64ex
    fetch_src "$SRC"
    prepare_src "$SRC" "$ROM"
    make_opts
    rm -rf "$SRC/build"
    say "building the asset tools for this PC"
    run_make "$SRC" "$OUT/build.log" -C tools -j"$(nproc)"
    # the cross compiler needs the arm64 copy of pkg-config's SDL2 answer
    if command -v aarch64-linux-gnu-pkg-config >/dev/null 2>&1; then sdlcfg="aarch64-linux-gnu-pkg-config sdl2"
    else sdlcfg="env PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig PKG_CONFIG_SYSROOT_DIR=/ pkg-config sdl2"; fi
    say "compiling for aarch64"
    # shellcheck disable=SC2086
    run_make "$SRC" "$OUT/build.log" $opts CROSS=aarch64-linux-gnu- CC=aarch64-linux-gnu-gcc CXX=aarch64-linux-gnu-g++ \
        SDLCONFIG="$sdlcfg" machine=aarch64 model="Raspberry Pi 3" -j"$(nproc)"
    out=$SRC/build/us_pc/sm64.us.f3dex2e.arm
    [ -f "$out" ] || die "the build finished but $out is missing, see $OUT/build.log"
    cp "$out" "$OUT/sm64.us.arm64"
    aarch64-linux-gnu-strip "$OUT/sm64.us.arm64"
    echo "$features" > "$OUT/features"
    say "done: $OUT/sm64.us.arm64 (features: $features)"
    ;;
*)
    usage
    ;;
esac
