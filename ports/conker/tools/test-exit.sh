#!/bin/bash
# Checks every way the game can be asked to leave: status code, no abort, no stray "terminate called", and that the
# save file is byte-for-byte what it was.
#
#   test-exit.sh PROGRAM ROM [MODS_DIR] [SEED_SAVE]
#
#   PROGRAM    conker-pi.x86_64 (the --native build; needs xvfb, Mesa llvmpipe)
#   ROM        your US .z64 (read in place, never copied)
#   MODS_DIR   build.sh's OUTDIR/mods: with conker_skip_intro.nrm in it the save-file screen is reached after ~16 s
#              (without it the test waits 10 s, in the logos)
#   SEED_SAVE  optional: a real conker.n64.us.1.0.bin (2 KB) put in saves/ first and compared after each exit
#
# Cases: remote 'q', SIGTERM, SIGINT, SIGHUP (all must end with status 0), the X server being killed (display loss:
# must end with status 1 and the line "display connection lost", never abort()).
# Own X display each time; nothing outside a mktemp -d directory is touched; no process is killed except the ones
# started here. Exit status: 0 when every case passed.
set -u
PROG=${1:?usage: test-exit.sh PROGRAM ROM [MODS_DIR] [SEED_SAVE]}
ROM=${2:?usage: test-exit.sh PROGRAM ROM [MODS_DIR] [SEED_SAVE]}
MODS=${3:-}
SEED=${4:-}
PROG=$(readlink -f "$PROG"); ROM=$(readlink -f "$ROM")
command -v Xvfb >/dev/null || { echo "needs Xvfb (apt install xvfb)" >&2; exit 2; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0

free_display() { local n=$((700 + RANDOM % 200)); while [ -e /tmp/.X11-unix/X$n ] || [ -e /tmp/.X$n-lock ]; do n=$((n + 1)); done; echo $n; }

run_case() {   # name trigger expected_status
    local name=$1 trigger=$2 want=$3
    local d=$T/$name; mkdir -p "$d/game/saves" "$d/game/mods" "$d/run"
    [ -n "$SEED" ] && cp "$SEED" "$d/game/saves/conker.n64.us.1.0.bin"
    local wait_s=10
    if [ -n "$MODS" ] && [ -f "$MODS/conker_skip_intro.nrm" ]; then cp "$MODS/conker_skip_intro.nrm" "$d/game/mods/"; wait_s=18; fi
    local disp; disp=$(free_display)
    Xvfb ":$disp" -screen 0 1280x720x24 -nolisten tcp > "$d/xvfb.log" 2>&1 &
    local xpid=$!
    sleep 2
    ( DISPLAY=":$disp" PIDEN_RUN="$d/run" PIDEN_GAME_DIR="$d/game" PIDEN_ROM="$ROM" PIDEN_WINDOWED=1 \
      CONKER_MOD_SKIP_INTRO=$([ "$wait_s" = 18 ] && echo 1 || echo 0) \
      MESA_GLES_VERSION_OVERRIDE=2.0 LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy \
      exec "$PROG" > "$d/log" 2>&1 ) &
    local gpid=$!
    sleep "$wait_s"
    if ! kill -0 "$gpid" 2>/dev/null; then echo "FAIL $name: the game was not running after ${wait_s}s"; tail -3 "$d/log"; fails=$((fails + 1)); kill "$xpid" 2>/dev/null; wait 2>/dev/null; return; fi
    case $trigger in
        q) printf 'q\n' > "$d/run/in" ;;
        TERM|INT|HUP) kill -"$trigger" "$gpid" ;;
        xkill) kill -KILL "$xpid" ;;
    esac
    local i=0
    while kill -0 "$gpid" 2>/dev/null && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
    local status
    if kill -0 "$gpid" 2>/dev/null; then kill -KILL "$gpid"; wait "$gpid" 2>/dev/null; status=hang; else wait "$gpid" 2>/dev/null; status=$?; fi
    kill "$xpid" 2>/dev/null; wait "$xpid" 2>/dev/null
    local ok=1 why=""
    [ "$status" = "$want" ] || { ok=0; why="$why status $status (wanted $want);"; }
    grep -q "terminate called\|Aborted" "$d/log" && { ok=0; why="$why abort/terminate in the log;"; }
    if [ "$trigger" = xkill ]; then grep -q "display connection lost" "$d/log" || { ok=0; why="$why no 'display connection lost' line;"; }; fi
    if [ -n "$SEED" ]; then cmp -s "$SEED" "$d/game/saves/conker.n64.us.1.0.bin" || { ok=0; why="$why save file changed or missing;"; }; fi
    if [ $ok = 1 ]; then echo "PASS $name (status $status, took ${i}00 ms)"; else echo "FAIL $name:$why"; tail -4 "$d/log" | cut -c1-160; fails=$((fails + 1)); fi
}

run_case remote-q q 0
run_case sigterm TERM 0
run_case sigint INT 0
run_case sighup HUP 0
run_case x-killed xkill 1
if [ $fails = 0 ]; then echo "all exit paths ok"; else echo "$fails case(s) failed"; fi
[ $fails = 0 ]
