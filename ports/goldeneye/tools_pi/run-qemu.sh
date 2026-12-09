#!/usr/bin/env bash
# run-qemu.sh - run the AArch64 ge007 binary under qemu-user inside Xvfb with
# Mesa llvmpipe software rendering. See PI-BUILD.md.
#
#   tools_pi/run-qemu.sh [game args...]
#
# Environment (all optional except where noted):
#   BUILD_DIR    dir holding ge007.aarch64      (default: ./build/pi-arm64)
#   DATA_DIR     run dir that CONTAINS data/ (data/ge007.ntsc-final.z64,
#                data/pcmodels-ntsc-final/, data/pccg-ntsc-final/). The game
#                is started with this as CWD, and writes ge007.ini / ge007.eep
#                / ppm/ there.                  (default: ./run)
#   GL_VERSION   forwarded as --gl-version, e.g. "2.0es", "3.0es", "3.2core",
#                "2.1".  Empty = game's default probe order (3.0 compat first).
#   TIMEOUT      seconds before the game is killed       (default: 120)
#   GEOM         Xvfb screen WxHxD                       (default: 640x480x24)
#   SHOT         if set, path of a PNG; a screenshot of the Xvfb root is
#                taken at SHOT_DELAY seconds after launch (default delay: 60)
#   SHOT_DELAY   see above; may be a space separated list, then SHOT gets a
#                _<n> suffix per shot.
#   LOG          log file (stdout+stderr of the game)    (default: $DATA_DIR/run.log)
#   GE_*         any GE_* env vars (GE_PCDUMP, GE_INPUTSCRIPT, GE_STARTMENU...)
#                are passed through untouched.
# Example, level 9 with an ES 2.0 context request:
#   GL_VERSION=2.0es BUILD_DIR=... DATA_DIR=... tools_pi/run-qemu.sh -level_09
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/pi-arm64}"
DATA_DIR="${DATA_DIR:-$ROOT/run}"
TIMEOUT="${TIMEOUT:-120}"
GEOM="${GEOM:-640x480x24}"
SHOT_DELAY="${SHOT_DELAY:-60}"
LOG="${LOG:-$DATA_DIR/run.log}"
BIN="$BUILD_DIR/ge007.aarch64"

[ -x "$BIN" ] || { echo "no binary: $BIN" >&2; exit 2; }
[ -d "$DATA_DIR/data" ] || { echo "no $DATA_DIR/data (see PI-BUILD.md)" >&2; exit 2; }
QEMU="$(command -v qemu-aarch64-static || command -v qemu-aarch64)" \
  || { echo "qemu-aarch64(-static) not installed" >&2; exit 2; }

ARGS=("$@")
[ -n "${GL_VERSION:-}" ] && ARGS=(--gl-version "$GL_VERSION" "${ARGS[@]}")

# Software GL. Mesa's llvmpipe needs no DRM node; the arm64 libs are found via
# the multiarch /lib/ld-linux-aarch64.so.1 + /usr/lib/aarch64-linux-gnu.
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
export LP_NUM_THREADS="${LP_NUM_THREADS:-2}"
export SDL_AUDIODRIVER="${SDL_AUDIODRIVER:-dummy}"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-x11}"
export QEMU_CPU="${QEMU_CPU:-cortex-a53}"

if [ "${RUN_QEMU_INNER:-}" = 1 ]; then   # runs inside the Xvfb session
  eval "ARGS=($ARGS_SER)"
  if [ -n "${SHOT:-}" ]; then
    n=0; set -- $SHOT_DELAY; many=$#
    for d in "$@"; do
      n=$((n+1)); f="$SHOT"; [ "$many" -gt 1 ] && f="${SHOT%.png}_$n.png"
      ( sleep "$d"; import -window root "$f" 2>/dev/null && echo "screenshot: $f" >&2 ) &
    done
  fi
  cd "$DATA_DIR" || exit 2
  exec timeout --signal=TERM --kill-after=10 "$TIMEOUT" "$QEMU" "$BIN" "${ARGS[@]}"
fi

export BUILD_DIR DATA_DIR TIMEOUT SHOT SHOT_DELAY QEMU BIN RUN_QEMU_INNER=1
export ARGS_SER="$(printf '%q ' "${ARGS[@]}")"
mkdir -p "$(dirname "$LOG")"
xvfb-run -a -s "-screen 0 $GEOM" bash "$0" 2>&1 | tee "$LOG"
exit "${PIPESTATUS[0]}"
