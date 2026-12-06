#include "canvas2d.h"
#include "dom_shim.h"
#include "jsbridge.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
namespace {
struct alignas(std::max_align_t) Header {
    size_t bytes;
};
size_t liveBytes = 0, limit = std::numeric_limits<size_t>::max();
struct Gpu : canvas2d::Backend {
    bool enabled = false;
    int clears = 0, created = 0;
    void canvasCreated(dom::Canvas *) override { created++; }
    bool fillRect(dom::Canvas *c, int, int, int, int) override {
        if (!enabled)
            return false;
        std::vector<dom::RGBA>().swap(c->pixels);
        return true;
    }
    bool clearRect(dom::Canvas *c, int x, int y, int w, int h) override {
        if (!enabled)
            return false;
        if (!c->pixels.empty() || x || y || w != c->width || h != c->height || c->state.clipping ||
            c->state.globalAlpha != 1 || !c->stack.empty() || !c->state.pathX.empty())
            std::exit(8);
        clears++;
        return true;
    }
};
} // namespace
void *operator new(size_t n) {
    if (n > limit || liveBytes > limit - n)
        throw std::bad_alloc();
    auto *h = static_cast<Header *>(std::malloc(sizeof(Header) + n));
    if (!h)
        throw std::bad_alloc();
    h->bytes = n;
    liveBytes += n;
    return h + 1;
}
void operator delete(void *p) noexcept {
    if (!p)
        return;
    auto *h = static_cast<Header *>(p) - 1;
    liveBytes -= h->bytes;
    std::free(h);
}
void *operator new[](size_t n) { return ::operator new(n); }
void operator delete[](void *p) noexcept { ::operator delete(p); }
void operator delete(void *p, size_t) noexcept { ::operator delete(p); }
void operator delete[](void *p, size_t) noexcept { ::operator delete(p); }
bool eval(JSContext *ctx, const char *s) {
    JSValue v = JS_Eval(ctx, s, std::strlen(s), "canvas-reset", JS_EVAL_TYPE_GLOBAL);
    bool ok = !JS_IsException(v);
    if (!ok) {
        JSValue e = JS_GetException(ctx);
        const char *m = JS_ToCString(ctx, e);
        std::fprintf(stderr, "%s\n", m ? m : "exception");
        JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
    return ok;
}
int main() {
    dom::Window window;
    canvas2d::init();
    Gpu gpu;
    canvas2d::setBackend(&gpu);
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    jsbridge::install(ctx, &window);
    bool ok = eval(ctx, R"JS(
  var canvas=document.createElement('canvas');canvas.width=4;canvas.height=4;var context=canvas.getContext('2d');
  context.fillStyle='#ff0000';context.fillRect(0,0,4,4);context.globalAlpha=.25;context.save();context.translate(1,1);context.beginPath();context.rect(1,1,1,1);context.clip();
  canvas.width=canvas.width;
  if(context.globalAlpha!==1)throw Error('same width did not reset state');
  context.restore();if(context.globalAlpha!==1)throw Error('saved state survived reset');
  if(context.getImageData(0,0,1,1).data[3]!==0)throw Error('same width did not clear pixels');
  context.fillStyle='#00ff00';context.fillRect(0,0,1,1);if(context.getImageData(0,0,1,1).data[1]!==255)throw Error('transform or clipping survived reset');
  canvas.height=4;if(context.getImageData(0,0,1,1).data[3]!==0)throw Error('same height did not clear pixels');
  canvas.width=1200;canvas.height=638;
 )JS");
    if (ok) {
        gpu.enabled = true;
        ok = eval(ctx, "context.fillRect(0,0,1200,638);");
    }
    const int created = gpu.created;
    limit = liveBytes + 65536;
    if (ok)
        try {
            ok = eval(ctx, "for(let "
                           "i=0;i<500;i++){context.globalAlpha=.5;context.save();context.translate("
                           "3,4);canvas.height=canvas.height;}");
        } catch (const std::bad_alloc &) {
            std::fprintf(stderr, "same-size GPU reset allocated a full CPU backing\n");
            ok = false;
        }
    limit = std::numeric_limits<size_t>::max();
    if (gpu.clears != 500 || gpu.created != created)
        ok = false;
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    canvas2d::setBackend(nullptr);
    std::printf("canvas reset: %s (%d GPU clears)\n", ok ? "pass" : "fail", gpu.clears);
    return ok ? 0 : 1;
}
