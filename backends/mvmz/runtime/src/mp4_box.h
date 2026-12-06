#pragma once

// ISO BMFF box helpers shared by the MP4 track readers (mp4_audio, mp4_video).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mp4_box {

inline uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
inline uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
inline uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

struct Span {
    const uint8_t *p = nullptr;
    size_t n = 0;
};

// Finds the first child box `type` inside [s.p, s.p + s.n). Returns its payload.
inline bool child(Span s, const char *type, Span &out) {
    size_t at = 0;
    while (at + 8 <= s.n) {
        uint64_t size = be32(s.p + at);
        size_t head = 8;
        if (size == 1) {
            if (at + 16 > s.n) return false;
            size = be64(s.p + at + 8);
            head = 16;
        } else if (size == 0) {
            size = s.n - at;
        }
        if (size < head || at + size > s.n) return false;
        if (memcmp(s.p + at + 4, type, 4) == 0) {
            out.p = s.p + at + head;
            out.n = (size_t)size - head;
            return true;
        }
        at += (size_t)size;
    }
    return false;
}

inline bool path(Span s, const char *const *types, int count, Span &out) {
    Span cur = s;
    for (int i = 0; i < count; ++i)
        if (!child(cur, types[i], cur)) return false;
    out = cur;
    return true;
}

// Reads the whole top-level moov box of `filePath`.
inline bool readMoov(const std::string &filePath, std::vector<uint8_t> &moov, std::string &why) {
    moov.clear();
    FILE *f = fopen(filePath.c_str(), "rb");
    if (!f) { why = "cannot open"; return false; }
    uint8_t head[16];
    long at = 0;
    while (fseek(f, at, SEEK_SET) == 0 && fread(head, 1, 8, f) == 8) {
        uint64_t size = be32(head);
        long headLen = 8;
        if (size == 1) {
            if (fread(head + 8, 1, 8, f) != 8) break;
            size = be64(head + 8);
            headLen = 16;
        }
        if (size == 0 || size < (uint64_t)headLen) break;
        if (memcmp(head + 4, "moov", 4) == 0) {
            if (size > (64u << 20)) { why = "moov too large"; break; }
            moov.resize((size_t)(size - headLen));
            if (fread(moov.data(), 1, moov.size(), f) != moov.size()) moov.clear();
            break;
        }
        at += (long)size;
    }
    fclose(f);
    if (moov.empty()) { if (why.empty()) why = "no moov box"; return false; }
    return true;
}

// Sample sizes and file offsets from stsz/stco|co64/stsc of one stbl.
inline bool sampleTable(Span stbl, std::vector<uint32_t> &sizes, std::vector<uint64_t> &offsets,
                        std::string &why) {
    Span stsz, stsc, stco;
    if (!child(stbl, "stsz", stsz) || stsz.n < 12) { why = "no stsz"; return false; }
    const uint32_t fixedSize = be32(stsz.p + 4);
    const uint32_t count = be32(stsz.p + 8);
    if (count == 0 || (fixedSize == 0 && stsz.n < 12 + (size_t)count * 4)) { why = "bad stsz"; return false; }
    sizes.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        sizes[i] = fixedSize ? fixedSize : be32(stsz.p + 12 + i * 4);

    std::vector<uint64_t> chunks;
    if (child(stbl, "stco", stco) && stco.n >= 8) {
        const uint32_t n = be32(stco.p + 4);
        if (stco.n < 8 + (size_t)n * 4) { why = "bad stco"; return false; }
        for (uint32_t i = 0; i < n; ++i) chunks.push_back(be32(stco.p + 8 + i * 4));
    } else if (child(stbl, "co64", stco) && stco.n >= 8) {
        const uint32_t n = be32(stco.p + 4);
        if (stco.n < 8 + (size_t)n * 8) { why = "bad co64"; return false; }
        for (uint32_t i = 0; i < n; ++i) chunks.push_back(be64(stco.p + 8 + i * 8));
    } else {
        why = "no chunk offsets";
        return false;
    }
    if (!child(stbl, "stsc", stsc) || stsc.n < 8) { why = "no stsc"; return false; }
    const uint32_t runs = be32(stsc.p + 4);
    if (runs == 0 || stsc.n < 8 + (size_t)runs * 12) { why = "bad stsc"; return false; }

    offsets.resize(count);
    uint32_t sample = 0;
    for (uint32_t r = 0; r < runs && sample < count; ++r) {
        const uint32_t first = be32(stsc.p + 8 + r * 12);           // 1-based
        const uint32_t perChunk = be32(stsc.p + 8 + r * 12 + 4);
        const uint32_t last = r + 1 < runs ? be32(stsc.p + 8 + (r + 1) * 12) : (uint32_t)chunks.size() + 1;
        for (uint32_t c = first; c < last && c <= chunks.size() && sample < count; ++c) {
            uint64_t at = chunks[c - 1];
            for (uint32_t k = 0; k < perChunk && sample < count; ++k) {
                offsets[sample] = at;
                at += sizes[sample];
                ++sample;
            }
        }
    }
    if (sample != count) { why = "sample table does not cover every sample"; return false; }
    return true;
}

} // namespace mp4_box
