#!/bin/sh
# How the videos here were made, with ffmpeg: ten seconds each. The middle's gray says which second
# it is, 20 + 24 * second; the corners, clockwise from the top left: red, green, white, blue.
# capk-test-turned has no sound, and says that it is to be turned clockwise by 90 degrees.
set -e
cd "$(dirname "$0")"
top='lt(Y\,36)' low='gt(Y\,143)' left='lt(X\,64)' right='gt(X\,255)'
gray='if(between(X\,64\,255)*between(Y\,36\,143)\,20+floor(T)*24\,0)'
picture="color=black:s=320x180:r=30:d=10,format=rgb24,geq=r=if($top*$left+$low*$right\,255\,$gray):g=if($top*$right+$low*$right\,255\,$gray):b=if($low\,255*gt($left+$right\,0)\,$gray)"
sound='sine=f=1000:d=10,volume=0.25'
make() { ffmpeg -y -loglevel error "$@"; }
plain='-bitexact -map_metadata -1'
make -f lavfi -i "$picture" -f lavfi -i "$sound" -c:v libx264 -g 150 -pix_fmt yuv420p -preset veryslow -crf 20 \
    -c:a aac -b:a 32k $plain capk-test-avc.mp4
make -f lavfi -i "$picture" -f lavfi -i "$sound" -c:v libvpx-vp9 -g 60 -pix_fmt yuv420p -b:v 60k \
    -c:a libopus -b:a 24k $plain capk-test-vp9.webm
make -f lavfi -i "$picture" -c:v libx265 -x265-params log-level=error -tag:v hvc1 -pix_fmt yuv420p -crf 22 $plain upright.mp4
make -display_rotation:v 270 -i upright.mp4 -c copy $plain capk-test-turned.mp4
rm upright.mp4
