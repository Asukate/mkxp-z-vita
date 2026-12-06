#include "mp4_video.h"
#include "mp4_box.h"

#include <algorithm>
#include <cstring>

namespace mp4_video {
namespace {

using mp4_box::be16;
using mp4_box::be32;
using mp4_box::be64;
using mp4_box::Span;
using mp4_box::child;
using mp4_box::path;

bool parseAvcC(const uint8_t *p, size_t n, Track &t, std::string &why) {
    if (n < 7 || p[0] != 1) { why = "bad avcC"; return false; }
    t.profile = p[1];
    t.level = p[3];
    t.lengthSize = (p[4] & 3) + 1;
    size_t at = 5;
    const int nSps = p[at++] & 0x1F;
    for (int i = 0; i < nSps; ++i) {
        if (at + 2 > n) { why = "avcC: short SPS"; return false; }
        const uint16_t len = be16(p + at); at += 2;
        if (at + len > n) { why = "avcC: short SPS"; return false; }
        t.sps.emplace_back(p + at, p + at + len); at += len;
    }
    if (at >= n) { why = "avcC: no PPS"; return false; }
    const int nPps = p[at++];
    for (int i = 0; i < nPps; ++i) {
        if (at + 2 > n) { why = "avcC: short PPS"; return false; }
        const uint16_t len = be16(p + at); at += 2;
        if (at + len > n) { why = "avcC: short PPS"; return false; }
        t.pps.emplace_back(p + at, p + at + len); at += len;
    }
    if (t.sps.empty() || t.pps.empty()) { why = "avcC: no SPS/PPS"; return false; }
    return true;
}

bool parseTrak(Span trak, Track &t, std::string &why) {
    static const char *hdlrPath[] = {"mdia", "hdlr"};
    Span hdlr;
    if (!path(trak, hdlrPath, 2, hdlr) || hdlr.n < 12 || memcmp(hdlr.p + 8, "vide", 4) != 0)
        return false;                       // not a video track: caller keeps looking

    static const char *mdhdPath[] = {"mdia", "mdhd"};
    Span mdhd;
    uint64_t mdDuration = 0;
    if (path(trak, mdhdPath, 2, mdhd) && mdhd.n >= 24) {
        if (mdhd.p[0] == 1 && mdhd.n >= 32) { t.timescale = be32(mdhd.p + 20); mdDuration = be64(mdhd.p + 24); }
        else { t.timescale = be32(mdhd.p + 12); mdDuration = be32(mdhd.p + 16); }
    }
    if (!t.timescale) { why = "video track has no timescale"; return false; }

    static const char *stblPath[] = {"mdia", "minf", "stbl"};
    Span stbl, stsd, stts, ctts;
    if (!path(trak, stblPath, 3, stbl)) { why = "video track has no sample table"; return false; }
    if (!child(stbl, "stsd", stsd) || stsd.n < 16) { why = "no stsd"; return false; }
    const uint8_t *entry = stsd.p + 8;
    const uint32_t entrySize = std::min<uint32_t>(be32(entry), (uint32_t)(stsd.n - 8));
    if (memcmp(entry + 4, "avc1", 4) != 0 && memcmp(entry + 4, "avc3", 4) != 0) {
        why = std::string("video codec '") + std::string((const char *)entry + 4, 4) + "' is not H.264";
        return false;
    }
    if (entrySize < 86) { why = "short video sample entry"; return false; }
    t.width = be16(entry + 32);
    t.height = be16(entry + 34);
    Span ext{entry + 86, entrySize - 86u}, avcC;
    if (!child(ext, "avcC", avcC)) { why = "no avcC"; return false; }
    if (!parseAvcC(avcC.p, avcC.n, t, why)) return false;

    if (!mp4_box::sampleTable(stbl, t.sizes, t.offsets, why)) return false;
    const size_t count = t.sizes.size();

    // Decode times (stts) plus composition offsets (ctts) = display times.
    if (!child(stbl, "stts", stts) || stts.n < 8) { why = "no stts"; return false; }
    std::vector<int64_t> pts(count, 0);
    {
        const uint32_t runs = be32(stts.p + 4);
        if (stts.n < 8 + (size_t)runs * 8) { why = "bad stts"; return false; }
        int64_t dts = 0;
        size_t s = 0;
        for (uint32_t r = 0; r < runs && s < count; ++r) {
            const uint32_t n = be32(stts.p + 8 + r * 8), delta = be32(stts.p + 12 + r * 8);
            for (uint32_t k = 0; k < n && s < count; ++k) { pts[s++] = dts; dts += delta; }
        }
        if (!mdDuration) mdDuration = (uint64_t)dts;
    }
    if (child(stbl, "ctts", ctts) && ctts.n >= 8) {
        const bool signedOff = ctts.p[0] == 1;
        const uint32_t runs = be32(ctts.p + 4);
        if (ctts.n < 8 + (size_t)runs * 8) { why = "bad ctts"; return false; }
        size_t s = 0;
        for (uint32_t r = 0; r < runs && s < count; ++r) {
            const uint32_t n = be32(ctts.p + 8 + r * 8), raw = be32(ctts.p + 12 + r * 8);
            const int64_t off = signedOff ? (int64_t)(int32_t)raw : (int64_t)raw;
            for (uint32_t k = 0; k < n && s < count; ++k) pts[s++] += off;
        }
    }
    // The first displayed frame shows at 0 (an edit list normally says the same).
    const int64_t minPts = *std::min_element(pts.begin(), pts.end());
    t.ptsMs.resize(count);
    for (size_t i = 0; i < count; ++i)
        t.ptsMs[i] = (pts[i] - minPts) * 1000 / (int64_t)t.timescale;
    t.durationMs = mdDuration * 1000u / t.timescale;
    return true;
}

} // namespace

bool parse(const std::string &filePath, Track &out, std::string &why) {
    out = Track{};
    std::vector<uint8_t> moov;
    if (!mp4_box::readMoov(filePath, moov, why)) return false;
    Span s{moov.data(), moov.size()};
    size_t pos = 0;
    while (pos + 8 <= s.n) {
        const uint32_t size = be32(s.p + pos);
        if (size < 8 || pos + size > s.n) break;
        if (memcmp(s.p + pos + 4, "trak", 4) == 0) {
            Track t;
            std::string reason;
            if (parseTrak(Span{s.p + pos + 8, size - 8u}, t, reason)) {
                out = std::move(t);
                return true;
            }
            if (!reason.empty()) { why = reason; return false; }
        }
        pos += size;
    }
    why = "no video track";
    return false;
}

bool toAnnexB(const Track &t, const uint8_t *p, uint32_t size, bool withParams,
              std::vector<uint8_t> &out) {
    static const uint8_t kStart[4] = {0, 0, 0, 1};
    out.clear();
    if (withParams) {
        for (const auto &v : t.sps) { out.insert(out.end(), kStart, kStart + 4); out.insert(out.end(), v.begin(), v.end()); }
        for (const auto &v : t.pps) { out.insert(out.end(), kStart, kStart + 4); out.insert(out.end(), v.begin(), v.end()); }
    }
    uint32_t at = 0;
    const int ls = t.lengthSize;
    while (at + (uint32_t)ls <= size) {
        uint32_t len = 0;
        for (int i = 0; i < ls; ++i) len = len << 8 | p[at + i];
        at += (uint32_t)ls;
        if (len == 0 || at + len > size) return false;
        out.insert(out.end(), kStart, kStart + 4);
        out.insert(out.end(), p + at, p + at + len);
        at += len;
    }
    return at == size && !out.empty();
}

} // namespace mp4_video
