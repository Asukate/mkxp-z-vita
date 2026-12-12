#pragma once
#include "canvas2d.h"
#include <algorithm>
#include <cmath>

namespace canvas2d {

// Conservative early-out for additive radial masks. A linear light contributes
// max(0, 1 - distance / radius) * color. Omitting the clamp gives a concave
// lower bound, so the sum reaches its minimum at one of the four corners.
// Keep negative terms in this test: summing *clamped* corner intensities can
// miss a dark spot in the middle. Ignore clipped or non-linear lights entirely.
inline bool radialMaskSaturates(int width, int height, const RadialLightItem *items, size_t n) {
    if (n < 2) return false;
    float lower[4] = {};
    for (size_t i = 0; i < n; ++i) {
        const auto &l = items[i];
        if (!(l.x0 <= 0 && l.y0 <= 0 && l.x1 >= width && l.y1 >= height &&
              l.r0 == 0 && l.r1 >= 128 && std::isfinite(l.r1) && l.brightness == 0 &&
              l.r >= 0 && l.r <= 1 && l.g >= 0 && l.g <= 1 && l.b >= 0 && l.b <= 1))
            continue;
        const float intensity = std::min(l.r, std::min(l.g, l.b));
        const float inv = 1.f / l.r1;
        for (int j = 0; j < 4; ++j) {
            const float dx = ((j & 1) ? width : 0) - l.cx;
            const float dy = ((j & 2) ? height : 0) - l.cy;
            const float distance = std::sqrt(dx * dx + dy * dy);
            // A tap on the 128-square falloff map is at most 2*sqrt(2)/128
            // from the true point in radius units. Reserve 5% per light for
            // this, 8-bit quantization, intensity batching and interpolation.
            lower[j] += intensity * (1.f - distance * inv) - 0.05f;
        }
    }
    return lower[0] >= 1.f && lower[1] >= 1.f && lower[2] >= 1.f && lower[3] >= 1.f;
}

} // namespace canvas2d
