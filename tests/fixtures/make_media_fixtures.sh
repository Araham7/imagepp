#!/usr/bin/env bash
# Small video / audio files for the Stage 11 tests (made with ffmpeg, no outside material).
#   tests/fixtures/make_media_fixtures.sh   (writes into tests/fixtures/)
set -euo pipefail
cd "$(dirname "$0")"
F="ffmpeg -hide_banner -v error -y"
# 3 s, 320x240, H.264 + AAC, with a GPS location and a title (must be removed on upload)
$F -f lavfi -i "testsrc2=size=320x240:rate=25:duration=3" -f lavfi -i "sine=frequency=440:duration=3" \
   -c:v libx264 -preset veryfast -crf 30 -pix_fmt yuv420p -c:a aac -b:a 64k \
   -metadata location="+48.8577+002.2950/" -metadata title="SECRET-TITLE" -metadata comment="PrivacyCam" -movflags +faststart clip.mp4
# 2 s WebM (VP9 + Opus)
$F -f lavfi -i "testsrc=size=256x144:rate=20:duration=2" -f lavfi -i "sine=frequency=660:duration=2" \
   -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 200k -c:a libopus -b:a 48k clip.webm
# phone video: stored 320x180, shown turned 90 degrees (display matrix) -> 180x320
$F -f lavfi -i "testsrc2=size=320x180:rate=15:duration=2" -c:v libx264 -preset veryfast -crf 32 -pix_fmt yuv420p -an flat.tmp.mp4
$F -display_rotation 90 -i flat.tmp.mp4 -c copy portrait.mp4
rm -f flat.tmp.mp4
# 3 s MP3 with an ID3 title + cover picture (removed on upload)
$F -f lavfi -i "sine=frequency=330:duration=3" -f lavfi -i "color=c=red:s=32x32:d=1" -map 0:a -map 1:v -c:a libmp3lame -b:a 64k \
   -c:v mjpeg -disposition:v attached_pic -id3v2_version 3 -metadata title="SECRET-TITLE" tone.mp3
# 1 s WAV
$F -f lavfi -i "sine=frequency=220:duration=1" -c:a pcm_s16le tone.wav
ls -la clip.mp4 clip.webm portrait.mp4 tone.mp3 tone.wav
