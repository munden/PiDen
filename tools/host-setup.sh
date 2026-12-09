#!/bin/bash
# One-time set-up of an x86_64 Ubuntu 24.04 or Debian 13 machine for cross building PiDen game programs for the Pi
# (tools/pc-build.sh). Needs root (run with sudo). Safe to run again.
#
#   sudo tools/host-setup.sh            install everything
#        tools/host-setup.sh --check    only say what is missing (no root needed)
#   sudo tools/host-setup.sh --emulation   also install qemu-user + Xvfb + Mesa (arm64) to smoke-test arm64 programs
#
# What it does: adds the arm64 package architecture (on Ubuntu the arm64 packages come from ports.ubuntu.com, so the
# stock sources are first limited to amd64), then installs the aarch64 cross compilers and the arm64 SDL2 / GLES
# development files. Same recipe as GoldenPi's PI-BUILD.md and SM64pi's scripts/host-setup.sh.
set -euo pipefail

MODE=install
EMU=0
for a in "$@"; do
  case "$a" in
    --check) MODE=check ;;
    --emulation) EMU=1 ;;
    -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
    *) echo "host-setup.sh: unknown option $a" >&2; exit 2 ;;
  esac
done

[ "$(uname -m)" = x86_64 ] || { echo "host-setup.sh: this is for an x86_64 build machine, not $(uname -m)" >&2; exit 1; }
[ -r /etc/os-release ] || { echo "host-setup.sh: cannot read /etc/os-release" >&2; exit 1; }
# shellcheck disable=SC1091
. /etc/os-release
case "${ID:-}:${VERSION_ID:-}" in
  ubuntu:24.04) FLAVOUR=ubuntu ;;
  debian:13) FLAVOUR=debian ;;
  *) echo "host-setup.sh: tested on Ubuntu 24.04 and Debian 13 only (this is ${PRETTY_NAME:-unknown}); continuing anyway" >&2
     case "${ID:-}" in ubuntu) FLAVOUR=ubuntu ;; *) FLAVOUR=debian ;; esac ;;
esac

HOST_PKGS="build-essential git cmake make ccache pkg-config file python3 bsdextrautils libaudiofile-dev zlib1g-dev
  gcc-aarch64-linux-gnu g++-aarch64-linux-gnu binutils-aarch64-linux-gnu libc6-dev-arm64-cross"
ARM_PKGS="libsdl2-dev:arm64 libgles-dev:arm64 libegl-dev:arm64 zlib1g-dev:arm64"
EMU_PKGS="qemu-user-static xvfb imagemagick libgl1-mesa-dri:arm64 libgles2:arm64 libegl1:arm64 libglx-mesa0:arm64 libgbm1:arm64"
ALL="$HOST_PKGS $ARM_PKGS"
[ "$EMU" = 1 ] && ALL="$ALL $EMU_PKGS"

missing=""
for p in $ALL; do
  dpkg -s "$p" >/dev/null 2>&1 || missing="$missing $p"
done

if [ "$MODE" = check ]; then
  if [ -z "$missing" ]; then echo "host-setup.sh: everything is installed"; exit 0; fi
  echo "host-setup.sh: missing packages:$missing"
  dpkg --print-foreign-architectures | grep -qx arm64 || echo "host-setup.sh: the arm64 package architecture is not enabled"
  exit 1
fi

[ "$(id -u)" = 0 ] || { echo "host-setup.sh: run it as root: sudo $0" >&2; exit 1; }

if [ "$FLAVOUR" = ubuntu ]; then
  # keep the stock sources amd64-only, or apt looks for arm64 packages on archive.ubuntu.com
  if [ -f /etc/apt/sources.list.d/ubuntu.sources ]; then
    if ! grep -q '^Architectures:' /etc/apt/sources.list.d/ubuntu.sources; then
      sed -i 's/^Types: deb$/Types: deb\nArchitectures: amd64/' /etc/apt/sources.list.d/ubuntu.sources
    fi
  elif [ -f /etc/apt/sources.list ] && ! grep -q 'arch=amd64' /etc/apt/sources.list; then
    sed -i -E 's/^deb (http|https):/deb [arch=amd64] \1:/' /etc/apt/sources.list
  fi
  if [ ! -f /etc/apt/sources.list.d/ubuntu-arm64.sources ]; then
    cat > /etc/apt/sources.list.d/ubuntu-arm64.sources <<EOT
Types: deb
URIs: http://ports.ubuntu.com/ubuntu-ports
Suites: ${VERSION_CODENAME:-noble} ${VERSION_CODENAME:-noble}-updates ${VERSION_CODENAME:-noble}-backports ${VERSION_CODENAME:-noble}-security
Components: main universe restricted multiverse
Architectures: arm64
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOT
  fi
fi
dpkg --add-architecture arm64
apt-get update
# shellcheck disable=SC2086
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends $ALL
echo "host-setup.sh: done. Cross compilers: $(aarch64-linux-gnu-gcc --version | head -n 1)"
