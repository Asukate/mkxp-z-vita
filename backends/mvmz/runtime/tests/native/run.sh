#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?usage: run.sh OUTPUT_DIRECTORY}"
mkdir -p "$OUT"
QJS="$ROOT/third_party/quickjs"
VERSION="$(cat "$QJS/VERSION")"
objects=()
for name in quickjs libregexp libunicode cutils dtoa; do
  gcc -c -O2 -g -fwrapv -fno-strict-aliasing -D_GNU_SOURCE -D__vita__ \
    -DCONFIG_VERSION="\"$VERSION\"" -I"$QJS" "$QJS/$name.c" -o "$OUT/$name.o"
  objects+=("$OUT/$name.o")
done
gcc -g -I"$QJS" "$ROOT/tests/native/allocator.c" "${objects[@]}" -lm -lpthread -ldl -o "$OUT/allocator"
"$OUT/allocator"
ffmpeg -hide_banner -loglevel error -f lavfi -i sine=frequency=440:duration=0.2 \
  -ar 44100 -ac 2 -c:a libvorbis -y "$OUT/tone.ogg"
g++ -std=c++17 -O1 -g -DVITA -ffunction-sections -fdata-sections \
  -I"$ROOT/tests/native/stubs" -I"$QJS" -I"$ROOT/src" -I"$ROOT/third_party/stb" \
  "$ROOT/tests/native/audio.cpp" "$ROOT/src/host_fs.cpp" "${objects[@]}" \
  -Wl,--gc-sections -lm -lpthread -ldl -o "$OUT/audio"
"$OUT/audio" "$OUT/tone.ogg"
for spec in '22050 1' '48000 2'; do
  read -r rate channels <<< "$spec"
  ffmpeg -hide_banner -loglevel error -f lavfi -i sine=frequency=440:duration=0.2 \
    -ar "$rate" -ac "$channels" -c:a libvorbis -y "$OUT/tone-$rate.ogg"
  "$OUT/audio" "$OUT/tone-$rate.ogg"
done
