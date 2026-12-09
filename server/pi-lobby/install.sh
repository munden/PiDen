#!/bin/sh
# Installs (or updates) the pi-lobby server on a Debian or Ubuntu machine. Run as root, for example pasted into the
# DigitalOcean web console:
#   curl -fsSL https://raw.githubusercontent.com/munden/pi-games/claude/great-franklin-wi51lr/server/pi-lobby/install.sh | sh
# It installs a C compiler if there is none, builds pilobby from the source next to this script (or downloads it),
# and runs it as a service that starts at boot, as its own unprivileged user, on TCP port 27007 (PORT=... to change).
# Remove again with: systemctl disable --now pilobby; rm /etc/systemd/system/pilobby.service /usr/local/bin/pilobby
set -eu
PORT=${PORT:-27007}
SRC_URL=${SRC_URL:-https://raw.githubusercontent.com/munden/pi-games/claude/great-franklin-wi51lr/server/pi-lobby/pilobby.c}
[ "$(id -u)" = 0 ] || { echo "run this as root (sudo sh install.sh)"; exit 1; }
if ! command -v cc >/dev/null 2>&1; then
    echo "== installing the C compiler"
    apt-get update -q && DEBIAN_FRONTEND=noninteractive apt-get install -y -q gcc libc6-dev
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
if [ -f "$(dirname "$0")/pilobby.c" ]; then cp "$(dirname "$0")/pilobby.c" "$tmp/pilobby.c"
else echo "== downloading the source"; curl -fsSL -o "$tmp/pilobby.c" "$SRC_URL"; fi
echo "== building"
cc -O2 -Wall -Wextra -o "$tmp/pilobby" "$tmp/pilobby.c"
install -m 755 "$tmp/pilobby" /usr/local/bin/pilobby
cat > /etc/systemd/system/pilobby.service <<UNIT
[Unit]
Description=pi-games lobby and relay server
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=/usr/local/bin/pilobby -p $PORT
DynamicUser=yes
Restart=always
RestartSec=2
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
PrivateDevices=yes
MemoryMax=64M

[Install]
WantedBy=multi-user.target
UNIT
systemctl daemon-reload
systemctl enable pilobby >/dev/null 2>&1
systemctl restart pilobby
if command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -q "Status: active"; then ufw allow "$PORT/tcp" >/dev/null && echo "== opened port $PORT in ufw"; fi
sleep 1
if systemctl is-active --quiet pilobby; then echo "== pilobby is running on TCP port $PORT"
else echo "== pilobby did not start: journalctl -u pilobby -n 20"; exit 1; fi
echo "If the droplet has a DigitalOcean cloud firewall, also allow inbound TCP $PORT there (Networking > Firewalls)."
