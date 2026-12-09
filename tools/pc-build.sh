#!/bin/bash
# Builds a game package for the Pi on an x86_64 PC (run tools/host-setup.sh once first).
#
#   tools/pc-build.sh GAME_ID [ROM]
#
# Runs games/GAME_ID/build.sh --cross, then packs the result as dist/GAME_ID-VERSION.tar.gz with a top-level
# piden-package.ini (game, features, version). Install it on the Pi with `pidenctl install FILE` or from the web page.
# ROM is needed when game.ini says rom_at_runtime = no (the data is built into the program, e.g. sm64); give the
# path of the file, or leave it out and the first matching file in ./roms/ is used.
# A package for such a game contains data from your ROM: it is for your own PiDen only. Never share or upload it.
# dist/ and work/ are ignored by git. Work files stay in work/pc-build/GAME_ID so a second run is faster.
# PIDEN_PC_WORK and PIDEN_DIST move them elsewhere (keep ROM-derived output out of any repository).
set -euo pipefail

die() { echo "pc-build: $*" >&2; exit 1; }

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ID=${1:-}
ROM=${2:-}
if [ -z "$ID" ] || [ "$ID" = -h ] || [ "$ID" = --help ]; then sed -n '2,11p' "$0"; exit 2; fi
case "$ID" in *[!a-z0-9_-]*|"") die "bad game id: $ID" ;; esac
G=$ROOT/games/$ID
[ -f "$G/game.ini" ] || die "no such game: $ID (see games/)"

ini() { sed -n "s/^$1[[:space:]]*=[[:space:]]*\([^#]*[^#[:space:]]\).*/\1/p" "$G/game.ini" | head -n 1; }
build=$(ini build)
case ",$build," in
  *,pc,*) ;;
  *) die "$ID cannot be built on a PC (build = ${build:-none}); see games/$ID/README.md" ;;
esac
binary=$(ini binary)
at_runtime=$(ini rom_at_runtime)
to_build=$(ini rom_to_build)
need_rom=yes; if [ "$at_runtime" = yes ] && [ "$to_build" != yes ]; then need_rom=no; fi
shas=$(ini rom_sha1)
[ -x "$G/build.sh" ] || die "games/$ID/build.sh is missing"

if [ "$need_rom" = yes ]; then
  if [ -z "$ROM" ] && [ -d "$ROOT/roms" ]; then
    for f in "$ROOT"/roms/*; do
      [ -f "$f" ] || continue
      h=$(sha1sum "$f" | cut -d' ' -f1)
      case ",$(echo "$shas" | tr -d ' ')," in *,"$h",*) ROM=$f; break ;; esac
    done
  fi
  [ -n "$ROM" ] || die "$ID needs your ROM to build: tools/pc-build.sh $ID /path/to/rom"
  [ -f "$ROM" ] || die "ROM not found: $ROM"
  h=$(sha1sum "$ROM" | cut -d' ' -f1)
  case ",$(echo "$shas" | tr -d ' ')," in
    *,"$h",*) ;;
    *) die "this ROM has SHA-1 $h; $ID needs $shas" ;;
  esac
fi

WORK=${PIDEN_PC_WORK:-$ROOT/work/pc-build}/$ID
mkdir -p "$WORK"
echo "building $ID in $WORK"
if [ "$need_rom" != yes ]; then
  sh "$G/build.sh" --cross "$WORK"
else
  sh "$G/build.sh" --cross "$WORK" "$ROM"
fi
[ -f "$WORK/$binary" ] || die "the build did not produce $binary"

version=$(date +%Y%m%d)
STAGE=$(mktemp -d "${TMPDIR:-/tmp}/piden-pkg.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT
for f in "$WORK"/*; do
  case "$(basename "$f")" in work|*.log|piden-package.ini) continue ;; esac
  cp -R "$f" "$STAGE/"
done
features=""
[ -f "$WORK/features" ] && features=$(tr -s ' \n' ',' < "$WORK/features" | sed 's/^,//; s/,$//')
{
  echo "game = $ID"
  echo "version = $version"
  echo "features = $features"
} > "$STAGE/piden-package.ini"
DIST=${PIDEN_DIST:-$ROOT/dist}
mkdir -p "$DIST"
OUT=$DIST/$ID-$version.tar.gz
( cd "$STAGE" && tar --owner=0 --group=0 --numeric-owner -czf "$OUT" -- * )
echo "package: $OUT ($(du -h "$OUT" | cut -f1))"
if [ "$at_runtime" != yes ] || [ "$to_build" = yes ]; then echo "note: it was made with your ROM; keep it to yourself."; fi
