// c++ -std=c++17 -O2 -I src -I third_party/stb tests/test_mv_bitmap_text.cpp src/canvas2d.cpp src/apng_player.cpp -lz
// Pass a local TTF font path as the sole argument.
#include "mv_bitmap_text.h"
#include <cassert>
#include <cstring>

int main(int argc, char **argv) {
    using namespace canvas2d;
    assert(argc == 2);
    loadFont("GameFont", argv[1]);
    assert(isFontLoaded("GameFont"));
    dom::Canvas c;
    c.width = 180;
    c.height = 64;
    c.pixels.resize(c.width * c.height);
    for (auto align : {"left", "right", "center", "undefined"})
    for (auto alpha : {0.f, .43f, 1.f})
    for (auto width : {60.f, 180.f})
    for (auto line : {0.f, 2.f, 5.f}) {
        c.state.globalAlpha = alpha;
        c.state.hasGradientFill = true;
        c.state.hasPatternFill = true;
        c.state.patternCanvas = &c;
        c.state.pathX.push_back(2.f);
        auto fast = c;
        auto ref = c;
        auto &s = ref.state;
        s.font = "24px GameFont";
        s.textAlign = align;
        s.textBaseline = "alphabetic";
        s.globalAlpha = 1.f;
        s.strokeStyle = "rgba(36,64,12,0.6)";
        parseColor(s.strokeStyle, s.strokeR, s.strokeG, s.strokeB, s.strokeA);
        s.lineWidth = line;
        s.lineJoin = "round";
        strokeText(&ref, "HP 120/165", 90, 36.4f, width);
        s.globalAlpha = alpha;
        s.fillStyle = "#fe432a";
        s.hasGradientFill = s.hasPatternFill = false;
        s.patternCanvas = nullptr;
        parseColor(s.fillStyle, s.fillR, s.fillG, s.fillB, s.fillA);
        fillText(&ref, "HP 120/165", 90, 36.4f, width);
        drawBitmapText(&fast, "HP 120/165", 90, 36.4f, width, s.font, align, s.strokeStyle, line, s.fillStyle);
        assert(fast.version == ref.version);
        assert(!std::memcmp(fast.pixels.data(), ref.pixels.data(), c.pixels.size()*sizeof(dom::RGBA)));
        if (alpha == 1.f) assert(std::memcmp(fast.pixels.data(), c.pixels.data(), c.pixels.size()*sizeof(dom::RGBA)));
        assert(fast.state.globalAlpha == alpha && fast.state.hasGradientFill && fast.state.hasPatternFill);
        assert(fast.state.patternCanvas == &c && fast.state.pathX == c.state.pathX);
        assert(fast.state.font == c.state.font && fast.state.lineJoin == c.state.lineJoin);
    }
}
