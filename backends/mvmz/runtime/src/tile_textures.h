#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace canvas2d {

// The Vita may load one PNG through several URLs. Keep distinct canvas state
// and CPU bytes. Only the immutable names of a finished GPU upload are shared.
// The backend must delete or quarantine them exactly once, on last release.
class TileTextures {
    using Names = std::vector<uint32_t>;
    std::shared_ptr<const Names> names;

public:
    bool empty() const { return !names; }
    size_t size() const { return names ? names->size() : 0; }
    const uint32_t *data() const { return names->data(); }
    uint32_t operator[](size_t i) const { return (*names)[i]; }
    bool shared() const { return names.use_count() > 1; }
    uint64_t attributedBytes(uint64_t total) const {
        return names ? total / names.use_count() : 0;
    }
    void take(Names &&ids) { names = std::make_shared<Names>(std::move(ids)); }
    void reset() { names.reset(); }
};

inline bool sameEncodedTiles(const std::vector<uint8_t> &bytes, const uint8_t *src, size_t n) {
    return n && bytes.size() == n && !std::memcmp(bytes.data(), src, n);
}

} // namespace canvas2d
