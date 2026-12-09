#!/bin/sh
# Starts GoldenEye (GoldenPi port) from the package built by build.sh --cross. Run by `pidenctl run goldeneye`.
# The program wants ./data/ge007.ntsc-final.z64 (your ROM) and two folders made from the ROM:
# data/pcmodels-ntsc-final and data/pccg-ntsc-final. The folders are generated on the first start (a few seconds).
# Settings and saves are data/ge007.ini and data/ge007.eep. Output goes to $PIDEN_GAME_DIR/run.log (run.log.1 = before).
set -eu

fail() { echo "goldeneye: $*" >&2; exit 1; }

dir=${PIDEN_GAME_DIR:-}
[ -n "$dir" ] || fail "PIDEN_GAME_DIR is not set (start the game with pidenctl run goldeneye)"
bin=${PIDEN_BIN:-$dir/ge007.aarch64}
[ -f "$bin" ] || fail "the program $bin is missing; install a game package made by tools/pc-build.sh goldeneye"
[ -x "$bin" ] || chmod +x "$bin" 2>/dev/null || fail "$bin is not executable"
rom=${PIDEN_ROM:-}
if [ -z "$rom" ] || [ ! -f "$rom" ]; then fail "the GoldenEye (USA) ROM is not in your ROM folder"; fi

cd "$dir"
log=$dir/run.log
[ -f "$log" ] && mv -f "$log" "$log.1"
mkdir -p data || fail "cannot create $dir/data"

# the ROM, under the name the program looks for
if [ ! -e data/ge007.ntsc-final.z64 ] || ! cmp -s "$rom" data/ge007.ntsc-final.z64; then
    rm -f data/ge007.ntsc-final.z64
    ln -s "$rom" data/ge007.ntsc-final.z64 2>/dev/null || cp "$rom" data/ge007.ntsc-final.z64 || fail "cannot link the ROM into $dir/data"
fi

# models and collision data made from the ROM (once)
if [ ! -f data/pcmodels-ntsc-final/pcmodels.bin ] || [ ! -f data/pccg-ntsc-final/pccg.bin ]; then
    command -v python3 >/dev/null 2>&1 || fail "python3 is needed once to prepare the game data (sudo apt install python3)"
    [ -f prepare-assets/prepare-assets.py ] || fail "prepare-assets is missing from the package"
    echo "preparing the game data from your ROM" > "$log"
    # the converter stages the ROM inside its own folder, so run it in place (the game folder is writable)
    python3 -I prepare-assets/prepare-assets.py --rom "$rom" --out "$dir" >> "$log" 2>&1 \
        || fail "preparing the game data failed, see $log"
    if [ ! -f data/pcmodels-ntsc-final/pcmodels.bin ] || [ ! -f data/pccg-ntsc-final/pccg.bin ]; then
        fail "the game data is still missing after preparing it, see $log"
    fi
fi

# ini_set KEY VALUE: ge007.ini is "[Section]" blocks of "Key = value" (rewritten by the game on exit).
# Drop the old line (sectioned or dotted) and put a dotted "Section.Key = value" first; the game reads both forms.
ini=data/ge007.ini
ini_set() {
    if [ -f "$ini" ]; then src=$ini; else src=/dev/null; fi
    awk -v k="$1" -v v="$2" '
        BEGIN { print k " = " v }
        /^[ \t]*\[/ { s = $0; gsub(/[][ \t\r]/, "", s); sec = s; print; next }
        {
            line = $0; sub(/^[ \t]+/, "", line)
            split(line, kv, /[ \t]*=/)
            name = kv[1]
            if (name == k || (sec != "" && sec "." name == k)) next
            print
        }' "$src" > "$ini.tmp" && mv -f "$ini.tmp" "$ini"
}
flag() { if [ "$(eval "echo \"\${PIDEN_MOD_$1:-0}\"")" = 1 ]; then echo 1; else echo 0; fi; }

if [ "${PIDEN_WINDOWED:-0}" = 1 ]; then ini_set Video.Fullscreen 0; else ini_set Video.Fullscreen 1; fi
ini_set Game.SkipIntro "$(flag SKIP_INTRO)"
ini_set Game.AllUnlocked "$(flag ALL_MISSIONS)"
ini_set Game.NoHitFlash "$(flag NO_HIT_FLASH)"
ini_set Video.DisplayFPS "$(flag FPS_COUNTER)"
if [ "$(flag NO_SCREEN_SHAKE)" = 1 ]; then ini_set Game.ScreenShakeIntensity 0; else ini_set Game.ScreenShakeIntensity 1; fi

# GoldenEye's own default pad layout (bindings.default); the owner's bindings.ini still wins (see the file).
here=$(cd "$(dirname "$0")" && pwd)
if [ -f "$here/bindings.default" ]; then PIDEN_GAME_BINDINGS=$here/bindings.default; export PIDEN_GAME_BINDINGS; fi

# Render size: the program reads PIDEN_RES and PIDEN_FILTER itself (PG_RENDER_RES / PG_RENDER_FILTER, which pidenctl
# also exports, are the older names for the same thing). "WxH" renders exactly that size: 16:9 sizes (426x240 ...)
# get a wide field of view, 4:3 sizes the original shape; the picture is scaled up as far as it fits, centred,
# black bars where the shapes differ. Empty = the screen's own size.
# PIDEN_ARGS is empty unless a mod adds flags.
# shellcheck disable=SC2086
exec "$bin" ${PIDEN_ARGS:-} > "$log" 2>&1
