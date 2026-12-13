#pragma once
#include "canvas2d.h"
#include "tile_textures.h"

namespace canvas2d {

// Simultaneous large pictures can arrive several frames before first use
// (e.g. battle actor sheets during a scene transition). Hold the completed
// worker buffers briefly, without allocating copies. The canvas still owns
// its original encoded image, so a miss is always harmless.
class PendingTiles {
    static constexpr size_t kSlots = 4;
    static constexpr uint32_t kExpireFrames = 60u;
    static constexpr uint64_t kMaxSlotBytes = 12ull << 20;
    static constexpr uint64_t kMaxTotalBytes = 24ull << 20;

    struct Slot {
        std::vector<PrepackedTile> tiles;
        std::vector<uint8_t> png;
        int w = 0, h = 0;
        uint32_t start = 0;
        uint64_t bytes = 0;
    } slots[kSlots];

public:
    void expire(uint32_t now) {
        for (auto &s : slots)
            if (!s.tiles.empty() && now - s.start >= kExpireFrames) s = {};
    }

    bool hold(int w, int h, std::vector<PrepackedTile> &tiles,
              std::vector<uint8_t> &png, uint32_t now, size_t heapRoom) {
        expire(now);
        // The buffers are already charged to the heap at this point. Leave
        // space for subsequent decodes, even under bursts of image loads.
        if (heapRoom < (24u << 20)) {
            for (auto &s : slots) s = {};
            return false;
        }
        if (tiles.empty() || png.empty()) return false;
        uint64_t bytes = png.capacity() + uint64_t(tiles.capacity()) * sizeof(PrepackedTile);
        for (const auto &tile : tiles) bytes += tile.packed16.capacity();
        if (bytes > kMaxSlotBytes) return false;
        uint64_t totalBytes = 0;
        Slot *free = nullptr;
        for (auto &s : slots) {
            if (s.tiles.empty()) {
                if (!free) free = &s;
            } else {
                if (s.w == w && s.h == h && sameEncodedTiles(s.png, png.data(), png.size()))
                    return false;
                totalBytes += s.bytes;
            }
        }
        if (!free || totalBytes + bytes > kMaxTotalBytes) return false;
        free->w = w;
        free->h = h;
        free->start = now;
        free->bytes = bytes;
        free->tiles.swap(tiles);
        free->png.swap(png);
        return true;
    }

    std::vector<PrepackedTile> take(int w, int h, const std::vector<uint8_t> &png, uint32_t now) {
        expire(now);
        for (auto &s : slots) {
            if (s.w != w || s.h != h || !sameEncodedTiles(s.png, png.data(), png.size())) continue;
            std::vector<PrepackedTile> result;
            result.swap(s.tiles);
            s = {};
            return result;
        }
        return {};
    }
};
} // namespace canvas2d
