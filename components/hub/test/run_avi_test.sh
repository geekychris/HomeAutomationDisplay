#!/usr/bin/env bash
# The AVI reader (avi.c) on the host, against what the hub's ffmpeg makes.
# Needs a C compiler and ffmpeg. Run from anywhere.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -O1 -o "$tmp/avi_test" "$here/avi_test.c" "$here/../avi.c"
ffmpeg -loglevel error -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=440:sample_rate=44100 \
    -t 3 -c:v libx264 -pix_fmt yuv420p -c:a aac "$tmp/src.mp4"
conv() {   # out, size box, sampling, audio args...
    local out=$1 box=$2 pix=$3; shift 3
    ffmpeg -nostdin -loglevel error -i "$tmp/src.mp4" -map 0:v:0 \
        -vf "fps=10,scale=$box:force_original_aspect_ratio=decrease:force_divisible_by=16,format=$pix" \
        -c:v mjpeg -q:v 8 "$@" -map_metadata -1 -f avi - > "$tmp/$out"
}
conv p4.avi 1024:592 yuvj420p -map 0:a:0? -c:a pcm_s16le -ar 32000 -ac 1
conv cyd.avi 320:240 yuvj444p -an
# Odd-sized audio chunks (mono 16-bit at 11025 Hz makes some), to test the pad byte.
conv odd.avi 480:320 yuvj420p -map 0:a:0? -c:a pcm_u8 -ar 11025 -ac 1
"$tmp/avi_test" "$tmp/p4.avi" 30 1 1024 576
"$tmp/avi_test" "$tmp/cyd.avi" 30 0 320 176
# 8-bit audio: the reader still finds every chunk (the player plays it silent).
"$tmp/avi_test" "$tmp/odd.avi" 30 2 480 272
