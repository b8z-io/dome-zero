#!/bin/sh
# Turns a domemaster movie (the dome piece's render, any size) into one the CardputerZero plays smoothly:
# 1024x1024 H.264 (High, level 4.1, bitrate capped for its hardware decoder), a keyframe a second for quick
# seeking, stereo AAC. Run it anywhere with ffmpeg, then copy the result to ~/Videos/dome/ on the device.
#   tools/prepare.sh dome-master.mp4 [dome.mp4]
set -e
in=$1
out=${2:-dome.mp4}
[ -n "$in" ] || { echo "usage: $0 INPUT.mp4 [OUTPUT.mp4]"; exit 1; }
ffmpeg -hide_banner -y -i "$in" \
  -vf "scale=1024:1024:flags=lanczos" -r 30 \
  -c:v libx264 -preset slow -profile:v high -level 4.1 -crf 20 -maxrate 10M -bufsize 20M -g 30 -pix_fmt yuv420p \
  -c:a aac -b:a 192k -ac 2 -movflags +faststart "$out"
echo "ready: $out (copy it to ~/Videos/dome/ on the CardputerZero)"
