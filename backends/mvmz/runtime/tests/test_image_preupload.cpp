#include "jsbridge.h"
#include "canvas2d.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace {
struct ProbeBackend final : canvas2d::Backend {
    bool allowUpload = true, badOrder = false;
    int uploads = 0, decoded = 0;
    dom::Canvas *last = nullptr;
    uint32_t nativeTexture(dom::Canvas *c) override {
        uploads++; last = c; return allowUpload ? 1 : 0;
    }
    void imageDecoded(dom::Canvas *c, const uint8_t *, size_t) override {
        if (!allowUpload || c != last || uploads <= decoded) badOrder = true;
        decoded++;
    }
};
const unsigned char png[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0, 31, 21, 196, 137, 0, 0, 0, 13, 73, 68, 65, 84, 120, 156, 99, 56, 145, 98, 212, 0, 0, 5, 53, 1, 223, 115, 98, 227, 219, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
const unsigned char webp[] = {82, 73, 70, 70, 30, 0, 0, 0, 87, 69, 66, 80, 86, 80, 56, 76, 17, 0, 0, 0, 47, 0, 0, 0, 16, 7, 80, 178, 34, 87, 166, 128, 129, 136, 232, 127, 0, 0};
bool evaluate(JSContext *ctx, const char *source) {
    JSValue value = JS_Eval(ctx, source, std::strlen(source), "<image-preupload-test>", JS_EVAL_TYPE_GLOBAL);
    const bool ok = !JS_IsException(value);
    if (!ok) {
        JSValue e = JS_GetException(ctx); const char *s = JS_ToCString(ctx, e);
        std::fprintf(stderr, "%s\n", s ? s : "JS exception");
        if (s) JS_FreeCString(ctx, s); JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, value); return ok;
}
bool expectedPixels(const dom::Canvas *c) {
    return c && c->width == 1 && c->height == 1 && c->pixels.size() == 1 &&
        c->pixels[0].r == 100 && c->pixels[0].g == 50 &&
        c->pixels[0].b == 25 && c->pixels[0].a == 128;
}
}
int main() {
    char temp[] = "/tmp/qjv-image-preupload-XXXXXX";
    if (!mkdtemp(temp)) return 1;
    const std::string path = std::string(temp) + "/pixel.png";
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file) return 2;
    const bool written = std::fwrite(png, 1, sizeof(png), file) == sizeof(png);
    std::fclose(file); if (!written) return 3;
    dom::Window window; ProbeBackend backend;
    JSRuntime *rt = JS_NewRuntime(); JSContext *ctx = JS_NewContext(rt);
    jsbridge::install(ctx, &window); canvas2d::setBackend(&backend);
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "__testImagePath", JS_NewString(ctx, path.c_str()));
    JS_FreeValue(ctx, global);
    bool ok = evaluate(ctx, "var firstImage = new Image(); firstImage.src = __testImagePath;") &&
        backend.uploads == 1 && backend.decoded == 1 && !backend.badOrder && expectedPixels(backend.last);
    jsbridge::frame(ctx);
    backend.allowUpload = false;
    ok = ok && evaluate(ctx, "var secondImage = new Image(); secondImage.src = __testImagePath;") &&
        backend.uploads == 2 && backend.decoded == 1 && !backend.badOrder && expectedPixels(backend.last);
    jsbridge::frame(ctx);

    // The game may serve a WebP under a .png path. Dispatch on the bytes and
    // feed the same premultiplied canvas pixels to the renderer.
    file = std::fopen(path.c_str(), "wb");
    const bool webpWritten = file && std::fwrite(webp, 1, sizeof(webp), file) == sizeof(webp);
    if (file) std::fclose(file);
    backend.allowUpload = true;
    const bool webpOk = webpWritten && evaluate(ctx, "var webpImage = new Image(); webpImage.src = __testImagePath;") &&
        backend.uploads == 3 && backend.decoded == 2 && !backend.badOrder && expectedPixels(backend.last);
    jsbridge::frame(ctx);
    canvas2d::setBackend(nullptr);
    jsbridge::shutdownNativeMedia(ctx); JS_FreeContext(ctx); JS_FreeRuntime(rt);
    unlink(path.c_str()); rmdir(temp);
    if (!ok) { std::fprintf(stderr, "decoded image upload hook/pixel check failed\n"); return 4; }
    if (!webpOk) { std::fprintf(stderr, "WebP image under a PNG path failed\n"); return 5; }
    std::puts("image preupload: successful upload precedes hook; failed upload retains exact premultiplied pixels");
    return 0;
}
