// Bilinear upscale helpers shared by the backend and the host test.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

// Bilinear sample of canvas pixel (x, y) from a w x h canvas stored sw x sh.
static inline void sampleBilinear(const uint8_t *src, int sw, int sh, int x, int y, int w, int h,
                                  uint8_t *out) {
    float u = (x + 0.5f) * sw / w - 0.5f, v = (y + 0.5f) * sh / h - 0.5f;
    if (u < 0) u = 0;
    if (v < 0) v = 0;
    int ix = (int)u, iy = (int)v;
    if (ix > sw - 1) ix = sw - 1;
    if (iy > sh - 1) iy = sh - 1;
    const int ix1 = std::min(ix + 1, sw - 1), iy1 = std::min(iy + 1, sh - 1);
    const unsigned fx = (unsigned)((u - ix) * 256.f), fy = (unsigned)((v - iy) * 256.f);
    const uint8_t *a = src + ((size_t)iy * sw + ix) * 4, *b = src + ((size_t)iy * sw + ix1) * 4;
    const uint8_t *cc = src + ((size_t)iy1 * sw + ix) * 4, *d = src + ((size_t)iy1 * sw + ix1) * 4;
    for (int k = 0; k < 4; ++k) {
        const unsigned top = a[k] * (256 - fx) + b[k] * fx;
        const unsigned bot = cc[k] * (256 - fx) + d[k] * fx;
        out[k] = (uint8_t)((top * (256 - fy) + bot * fy + 32768) >> 16);
    }
}

static inline void upscaleBilinear(const uint8_t *src, int sw, int sh, uint8_t *dst, int w, int h) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            sampleBilinear(src, sw, sh, x, y, w, h, dst + ((size_t)y * w + x) * 4);
}

// buf holds w*h pixels; the sw x sh image sits at its end. Stretches it over
// the whole buffer top-down. Rows of the small image are read only after the
// rows above them are written, except near the bottom, where the remaining
// small rows are copied out first. Needs no second full-size block.
static inline void upscaleInPlace(uint8_t *buf, int sw, int sh, int w, int h) {
    const size_t base = ((size_t)w * h - (size_t)sw * sh) * 4;
    const uint8_t *small = buf + base;
    std::vector<uint8_t> tail;
    int tailFrom = sh;   // first small row held in `tail`
    for (int y = 0; y < h; ++y) {
        float v = (y + 0.5f) * sh / h - 0.5f;
        if (v < 0) v = 0;
        int iy = (int)v;
        if (iy > sh - 1) iy = sh - 1;
        if (tail.empty() && (size_t)(y + 1) * w * 4 > base + (size_t)iy * sw * 4) {
            tailFrom = iy;
            tail.assign(small + (size_t)iy * sw * 4, small + (size_t)sh * sw * 4);
        }
        uint8_t *row = buf + (size_t)y * w * 4;
        if (tail.empty()) {
            for (int x = 0; x < w; ++x) sampleBilinear(small, sw, sh, x, y, w, h, row + (size_t)x * 4);
        } else {
            // Same sampling, with rows >= tailFrom taken from the copy.
            const uint8_t *src = tail.data() - (size_t)tailFrom * sw * 4;
            for (int x = 0; x < w; ++x) sampleBilinear(src, sw, sh, x, y, w, h, row + (size_t)x * 4);
        }
    }
}
