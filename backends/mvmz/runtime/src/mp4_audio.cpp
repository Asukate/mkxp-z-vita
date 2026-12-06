#include "mp4_audio.h"
#include "mp4_box.h"

#include <cstdio>
#include <cstring>

namespace mp4_audio {
namespace {

static const int kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                               22050, 16000, 12000, 11025, 8000, 7350};

using mp4_box::be32;
using mp4_box::be64;
using mp4_box::Span;
using mp4_box::child;
using mp4_box::path;

// MPEG-4 descriptor length: up to four 7-bit groups.
bool descLen(const uint8_t *&p, const uint8_t *end, uint32_t &len) {
    len = 0;
    for (int i = 0; i < 4; ++i) {
        if (p >= end) return false;
        const uint8_t b = *p++;
        len = (len << 7) | (b & 0x7F);
        if (!(b & 0x80)) return true;
    }
    return true;
}

// Reads the AudioSpecificConfig out of an esds payload (after version/flags).
bool parseEsds(const uint8_t *p, const uint8_t *end, Track &t, std::string &why) {
    uint32_t len = 0;
    if (p >= end || *p++ != 0x03 || !descLen(p, end, len)) { why = "esds: no ES descriptor"; return false; }
    if (p + 3 > end) return false;
    p += 2;                               // ES_ID
    const uint8_t flags = *p++;
    if (flags & 0x80) p += 2;             // dependsOn_ES_ID
    if (flags & 0x40) { if (p >= end) return false; p += 1 + *p; }   // URL
    if (flags & 0x20) p += 2;             // OCR_ES_Id
    if (p >= end || *p++ != 0x04 || !descLen(p, end, len)) { why = "esds: no decoder config"; return false; }
    if (p + 13 > end) return false;
    const uint8_t oti = p[0];
    if (oti != 0x40 && oti != 0x66 && oti != 0x67 && oti != 0x68) {
        why = "audio is not AAC (object type indication " + std::to_string(oti) + ")";
        return false;
    }
    p += 13;
    if (p >= end || *p++ != 0x05 || !descLen(p, end, len) || len < 2 || p + 2 > end) {
        why = "esds: no AudioSpecificConfig";
        return false;
    }
    const uint32_t bits = (uint32_t)p[0] << 8 | p[1];
    t.objectType = (int)(bits >> 11);
    t.sampleRateIndex = (int)((bits >> 7) & 0xF);
    t.channelConfig = (int)((bits >> 3) & 0xF);
    if (t.sampleRateIndex >= 13) { why = "explicit AAC sample rate is not supported"; return false; }
    t.sampleRate = kRates[t.sampleRateIndex];
    return true;
}

bool parseTrak(Span trak, Track &t, std::string &why) {
    static const char *hdlrPath[] = {"mdia", "hdlr"};
    Span hdlr;
    if (!path(trak, hdlrPath, 2, hdlr) || hdlr.n < 12 || memcmp(hdlr.p + 8, "soun", 4) != 0)
        return false;                       // not a sound track: caller keeps looking

    static const char *mdhdPath[] = {"mdia", "mdhd"};
    Span mdhd;
    if (path(trak, mdhdPath, 2, mdhd) && mdhd.n >= 24)
        t.timescale = mdhd.p[0] == 1 ? be32(mdhd.p + 20) : be32(mdhd.p + 12);

    static const char *stblPath[] = {"mdia", "minf", "stbl"};
    Span stbl, stsd;
    if (!path(trak, stblPath, 3, stbl)) { why = "sound track has no sample table"; return false; }
    if (!child(stbl, "stsd", stsd) || stsd.n < 16) { why = "no stsd"; return false; }

    // First sample entry; must be mp4a. Search it for esds (QuickTime files
    // put it inside a 'wave' box, so a byte search is the robust option).
    const uint8_t *entry = stsd.p + 8;
    const uint32_t entrySize = be32(entry);
    if (memcmp(entry + 4, "mp4a", 4) != 0) {
        why = std::string("audio codec '") + std::string((const char *)entry + 4, 4) + "' is not AAC";
        return false;
    }
    const uint8_t *eend = entry + (entrySize <= stsd.n - 8 ? entrySize : stsd.n - 8);
    const uint8_t *esds = nullptr;
    for (const uint8_t *q = entry + 8; q + 4 <= eend; ++q)
        if (memcmp(q, "esds", 4) == 0) { esds = q + 4; break; }
    if (!esds || esds + 4 > eend) { why = "no esds"; return false; }
    if (!parseEsds(esds + 4, eend, t, why)) return false;
    if (t.objectType != 2) {
        why = "AAC object type " + std::to_string(t.objectType) + " (only AAC-LC)";
        return false;
    }
    if (t.channelConfig < 1 || t.channelConfig > 2) {
        why = "AAC channel config " + std::to_string(t.channelConfig) + " (only mono/stereo)";
        return false;
    }

    if (!mp4_box::sampleTable(stbl, t.sizes, t.offsets, why)) return false;
    return true;
}

} // namespace

bool parse(const std::string &filePath, Track &out, std::string &why) {
    out = Track{};
    std::vector<uint8_t> moov;
    if (!mp4_box::readMoov(filePath, moov, why)) return false;

    // First sound track, as a browser would play.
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
    why = "no sound track";
    return false;
}

void adtsHeader(const Track &t, uint32_t payload, uint8_t *h) {
    const uint32_t len = payload + 7;
    h[0] = 0xFF;
    h[1] = 0xF1;                                  // MPEG-4, layer 0, no CRC
    h[2] = (uint8_t)((t.objectType - 1) << 6 | t.sampleRateIndex << 2 | t.channelConfig >> 2);
    h[3] = (uint8_t)((t.channelConfig & 3) << 6 | len >> 11);
    h[4] = (uint8_t)(len >> 3);
    h[5] = (uint8_t)((len & 7) << 5 | 0x1F);
    h[6] = 0xFC;
}

bool readAdts(const std::string &filePath, const Track &t, std::vector<uint8_t> &data,
              std::vector<uint32_t> &frameStart, std::vector<uint32_t> &frameSize,
              std::string &why) {
    const size_t n = t.sizes.size();
    size_t total = 0;
    for (uint32_t s : t.sizes) total += s + 7;
    if (total > (64u << 20)) { why = "audio track too large"; return false; }
    FILE *f = fopen(filePath.c_str(), "rb");
    if (!f) { why = "cannot open"; return false; }
    data.resize(total);
    frameStart.resize(n);
    frameSize.resize(n);
    size_t w = 0;
    long pos = -1;
    for (size_t i = 0; i < n; ++i) {
        const uint32_t len = t.sizes[i] + 7;
        if (len > 0x1FFF) { fclose(f); why = "AAC frame too large"; return false; }
        uint8_t *h = data.data() + w;
        adtsHeader(t, t.sizes[i], h);
        // Samples in one chunk are contiguous: seek only when needed.
        if ((long)t.offsets[i] != pos && fseek(f, (long)t.offsets[i], SEEK_SET) != 0) {
            fclose(f);
            why = "seek failed";
            return false;
        }
        if (fread(h + 7, 1, t.sizes[i], f) != t.sizes[i]) {
            fclose(f);
            why = "short read";
            return false;
        }
        pos = (long)(t.offsets[i] + t.sizes[i]);
        frameStart[i] = (uint32_t)w;
        frameSize[i] = len;
        w += len;
    }
    fclose(f);
    return true;
}

} // namespace mp4_audio
