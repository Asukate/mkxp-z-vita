// Canvas 2D path coverage on the CPU canvas: sub-paths, curves, strokeRect,
// joins/caps/dashes and the transform calls MV/MZ plugins use.
#include "canvas2d.h"
#include "dom_shim.h"
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
constexpr float kPi = 3.14159265358979323846f;

void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

struct Canvas {
    dom::Canvas c;
    explicit Canvas(int w = 24, int h = 24) {
        canvas2d::createCanvas(&c, w, h);
        c.state.fillR = 255; c.state.fillA = 255;
        c.state.strokeG = 255; c.state.strokeA = 255;
    }
    ~Canvas() { canvas2d::freeCanvas(&c); }
    bool on(int x, int y) { return c.pixels[(size_t)y * c.width + x].a > 0; }
    int count() {
        int n = 0;
        for (auto &p : c.pixels) n += p.a > 0;
        return n;
    }
};

void strokeRectOutline() {
    Canvas k;
    k.c.state.lineWidth = 2;
    canvas2d::moveToPath(&k.c, 1, 1);
    canvas2d::lineToPath(&k.c, 5, 1);
    canvas2d::strokeRect(&k.c, 4, 4, 12, 12);
    check(k.on(4, 4) && k.on(15, 15) && k.on(10, 4) && k.on(4, 10), "strokeRect draws all four edges");
    check(!k.on(10, 10), "strokeRect leaves the inside empty");
    check(k.on(3, 3), "strokeRect miter corner is square");
    check(k.c.state.pathX.size() == 2, "strokeRect keeps the current path");
}

void subpaths() {
    Canvas k;
    canvas2d::beginPath(&k.c);
    canvas2d::rectPath(&k.c, 1, 1, 4, 4);
    canvas2d::rectPath(&k.c, 12, 12, 4, 4);
    canvas2d::fillPath(&k.c);
    check(k.on(2, 2) && k.on(13, 13), "two rect() calls fill both");
    check(!k.on(8, 8), "nothing between the rects");

    Canvas l;
    l.c.state.lineWidth = 2;
    canvas2d::beginPath(&l.c);
    canvas2d::moveToPath(&l.c, 2, 4);
    canvas2d::lineToPath(&l.c, 20, 4);
    canvas2d::moveToPath(&l.c, 2, 18);
    canvas2d::lineToPath(&l.c, 20, 18);
    canvas2d::strokePath(&l.c);
    check(l.on(10, 4) && l.on(10, 18), "moveTo keeps the earlier line");
    check(!l.on(20, 11) && !l.on(11, 11), "no line joins the two sub-paths");
}

void arcs() {
    Canvas k;
    canvas2d::beginPath(&k.c);
    canvas2d::arcPath(&k.c, 12, 12, 8, 0, kPi, true);  // anticlockwise: the upper half
    canvas2d::fillPath(&k.c);
    check(k.on(12, 7) && !k.on(12, 17), "anticlockwise arc fills the upper half");

    Canvas pie;
    canvas2d::beginPath(&pie.c);
    canvas2d::moveToPath(&pie.c, 12, 12);
    canvas2d::arcPath(&pie.c, 12, 12, 10, 0, kPi / 2);
    canvas2d::closePath(&pie.c);
    canvas2d::fillPath(&pie.c);
    check(pie.on(16, 16) && !pie.on(8, 8) && !pie.on(16, 8), "moveTo(centre) + arc fills a quarter");

    Canvas full;
    canvas2d::beginPath(&full.c);
    canvas2d::moveToPath(&full.c, 12, 12);
    canvas2d::arcPath(&full.c, 12, 12, 9, 0, 2 * kPi);
    canvas2d::fillPath(&full.c);
    check(full.on(12, 4) && full.on(4, 12) && full.on(19, 18) == false, "full arc after moveTo is a disc");

    Canvas e;
    canvas2d::beginPath(&e.c);
    canvas2d::ellipsePath(&e.c, 12, 12, 10, 3, 0, 0, 2 * kPi, false);
    canvas2d::fillPath(&e.c);
    check(e.on(20, 12) && e.on(12, 12) && !e.on(12, 7), "ellipse is wide and flat");

    Canvas r;
    canvas2d::beginPath(&r.c);
    canvas2d::ellipsePath(&r.c, 12, 12, 10, 3, kPi / 2, 0, 2 * kPi, false);
    canvas2d::fillPath(&r.c);
    check(r.on(12, 20) && !r.on(20, 12), "rotated ellipse is tall");
}

void curves() {
    Canvas k;
    canvas2d::beginPath(&k.c);
    canvas2d::moveToPath(&k.c, 2, 20);
    canvas2d::bezierCurvePath(&k.c, 2, 0, 22, 0, 22, 20);
    canvas2d::closePath(&k.c);
    canvas2d::fillPath(&k.c);
    check(k.on(12, 10) && k.on(4, 18) && !k.on(1, 2) && !k.on(12, 2), "bezier hump fills under the curve");

    Canvas q;
    canvas2d::beginPath(&q.c);
    canvas2d::moveToPath(&q.c, 2, 20);
    canvas2d::quadraticCurvePath(&q.c, 12, -4, 22, 20);
    canvas2d::closePath(&q.c);
    canvas2d::fillPath(&q.c);
    check(q.on(12, 12) && !q.on(3, 6), "quadratic hump fills under the curve");

    Canvas a;
    a.c.state.lineWidth = 2;
    canvas2d::beginPath(&a.c);
    canvas2d::moveToPath(&a.c, 2, 3);
    canvas2d::arcToPath(&a.c, 20, 3, 20, 21, 8);
    canvas2d::lineToPath(&a.c, 20, 21);
    canvas2d::strokePath(&a.c);
    check(a.on(8, 3) && a.on(20, 16), "arcTo draws both straight parts");
    check(!a.on(20, 3), "arcTo rounds the corner");
}

void roundRects() {
    Canvas k;
    const float radii[8] = {6, 6, 6, 6, 6, 6, 6, 6};
    canvas2d::beginPath(&k.c);
    canvas2d::roundRectPath(&k.c, 2, 2, 20, 20, radii);
    canvas2d::fillPath(&k.c);
    check(k.on(12, 12) && k.on(12, 2) && !k.on(2, 2) && !k.on(21, 21), "roundRect cuts the corners");

    Canvas f;  // negative width mirrors the rectangle
    canvas2d::beginPath(&f.c);
    canvas2d::roundRectPath(&f.c, 22, 2, -20, 20, radii);
    canvas2d::fillPath(&f.c);
    check(f.on(12, 12) && !f.on(2, 2), "roundRect with a negative width");
}

void transforms() {
    Canvas k;
    canvas2d::translateTransform(&k.c, 12, 6);
    canvas2d::rotateTransform(&k.c, kPi / 2);
    canvas2d::beginPath(&k.c);
    canvas2d::rectPath(&k.c, 0, 0, 10, 3);  // turned to point down
    canvas2d::fillPath(&k.c);
    check(k.on(10, 12) && !k.on(18, 7), "rotate turns the path");

    Canvas m;
    canvas2d::multiplyTransform(&m.c, 2, 0, 0, 2, 1, 1);
    check(m.c.state.m00 == 2 && m.c.state.m02 == 1 && m.c.state.hasTransform, "transform() multiplies");
    canvas2d::multiplyTransform(&m.c, 1, 0, 0, 1, 3, 0);
    check(m.c.state.m02 == 7, "transform() translation uses the current scale");
    canvas2d::setTransform(&m.c, 1, 0, 0, 1, 0, 0);
    check(!m.c.state.hasTransform, "setTransform identity");
}

void rules() {
    Canvas k;
    canvas2d::beginPath(&k.c);
    canvas2d::rectPath(&k.c, 2, 2, 20, 20);
    canvas2d::rectPath(&k.c, 8, 8, 8, 8);
    check(canvas2d::isPointInPath(&k.c, 12, 12, false), "nonzero: same-direction rects stay filled");
    check(!canvas2d::isPointInPath(&k.c, 12, 12, true), "evenodd: inner rect is a hole");
    check(canvas2d::isPointInPath(&k.c, 4, 4, true) && !canvas2d::isPointInPath(&k.c, 23, 23, false),
          "isPointInPath outer area");
    canvas2d::fillPath(&k.c, true);
    check(k.on(4, 4) && !k.on(12, 12), "fill('evenodd') leaves the hole");

    Canvas s;
    s.c.state.lineWidth = 4;
    canvas2d::beginPath(&s.c);
    canvas2d::moveToPath(&s.c, 2, 12);
    canvas2d::lineToPath(&s.c, 22, 12);
    check(canvas2d::isPointInStroke(&s.c, 12, 13.5f) && !canvas2d::isPointInStroke(&s.c, 12, 16),
          "isPointInStroke uses the line width");
}

void strokeStyles() {
    Canvas d;
    d.c.state.lineWidth = 2;
    d.c.state.lineDash = {4, 4};
    canvas2d::beginPath(&d.c);
    canvas2d::moveToPath(&d.c, 0, 12);
    canvas2d::lineToPath(&d.c, 24, 12);
    canvas2d::strokePath(&d.c);
    check(d.on(1, 12) && !d.on(5, 12) && d.on(9, 12), "dashes alternate");

    Canvas butt, square;
    for (Canvas *k : {&butt, &square}) {
        k->c.state.lineWidth = 4;
        if (k == &square) k->c.state.lineCap = "square";
        canvas2d::beginPath(&k->c);
        canvas2d::moveToPath(&k->c, 6, 12);
        canvas2d::lineToPath(&k->c, 18, 12);
        canvas2d::strokePath(&k->c);
    }
    check(!butt.on(5, 12) && square.on(5, 12), "square caps extend the line");

    Canvas miter, bevel;
    for (Canvas *k : {&miter, &bevel}) {
        k->c.state.lineWidth = 6;
        if (k == &bevel) k->c.state.lineJoin = "bevel";
        canvas2d::beginPath(&k->c);
        canvas2d::moveToPath(&k->c, 4, 20);
        canvas2d::lineToPath(&k->c, 4, 6);
        canvas2d::lineToPath(&k->c, 20, 6);
        canvas2d::strokePath(&k->c);
    }
    check(miter.on(2, 4) && !bevel.on(1, 3), "miter fills the outer corner, bevel cuts it");

    Canvas dot;
    dot.c.state.lineWidth = 6;
    dot.c.state.lineCap = "round";
    canvas2d::beginPath(&dot.c);
    canvas2d::moveToPath(&dot.c, 12, 12);
    canvas2d::lineToPath(&dot.c, 12, 12);
    canvas2d::strokePath(&dot.c);
    check(dot.on(12, 12) && dot.on(13, 13), "zero-length line with round caps is a dot");

    Canvas closed;
    closed.c.state.lineWidth = 2;
    canvas2d::beginPath(&closed.c);
    canvas2d::moveToPath(&closed.c, 4, 4);
    canvas2d::lineToPath(&closed.c, 20, 4);
    canvas2d::lineToPath(&closed.c, 20, 20);
    canvas2d::closePath(&closed.c);
    canvas2d::strokePath(&closed.c);
    check(closed.on(12, 12), "closePath strokes the closing edge");
    canvas2d::lineToPath(&closed.c, 4, 20);
    check(canvas2d::subpathCount(closed.c.state) == 2, "lineTo after closePath starts a new sub-path");
    size_t b, e;
    bool cl;
    canvas2d::subpathRange(closed.c.state, 1, b, e, cl);
    check(e - b == 2 && closed.c.state.pathX[b] == 4 && closed.c.state.pathY[b] == 4,
          "the new sub-path starts at the closed one's start");
}

void transformedFill() {
    // The CPU fill applies the transform (it used to ignore it).
    Canvas k;
    canvas2d::scaleTransform(&k.c, 2, 2);
    canvas2d::beginPath(&k.c);
    canvas2d::rectPath(&k.c, 6, 6, 4, 4);
    canvas2d::fillPath(&k.c);
    check(k.on(18, 18) && !k.on(8, 8), "fill uses the transform");

    Canvas t;  // a dash pattern grows with the transform
    canvas2d::scaleTransform(&t.c, 2, 2);
    t.c.state.lineDash = {2, 2};
    canvas2d::beginPath(&t.c);
    canvas2d::moveToPath(&t.c, 0, 6);
    canvas2d::lineToPath(&t.c, 12, 6);
    canvas2d::strokePath(&t.c);
    check(t.on(1, 12) && !t.on(5, 12) && t.on(9, 12), "dashes scale with the transform");
}

void resetAll() {
    Canvas k;
    k.c.state.lineWidth = 7;
    canvas2d::fillRect(&k.c, 0, 0, 24, 24);
    canvas2d::rectPath(&k.c, 1, 1, 2, 2);
    k.c.stack.push_back(k.c.state);
    canvas2d::resetContext(&k.c);
    check(k.count() == 0 && k.c.stack.empty() && k.c.state.pathX.empty() &&
          k.c.state.lineWidth == 1, "reset clears pixels, path, stack and style");
}
} // namespace

int main() {
    canvas2d::init();
    strokeRectOutline();
    subpaths();
    arcs();
    curves();
    roundRects();
    transforms();
    rules();
    strokeStyles();
    transformedFill();
    resetAll();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("canvas paths: all checks passed");
    return 0;
}
