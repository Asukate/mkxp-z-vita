#!/usr/bin/env bash
# Static, decoder-only FFmpeg for the MV/MZ runtime's WebM movies (VP8/VP9
# video, Opus/Vorbis sound). RPG Maker MV exports movies as .webm; the
# Vita's hardware decoders only take H.264, so these are decoded on the CPU.
# Same FFmpeg release and patch as bootstrap-ffmpeg-vita.sh (the RGSS WMV
# player), in its own prefix: the two builds enable different codecs.
set -euo pipefail
WS="$(realpath -m "${1:?usage: bootstrap-ffmpeg-webm-vita.sh WORKSPACE [JOBS]}")"
JOBS="${2:-4}"
: "${VITASDK:?set VITASDK}"
export PATH="$VITASDK/bin:$PATH"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="$WS/ffmpeg-webm/prefix"
AREA="$WS/ffmpeg-webm"
VERSION=7.1.3
SHA=f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe
ARCHIVE="ffmpeg-$VERSION.tar.xz"
LIBS=(libavformat libavcodec libswresample libavutil)
mkdir -p "$AREA"
cd "$AREA"
# Both the recipe and the installed files must still match on a cached build.
sha256sum "$HERE/bootstrap-ffmpeg-webm-vita.sh" "$HERE/ffmpeg-vita.patch" \
    "$VITASDK/bin/arm-vita-eabi-gcc" > inputs.new
if cmp -s inputs.new inputs.sha256 && sha256sum -c --quiet installed.sha256; then
    rm inputs.new
    exit 0
fi
if [[ ! -f "$ARCHIVE" ]]; then
    bash "$HERE/download-source.sh" "$ARCHIVE" "$SHA" \
        "https://ffmpeg.org/releases/$ARCHIVE" "https://www.ffmpeg.org/releases/$ARCHIVE"
fi
printf '%s  %s\n' "$SHA" "$ARCHIVE" | sha256sum -c -
BUILD="$(mktemp -d "$AREA/build.XXXXXX")"
trap 'rm -rf -- "$BUILD"' EXIT
tar -xJf "$ARCHIVE" -C "$BUILD" --strip-components=1
cd "$BUILD"
# Transforms above 8192 samples are unused here too (Vorbis' largest MDCT is
# 8192): leaving them out saves nearly 16 MiB of static memory.
patch -p1 --fuzz=0 < "$HERE/ffmpeg-vita.patch"
# FFmpeg expects int-sized enums: webm_movie.cpp, the only file that
# includes its headers, is built with -fno-short-enums too. The Opus
# decoder needs libswresample. Pthreads: frame-threaded picture decode.
# Input comes exclusively from the runtime's own AVIOContext.
./configure --prefix="$PREFIX" --enable-cross-compile --cross-prefix="$VITASDK/bin/arm-vita-eabi-" \
  --target-os=none --arch=armv7-a --cpu=cortex-a9 --enable-static --disable-shared \
  --disable-runtime-cpudetect --disable-armv5te --disable-armv6t2 --enable-pthreads --disable-iconv \
  --extra-cflags='-marm -mfpu=neon -mfloat-abi=hard -D_BSD_SOURCE -fno-short-enums -ffunction-sections -fdata-sections' \
  --disable-autodetect --disable-everything --disable-network --disable-doc --disable-programs \
  --disable-swscale --disable-avfilter --disable-avdevice --disable-postproc --disable-debug \
  --enable-demuxer=matroska --enable-decoder=vp8,vp9,opus,vorbis \
  --enable-parser=vp8,vp9,opus,vorbis --disable-encoders --disable-muxers
make -j"$JOBS"
make install-libs install-headers
cd "$PREFIX"
for lib in "${LIBS[@]}"; do
    sha256sum "lib/$lib.a" "lib/pkgconfig/$lib.pc" "include/$lib/"*.h
done > "$AREA/installed.new"
# 'sha256sum -c' runs from AREA on the next build.
sed 's|  |  prefix/|' "$AREA/installed.new" > "$AREA/installed.sha256"
rm "$AREA/installed.new"
mv "$AREA/inputs.new" "$AREA/inputs.sha256"
