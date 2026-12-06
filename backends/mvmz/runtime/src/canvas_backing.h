#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>
#include <zlib.h>

namespace canvas_backing {
// Leave output untouched on failure. A nonzero limit bounds both output size
// and vector capacity, so poorly compressible pixels retain their raw backing.
inline bool compress(const uint8_t *pixels, size_t bytes, size_t limit,
                     std::vector<uint8_t> &output) {
    if (bytes > std::numeric_limits<uInt>::max()) return false;
    z_stream stream = {};
    if (deflateInit(&stream, 1) != Z_OK) return false;
    stream.next_in = const_cast<Bytef *>(pixels);
    stream.avail_in = static_cast<uInt>(bytes);
    std::vector<uint8_t> compressed;
    uint8_t chunk[16384];
    int result;
    do {
        stream.next_out = chunk;
        stream.avail_out = sizeof(chunk);
        result = deflate(&stream, Z_FINISH);
        if (result != Z_OK && result != Z_STREAM_END) {
            deflateEnd(&stream); return false;
        }
        const size_t produced = sizeof(chunk) - stream.avail_out;
        if (limit) {
            if (produced > limit - compressed.size()) {
                deflateEnd(&stream); return false;
            }
            const size_t required = compressed.size() + produced;
            if (required > compressed.capacity()) {
                const size_t growth = compressed.capacity() > limit / 2
                    ? limit : compressed.capacity() * 2;
                compressed.reserve(std::min(limit, std::max(required, growth)));
            }
        }
        compressed.insert(compressed.end(), chunk, chunk + produced);
    } while (result != Z_STREAM_END);
    deflateEnd(&stream);
    output.swap(compressed);
    return true;
}
} // namespace canvas_backing
