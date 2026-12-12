#!/usr/bin/env bash
# Run with no arguments for generated fixtures. Optional arguments are local
# animated WMVs with audio, passed as paths so no game assets enter the repo.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/wmv-test.XXXXXXXX")
trap 'rm -r -- "$work"' EXIT
flags=$(pkg-config --cflags --libs libavformat libavcodec libswresample libavutil)
# shellcheck disable=SC2086
"${CXX:-c++}" -std=c++14 -O2 -Wall -Wextra -fno-short-enums -I"$root/src/display" \
    "$root/src/display/wmv-decoder.cpp" "$root/tests/wmv-decoder.cpp" $flags -o "$work/check"

video='testsrc2=size=160x96:rate=25:duration=2'
audio='sine=frequency=440:sample_rate=22050:duration=2'
ffmpeg -nostdin -v error -f lavfi -i "$video" -f lavfi -i "$audio" \
    -c:v wmv2 -c:a wmav2 -b:a 64k "$work/mono.wmv"
ffmpeg -nostdin -v error -f lavfi -i "$video" -c:v wmv2 -an "$work/silent.wmv"
ffmpeg -nostdin -v error -f lavfi -i "$audio" -c:a wmav2 -b:a 64k "$work/audio-only.asf"
head -c 64 "$work/mono.wmv" > "$work/truncated.wmv"

check_audio() {
    local bytes
    # Use the system decoder as a reference for resampling and final flushing.
    bytes=$(ffmpeg -nostdin -v error -i "$1" -map 0:a:0 -ac 2 -ar 48000 -f s16le - | wc -c)
    "$work/check" "$@" "$((bytes / 4))"
}

check_audio "$work/mono.wmv" mono 160 96 50
"$work/check" "$work/silent.wmv" silent 160 96 50 0
"$work/check" "$work/audio-only.asf" x
"$work/check" "$work/truncated.wmv" x
for file in "$@"; do
    IFS=, read -r w h count < <(ffprobe -v error -select_streams v:0 -count_frames \
        -show_entries stream=width,height,nb_read_frames -of csv=p=0 "$file")
    check_audio "$file" audio "$w" "$h" "$count"
done
echo 'wmv-decoder: ok'
