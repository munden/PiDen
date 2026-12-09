#!/usr/bin/env bash
# Rasterise the SVG artwork in assets/art-src/ to PNG.
# Usage: tools/render-art.sh [--regen]   (--regen re-runs assets/art-src/gen_art.py, needs python3 + fonttools)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/assets/art-src"

if [ "${1:-}" = "--regen" ]; then python3 "$src/gen_art.py"; fi

if command -v rsvg-convert >/dev/null 2>&1; then
  r() { rsvg-convert -w "$3" -h "$4" "$1" -o "$2"; }
elif command -v convert >/dev/null 2>&1; then
  r() { convert -background none -density 96 "$1" -resize "${3}x${4}!" "$2"; }
else
  echo "need rsvg-convert (apt install librsvg2-bin) or ImageMagick" >&2; exit 1
fi

mkdir -p "$root/assets/bt" "$root/assets/icons"
for f in "$src"/bt/*.svg;    do r "$f" "$root/assets/bt/$(basename "$f" .svg).png" 960 540; done
for f in "$src"/icons/*.svg; do r "$f" "$root/assets/icons/$(basename "$f" .svg).png" 64 64; done
for f in "$src"/covers/*.svg; do
  id="$(basename "$f" .svg)"; mkdir -p "$root/games/$id"; r "$f" "$root/games/$id/cover.png" 512 512
done
if command -v montage >/dev/null 2>&1; then
  ( cd "$root"
    montage assets/bt/*.png -tile 4x -geometry 480x270+4+4 -background '#101218' /tmp/_bt.png
    montage games/*/cover.png -tile 4x -geometry 256x256+4+4 -background '#101218' /tmp/_cv.png
    montage -background '#3a3f4c' assets/icons/*.png -tile 10x -geometry 64x64+8+8 /tmp/_ic.png
    convert /tmp/_bt.png /tmp/_cv.png /tmp/_ic.png -background '#101218' -gravity center -append "$src/contact-sheet.png"
    rm -f /tmp/_bt.png /tmp/_cv.png /tmp/_ic.png )
fi
