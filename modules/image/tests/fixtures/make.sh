#!/usr/bin/env bash
# Regenerates the fixtures with ImageMagick from hand-written RGBA pixels (the expected values in the tests).
# Run inside `nix develop`: tests/fixtures/make.sh
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

# 2x2: red, green / blue, white at alpha 128
printf '\xff\x00\x00\xff\x00\xff\x00\xff\x00\x00\xff\xff\xff\xff\xff\x80' > "$tmp/quad.rgba"
magick -size 2x2 -depth 8 "rgba:$tmp/quad.rgba" -define png:color-type=6 quad.png

# 16x8 JPEG: left 8x8 block red, right 8x8 block blue (block-aligned so quality 95 stays close)
magick -size 8x8 xc:'#ff0000' -size 8x8 xc:'#0000ff' +append -quality 95 -sampling-factor 4:4:4 halves.jpg

# 2x2 animated GIF, looping forever, frames are partial rects composited over the previous one:
#   100 ms: red everywhere; 200 ms: + blue at (1,1); 300 ms: + green at (0,0)
magick -dispose none \
       -delay 10 -size 2x2 xc:'#ff0000' \
       \( -delay 20 -size 1x1 xc:'#0000ff' -repage 2x2+1+1 \) \
       \( -delay 30 -size 1x1 xc:'#00ff00' -repage 2x2+0+0 \) \
       -loop 0 steps.gif

# lossless WebP of the 2x2 quad, and the GIF animation as an animated lossless WebP
magick quad.png -define webp:lossless=true -define webp:exact=true quad.webp
magick steps.gif -coalesce -define webp:lossless=true -loop 0 steps.webp
python3 make_vtf.py
