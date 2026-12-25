#!/usr/bin/env bash
# Makes the files the load test uploads (needs ffmpeg). Same files on every machine:
#   photo-1920.jpg  1920x1280 photo-like JPEG (~0.4 MB)
#   photo-small.jpg 640x427 JPEG (rate limit check)
#   clip-720p.mp4   10 s 1280x720 H.264 + AAC (~2 MB)
#   big-16mb.mp4    ~16 MB 1080p H.264 (resumable / tus uploads)
set -euo pipefail
OUT=${1:-$(cd "$(dirname "$0")" && pwd)/fixtures}
mkdir -p "$OUT"
F="ffmpeg -hide_banner -loglevel error -y"
[ -s "$OUT/photo-1920.jpg" ] || $F -f lavfi -i "testsrc2=s=1920x1280,noise=alls=10:allf=t" -frames:v 1 -q:v 4 "$OUT/photo-1920.jpg"
[ -s "$OUT/photo-small.jpg" ] || $F -i "$OUT/photo-1920.jpg" -vf scale=640:-2 -q:v 4 "$OUT/photo-small.jpg"
[ -s "$OUT/clip-720p.mp4" ] || $F -f lavfi -i "testsrc2=s=1280x720:r=30,noise=alls=8:allf=t" -f lavfi -i "sine=f=440:sample_rate=48000" \
    -t 10 -c:v libx264 -preset veryfast -b:v 1500k -pix_fmt yuv420p -c:a aac -b:a 96k -movflags +faststart "$OUT/clip-720p.mp4"
if [ ! -s "$OUT/big-16mb.mp4" ]; then
    $F -f lavfi -i "testsrc2=s=1920x1080:r=30,noise=alls=12:allf=t" -t 32 -c:v libx264 -preset ultrafast -b:v 4000k -maxrate 4000k -bufsize 8000k \
        -pix_fmt yuv420p -movflags +faststart "$OUT/big-16mb.mp4"
fi
ls -l "$OUT"
