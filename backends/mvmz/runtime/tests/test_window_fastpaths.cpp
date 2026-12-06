// The CPU drawImage fast path and canvas2d::adjustTone give the same pixels as
// the general paths. Build on Linux: g++ -std=c++17 -O2 -I vita-runtime/src
// -I vita-runtime/third_party/stb vita-runtime/tests/test_window_fastpaths.cpp
// vita-runtime/src/canvas2d.cpp -o test_window_fastpaths
#include "canvas2d.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using dom::Canvas;
using dom::RGBA;
static unsigned g_seed = 12345;
static unsigned rnd() { g_seed = g_seed * 1103515245u + 12345u; return g_seed >> 8; }
static Canvas mk(int w, int h, bool random) {
    Canvas c; c.width = w; c.height = h; c.pixels.resize((size_t)w * h);
    for (auto &p : c.pixels) {
        if (!random) { p = {0, 0, 0, 0}; continue; }
        unsigned k = rnd() % 4;
        uint8_t a = k == 0 ? 0 : k == 1 ? 255 : (uint8_t)(rnd() % 256);
        // Premultiplied storage: rgb <= a.
        p = {(uint8_t)(a ? rnd() % (a + 1) : 0), (uint8_t)(a ? rnd() % (a + 1) : 0),
             (uint8_t)(a ? rnd() % (a + 1) : 0), a};
    }
    return c;
}
static bool same(const Canvas &a, const Canvas &b) {
    return a.pixels.size() == b.pixels.size() &&
           std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(RGBA)) == 0;
}
int main() {
    canvas2d::setBackend(nullptr);
    int fails = 0;
    for (int t = 0; t < 400; ++t) {
        Canvas src = mk(192, 192, true);
        Canvas base = mk(150 + rnd() % 60, 100 + rnd() % 60, t % 2 == 0);
        Canvas fast = base, slow = base;
        int sx = rnd() % 96, sy = rnd() % 96, sw = 1 + rnd() % 96, sh = 1 + rnd() % 96;
        int dx = (int)(rnd() % 200) - 30, dy = (int)(rnd() % 160) - 30;
        int dw = 1 + rnd() % 260, dh = 1 + rnd() % 200;
        if (t % 3 == 0) { dw = sw; dh = sh; }
        if (t % 5 == 0) {
            for (Canvas *c : {&fast, &slow}) {
                c->state.clipping = true; c->state.clipX = 10.5f; c->state.clipY = 7;
                c->state.clipW = 90.25f; c->state.clipH = 60;
            }
        }
        // hasTransform with the identity matrix forces the general loop.
        slow.state.hasTransform = true;
        canvas2d::drawImage(&fast, &src, sx, sy, sw, sh, dx, dy, dw, dh);
        canvas2d::drawImage(&slow, &src, sx, sy, sw, sh, dx, dy, dw, dh);
        if (!same(fast, slow)) { fprintf(stderr, "drawImage mismatch t=%d\n", t); ++fails; }
    }
    // adjustTone vs getImageData + Uint8ClampedArray add + putImageData.
    const double tones[][3] = {{-68, -68, 0}, {17, 0, -255}, {0.5, -0.5, 2.5}, {255, 255, 255}, {-1.5, 3.49, 100}};
    for (auto &tn : tones) {
        Canvas a = mk(160, 90, true), b = a;
        canvas2d::adjustTone(&a, tn[0], tn[1], tn[2]);
        std::vector<uint8_t> img((size_t)b.width * b.height * 4);
        canvas2d::getImageData(&b, 0, 0, b.width, b.height, img.data());
        for (size_t i = 0; i < img.size(); i += 4)
            for (int k = 0; k < 3; ++k) {
                double x = img[i + k] + tn[k];
                img[i + k] = !(x > 0) ? 0 : x >= 255 ? 255 : (uint8_t)std::nearbyint(x);
            }
        canvas2d::putImageData(&b, img.data(), 0, 0, b.width, b.height);
        if (!same(a, b)) { fprintf(stderr, "adjustTone mismatch %g %g %g\n", tn[0], tn[1], tn[2]); ++fails; }
    }
    if (fails) { fprintf(stderr, "FAIL: %d\n", fails); return 1; }
    puts("PASS: drawImage fast path and adjustTone match the general paths");
    return 0;
}
