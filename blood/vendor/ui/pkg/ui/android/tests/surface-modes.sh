#!/bin/sh
# Capture each BloodView over a #5090d0 RGB_565 SurfaceView, leaving (100,1400) unpainted.
# API 36+: save surf-<mode>.png and surf-<mode>.txt for each case. For canvas = (SurfaceView)view.getChildAt(0), log in surfaceChanged:
# "format=" + format + " z=" + canvas.getCompositionOrder().
# linear uses the default constructor, encoded uses Blending.SRGB. Repeat both
# with SurfaceMode.TRANSLUCENT for the -overlay cases.
set -eu
cd "$1"
for mode in linear encoded linear-overlay encoded-overlay; do
    # SurfaceHolder reports RGB_565 (4) by default or TRANSLUCENT (-3).
    case "$mode" in
        *-overlay) z=-1; format=-3; expected=5292CE ;;
        *) z=-2; format=4; expected=000000 ;;
    esac
    grep -F "format=$format z=$z" "surf-$mode.txt"
    rgb=$(magick "surf-$mode.png" -crop 1x1+100+1400 -depth 8 -format '%[hex:p{0,0}]' info:)
    case "$rgb" in
        "$expected"*) ;;
        *) echo "$mode: expected $expected, got $rgb" >&2; exit 1 ;;
    esac
done
