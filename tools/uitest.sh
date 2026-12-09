#!/bin/bash
# UI test: runs bin/piden-ui in a virtual X server against the real bin/pidenctl (PIDEN_FAKE=1) with a
# fake sm64 program, drives it with scripts, saves screenshots to tests/out/ui/*.png and checks launch,
# SIGUSR1 and fifo behaviour. tools/fake-pidenctl is used only for states the real tool cannot produce
# here (need-build with a build in progress, zero games).
# UI_BIN=path runs another binary (make uitest-asan uses the sanitizer build).
# Needs: xvfb-run, ImageMagick (convert) or python3 for the BMP -> PNG step.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=$ROOT/tests/out/ui
mkdir -p "$OUT"
rm -f "$OUT"/*.png "$OUT"/*.bmp
UI_BIN=${UI_BIN:-$ROOT/bin/piden-ui}
[ -x "$UI_BIN" ] || make -s ui || { echo "build failed"; exit 1; }
command -v xvfb-run >/dev/null || { echo "SKIP: xvfb-run not installed"; exit 0; }

T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
# leaks inside the system libraries (SDL, Mesa, X11, fontconfig) are not ours
printf 'leak:libX11\nleak:libGL\nleak:libgallium\nleak:libLLVM\nleak:libfontconfig\nleak:libdbus\nleak:libdrm\nleak:libxcb\nleak:libEGL\nleak:libSDL2\nleak:libfreetype\nleak:libpng\nleak:libharfbuzz\nleak:dl_open\n' > "$T/lsan.supp"
FAILS=0
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# run NAME WxH SCRIPT-BODY [env...]
run() {
    local name=$1 wh=$2 body=$3; shift 3
    local d=$T/$name
    rm -rf "$d"; mkdir -p "$d/data/games/sm64"
    printf '%s\n' "$body" > "$d/script.txt"
    # a stand-in for the sm64 program: makes the game "ready" for the real pidenctl
    case ${BINMODE:-sleep} in
    fail)   printf '#!/bin/sh\necho "boom: cannot open display" >&2\nexit 3\n' ;;
    ignore) printf '#!/bin/sh\ntrap "" TERM\nexec sleep ${FAKE_RUN_SECONDS:-60}\n' ;;
    *)      printf '#!/bin/sh\nexec sleep ${FAKE_RUN_SECONDS:-60}\n' ;;
    esac > "$d/data/games/sm64/sm64.us.arm64"
    chmod +x "$d/data/games/sm64/sm64.us.arm64"
    local rc=0 try
    for try in 1 2; do   # a second try only if the X server vanished (parallel xvfb-run on a shared machine)
        rc=0
    env PIDEN_FAKE=1 PIDEN_HOME="$ROOT" PIDENCTL="${PIDENCTL:-$ROOT/bin/pidenctl}" ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 LSAN_OPTIONS=suppressions=$T/lsan.supp \
        PIDEN_CONFIG="$d/cfg" PIDEN_DATA="$d/data" PIDEN_RUN="$d/run" T="$d" TOP="$T" OUT="$OUT" \
        SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy FAKE_SPEED=0 "$@" \
        timeout 120 xvfb-run -a -s "-screen 0 ${wh}x24" \
        "$UI_BIN" --windowed "$wh" --script "$d/script.txt" > "$d/out.log" 2>&1 || rc=$?
        grep -q "X connection to .* broken\|XIO:\|Xvfb failed\|Cannot open display" "$d/out.log" && [ $rc -ne 0 ] || break
        echo "$name: X server problem, retrying"
    done
    if [ $rc -ne 0 ]; then fail "$name exited with $rc"; sed 's/^/    /' "$d/out.log" | tail -15; fi
    for f in "$OUT"/*.bmp; do
        [ -e "$f" ] || continue
        if command -v convert >/dev/null; then convert "$f" "${f%.bmp}.png"
        else python3 -c 'import sys;from PIL import Image;Image.open(sys.argv[1]).save(sys.argv[2])' "$f" "${f%.bmp}.png"; fi
        rm -f "$f"
    done
    echo "$name: done (rc=$rc)"
}

# ---- 1. walk: home, game pages, mods, settings --------------------------------------------------
run walk 1280x720 '
wait 800
shot $OUT/01-home.bmp
pad a
wait 500
expect Super Mario
shot $OUT/02-game-ready.bmp
pad down
pad a
wait 500
expect Picture size
shot $OUT/03-picture-size.bmp
pad up 12
wait 300
shot $OUT/03b-picture-pixels-focus.bmp
pad right
wait 400
shot $OUT/03c-picture-sharp.bmp
pad left
wait 300
pad down
pad b
wait 300
pad down
pad a
wait 400
expect Modifications
shot $OUT/04-mods.bmp
pad down 3
wait 300
shot $OUT/04b-mods-scrolled.bmp
sh $PIDENCTL mod sm64 skip_intro on
sh $PIDENCTL set sm64 res 960x540
fifo reload
wait 800
shot $OUT/04c-mods-after-reload.bmp
pad b
wait 400
sh $PIDENCTL set sm64 res 1280x720
fifo reload
wait 800
shot $OUT/04d-game-after-reload.bmp
pad b
wait 300
pad right
wait 500
pad a
wait 600
expect GoldenEye
shot $OUT/05-game-need-rom.bmp
pad b
wait 300
pad y
wait 500
pad a
wait 500
expect Settings
shot $OUT/07-settings.bmp
pad a
wait 1200
expect Wi-Fi
shot $OUT/08-wifi.bmp
pad b
wait 300
pad down
pad a
wait 500
expect Bluetooth
shot $OUT/09-bluetooth.bmp
pad b
wait 300
pad down
pad a
wait 500
expect Controllers
shot $OUT/10-controllers.bmp
quit
'

# need-build and the build progress only exist in the fake backend (no ROM, no toolchain here)
run need-build 1280x720 '
wait 800
pad right 2
wait 500
pad a
wait 600
shot $OUT/06-game-need-build.bmp
pad a
wait 900
shot $OUT/06b-building.bmp
wait 4500
shot $OUT/06c-built.bmp
quit
' PIDENCTL="$ROOT/tools/fake-pidenctl" FAKE_SPEED=1

# ---- 2. fifo launch + SIGUSR1 return --------------------------------------------------------------
# While a game runs SDL is shut down and the script is paused, so a background watcher sends SIGUSR1
# once the state file says "game sm64". Afterwards the script checks the state is "menu" again.
cat > "$T/watch.sh" <<'W'
#!/bin/sh
# usage: watch.sh RUNDIR MARKER SIGNAL
i=0
while [ $i -lt 150 ]; do
    if grep -q "game sm64" "$1/state" 2>/dev/null; then
        sleep 0.5
        echo "saw-game" > "$2"
        kill -$3 "$(cat "$1/ui.pid")"
        echo "sent" >> "$2"
        exit 0
    fi
    sleep 0.1; i=$((i+1))
done
W
chmod +x "$T/watch.sh"

run launch 1280x720 '
wait 700
sh $TOP/watch.sh $PIDEN_RUN $T/usr1 USR1 &
fifo launch sm64
waitfile $T/usr1 sent 20000
waitfile $PIDEN_RUN/state menu 10000
wait 800
shot $OUT/20-after-usr1.bmp
quit
' FAKE_RUN_SECONDS=60
grep -q "saw-game" "$T/launch/usr1" 2>/dev/null || fail "launch: game state was never seen"
grep -q sent "$T/launch/usr1" 2>/dev/null || fail "launch: SIGUSR1 not sent"
[ ! -e "$T/launch/run/ui.pid" ] || fail "launch: ui.pid left behind"

# ---- 3. launch from the menu with A, game ends by itself, SIGTERM-ignoring game gets SIGKILL ------
run menu-launch 1280x720 '
wait 700
pad a
wait 400
expect Super Mario
pad a
wait 400
waitfile $PIDEN_RUN/state menu 15000
wait 1500
shot $OUT/21-after-game.bmp
quit
' FAKE_RUN_SECONDS=2

BINMODE=ignore run kill 1280x720 '
wait 700
sh $TOP/watch.sh $PIDEN_RUN $T/usr1k USR1 &
fifo launch sm64
waitfile $T/usr1k sent 20000
waitfile $PIDEN_RUN/state menu 10000
quit
' FAKE_RUN_SECONDS=60
pgrep -f "sleep 60" >/dev/null && fail "kill: a fake game process survived"

# ---- 4. game that fails fast shows the log tail ------------------------------------------------------
BINMODE=fail run failfast 1280x720 '
wait 700
pad a
wait 400
pad a
wait 1500
shot $OUT/22-run-failed.bmp
pad b
wait 300
quit
'

# ---- 5. remote fifo: frame screenshot, goto, launch of a game that is not ready ---------------------
run remote 1280x720 '
wait 700
fifo s 640
waitfile $PIDEN_RUN/frame.bmp BM 5000
fifo goto settings
wait 500
expect Settings
fifo launch goldeneye
wait 500
shot $OUT/23-refused.bmp
quit
'
[ -s "$T/remote/run/frame.bmp" ] || fail "remote: frame.bmp not written"

# ---- 6. error cases ---------------------------------------------------------------------------------
run no-pidenctl 1280x720 '
wait 800
shot $OUT/30-no-pidenctl.bmp
quit
' PIDENCTL=/nonexistent/pidenctl

run no-games 1280x720 '
wait 800
shot $OUT/31-no-games.bmp
pad a
wait 400
shot $OUT/32-no-games-a.bmp
quit
' FAKE_NO_GAMES=1 PIDENCTL="$ROOT/tools/fake-pidenctl"

# ---- 7. layouts: 4:3 and 1080p ----------------------------------------------------------------------
run ar43 1024x768 '
wait 700
shot $OUT/40-home-4x3.bmp
pad a
wait 500
shot $OUT/41-game-4x3.bmp
pad b
wait 300
pad right 4
wait 500
pad a
wait 500
shot $OUT/42-settings-4x3.bmp
quit
'
run hd 1920x1080 '
wait 700
shot $OUT/50-home-1080p.bmp
pad a
wait 500
shot $OUT/51-game-1080p.bmp
quit
'

n=$(ls "$OUT"/*.png 2>/dev/null | wc -l)
echo "screenshots: $n in $OUT"
[ "$n" -ge 15 ] || fail "too few screenshots ($n)"
if [ $FAILS -ne 0 ]; then echo "uitest: $FAILS failure(s)"; exit 1; fi
echo "uitest: all passed"
