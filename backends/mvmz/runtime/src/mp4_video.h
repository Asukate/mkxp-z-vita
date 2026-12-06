#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Minimal MP4 (ISO BMFF) reader for a movie's first H.264 video track.
//
// SceAvPlayer stops H.264 High profile movies after a few frames on the Vita
// (Felvidek: every High profile movie ends at once). The runtime decodes
// those itself with the hardware AVC decoder (sceAvcdec); this reader gives
// it the samples, their display times and the SPS/PPS.
namespace mp4_video {

struct Track {
    int width = 0, height = 0;           // from the sample entry
    int profile = 0, level = 0;          // avcC profile_idc / level_idc
    int lengthSize = 4;                  // NAL length prefix bytes
    std::vector<std::vector<uint8_t>> sps, pps;
    uint32_t timescale = 0;
    uint64_t durationMs = 0;
    std::vector<uint64_t> offsets;       // file offset of each sample (decode order)
    std::vector<uint32_t> sizes;
    std::vector<int64_t> ptsMs;          // display time of each sample, first frame = 0
};

// Parses `path`. Returns false (with a short reason) when there is no usable
// H.264 video track.
bool parse(const std::string &path, Track &out, std::string &why);

// Converts one length-prefixed sample to Annex B (start codes) into `out`,
// with SPS/PPS first when `withParams`. Returns false on a malformed sample.
bool toAnnexB(const Track &t, const uint8_t *sample, uint32_t size, bool withParams,
              std::vector<uint8_t> &out);

} // namespace mp4_video
