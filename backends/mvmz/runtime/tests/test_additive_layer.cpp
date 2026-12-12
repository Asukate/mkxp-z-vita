// Standalone test: c++ -std=c++17 -I src tests/test_additive_layer.cpp
#include "additive_layer.h"
#include <cassert>

int main() {
    canvas2d::AdditiveLayer layer;
    dom::Canvas src;
    src.width = src.height = 512;
    canvas2d::DrawItem items[6];
    for (int i = 1; i < 5; ++i) {
        auto &q = items[i];
        q.gco = dom::Gco::LIGHTER;
        q.src = &src;
        q.sw = q.dw = q.sh = q.dh = 512;
        q.alpha = 0.2f;
    }
    size_t first, count;
    auto hit = [&](uint32_t frame) {
        return layer.observe(items, 6, 816, 624, frame, first, count);
    };
    for (unsigned i = 0; i < 7; ++i) {
        assert(!hit(i));
        assert(!hit(i));
    }
    assert(hit(7));
    assert(first == 1 && count == 4);
    layer.valid = true;
    assert(hit(8));
    items[3].m[5] += 1;
    assert(!hit(9) && !layer.valid);
    for (unsigned i = 10; i < 16; ++i) assert(!hit(i));
    assert(hit(16));
    layer.valid = true;
    ++src.version;
    assert(!hit(17) && !layer.valid);
    items[2].gco = dom::Gco::SOURCE_OVER;
    for (unsigned i = 18; i < 30; ++i) assert(!hit(i));
    items[2].gco = dom::Gco::LIGHTER;
    for (unsigned i = 30; i < 60; ++i) {
        items[2].alpha *= 0.99f;
        assert(!hit(i));
    }
}
