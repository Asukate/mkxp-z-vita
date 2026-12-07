// Canvas 2D colors, shadows and filters on the CPU canvas, and the scratch
// canvases an effect hands to a backend (each one created is freed).
#include "canvas2d.h"
#include "dom_shim.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

struct Canvas {
    dom::Canvas c;
    explicit Canvas(int w = 48, int h = 48) {
        canvas2d::createCanvas(&c, w, h);
        c.state.fillR = 255; c.state.fillG = 0; c.state.fillB = 0; c.state.fillA = 255;
        c.state.strokeG = 255; c.state.strokeA = 255;
    }
    ~Canvas() { canvas2d::freeCanvas(&c); }
    dom::RGBA at(int x, int y) const { return c.pixels[(size_t)y * c.width + x]; }
    void shadow(const char *color, float blur, float ox, float oy) {
        check(canvas2d::parseColorStrict(color, c.state.shadowRGBA), "test shadow colour parses");
        c.state.shadowColor = color;
        c.state.shadowBlur = blur;
        c.state.shadowOffsetX = ox;
        c.state.shadowOffsetY = oy;
    }
};

bool near(int a, int b, int tol = 3) { return std::abs(a - b) <= tol; }

void colors() {
    dom::RGBA c;
    check(canvas2d::parseColorStrict("rgb(255, 0, 0)", c) && c.r == 255 && c.a == 255, "rgb()");
    check(canvas2d::parseColorStrict("rgba(0 128 255 / 50%)", c) && c.g == 128 && near(c.a, 128, 1),
          "space syntax with / alpha");
    check(canvas2d::parseColorStrict("white", c) && c.r == 255 && c.b == 255, "named white");
    check(canvas2d::parseColorStrict(" Transparent ", c) && c.a == 0, "transparent");
    check(canvas2d::parseColorStrict("#0f08", c) && c.g == 255 && c.a == 136, "#rgba");
    check(canvas2d::parseColorStrict("#11223380", c) && c.r == 0x11 && c.a == 0x80, "#rrggbbaa");
    check(canvas2d::parseColorStrict("hsl(120, 100%, 50%)", c) && c.g == 255 && c.r == 0, "hsl()");
    check(canvas2d::parseColorStrict("rgb(100%, 0%, 0%)", c) && c.r == 255, "percent rgb");
    check(!canvas2d::parseColorStrict("#zzz", c), "bad hex is refused, not thrown");
    check(!canvas2d::parseColorStrict("notacolor", c), "unknown name refused");
    check(!canvas2d::parseColorStrict("rgb(1,2)", c), "rgb with two numbers refused");

    uint8_t r, g, b, a;
    check(canvas2d::parseColor("#zzz", r, g, b, a) && r == 0 && a == 255, "lenient parse: bad -> black");
    check(canvas2d::parseColor("white", r, g, b, a) && r == 255, "fillStyle white is white");
}

void filterSyntax() {
    check(canvas2d::validFilter("none"), "none");
    check(canvas2d::validFilter("blur(4px)"), "blur");
    check(canvas2d::validFilter("brightness(150%) contrast(2)"), "two functions");
    check(canvas2d::validFilter("drop-shadow(2px 2px 4px rgba(0, 0, 0, .5))"), "drop-shadow");
    check(canvas2d::validFilter("drop-shadow(black 1px 1px)"), "drop-shadow colour first");
    check(canvas2d::validFilter("hue-rotate(0.5turn) grayscale()"), "units and empty args");
    check(canvas2d::validFilter("url(#f)"), "url() accepted (not drawn)");
    check(!canvas2d::validFilter("blur(-1px)"), "negative blur refused");
    check(!canvas2d::validFilter("blur(4em)"), "em refused");
    check(!canvas2d::validFilter("sparkle(1)"), "unknown function refused");
    check(!canvas2d::validFilter("blur(4px"), "unclosed refused");
}

void shadowOffset() {
    Canvas k;
    k.shadow("black", 0, 6, 6);
    canvas2d::fillRect(&k.c, 10, 10, 10, 10);
    const dom::RGBA in = k.at(15, 15), sh = k.at(23, 23), off = k.at(5, 5);
    check(in.r == 255 && in.a == 255, "shape drawn on top of its shadow");
    check(sh.a == 255 && sh.r == 0, "hard shadow at the offset");
    check(off.a == 0, "nothing outside shape and shadow");
    check(k.at(21, 13).a == 0, "shadow only where the offset puts it");
}

void shadowBlur() {
    Canvas k;
    k.shadow("rgba(0, 0, 255, 1)", 8, 0, 0);
    canvas2d::fillRect(&k.c, 16, 16, 16, 16);
    const int a1 = k.at(33, 24).a, a3 = k.at(35, 24).a, a6 = k.at(38, 24).a;
    check(a1 > a3 && a3 > a6 && a1 > 0, "blurred shadow fades with distance");
    check(k.at(34, 24).b > 0 && k.at(34, 24).r == 0, "shadow takes the shadow colour");
    check(k.at(24, 24).r == 255, "shape unchanged by its shadow");
    check(k.at(2, 2).a == 0, "far corner untouched");
}

void shadowAlphaAndTransparent() {
    Canvas k;
    k.c.state.globalAlpha = 0.5f;
    k.shadow("black", 0, 8, 0);
    canvas2d::fillRect(&k.c, 4, 4, 8, 8);
    check(near(k.at(6, 6).a, 128), "globalAlpha applies to the shape");
    check(near(k.at(18, 6).a, 128), "globalAlpha applies to the shadow");

    Canvas t;
    t.shadow("transparent", 4, 8, 8);
    canvas2d::fillRect(&t.c, 4, 4, 8, 8);
    check(t.at(16, 16).a == 0, "transparent shadow draws nothing");
}

void shadowTransformAndClip() {
    Canvas k;
    canvas2d::scaleTransform(&k.c, 2, 2);
    k.shadow("black", 0, 4, 0);   // offsets are not scaled by the transform
    canvas2d::fillRect(&k.c, 2, 2, 4, 4);   // device 4..12
    check(k.at(8, 8).r == 255, "scaled shape");
    check(k.at(14, 8).a == 255 && k.at(14, 8).r == 0, "shadow 4 device px to the right");
    check(k.at(17, 8).a == 0, "shadow not offset by 8");

    Canvas c;
    canvas2d::beginPath(&c.c);
    canvas2d::rectPath(&c.c, 0, 0, 14, 48);
    canvas2d::clipPath(&c.c);
    c.shadow("black", 0, 8, 0);
    canvas2d::fillRect(&c.c, 2, 2, 8, 8);
    check(c.at(12, 5).a == 255, "shadow inside the clip");
    check(c.at(16, 5).a == 0, "shadow cut by the clip");
}

void gradientLinesUp() {
    Canvas plain(64, 32), fx(64, 32);
    for (Canvas *k : {&plain, &fx}) {
        dom::CanvasStyle &s = k->c.state;
        s.hasGradientFill = true;
        s.gx0 = 0; s.gx1 = 64; s.gy0 = s.gy1 = 0;
        s.gradR0 = 255; s.gradG0 = 0; s.gradB0 = 0; s.gradA0 = 255;
        s.gradR1 = 0; s.gradG1 = 0; s.gradB1 = 255; s.gradA1 = 255;
    }
    fx.shadow("black", 0, 0, 12);
    canvas2d::fillRect(&plain.c, 20, 4, 30, 8);
    canvas2d::fillRect(&fx.c, 20, 4, 30, 8);
    bool same = true;
    for (int x = 20; x < 50; ++x) {
        const dom::RGBA a = plain.at(x, 6), b = fx.at(x, 6);
        same = same && near(a.r, b.r, 1) && near(a.b, b.b, 1);
    }
    check(same, "gradient lines up the same with a shadow");

    Canvas pp(64, 32), pf(64, 32);
    for (Canvas *k : {&pp, &pf}) {
        dom::CanvasStyle &s = k->c.state;
        s.hasGradientFill = true;
        s.gx0 = 0; s.gx1 = 64; s.gy0 = s.gy1 = 0;
        s.gradR0 = 255; s.gradG0 = 0; s.gradB0 = 0; s.gradA0 = 255;
        s.gradR1 = 0; s.gradG1 = 0; s.gradB1 = 255; s.gradA1 = 255;
        canvas2d::beginPath(&k->c);
        canvas2d::rectPath(&k->c, 20, 4, 30, 8);
    }
    pf.shadow("black", 0, 0, 12);
    canvas2d::fillPath(&pp.c);
    canvas2d::fillPath(&pf.c);
    same = true;
    for (int x = 20; x < 50; ++x) {
        const dom::RGBA a = pp.at(x, 6), b = pf.at(x, 6);
        same = same && near(a.r, b.r, 1) && near(a.b, b.b, 1);
    }
    check(same, "path gradient lines up the same with a shadow");
}

void filters() {
    Canvas g;
    g.c.state.filter = "grayscale(1)";
    canvas2d::fillRect(&g.c, 4, 4, 8, 8);
    const dom::RGBA p = g.at(6, 6);
    check(near(p.r, 54) && near(p.g, 54) && near(p.b, 54), "grayscale red");

    Canvas inv;
    inv.c.state.filter = "invert(100%)";
    canvas2d::fillRect(&inv.c, 4, 4, 8, 8);
    check(inv.at(6, 6).r == 0 && inv.at(6, 6).g == 255 && inv.at(6, 6).b == 255, "invert red -> cyan");

    Canvas op;
    op.c.state.filter = "opacity(50%) brightness(0)";
    canvas2d::fillRect(&op.c, 4, 4, 8, 8);
    check(near(op.at(6, 6).a, 128) && op.at(6, 6).r == 0, "opacity then brightness");

    Canvas bl;
    bl.c.state.filter = "blur(3px)";
    canvas2d::fillRect(&bl.c, 16, 16, 16, 16);
    check(bl.at(14, 24).a > 0 && bl.at(14, 24).a < 128, "blur spreads outside the shape");
    check(bl.at(24, 24).a > 240, "blur keeps the centre solid");
    const dom::RGBA e = bl.at(14, 24);
    check(e.r <= e.a && e.g == 0, "blurred pixels stay premultiplied");

    Canvas ds;
    ds.c.state.filter = "drop-shadow(5px 0 0 blue)";
    canvas2d::fillRect(&ds.c, 4, 4, 8, 8);
    check(ds.at(14, 6).b == 255 && ds.at(14, 6).r == 0, "drop-shadow filter");
    check(ds.at(6, 6).r == 255, "drop-shadow under the shape");

    Canvas none;
    none.c.state.filter = "none";
    canvas2d::fillRect(&none.c, 4, 4, 8, 8);
    check(none.at(6, 6).r == 255, "filter none draws normally");
}

void pathsAndImages() {
    Canvas k;
    k.shadow("black", 0, 0, 10);
    k.c.state.lineWidth = 2;
    canvas2d::beginPath(&k.c);
    canvas2d::moveToPath(&k.c, 4, 4);
    canvas2d::lineToPath(&k.c, 30, 4);
    canvas2d::strokePath(&k.c);
    check(k.at(15, 4).g == 255, "stroke drawn");
    check(k.at(15, 14).a == 255 && k.at(15, 14).g == 0, "stroke shadow");

    Canvas f;
    f.shadow("black", 0, 10, 0);
    canvas2d::beginPath(&f.c);
    canvas2d::arcPath(&f.c, 10, 10, 5, 0, 6.2831853f);
    canvas2d::fillPath(&f.c);
    check(f.at(10, 10).r == 255 && f.at(20, 10).a == 255 && f.at(20, 10).r == 0, "fill shadow");

    Canvas src(8, 8);
    canvas2d::fillRect(&src.c, 0, 0, 8, 8);
    Canvas dst;
    dst.shadow("black", 0, 0, 9);
    canvas2d::drawImage(&dst.c, &src.c, 0, 0, 8, 8, 4, 4, 8, 8);
    check(dst.at(6, 6).r == 255 && dst.at(6, 15).a == 255 && dst.at(6, 15).r == 0, "drawImage shadow");
}

// A backend that draws nothing itself and counts canvases.
struct CountingBackend : canvas2d::Backend {
    int created = 0, freed = 0;
    std::vector<const dom::Canvas *> live;
    void canvasCreated(dom::Canvas *c) override { created++; live.push_back(c); }
    void canvasFreed(dom::Canvas *c) override {
        freed++;
        for (size_t i = 0; i < live.size(); ++i)
            if (live[i] == c) { live.erase(live.begin() + (long)i); break; }
    }
};

void backendBookkeeping() {
    CountingBackend b;
    Canvas k;   // created before the backend: not counted
    canvas2d::setBackend(&b);
    k.shadow("black", 2, 3, 3);
    k.c.state.filter = "blur(1px)";
    canvas2d::fillRect(&k.c, 10, 10, 10, 10);
    check(canvas2d::backend() == &b, "backend restored after the effect");
    check(b.created == 2 && b.freed == 2 && b.live.empty(), "scratch canvases freed");
    check(k.at(15, 15).r > 200, "drawn with a backend present");
    canvas2d::setBackend(nullptr);
}

void bigAreaFallsBack() {
    Canvas k(1600, 1200);
    k.shadow("black", 4, 4, 4);
    canvas2d::fillRect(&k.c, 0, 0, 1600, 1200);
    check(k.at(800, 600).r == 255, "huge shadowed draw still draws (without the shadow)");
}

void saveRestoreKeepsEffects() {
    Canvas k;
    k.shadow("black", 0, 4, 4);
    k.c.state.filter = "blur(2px)";
    canvas2d::fillRect(&k.c, 4, 4, 4, 4);
    check(k.c.state.filter == "blur(2px)" && k.c.state.shadowOffsetX == 4, "state intact after a draw");
}
} // namespace

int main() {
    colors();
    filterSyntax();
    shadowOffset();
    shadowBlur();
    shadowAlphaAndTransparent();
    shadowTransformAndClip();
    gradientLinesUp();
    filters();
    pathsAndImages();
    backendBookkeeping();
    bigAreaFallsBack();
    saveRestoreKeepsEffects();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("canvas effects: all checks passed\n");
    return 0;
}
