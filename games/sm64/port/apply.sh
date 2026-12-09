#!/bin/sh
# Add the PiDen bridge to an sm64ex checkout:   port/apply.sh /path/to/sm64ex
# Copies controller_piden.c and the bridge (../../../bridge) into src/pc/controller/ and applies hooks.patch (three small
# hooks in controller_entry_point.c and gfx_sdl2.c). Safe to run again: the two hooked files are reset first.
# Needs the checkout to be a git clone (build.sh makes it one).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
BRIDGE=${PIDEN_BRIDGE_DIR:-$HERE/../../../bridge}
SRC=${1:?usage: apply.sh /path/to/sm64ex}
[ -d "$SRC/src/pc/controller" ] || { echo "apply.sh: $SRC is not an sm64ex checkout" >&2; exit 1; }
for f in piden_bridge.c piden_bridge.h piden_scale_gles2.c piden_scale_gles2.h; do
    [ -f "$BRIDGE/$f" ] || { echo "apply.sh: $BRIDGE/$f is missing" >&2; exit 1; }
done
git -C "$SRC" checkout -- src/pc/controller/controller_entry_point.c src/pc/gfx/gfx_sdl2.c
git -C "$SRC" apply "$HERE/hooks.patch"
cp "$HERE/controller_piden.c" "$SRC/src/pc/controller/controller_piden.c"
for f in piden_bridge.c piden_bridge.h piden_scale_gles2.c piden_scale_gles2.h; do
    cp "$BRIDGE/$f" "$SRC/src/pc/controller/$f"
done
echo "apply.sh: PiDen bridge added to $SRC"
