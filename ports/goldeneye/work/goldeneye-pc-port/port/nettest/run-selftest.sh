#!/bin/sh
# Builds net_selftest and the server in a scratch dir and runs: fail-connect test, host+client match test,
# server-kill/reconnect test. Usage: run-selftest.sh [SCRATCHDIR]   (needs cc; the repository root is found from here)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
PORTDIR=$HERE/..
ROOT=$(cd "$HERE/../../../../../.." && pwd)
D=${1:-${TMPDIR:-/tmp}/ge-nettest}
mkdir -p "$D"
cc -O1 -Wall -Wextra -DNET_STANDALONE -I "$PORTDIR/include" -o "$D/net_selftest" "$HERE/net_selftest.c" "$PORTDIR/src/net.c" -lpthread
cc -O2 -o "$D/pilobby" "$ROOT/server/pi-lobby/pilobby.c"
P=${PORT:-27111}
"$D/pilobby" -p $P >"$D/server.log" 2>&1 & SP=$!
trap 'kill $SP 2>/dev/null || true' EXIT
sleep 0.5
echo "== connection failures (nothing listens on port 1)"
"$D/net_selftest" 127.0.0.1 1 fail
echo "== host + client"
"$D/net_selftest" 127.0.0.1 $P host > "$D/host.out" 2>&1 & HP=$!
sleep 0.5
"$D/net_selftest" 127.0.0.1 $P client > "$D/client.out" 2>&1 && CR=0 || CR=1
wait $HP && HR=0 || HR=1
echo "-- host"; cat "$D/host.out"; echo "-- client"; cat "$D/client.out"
echo "== server killed and restarted"
"$D/net_selftest" 127.0.0.1 $P watch > "$D/watch.out" 2>&1 & WP=$!
sleep 2
kill $SP; wait $SP 2>/dev/null || true
sleep 3
"$D/pilobby" -p $P >"$D/server2.log" 2>&1 & SP=$!
wait $WP && WR=0 || WR=1
cat "$D/watch.out"
[ "$CR$HR$WR" = 000 ] && echo "ALL SELFTESTS PASSED" || { echo "SELFTESTS FAILED (client $CR host $HR watch $WR)"; exit 1; }
