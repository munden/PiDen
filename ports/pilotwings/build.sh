#!/usr/bin/env bash
# Builds Pilotwings 64 for PiDen: Birdman64 (pinned) + the patch in patches/ + the pw64-pi crate (SDL2 + OpenGL ES 2.0
# front end + the PiDen bridge) in crates/pw64-pi/.
#
#   ports/pilotwings/build.sh --cross  OUTDIR [ROM]   aarch64 program for the Pi Zero 2 W (Cortex-A53)
#   ports/pilotwings/build.sh --native OUTDIR [ROM]   x86_64 program with the same GLES 2 back end (for testing on a PC)
#
# Run it on an x86_64 Ubuntu 24.04 / Debian 13 PC. --cross needs `sudo tools/host-setup.sh` (aarch64 gcc + arm64 SDL2) and
# `rustup target add aarch64-unknown-linux-gnu`; --native needs libsdl2-dev. Both need Rust (1.98+), git, python3 with pip,
# network access to github.com, crates.io, pypi.org and files.pythonhosted.org.
# ROM (optional): checked against the SHA-1 of the US ROM; with --native and PW_SMOKE=1 it is used for a short headless boot.
# It is NEVER copied anywhere.
#
# OUTDIR gets:  pilotwings-pi.arm64 (or pilotwings-pi.x86_64), features, BUILD-INFO.txt, LICENSE-Birdman64.txt, work/ (sources).
#
# The program contains the decompiled game code (compiled from the community decompilation by Birdman64's build), so it is
# for personal use only: do not distribute it. It still needs the ROM at every start (the game data is read from it).
set -euo pipefail

BIRDMAN_URL=https://github.com/NoahVl/Birdman64
BIRDMAN_SHA=014a0cce63d1fcef9e535efa2caa991c74de4af1
DECOMP_URL=https://github.com/gcsmith/Pilotwings64Decomp
DECOMP_SHA=2529dabfb5f5776818e78d06f7976631d1823fbe
ZIG_VER=0.16.0
ZIG_WHEEL_SHA256=9fcda73f62b851dd72a54b710ad40a209896db14cfb13649e62191243556342b
ROM_SHA1=ec771aedf54ee1b214c25404fb4ec51cfd43191a

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

die() { echo "pilotwings build: $*" >&2; exit 1; }
usage() { sed -n 2,9p "$0" | sed 's/^# \{0,1\}//'; exit 2; }

mode=${1:-}; out=${2:-}; rom=${3:-}
case "$mode" in --cross|--native) ;; *) usage ;; esac
[ -n "$out" ] || usage
mkdir -p "$out"; out=$(cd "$out" && pwd)
work=${PW_WORK:-$out/work}
mkdir -p "$work"

if [ -n "$rom" ]; then
  [ -f "$rom" ] || die "ROM not found: $rom"
  got=$(sha1sum "$rom" | cut -d' ' -f1)
  [ "$got" = "$ROM_SHA1" ] || echo "pilotwings build: warning: $rom has SHA-1 $got, not $ROM_SHA1 (the US ROM, z64 order); the program may not accept it" >&2
fi
[ "$(uname -m)" = x86_64 ] || die "run this on an x86_64 PC"
for t in git cargo python3 patch; do command -v "$t" >/dev/null || die "missing tool: $t"; done

fetch() { # url sha dir
  if [ ! -d "$3/.git" ]; then git init -q "$3"; git -C "$3" remote add origin "$1"; fi
  if [ "$(git -C "$3" rev-parse -q --verify HEAD 2>/dev/null || true)" != "$2" ]; then
    git -C "$3" fetch -q --depth 1 origin "$2"
    git -C "$3" checkout -q -f "$2"
  fi
}

echo "== sources (pinned)"
fetch "$BIRDMAN_URL" "$BIRDMAN_SHA" "$work/Birdman64"
fetch "$DECOMP_URL" "$DECOMP_SHA" "$work/decomp"

echo "== zig $ZIG_VER (compiles the decomp C; from the PyPI wheel, hash-checked)"
zigdir=$work/zig
if [ ! -x "$zigdir/ziglang/zig" ]; then
  mkdir -p "$work/dl" "$zigdir"
  python3 -m pip download "ziglang==$ZIG_VER" --no-deps --only-binary=:all: --platform manylinux_2_12_x86_64 \
    --python-version 3.9 --implementation py --abi none -d "$work/dl" >/dev/null
  whl=$(ls "$work"/dl/ziglang-"$ZIG_VER"-*.whl | head -n1)
  [ "$(sha256sum "$whl" | cut -d' ' -f1)" = "$ZIG_WHEEL_SHA256" ] || die "ziglang wheel hash mismatch"
  python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$whl" "$zigdir"
  chmod +x "$zigdir/ziglang/zig"
fi
export PW64_ZIG=$zigdir/ziglang/zig

echo "== patch + our crate"
src=$work/src
rm -rf "$src"
git -C "$work/Birdman64" worktree prune
mkdir -p "$src"
git -C "$work/Birdman64" archive "$BIRDMAN_SHA" | tar -x -C "$src"
rm -rf "$src/decomp"; ln -s "$work/decomp" "$src/decomp"
rm -f "$src/Cargo.lock"
for p in "$here"/patches/*.patch; do patch -s -p1 -d "$src" < "$p"; done
mkdir -p "$src/crates/pw64-pi"
cp -r "$here/crates/pw64-pi/." "$src/crates/pw64-pi/"
mkdir -p "$src/crates/pw64-pi/bridge"
cp "$repo"/bridge/piden_bridge.c "$repo"/bridge/piden_bridge.h "$src/crates/pw64-pi/bridge/"
cp "$here/Cargo.lock" "$src/Cargo.lock"

cd "$src"
export CARGO_PROFILE_RELEASE_LTO=fat CARGO_PROFILE_RELEASE_DEBUG=0 CARGO_PROFILE_RELEASE_STRIP=symbols \
       CARGO_PROFILE_RELEASE_PANIC=abort CARGO_PROFILE_RELEASE_OPT_LEVEL=3 CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1
if [ "$mode" = --cross ]; then
  command -v aarch64-linux-gnu-gcc >/dev/null || die "aarch64-linux-gnu-gcc missing (sudo tools/host-setup.sh)"
  [ -e /usr/lib/aarch64-linux-gnu/libSDL2.so ] || die "arm64 SDL2 development files missing (sudo tools/host-setup.sh)"
  rustup target list --installed 2>/dev/null | grep -qx aarch64-unknown-linux-gnu || die "run: rustup target add aarch64-unknown-linux-gnu"
  target=aarch64-unknown-linux-gnu
  export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER=aarch64-linux-gnu-gcc CC_aarch64_unknown_linux_gnu=aarch64-linux-gnu-gcc
  export RUSTFLAGS="-C target-cpu=cortex-a53 -L /usr/lib/aarch64-linux-gnu"
  name=pilotwings-pi.arm64
  echo "== cargo build (aarch64, cortex-a53, fat LTO)"
  cargo build --release --locked -p pw64-pi --target "$target" --target-dir "$work/target-arm"
  bin=$work/target-arm/$target/release/pilotwings-pi
else
  [ -e /usr/include/SDL2/SDL.h ] || command -v sdl2-config >/dev/null || die "libsdl2-dev missing"
  name=pilotwings-pi.x86_64
  echo "== cargo build (x86_64, fat LTO)"
  cargo build --release --locked -p pw64-pi --target-dir "$work/target-x86"
  bin=$work/target-x86/release/pilotwings-pi
fi

install -m 755 "$bin" "$out/$name"
printf 'gles2\n' > "$out/features"
cp "$src/LICENSE" "$out/LICENSE-Birdman64.txt" 2>/dev/null || true
cat > "$out/BUILD-INFO.txt" <<EOT
Pilotwings 64 for PiDen ($mode)
Birdman64 $BIRDMAN_URL @ $BIRDMAN_SHA (MIT)
Pilotwings64Decomp $DECOMP_URL @ $DECOMP_SHA
zig $ZIG_VER (wheel sha256 $ZIG_WHEEL_SHA256), rustc $(rustc --version)
Contains decompiled game code: personal use only, do not distribute. Needs the US ROM (SHA-1 $ROM_SHA1) at every start.
EOT
echo "== done: $out/$name ($(du -h "$out/$name" | cut -f1)), features: $(tr '\n' ' ' < "$out/features")"
echo "Contains ROM-derived code (the decompiled game, compiled in): personal use only. The ROM is still needed at run time."

if [ "$mode" = --native ] && [ "${PW_SMOKE:-0}" = 1 ] && [ -n "$rom" ]; then
  echo "== smoke boot (xvfb, 5 s, Mesa llvmpipe ES 2.0)"
  command -v xvfb-run >/dev/null || die "xvfb-run missing"
  sd=$(mktemp -d)
  PIDEN_ROM=$rom PIDEN_GAME_DIR=$sd PIDEN_RUN=$sd/run PW64_WINDOW=640x480 MESA_GLES_VERSION_OVERRIDE=2.0 LIBGL_ALWAYS_SOFTWARE=1 \
    SDL_AUDIODRIVER=dummy PW64_MAX_RETRACES=300 xvfb-run -a timeout 60 "$out/$name" 2>&1 | grep -E '^\[gl\]|first gfx task|stopped' || true
  rm -rf "$sd"
fi
