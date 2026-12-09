#!/bin/sh
# Starts sm64ex as built by build.sh. Run by `pidenctl run sm64` with the environment from docs/ARCHITECTURE.md.
# Saves and sm64config.txt live in $PIDEN_GAME_DIR/save. Output goes to $PIDEN_GAME_DIR/run.log (run.log.1 = the run before).
set -eu

fail() { echo "sm64: $*" >&2; exit 1; }

dir=${PIDEN_GAME_DIR:-}
[ -n "$dir" ] || fail "PIDEN_GAME_DIR is not set (start the game with pidenctl run sm64)"
bin=${PIDEN_BIN:-$dir/sm64.us.arm64}
[ -f "$bin" ] || fail "the program $bin is missing; build it first (pidenctl build sm64, or install a package from tools/pc-build.sh)"
[ -x "$bin" ] || chmod +x "$bin" 2>/dev/null || fail "$bin is not executable"

mkdir -p "$dir/save" || fail "cannot create $dir/save"
log=$dir/run.log
[ -f "$log" ] && mv -f "$log" "$log.1"

# cfg_set FILE KEY VALUE: sm64config.txt holds lines of "key value"; replace the line or add it.
cfg_set() {
    if [ -f "$1" ]; then
        awk -v k="$2" -v v="$3" '
            $1 == k { if (!done) { print k " " v; done = 1 } ; next }
            { print }
            END { if (!done) print k " " v }' "$1" > "$1.tmp" && mv -f "$1.tmp" "$1"
    else
        printf '%s %s\n' "$2" "$3" > "$1"
    fi
}

# Mods that are settings in the game's config file are written on every start, on or off.
cfg=$dir/save/sm64config.txt
if [ "${PIDEN_MOD_ANALOG_CAMERA:-0}" = 1 ]; then
    cfg_set "$cfg" bettercam_enable true
    cfg_set "$cfg" bettercam_analog true
else
    cfg_set "$cfg" bettercam_enable false
fi
if [ "${PIDEN_MOD_SHARP_TEXTURES:-0}" = 1 ]; then cfg_set "$cfg" texture_filtering 0; else cfg_set "$cfg" texture_filtering 1; fi

# The bridge inside the program reads PIDEN_RUN, PIDEN_BINDINGS, PIDEN_RES, PIDEN_FILTER, PIDEN_HOME_*.
mode=--fullscreen
[ "${PIDEN_WINDOWED:-0}" = 1 ] && mode=--windowed       # for tests on a desktop PC
cd "$dir"
# shellcheck disable=SC2086  # PIDEN_ARGS is a list of flags from the enabled mods
exec "$bin" --savepath "$dir/save" "$mode" ${PIDEN_ARGS:-} > "$log" 2>&1
