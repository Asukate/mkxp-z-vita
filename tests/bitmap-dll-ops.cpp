// Host test for util/bitmap-dll-ops.h (Win32 bitmap DLL stand-ins).
#include "util/bitmap-dll-ops.h"
#include <cstdio>
#include <cstdlib>

using namespace hardrpg::bitmapdll;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

struct Img {
    std::vector<uint8_t> d; int w, h;
    Img(int w_, int h_, uint8_t r = 0, uint8_t g = 0, uint8_t b = 0, uint8_t a = 0) : d(w_ * h_ * 4), w(w_), h(h_) {
        for (int i = 0; i < w * h; ++i) { d[i*4] = r; d[i*4+1] = g; d[i*4+2] = b; d[i*4+3] = a; }
    }
    Pixels px() { return Pixels{d.data(), w, h, w * 4}; }
    uint8_t *at(int x, int y) { return &d[(y * w + x) * 4]; }
};

int main() {
    // HN_Light: white darkness layer, an inverted light multiplied in, cuts a hole.
    {
        Img dark(8, 8, 255, 255, 255, 255);
        Img light(2, 2, 255, 255, 255, 255); // bright light ...
        invert(light.px());                  // ... becomes black
        CHECK(light.at(0, 0)[0] == 0 && light.at(0, 0)[3] == 255);
        blendBlt(dark.px(), 3, 3, light.px(), 0, 0, 2, 2, BlendMul, 255);
        CHECK(dark.at(3, 3)[0] == 0 && dark.at(4, 4)[2] == 0 && dark.at(3, 3)[3] == 255);
        CHECK(dark.at(0, 0)[0] == 255 && dark.at(5, 5)[1] == 255);
        // half transparent light pixel darkens half
        Img soft(1, 1, 0, 0, 0, 128);
        blendBlt(dark.px(), 0, 0, soft.px(), 0, 0, 1, 1, BlendMul, 255);
        CHECK(std::abs(dark.at(0, 0)[0] - 127) <= 1);
        // clipping at negative offsets
        blendBlt(dark.px(), -1, -1, light.px(), 0, 0, 2, 2, BlendMul, 255);
        CHECK(dark.at(0, 0)[0] == 0 && dark.at(1, 0)[0] == 255);
    }
    // add / sub / normal
    {
        Img d(1, 1, 100, 100, 100, 255), s(1, 1, 200, 50, 0, 255);
        blendBlt(d.px(), 0, 0, s.px(), 0, 0, 1, 1, BlendAdd, 255);
        CHECK(d.at(0, 0)[0] == 255 && d.at(0, 0)[1] == 150 && d.at(0, 0)[2] == 100);
        blendBlt(d.px(), 0, 0, s.px(), 0, 0, 1, 1, BlendSub, 255);
        CHECK(d.at(0, 0)[0] == 55 && d.at(0, 0)[1] == 100);
        Img t(1, 1);
        blendBlt(t.px(), 0, 0, s.px(), 0, 0, 1, 1, BlendNormal, 255);
        CHECK(t.at(0, 0)[0] == 200 && t.at(0, 0)[3] == 255);
    }
    // bado bilinear: a 2x2 source scaled to 4x4 keeps its corners and stays opaque
    {
        Img s(2, 2, 0, 0, 0, 255);
        s.at(1, 1)[0] = 255;
        Img d(4, 4);
        stretchReplace(d.px(), s.px(), 0, 0, 2, 2);
        CHECK(d.at(0, 0)[0] == 0 && d.at(3, 3)[0] == 255 && d.at(0, 0)[3] == 255 && d.at(3, 0)[3] == 255);
        CHECK(d.at(1, 1)[0] > 0 && d.at(1, 1)[0] < 255);
    }
    // bado rotate: 90 degrees counter-clockwise moves the top-right pixel to the top-left
    {
        Img s(4, 4, 0, 0, 0, 255);
        s.at(3, 0)[1] = 255;
        Img d(4, 4);
        rotateReplace(d.px(), s.px(), 0, 0, 4, 4, 90, 1.0, 1.0);
        CHECK(d.at(0, 0)[1] == 255);
        CHECK(d.at(3, 0)[1] == 0);
        Img z(8, 8);
        rotateReplace(z.px(), s.px(), 0, 0, 4, 4, 0, 2.0, 2.0);
        CHECK(z.at(7, 0)[1] == 255 && z.at(0, 7)[1] == 0 && z.at(4, 4)[3] == 255);
    }
    // TRGSSX regular polygon and fill
    {
        Img d(41, 41);
        fillPolygon(d.px(), regularPolygon(20, 20, 18, 6), 0xFFFF0000u, 0xFFFF0000u);
        CHECK(d.at(20, 20)[0] == 255 && d.at(20, 20)[3] == 255 && d.at(0, 0)[3] == 0);
        Img e(41, 41);
        drawPolygon(e.px(), regularPolygon(20, 20, 18, 4), 0xFF00FF00u, 2);
        CHECK(e.at(20, 2)[1] == 255 && e.at(20, 20)[3] == 0);
        Img g(41, 41);
        fillPolygon(g.px(), regularPolygon(20, 20, 18, 4), 0x00000000u, 0xFF0000FFu);
        CHECK(g.at(20, 20)[3] < 40 && g.at(20, 5)[3] > 180);
        Img sp(41, 41);
        drawSpoke(sp.px(), 20, 20, 18, 4, 0xFFFFFFFFu, 1);
        CHECK(sp.at(20, 10)[3] == 255 && sp.at(10, 10)[3] == 0);
    }
    // mosaic, blur, invert, tone, clip mask
    {
        Img d(4, 4, 0, 0, 0, 255);
        d.at(0, 0)[0] = 255;
        mosaic(d.px(), 0, 0, 4, 4, 2, 2);
        CHECK(d.at(1, 1)[0] == 63 && d.at(2, 2)[0] == 0);
        Img b(5, 1, 0, 0, 0, 255);
        b.at(2, 0)[0] = 255;
        blur(b.px(), 1);
        CHECK(b.at(1, 0)[0] == 85 && b.at(0, 0)[0] == 0);
        Img t(1, 1, 10, 20, 250, 255);
        changeTone(t.px(), -20, 10, 10);
        CHECK(t.at(0, 0)[0] == 0 && t.at(0, 0)[1] == 30 && t.at(0, 0)[2] == 255);
        Img g(3, 1, 9, 9, 9, 255), m(1, 1, 0, 0, 0, 128);
        clipMask(g.px(), m.px(), 1, 0, 0);
        CHECK(g.at(0, 0)[3] == 0 && g.at(1, 0)[3] == 128);
    }
    // Windows pixel data: BGRA, bottom-up, round trip
    {
        Img d(2, 2);
        d.at(0, 0)[0] = 1; d.at(0, 0)[2] = 3; d.at(0, 0)[3] = 4;
        std::vector<uint8_t> win(16);
        toWindowsBGRA(d.px(), win.data());
        CHECK(win[8] == 3 && win[10] == 1 && win[11] == 4);
        Img e(2, 2);
        fromWindowsBGRA(e.px(), win.data());
        CHECK(e.d == d.d);
    }
    // TRGSSX rop
    {
        Img d(1, 1, 0xF0, 0x0F, 0, 255), s(1, 1, 0x0F, 0x0F, 0xFF, 100);
        ropBlt(d.px(), 0, 0, 1, 1, s.px(), 0, 0, 0x00EE0086u);
        CHECK(d.at(0, 0)[0] == 0xFF && d.at(0, 0)[3] == 255);
        ropBlt(d.px(), 0, 0, 1, 1, s.px(), 0, 0, 0x00CC0020u);
        CHECK(d.at(0, 0)[2] == 0xFF && d.at(0, 0)[3] == 100);
    }
    std::printf(failures ? "bitmap-dll-ops: %d failures\n" : "bitmap-dll-ops: all passed\n", failures);
    return failures ? 1 : 0;
}
