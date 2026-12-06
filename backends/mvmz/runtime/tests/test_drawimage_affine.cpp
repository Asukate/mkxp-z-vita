// Standalone native regression for the Canvas2D CPU affine image path.
// Build on Linux: g++ -std=c++17 -O2 -I vita-runtime/src
// -I vita-runtime/third_party/stb vita-runtime/tests/test_drawimage_affine.cpp
// vita-runtime/src/canvas2d.cpp -o /tmp/canvas-affine-test
#include "canvas2d.h"
#include <cassert>
#include <cstdio>
using dom::Canvas;
using dom::RGBA;
static Canvas mk(int w, int h) {
    Canvas c;
    c.width=w; c.height=h;
    c.pixels.resize(w*h, {0,0,0,0});
    return c;
}
static void assertColor(const Canvas& c, int x, int y, RGBA v) {
    auto a = c.pixels[y*c.width+x];
    if (a.r!=v.r || a.g!=v.g || a.b!=v.b || a.a!=v.a) {
        fprintf(stderr, "pixel (%d,%d) actual=%d,%d,%d,%d expected=%d,%d,%d,%d\n",
                x,y,a.r,a.g,a.b,a.a,v.r,v.g,v.b,v.a);
        assert(false);
    }
}
int main() {
    canvas2d::setBackend(nullptr);
    Canvas source=mk(2,2);
    source.pixels={RGBA{255,0,0,255},RGBA{0,255,0,255},
                   RGBA{0,0,255,255},RGBA{255,255,255,255}};
    Canvas dest=mk(12,12);
    canvas2d::drawImage(&dest,&source,0,0,2,2,1,1,2,2);
    assertColor(dest,1,1,{255,0,0,255});
    assertColor(dest,2,1,{0,255,0,255});
    dest=mk(12,12);
    dest.state.hasTransform=true;dest.state.m00=5;dest.state.m11=5;
    canvas2d::drawImage(&dest,&source,0,0,2,2,0,0,2,2);
    for(int y=0;y<10;y++)for(int x=0;x<10;x++)
        assertColor(dest,x,y,source.pixels[(y/5)*2+x/5]);
    assertColor(dest,10,9,{0,0,0,0});
    dest=mk(8,8);
    dest.state.hasTransform=true;
    dest.state.m00=0;dest.state.m10=-1;
    dest.state.m01=1;dest.state.m11=0;
    dest.state.m02=5;dest.state.m12=1;
    canvas2d::drawImage(&dest,&source,0,0,2,2,0,0,2,2);
    assertColor(dest,4,1,{255,0,0,255});
    assertColor(dest,4,2,{0,255,0,255});
    assertColor(dest,3,1,{0,0,255,255});
    assertColor(dest,3,2,{255,255,255,255});
    assertColor(dest,5,1,{0,0,0,0});
    dest=mk(12,12);
    dest.state.hasTransform=true;dest.state.m00=5;dest.state.m11=5;
    dest.state.clipping=true;
    dest.state.clipX=3;dest.state.clipY=0;
    dest.state.clipW=3;dest.state.clipH=12;
    canvas2d::drawImage(&dest,&source,0,0,2,2,0,0,2,2);
    assertColor(dest,2,3,{0,0,0,0});
    assertColor(dest,3,3,{255,0,0,255});
    assertColor(dest,5,3,{0,255,0,255});
    assertColor(dest,6,3,{0,0,0,0});
    puts("PASS: scaled drawImage has no gaps; identity, rotation, clip correct");
}
