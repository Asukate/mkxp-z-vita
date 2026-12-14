#pragma once

#include <cstdint>
#include <string>
#include <vector>

// WebM movies (VP8/VP9 video, Opus/Vorbis sound) decoded on the CPU with a
// decoder-only FFmpeg build (scripts/bootstrap-ffmpeg-webm-vita.sh).
//
// RPG Maker MV exports its movies as .webm, and some games ship nothing else
// (Escaped Chasm, issue 64). The Vita's hardware decoders take only H.264, so
// video.cpp plays these through its own-decoder path: one Stream decodes the
// pictures into its frame slots, a second one (same file, opened again)
// decodes the sound for the movie audio ring.
namespace webm_movie {

struct Stream;

enum class Kind { Video, Audio };

struct Info {
    int width = 0, height = 0;       // video: coded picture size
    int rate = 0, channels = 0;      // audio: as decoded (channels are cut to 2)
    uint64_t durationMs = 0;
    std::string codec;
};

// Opens the first stream of `kind` in `path`. nullptr (with a short reason)
// when the file has none or it cannot be decoded. `threads` > 1 decodes
// that many pictures at once (FFmpeg frame threads).
Stream *open(const std::string &path, Kind kind, Info &info, std::string &why, int threads = 1);

// Skips the in-loop deblocking filter while true: about a third less work
// per picture, slightly blockier. For pictures that are running late.
void setFastDecode(Stream *s, bool fast);

// Decodes the next picture into `dst`: an NV12 frame of dstW x dstH
// (luma plane, then interleaved Cb/Cr rows, pitch dstW). dstW/dstH may be
// larger than the picture (alignment); the extra edge repeats the last
// column/row. 1 = a picture, 0 = end of stream, -1 = error.
int nextVideo(Stream *s, uint8_t *dst, int dstW, int dstH, int64_t &ptsMs);

// Decodes the next block of sound as interleaved signed 16-bit samples,
// 1 or 2 channels at the rate `rate`. 1 = data, 0 = end of stream, -1 = error.
int nextAudio(Stream *s, std::vector<int16_t> &pcm, int &rate, int &channels, int64_t &ptsMs);

// Back to the first packet (looping movies).
bool rewind(Stream *s);

void close(Stream *s);

} // namespace webm_movie
