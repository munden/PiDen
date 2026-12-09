#!/bin/sh
# Builds Pilotwings 64 for the Pi Zero 2 W on an x86_64 Ubuntu/Debian PC. tools/pc-build.sh pilotwings ROM calls
# this and packs the result. The work is done by ports/pilotwings/build.sh (see ports/pilotwings/README.md).
#
#   build.sh --cross  OUTDIR ROM     aarch64 program (pilotwings-pi.arm64)
#   build.sh --native OUTDIR ROM     x86_64 program with the same OpenGL ES 2 renderer, for tests on the PC
#
# The program contains compiled game code made with your ROM: it is for your own use, not for sharing.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
case "${1:-}" in --cross|--native) ;; *) sed -n 2,7p "$0" >&2; exit 2 ;; esac
[ -n "${2:-}" ] && [ -n "${3:-}" ] || { sed -n 2,7p "$0" >&2; exit 2; }
exec bash "$HERE/../../ports/pilotwings/build.sh" "$1" "$2" "$3"
