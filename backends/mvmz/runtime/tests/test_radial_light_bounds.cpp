// Standalone test: c++ -std=c++17 -I src tests/test_radial_light_bounds.cpp
#include "radial_light_bounds.h"
#include <cassert>
#include <limits>

using canvas2d::RadialLightItem;

int main() {
    constexpr int w = 600, h = 440;
    RadialLightItem lights[] = {
        {-80, 150, 0, 1750, 1, 1, 1, 0, 0, 0, w, h},
        {-110, 1530, 0, 1750, 1, 1, 1, 0, 0, 0, w, h},
        {1190, 1390, 0, 1750, 1, 1, 1, 0, 0, 0, w, h},
        {1190, 50, 0, 1750, 1, 1, 1, 0, 0, 0, w, h}
    };
    auto saturated = [&] { return canvas2d::radialMaskSaturates(w, h, lights, 4); };
    assert(saturated());
    lights[0].g = .97f;
    assert(saturated());
    lights[0].g = .1f;
    assert(!saturated());
    lights[0].g = 1.f;
    lights[0].x1 = w - 1;
    assert(!saturated());
    lights[0].x1 = w;
    lights[0].r1 = std::numeric_limits<float>::quiet_NaN();
    assert(!saturated());

    // Multiple small lights saturate the corners but leave the center dark.
    RadialLightItem corners[8];
    for (int i = 0; i < 8; ++i) {
        corners[i] = {float(i & 1 ? w : 0), float(i & 2 ? h : 0), 0, 150,
                      1, 1, 1, 0, 0, 0, w, h};
    }
    assert(!canvas2d::radialMaskSaturates(w, h, corners, 8));
}
