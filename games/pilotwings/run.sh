#!/bin/sh
# Starts Pilotwings 64. Run by `pidenctl run pilotwings` with the environment from docs/ARCHITECTURE.md.
# The program reads the ROM ($PIDEN_ROM) every start. Output goes to $PIDEN_GAME_DIR/run.log (run.log.1 = before).
set -eu

fail() { echo "pilotwings: $*" >&2; exit 1; }

dir=${PIDEN_GAME_DIR:-}
if [ -z "$dir" ]; then fail "PIDEN_GAME_DIR is not set (start the game with pidenctl run pilotwings)"; fi
bin=${PIDEN_BIN:-$dir/pilotwings-pi.arm64}
if [ ! -f "$bin" ]; then fail "the program $bin is missing; build it on a PC with tools/pc-build.sh pilotwings ROM and install the package"; fi
if [ ! -x "$bin" ]; then chmod +x "$bin" 2>/dev/null || fail "$bin is not executable"; fi
rom=${PIDEN_ROM:-}
if [ -z "$rom" ] || [ ! -f "$rom" ]; then fail "the Pilotwings 64 (USA) ROM is not in your ROM folder"; fi

mkdir -p "$dir/saves" || fail "cannot create $dir/saves"
cd "$dir"
log=$dir/run.log
if [ -f "$log" ]; then mv -f "$log" "$log.1"; fi

# The program reads PIDEN_ROM, PIDEN_RUN, PIDEN_BINDINGS, PIDEN_RES, PIDEN_FILTER and PIDEN_HOME_* itself.
export PIDEN_ROM PIDEN_GAME_DIR
# shellcheck disable=SC2086  # PIDEN_ARGS is a list of flags from the enabled mods 
exec "$bin" ${PIDEN_ARGS:-} > "$log" 2>&1
