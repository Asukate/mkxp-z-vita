#pragma once

#include "canvas2d.h"
#include <algorithm>
#include <cmath>

namespace canvas2d {

// Track a single repeated, expensive group of additive quads. Geometry
// and source identity are checked each frame before reusing an image.
struct AdditiveLayer {
    std::vector<DrawItem> key;
    const dom::Canvas *source = nullptr;
    int width = 0, height = 0, srcWidth = 0, srcHeight = 0;
    uint32_t version = 0, lastFrame = 0;
    unsigned stable = 0;
    bool valid = false;

    static bool same(const DrawItem &a, const DrawItem &b) {
        return a.sx == b.sx && a.sy == b.sy && a.sw == b.sw && a.sh == b.sh &&
               a.dx == b.dx && a.dy == b.dy && a.dw == b.dw && a.dh == b.dh &&
               a.alpha == b.alpha && std::equal(a.m, a.m + 6, b.m);
    }

    bool observe(const DrawItem *items, size_t n, int w, int h, uint32_t frame,
                 size_t &first, size_t &count) {
        for (size_t i = 0; i < n;) {
            const DrawItem &item = items[i];
            if (item.gco != dom::Gco::LIGHTER || !item.src) { ++i; continue; }
            const size_t start = i;
            float area = 0;
            while (i < n && items[i].gco == dom::Gco::LIGHTER && items[i].src == item.src) {
                const auto &q = items[i++];
                area += float(q.dw) * q.dh * std::fabs(q.m[0] * q.m[3] - q.m[1] * q.m[2]);
            }
            if (i - start < 3 || i - start > 64 || area < 2.f * w * h) continue;
            first = start;
            count = i - start;
            auto *src = item.src;
            if (source != src || srcWidth != src->width || srcHeight != src->height ||
                width != w || height != h || version != src->version || key.size() != count ||
                !std::equal(key.begin(), key.end(), items + first, same)) {
                key.assign(items + first, items + i);
                source = src;
                version = src->version;
                srcWidth = src->width;
                srcHeight = src->height;
                width = w;
                height = h;
                lastFrame = frame;
                stable = 1;
                valid = false;
                return false;
            }
            if (lastFrame != frame) {
                stable = frame - lastFrame <= 2 ? std::min(8u, stable + 1) : 1;
                lastFrame = frame;
            }
            return valid || stable == 8;
        }
        return false;
    }
};
} // namespace canvas2d
