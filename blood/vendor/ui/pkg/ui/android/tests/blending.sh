#!/bin/sh
# Compare 1080x2400 screencaps using ImageMagick. Swatch positions are in pixels.
# Usage: blending.sh encoded.png [linear.png]
set -eu

check() {
    # Vulkan and Android can round half a code value in opposite directions.
    rgb=$(magick "$file" -crop "1x1+$1+$2" -depth 8 rgb:- | od -An -tu1)
    echo "$rgb" | awk -v r="$3" -v g="$4" -v b="$5" '
        function near(x,y) { return x >= y-1 && x <= y+1 }
        { exit !(NF == 3 && near($1,r) && near($2,g) && near($3,b)) }
    ' || { echo "$file ($1,$2): expected $3 $4 $5, got $rgb" >&2; exit 1; }
}

file=$1
check 230 240 128 128 128  # 50% black on white
check 700 240 117 117 117  # 38% white on #202020
check 220 430 224 224 224  # one-pixel 12% black rule on white
check 250 680 40 72 104    # 50% black layer over #5090d0 in a picture

if [ "$#" -eq 2 ]; then
    file=$2
    check 230 240 188 188 188
    check 700 240 167 167 167
    check 220 430 241 241 241
    check 250 680 57 104 152
fi
