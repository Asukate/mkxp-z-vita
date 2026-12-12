#!/usr/bin/env bash
# Static, decoder-only FFmpeg for the RGSS movie player. The SDK archive
# shipped with the CI image has no WMV3 or WMA Pro decoder.
set -euo pipefail
WS="$(realpath -m "${1:?usage: bootstrap-ffmpeg-vita.sh WORKSPACE [JOBS]}")"
JOBS="${2:-4}"
: "${VITASDK:?set VITASDK}"
export PATH="$VITASDK/bin:$PATH"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="$WS/prefix"
AREA="$WS/ffmpeg-vita"
VERSION=7.1.3
SHA=f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe
ARCHIVE="ffmpeg-$VERSION.tar.xz"
LIBS=(libavformat libavcodec libswresample libavutil)
mkdir -p "$AREA"
cd "$AREA"
# Both the recipe and the installed files must still match on a cached build.
sha256sum "$HERE/bootstrap-ffmpeg-vita.sh" "$HERE/ffmpeg-vita.patch" \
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
# WMA Pro's largest transform is 8192 samples. Omitting unused larger
# transforms saves nearly 16 MiB of static memory even outside playback.
patch -p1 --fuzz=0 < "$HERE/ffmpeg-vita.patch"
# FFmpeg expects int-sized enums. Only its dedicated C++ bridge shares
# this ABI. Input comes exclusively from the engine's custom AVIOContext.
./configure --prefix="$PREFIX" --enable-cross-compile --cross-prefix="$VITASDK/bin/arm-vita-eabi-" \
  --target-os=none --arch=armv7-a --cpu=cortex-a9 --enable-static --disable-shared \
  --disable-runtime-cpudetect --disable-armv5te --disable-armv6t2 --disable-pthreads --disable-iconv \
  --extra-cflags='-marm -mfpu=neon -mfloat-abi=hard -D_BSD_SOURCE -fno-short-enums -ffunction-sections -fdata-sections' \
  --disable-autodetect --disable-everything --disable-network --disable-doc --disable-programs \
  --disable-swscale --disable-avfilter --disable-avdevice --disable-postproc --disable-debug \
  --enable-demuxer=asf --enable-decoder=wmv1,wmv2,wmv3,vc1,wmav1,wmav2,wmapro \
  --enable-parser=vc1 --disable-encoders --disable-muxers
make -j"$JOBS"
make install-libs install-headers
cd "$PREFIX"
for lib in "${LIBS[@]}"; do
    sha256sum "lib/$lib.a" "lib/pkgconfig/$lib.pc" "include/$lib/"*.h
done > "$AREA/installed.new"
# 'sha256sum -c' runs from AREA on the next build.
sed 's|  |  ../prefix/|' "$AREA/installed.new" > "$AREA/installed.sha256"
rm "$AREA/installed.new"
mv "$AREA/inputs.new" "$AREA/inputs.sha256"
