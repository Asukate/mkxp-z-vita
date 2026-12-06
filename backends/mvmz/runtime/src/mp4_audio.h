#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Minimal MP4 (ISO BMFF) reader for a movie's first AAC audio track.
//
// SceAvPlayer's own audio is unreliable on the Vita: the first player of a
// session returns no audio at all, and a file with two audio tracks (as
// browsers allow; they play the first) comes back as noise. The runtime
// therefore reads the first sound track itself and decodes it with the
// hardware AAC decoder, while SceAvPlayer keeps doing the video.
namespace mp4_audio {

struct Track {
    int objectType = 0;        // AAC audio object type (2 = LC)
    int sampleRateIndex = 0;   // ADTS frequency index
    int sampleRate = 0;
    int channelConfig = 0;
    uint32_t timescale = 0;    // mdhd timescale of the track
    std::vector<uint64_t> offsets;   // file offset of each AAC access unit
    std::vector<uint32_t> sizes;     // size of each AAC access unit
};

// Parses `path`. Returns false (with a short reason) when the file has no
// usable AAC-LC sound track.
bool parse(const std::string &path, Track &out, std::string &why);

// Writes the 7-byte ADTS header for one access unit of `payload` bytes.
void adtsHeader(const Track &t, uint32_t payload, uint8_t *h);

// Reads every access unit of `t` from `path` into one buffer, each prefixed
// with a 7-byte ADTS header (so the decoder gets the config with each frame).
// `frameStart[i]` / `frameSize[i]` index the ADTS frames in `data`.
bool readAdts(const std::string &path, const Track &t, std::vector<uint8_t> &data,
              std::vector<uint32_t> &frameStart, std::vector<uint32_t> &frameSize,
              std::string &why);

} // namespace mp4_audio
