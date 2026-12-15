// jsbridge.cpp - QuickJS bindings for the DOM/Canvas shim layer.
//
// Design (spike phase): the game engine runs on QuickJS with real DOM/Canvas
// objects backed by the canvas2d CPU rasterizer. PIXI's own CanvasRenderer
// drives the GameCanvas 2D context; WebGL is made unavailable so the engine
// auto-selects canvas mode. Host renders the GameCanvas pixels via GLES2.

#include "jsbridge.h"
#include "canvas2d.h"
#include "mv_bitmap_text.h"
#include "apng_player.h"
#ifdef VITA
#include "audio.h"   // outside namespace jsbridge: it declares vita_audio::
#include "video.h"   // native HTML <video> -> SceAvPlayer
#include "vita_canvas_backend.h"
#include "vita_effekseer.h"
#include "vita_mem.h"
#include "vita_rescue.h"
#if defined(VITA) && defined(QUICKJS_ON_V8)
extern "C" bool vita_mem_take_emergency();
extern "C" bool vita_mem_rearm();
extern "C" void vita_mem_cleanup_done();
extern "C" bool vita_mem_has_waiters();
#endif
#endif
#include "host_iface.h"
#include "lazy_json.h"
#include "lz_string_native.h"
#include "mv_natives.h"
#ifdef QUICKJS_ON_V8
#include "v8_fast_runtime.h"
#endif
#include "tex16.h"
#include "upscale.h"
#include "aes_ctr.h"
#include <zlib.h>
#include <cstdio>
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <deque>
#include <cmath>
#include <new>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <pthread.h>
#include <mutex>
#include <condition_variable>
#ifdef VITA
#include <psp2/kernel/threadmgr.h>
#endif

// diagnostic sink for platform logs (Vita: file). Weak default = printf.
extern "C" __attribute__((weak)) void vita_log(const char *msg) {
    fputs(msg, stdout);
    fflush(stdout);
}
__attribute__((format(printf, 1, 2)))
static void vlogf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

#include <unordered_map>
#include <malloc.h>
#include <time.h>

#ifdef VITA
extern unsigned int _newlib_heap_size_user;   // vita_main.cpp: fixed newlib heap size
#endif

namespace jsbridge {

// ---- helpers --------------------------------------------------------------

static dom::Canvas *getCanvas(JSContext *ctx, JSValueConst obj) {
    dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(obj, JS_GetClassID(obj));
    if (c && (c->width < 0 || c->width > 8192 || c->height < 0 || c->height > 8192)) {
        vlogf("[canvas-guard] OP ON INSANE CANVAS c=%p w=%d h=%d\n",
              (void *)c, c->width, c->height);
        return nullptr;
    }
    return c;
}

static std::string toStr(JSContext *ctx, JSValueConst v) {
    const char *s = JS_ToCString(ctx, v);
    std::string out = s ? s : "";
    if (s) JS_FreeCString(ctx, s);
    return out;
}

// ---- class IDs --------------------------------------------------------------

static JSClassID g_canvasClassId;
static JSClassID g_contextClassId;
static JSClassID g_imageClassId;
static JSClassID g_xhrClassId;

// script srcs registered with the fake DOM (boot scripts + plugins)
static std::vector<std::string> g_scriptSrcs;

// deferred Image load events: engine sets src, THEN attaches listeners.
// We fire onload on the next frame tick so listeners are attached by then.
static std::vector<JSValue> g_deferredImageLoads;
static std::vector<JSValue> g_deferredImageErrors;

// Deferred HTML video error callbacks. Real Vita video playback uses
// SceAvPlayer below; this queue is only the browser-compatible failure path for
// a missing/unsupported MP4 or a native player open failure. Errors must remain
// asynchronous because RPG Maker sets _videoLoading after element.load() returns.
static std::vector<JSValue> g_deferredMediaLoads;

#ifdef VITA
// Strong reference to the single HTML <video> element owned by RPG Maker's
// Graphics object while SceAvPlayer is preparing/playing it.
static JSValue g_activeVideoElement = JS_UNDEFINED;
static bool g_activeVideoLoadedEvent = false;
static bool g_activeVideoTerminalEvent = false;
static std::vector<JSValue> g_activeAudioElements;
#endif

// blob store for createObjectURL (decrypted image bytes)
static std::unordered_map<std::string, std::vector<uint8_t>> g_blobs;
static int g_blobCounter = 0;

// document.currentScript: the <script> element synchronously evaluating, or
// null. Script eval is synchronous here (appendChild -> evalFile), so a plain
// saved/restored slot is exact. Worker bootstraps locate sibling files
// through it. Set in install(), saved/restored at each script eval.
static JSValue g_currentScript;
static JSClassID g_workerClassId;

// ---- canvas element ----------------------------------------------------------

static JSValue js_canvas_getContext(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_ThrowTypeError(ctx, "invalid canvas");
    // only 2d is supported; any other kind (webgl etc) returns null so
    // PIXI.utils.isWebGLSupported() reports false and canvas mode is chosen.
    if (argc < 1 || toStr(ctx, argv[0]) != "2d") return JS_NULL;
    JSValue obj = JS_NewObjectClass(ctx, g_contextClassId);
    JS_SetOpaque(obj, c);
    // Browser CanvasRenderingContext2D objects keep their originating canvas
    // alive. Our native context stores only a raw Canvas*, so without this
    // strong JS edge QuickJS may collect the Canvas wrapper while JS still
    // retains the context, letting the Canvas finalizer delete c underneath
    // subsequent context calls. Keep the wrapper reachable for context life.
    JS_SetPropertyStr(ctx, obj, "__canvasOwner", JS_DupValue(ctx, this_val));
    JS_SetPropertyStr(ctx, obj, "canvas", JS_DupValue(ctx, this_val));
    JS_SetPropertyStr(ctx, obj, "__patternOwnerStack", JS_NewArray(ctx));
    JS_SetPropertyStr(ctx, obj, "__fillPatternOwner", JS_UNDEFINED);
    return obj;
}

static JSValue js_canvas_get_width(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewInt32(ctx, c->width) : JS_UNDEFINED;
}
static JSValue js_canvas_set_width(JSContext *ctx, JSValueConst this_val,
                                   JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    int32_t w = 0;
    if (c && JS_ToInt32(ctx, &w, val) == 0) {
        canvas2d::resizeCanvas(c, w, c->height);
    }
    return JS_UNDEFINED;
}
static JSValue js_canvas_get_height(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewInt32(ctx, c->height) : JS_UNDEFINED;
}
static bool g_diagnosticsEnabled = false;
static JSValue js_canvas_set_height(JSContext *ctx, JSValueConst this_val,
                                    JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    int32_t h = 0;
    if (c && JS_ToInt32(ctx, &h, val) == 0) {
        canvas2d::resizeCanvas(c, c->width, h);
#if defined(VITA) && defined(QUICKJS_ON_V8)
        // Who makes big canvases (diagnostic only).
        if (g_diagnosticsEnabled && (int64_t)c->width * h >= 400000) {
            static unsigned n = 0;
            if (++n <= 6 || (n % 32) == 0) {
                char stack[512];
                JS_V8_StackSummary(stack, sizeof stack);
                vlogf("[canvas-big] n=%u %dx%d js=%s\n", n, c->width, h, stack);
            }
        }
#endif
    }
    return JS_UNDEFINED;
}

static uint64_t splitNowUs();
static int g_frameCount = 0;   // early-frame ctx tracing gate

void setDiagnosticsEnabled(bool enabled) { g_diagnosticsEnabled = enabled; }

// GC poke interval in frames, from ux0:/data/runtime_gc_frames.txt.
// Production default is 0 (disabled). Forced full GC is a diagnostic experiment
// and can create visible stalls; opt into it explicitly for a memory-pressure run.
static int g_gcIntervalFrames = 0;
static int loadGcInterval() {
#ifdef VITA
    if (!vita_mem::ux0DataMayExist("ux0:/data/runtime_gc_frames.txt")) return 0;
#endif
    FILE *f = fopen("ux0:/data/runtime_gc_frames.txt", "rb");
    if (!f) return 0;
    char buf[24] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    int v = 0;
    bool any = false;
    for (size_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c >= '0') {
            if (c <= '9') {
                v = v * 10 + (c - '0');
                any = true;
            }
        }
    }
    return any ? v : 0;
}

#define CTX_IMPL(name) \
static JSValue js_ctx_##name(JSContext *ctx, JSValueConst this_val, \
                             int argc, JSValueConst *argv) { \
    if (g_diagnosticsEnabled && g_frameCount <= 8) vlogf("[ctx] " #name "\n");

static int g_ctxDrawCount = 0;
static int g_ctxDrawLog = 0;

// Set CTX_LOG=1 to trace every 10th draw call.
static void ctxLogInit() {
    const char *v = getenv("CTX_LOG");
    if (v && atoi(v) > 0) g_ctxDrawLog = 10;
}

CTX_IMPL(fillRect)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 4) return JS_UNDEFINED;
    int x, y, w, h;
    if (JS_ToInt32(ctx, &x, argv[0]) || JS_ToInt32(ctx, &y, argv[1]) ||
        JS_ToInt32(ctx, &w, argv[2]) || JS_ToInt32(ctx, &h, argv[3]))
        return JS_EXCEPTION;
    g_ctxDrawCount++;
    if (g_ctxDrawLog && g_ctxDrawCount % g_ctxDrawLog == 0)
        printf("[ctx] fillRect #%d %dx%d+%d+%d canvas=%s(%dx%d)\n",
               g_ctxDrawCount, w, h, x, y, c->id.c_str(), c->width, c->height);
    canvas2d::fillRect(c, x, y, w, h);
    return JS_UNDEFINED;
}

CTX_IMPL(clearRect)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 4) return JS_UNDEFINED;
    int x, y, w, h;
    if (JS_ToInt32(ctx, &x, argv[0]) || JS_ToInt32(ctx, &y, argv[1]) ||
        JS_ToInt32(ctx, &w, argv[2]) || JS_ToInt32(ctx, &h, argv[3]))
        return JS_EXCEPTION;
    canvas2d::clearRect(c, x, y, w, h);
    return JS_UNDEFINED;
}

// Resolve a drawImage source: canvas object, Image.__canvas, or Bitmap.__canvas.
static bool resolveSource(JSContext *ctx, JSValueConst v, dom::Canvas *&out) {
    dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(v, g_canvasClassId);
    if (c) { out = c; return true; }
    if (JS_IsObject(v)) {
        JSValue cv = JS_GetPropertyStr(ctx, v, "__canvas");
        if (!JS_IsNull(cv) && !JS_IsUndefined(cv)) {
            c = (dom::Canvas *)JS_GetOpaque(cv, g_canvasClassId);
            JS_FreeValue(ctx, cv);
            if (c) { out = c; return true; }
        } else {
            JS_FreeValue(ctx, cv);
        }
    }
    return false;
}

CTX_IMPL(drawImage)
    dom::Canvas *dst = getCanvas(ctx, this_val);
    if (!dst || argc < 3) return JS_UNDEFINED;
    dom::Canvas *src = nullptr;
    if (!resolveSource(ctx, argv[0], src)) return JS_UNDEFINED;
    g_ctxDrawCount++;
    if (g_ctxDrawLog && g_ctxDrawCount % g_ctxDrawLog == 0)
        printf("[ctx] drawImage #%d dst=%s(%dx%d) src=%dx%d\n",
               g_ctxDrawCount, dst->id.c_str(), dst->width, dst->height,
               src->width, src->height);
    int sx = 0, sy = 0, sw = src->width, sh = src->height, dx = 0, dy = 0, dw = 0, dh = 0;
    if (argc == 3) {
        if (JS_ToInt32(ctx, &dx, argv[1]) || JS_ToInt32(ctx, &dy, argv[2])) return JS_EXCEPTION;
        dw = sw; dh = sh;
    } else if (argc == 5) {
        if (JS_ToInt32(ctx, &dx, argv[1]) || JS_ToInt32(ctx, &dy, argv[2]) ||
            JS_ToInt32(ctx, &dw, argv[3]) || JS_ToInt32(ctx, &dh, argv[4]))
            return JS_EXCEPTION;
    } else if (argc >= 9) {
        if (JS_ToInt32(ctx, &sx, argv[1]) || JS_ToInt32(ctx, &sy, argv[2]) ||
            JS_ToInt32(ctx, &sw, argv[3]) || JS_ToInt32(ctx, &sh, argv[4]) ||
            JS_ToInt32(ctx, &dx, argv[5]) || JS_ToInt32(ctx, &dy, argv[6]) ||
            JS_ToInt32(ctx, &dw, argv[7]) || JS_ToInt32(ctx, &dh, argv[8]))
            return JS_EXCEPTION;
    } else {
        return JS_UNDEFINED;
    }
    canvas2d::drawImage(dst, src, sx, sy, sw, sh, dx, dy, dw, dh);
    return JS_UNDEFINED;
}

// ECMAScript ToInt32, as JS_ToInt32 applies to a drawImage argument.
static int32_t ecmaToInt32(double d) {
    if (!std::isfinite(d)) return 0;
    d = std::trunc(d);
    double m = std::fmod(d, 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}

// ctx.__hrpgDrawBatch(sources, records, count): count queued sprite draws.
// records is a Float64Array of 16 values per draw: sx sy sw sh dx dy dw dh,
// the setTransform a b c d e f, globalAlpha, composite code. Each draw is
// exactly ctx.setTransform(...); ctx.globalAlpha = ...; the composite; and
// ctx.drawImage(sources[i], sx..dh), in order, with one call from JS.
CTX_IMPL(__hrpgDrawBatch)
    dom::Canvas *dst = getCanvas(ctx, this_val);
    if (!dst || argc < 3) return JS_UNDEFINED;
    int32_t count = 0;
    if (JS_ToInt32(ctx, &count, argv[2]) || count <= 0) return JS_UNDEFINED;
    size_t off = 0, len = 0, bpe = 0;
    JSValue backing = JS_GetTypedArrayBuffer(ctx, argv[1], &off, &len, &bpe);
    if (JS_IsException(backing)) return JS_EXCEPTION;
    const double *rec = nullptr;
    if (bpe == sizeof(double)) {
        size_t abLen = 0;
        uint8_t *base = JS_GetArrayBuffer(ctx, &abLen, backing);
        if (base && off + len <= abLen) rec = (const double *)(base + off);
    }
    if (!rec || len / sizeof(double) < (size_t)count * 16) {
        JS_FreeValue(ctx, backing);
        return JS_ThrowTypeError(ctx, "__hrpgDrawBatch: records too short");
    }
    static const dom::Gco kGco[] = {
        dom::Gco::SOURCE_OVER, dom::Gco::LIGHTER, dom::Gco::MULTIPLY, dom::Gco::SCREEN,
        dom::Gco::DIFFERENCE, dom::Gco::DARKEN, dom::Gco::COPY, dom::Gco::SOURCE_ATOP,
        dom::Gco::DESTINATION_IN, dom::Gco::OTHER};
    static std::vector<canvas2d::DrawItem> items;
    items.resize((size_t)count);
    for (int32_t i = 0; i < count; ++i) {
        canvas2d::DrawItem &it = items[(size_t)i];
        const double *r = rec + (size_t)i * 16;
        JSValue sv = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        dom::Canvas *src = nullptr;
        if (!resolveSource(ctx, sv, src)) src = nullptr;
        JS_FreeValue(ctx, sv);
        it.src = src;
        it.sx = ecmaToInt32(r[0]); it.sy = ecmaToInt32(r[1]);
        it.sw = ecmaToInt32(r[2]); it.sh = ecmaToInt32(r[3]);
        it.dx = ecmaToInt32(r[4]); it.dy = ecmaToInt32(r[5]);
        it.dw = ecmaToInt32(r[6]); it.dh = ecmaToInt32(r[7]);
        for (int k = 0; k < 6; ++k) it.m[k] = (float)r[8 + k];
        it.alpha = (float)r[14];
        const int g = (int)r[15];
        it.gco = kGco[g >= 0 && g <= 9 ? g : 9];
        if (src) g_ctxDrawCount++;
    }
    JS_FreeValue(ctx, backing);
    canvas2d::drawImageBatch(dst, items.data(), items.size());
    return JS_UNDEFINED;
}

// ctx.__hrpgClearAndDrawBatch(clearRectsInt32, clearCount, sources, recordsFloat64, drawCount):
// Clears clearCount axis-aligned rects (x, y, w, h each) and draws drawCount
// queued sprites/tiles inside a single render-target pass (max 1 FBO scene).
CTX_IMPL(__hrpgClearAndDrawBatch)
    dom::Canvas *dst = getCanvas(ctx, this_val);
    if (!dst || argc < 5) return JS_UNDEFINED;
    int32_t clearCount = 0, drawCount = 0;
    if (JS_ToInt32(ctx, &clearCount, argv[1]) || JS_ToInt32(ctx, &drawCount, argv[4]))
        return JS_EXCEPTION;
    if (clearCount < 0) clearCount = 0;
    if (drawCount < 0) drawCount = 0;
    if (clearCount == 0 && drawCount == 0) return JS_UNDEFINED;

    static std::vector<canvas2d::ClearRect> clears;
    clears.clear();
    if (clearCount > 0) {
        size_t off = 0, len = 0, bpe = 0;
        JSValue backing = JS_GetTypedArrayBuffer(ctx, argv[0], &off, &len, &bpe);
        if (JS_IsException(backing)) return JS_EXCEPTION;
        const int32_t *cr = nullptr;
        if (bpe == sizeof(int32_t)) {
            size_t abLen = 0;
            uint8_t *base = JS_GetArrayBuffer(ctx, &abLen, backing);
            if (base && off + len <= abLen) cr = (const int32_t *)(base + off);
        }
        if (!cr || len / sizeof(int32_t) < (size_t)clearCount * 4) {
            JS_FreeValue(ctx, backing);
            return JS_ThrowTypeError(ctx, "__hrpgClearAndDrawBatch: clearRects too short");
        }
        clears.resize((size_t)clearCount);
        for (int32_t i = 0; i < clearCount; ++i) {
            clears[(size_t)i] = {cr[i * 4], cr[i * 4 + 1], cr[i * 4 + 2], cr[i * 4 + 3]};
        }
        JS_FreeValue(ctx, backing);
    }

    static std::vector<canvas2d::DrawItem> items;
    items.clear();
    if (drawCount > 0) {
        size_t off = 0, len = 0, bpe = 0;
        JSValue backing = JS_GetTypedArrayBuffer(ctx, argv[3], &off, &len, &bpe);
        if (JS_IsException(backing)) return JS_EXCEPTION;
        const double *rec = nullptr;
        if (bpe == sizeof(double)) {
            size_t abLen = 0;
            uint8_t *base = JS_GetArrayBuffer(ctx, &abLen, backing);
            if (base && off + len <= abLen) rec = (const double *)(base + off);
        }
        if (!rec || len / sizeof(double) < (size_t)drawCount * 16) {
            JS_FreeValue(ctx, backing);
            return JS_ThrowTypeError(ctx, "__hrpgClearAndDrawBatch: records too short");
        }
        static const dom::Gco kGco[] = {
            dom::Gco::SOURCE_OVER, dom::Gco::LIGHTER, dom::Gco::MULTIPLY, dom::Gco::SCREEN,
            dom::Gco::DIFFERENCE, dom::Gco::DARKEN, dom::Gco::COPY, dom::Gco::SOURCE_ATOP,
            dom::Gco::DESTINATION_IN, dom::Gco::OTHER};
        items.resize((size_t)drawCount);
        for (int32_t i = 0; i < drawCount; ++i) {
            canvas2d::DrawItem &it = items[(size_t)i];
            const double *r = rec + (size_t)i * 16;
            JSValue sv = JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
            dom::Canvas *src = nullptr;
            if (!resolveSource(ctx, sv, src)) src = nullptr;
            JS_FreeValue(ctx, sv);
            it.src = src;
            it.sx = ecmaToInt32(r[0]); it.sy = ecmaToInt32(r[1]);
            it.sw = ecmaToInt32(r[2]); it.sh = ecmaToInt32(r[3]);
            it.dx = ecmaToInt32(r[4]); it.dy = ecmaToInt32(r[5]);
            it.dw = ecmaToInt32(r[6]); it.dh = ecmaToInt32(r[7]);
            for (int k = 0; k < 6; ++k) it.m[k] = (float)r[8 + k];
            it.alpha = (float)r[14];
            const int g = (int)r[15];
            it.gco = kGco[g >= 0 && g <= 9 ? g : 9];
            if (src) g_ctxDrawCount++;
        }
        JS_FreeValue(ctx, backing);
    }

    canvas2d::clearAndDrawImageBatch(dst, clears.data(), clears.size(), items.data(), items.size());
    return JS_UNDEFINED;
}

// ctx.__hrpgDrawRadialLights(bgR, bgG, bgB, recordsFloat32, count):
// Clears dst to opaque (bgR, bgG, bgB) and draws `count` additive radial lights
// (12 floats each: cx, cy, r0, r1, r, g, b, brightness, x0, y0, x1, y1) in one
// GPU pass. Returns true when handled natively, false to fall back to JS.
CTX_IMPL(__hrpgDrawRadialLights)
    dom::Canvas *dst = getCanvas(ctx, this_val);
    if (!dst || argc < 5) return JS_FALSE;
    double bgR = 0, bgG = 0, bgB = 0;
    int32_t count = 0;
    if (JS_ToFloat64(ctx, &bgR, argv[0]) || JS_ToFloat64(ctx, &bgG, argv[1]) ||
        JS_ToFloat64(ctx, &bgB, argv[2]) || JS_ToInt32(ctx, &count, argv[4]))
        return JS_EXCEPTION;
    if (count < 0) return JS_FALSE;
    const float *rec = nullptr;
    JSValue backing = JS_UNDEFINED;
    if (count > 0) {
        size_t off = 0, len = 0, bpe = 0;
        backing = JS_GetTypedArrayBuffer(ctx, argv[3], &off, &len, &bpe);
        if (JS_IsException(backing)) return JS_EXCEPTION;
        if (bpe == sizeof(float)) {
            size_t abLen = 0;
            uint8_t *base = JS_GetArrayBuffer(ctx, &abLen, backing);
            if (base && off + len <= abLen) rec = (const float *)(base + off);
        }
        if (!rec || len / sizeof(float) < (size_t)count * 12) {
            JS_FreeValue(ctx, backing);
            return JS_FALSE;
        }
    }
    static std::vector<canvas2d::RadialLightItem> items;
    items.resize((size_t)count);
    for (int32_t i = 0; i < count; ++i) {
        const float *f = rec + (size_t)i * 12;
        canvas2d::RadialLightItem &it = items[(size_t)i];
        it.cx = f[0]; it.cy = f[1]; it.r0 = f[2]; it.r1 = f[3];
        it.r  = f[4]; it.g  = f[5]; it.b  = f[6]; it.brightness = f[7];
        it.x0 = f[8]; it.y0 = f[9]; it.x1 = f[10]; it.y1 = f[11];
    }
    if (count > 0) JS_FreeValue(ctx, backing);
    bool ok = canvas2d::drawRadialLightBatch(dst, (float)bgR, (float)bgG, (float)bgB,
                                             items.data(), items.size());
    return ok ? JS_TRUE : JS_FALSE;
}

CTX_IMPL(getImageData)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 4) return JS_UNDEFINED;
    int x, y, w, h;
    if (JS_ToInt32(ctx, &x, argv[0]) || JS_ToInt32(ctx, &y, argv[1]) ||
        JS_ToInt32(ctx, &w, argv[2]) || JS_ToInt32(ctx, &h, argv[3]))
        return JS_EXCEPTION;
    if (w <= 0 || h <= 0) return JS_UNDEFINED;
    // Read straight into the new array's storage: a second C++ copy of a
    // big rect doubled the peak (46 MB for a 2400x2400 collision map).
    const size_t bytes = (size_t)w * h * 4;
    JSValue lenArg = JS_NewInt64(ctx, (int64_t)bytes);
    JSValue arr = JS_NewTypedArray(ctx, 1, &lenArg, JS_TYPED_ARRAY_UINT8C);
    JS_FreeValue(ctx, lenArg);
    if (JS_IsException(arr)) return arr;
    JSValue bufVal = JS_GetTypedArrayBuffer(ctx, arr, nullptr, nullptr, nullptr);
    size_t arrLen = 0;
    uint8_t *dst = JS_GetArrayBuffer(ctx, &arrLen, bufVal);
    if (dst && arrLen >= bytes) {
        canvas2d::getImageData(c, x, y, w, h, dst);
    } else {
        std::vector<uint8_t> buf(bytes);
        canvas2d::getImageData(c, x, y, w, h, buf.data());
        if (dst && arrLen >= bytes) memcpy(dst, buf.data(), bytes);
    }
    JS_FreeValue(ctx, bufVal);

    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "data", arr);
    JS_SetPropertyStr(ctx, obj, "width", JS_NewInt32(ctx, w));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewInt32(ctx, h));
    return obj;
}

// ctx.__hrpgPixel(x, y): one exact straight pixel as 0xRRGGBBAA (a number,
// 0 outside the canvas), or -1 when no exact copy can answer (the caller
// then uses getImageData). For collision-map lookups on big images.
CTX_IMPL(__hrpgPixel)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_NewInt32(ctx, -1);
    int32_t x = 0, y = 0;
    if (JS_ToInt32(ctx, &x, argv[0]) || JS_ToInt32(ctx, &y, argv[1])) return JS_EXCEPTION;
    uint32_t v = 0;
    if (!canvas2d::exactPixel(c, x, y, &v)) return JS_NewInt32(ctx, -1);
    return JS_NewFloat64(ctx, (double)v);
}

// Same read, bounds handling, and unpremultiplication as getImageData.
// Stock MV getPixel needs only RGB; avoid allocating a typed array, backing
// buffer, and ImageData wrapper for every window palette lookup.
CTX_IMPL(__hrpgReadRGB)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_NewInt32(ctx, -1);
    int32_t x, y;
    if (JS_ToInt32(ctx, &x, argv[0]) || JS_ToInt32(ctx, &y, argv[1])) return JS_EXCEPTION;
    uint8_t rgba[4] = {};
    canvas2d::getImageData(c, x, y, 1, 1, rgba);
    return JS_NewInt32(ctx, (rgba[0] << 16) | (rgba[1] << 8) | rgba[2]);
}

CTX_IMPL(__hrpgAdjustTone)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 3) return JS_UNDEFINED;
    double r = 0, g = 0, b = 0;
    if (JS_ToFloat64(ctx, &r, argv[0]) || JS_ToFloat64(ctx, &g, argv[1]) ||
        JS_ToFloat64(ctx, &b, argv[2]))
        return JS_EXCEPTION;
    canvas2d::adjustTone(c, r, g, b);
    return JS_UNDEFINED;
}

CTX_IMPL(__hrpgRotateHue)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 1) return JS_UNDEFINED;
    double offset = 0;
    if (JS_ToFloat64(ctx, &offset, argv[0]))
        return JS_EXCEPTION;
    canvas2d::rotateHue(c, offset);
    return JS_UNDEFINED;
}

static double apngNowMs() {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

CTX_IMPL(__hrpgApngLoad)
    // ctx.__hrpgApngLoad(bytes): attach an APNG (Uint8Array or ArrayBuffer)
    // to this canvas for the native frame player. Returns {width, height,
    // delays} or null when the file needs the JS decoder.
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 1) return JS_NULL;
    size_t off = 0, len = 0, bpe = 0, abLen = 0;
    const uint8_t *bytes = nullptr;
    JSValue backing = JS_GetTypedArrayBuffer(ctx, argv[0], &off, &len, &bpe);
    if (JS_IsException(backing)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        backing = JS_DupValue(ctx, argv[0]);
        off = 0;
        len = (size_t)-1;
    }
    uint8_t *base = JS_GetArrayBuffer(ctx, &abLen, backing);
    if (base) {
        if (len == (size_t)-1) len = abLen;
        if (off + len <= abLen) bytes = base + off;
    }
    apng::Info info;
    const double t0 = apngNowMs();
    const bool ok = bytes && apng::load(c, bytes, len, &info);
    JS_FreeValue(ctx, backing);
    if (!ok) return JS_NULL;
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "width", JS_NewInt32(ctx, info.width));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewInt32(ctx, info.height));
    JSValue delays = JS_NewArray(ctx);
    for (size_t i = 0; i < info.delays.size(); i++)
        JS_SetPropertyUint32(ctx, delays, (uint32_t)i, JS_NewInt32(ctx, info.delays[i]));
    JS_SetPropertyStr(ctx, obj, "delays", delays);
    vlogf("[apng] native %dx%d n=%u %u KB in %.1f ms\n", info.width, info.height,
          (unsigned)info.delays.size(), (unsigned)(len >> 10), apngNowMs() - t0);
    return obj;
}

CTX_IMPL(__hrpgApngShow)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 1) return JS_FALSE;
    int32_t k = 0;
    if (JS_ToInt32(ctx, &k, argv[0])) return JS_EXCEPTION;
    // Optional second argument: a same-size canvas to draw into instead.
    dom::Canvas *target = nullptr;
    if (argc >= 2 && JS_IsObject(argv[1])) {
        target = getCanvas(ctx, argv[1]);
        if (!target || target->width != c->width || target->height != c->height) return JS_FALSE;
    }
    static int logged = 0;
    const double t0 = apngNowMs();
    const bool ok = apng::show(c, k, target);
    const double ms = apngNowMs() - t0;
    if (ms > 12.0 && logged < 40) {
        logged++;
        const apng::Timings &t = apng::lastTimings();
        vlogf("[apng] show %d took %.1f ms (steps=%d inflate=%.1f unfilter=%.1f expand=%.1f blend=%.1f put=%.1f%s)\n",
              k, ms, t.steps, t.inflate, t.unpack - t.inflate, t.expand, t.blend, t.put,
              t.partial ? " partial" : "");
    }
    return ok ? JS_TRUE : JS_FALSE;
}

CTX_IMPL(__hrpgApngForget)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) apng::forget(c);
    return JS_UNDEFINED;
}

CTX_IMPL(putImageData)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 3) return JS_UNDEFINED;
    JSValue dataVal = JS_GetPropertyStr(ctx, argv[0], "data");
    if (JS_IsException(dataVal)) return dataVal;
    int x, y, w = 0, h = 0;
    JS_ToInt32(ctx, &x, argv[1]);
    JS_ToInt32(ctx, &y, argv[2]);
    JSValue wv = JS_GetPropertyStr(ctx, argv[0], "width");
    JSValue hv = JS_GetPropertyStr(ctx, argv[0], "height");
    JS_ToInt32(ctx, &w, wv);
    JS_ToInt32(ctx, &h, hv);
    JS_FreeValue(ctx, wv);
    JS_FreeValue(ctx, hv);

    JSValue bufVal = JS_GetTypedArrayBuffer(ctx, dataVal, nullptr, nullptr, nullptr);
    size_t srcLen = 0;
    uint8_t *src = JS_GetArrayBuffer(ctx, &srcLen, bufVal);
    if (src && srcLen >= (size_t)w * h * 4) canvas2d::putImageData(c, src, x, y, w, h);
    JS_FreeValue(ctx, bufVal);
    JS_FreeValue(ctx, dataVal);
    return JS_UNDEFINED;
}

CTX_IMPL(save)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) c->stack.push_back(c->state);

    // CanvasStyle contains a raw patternCanvas pointer. Mirror save()/restore()
    // ownership in JS so a CanvasPattern (and therefore its source Canvas)
    // cannot be collected while a saved style can still restore that pointer.
    JSValue owners = JS_GetPropertyStr(ctx, this_val, "__patternOwnerStack");
    JSValue current = JS_GetPropertyStr(ctx, this_val, "__fillPatternOwner");
    if (JS_IsArray(ctx, owners)) {
        JSValue lenVal = JS_GetPropertyStr(ctx, owners, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, lenVal);
        JS_FreeValue(ctx, lenVal);
        JS_SetPropertyUint32(ctx, owners, len, current); // consumes current
    } else {
        JS_FreeValue(ctx, current);
    }
    JS_FreeValue(ctx, owners);
    return JS_UNDEFINED;
}
CTX_IMPL(restore)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c && !c->stack.empty()) {
        c->state = c->stack.back();
        c->stack.pop_back();
    }

    JSValue owners = JS_GetPropertyStr(ctx, this_val, "__patternOwnerStack");
    if (JS_IsArray(ctx, owners)) {
        JSValue lenVal = JS_GetPropertyStr(ctx, owners, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, lenVal);
        JS_FreeValue(ctx, lenVal);
        if (len > 0) {
            JSValue prior = JS_GetPropertyUint32(ctx, owners, len - 1);
            JS_SetPropertyStr(ctx, owners, "length", JS_NewUint32(ctx, len - 1));
            JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner", prior); // consumes prior
        } else {
            JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner", JS_UNDEFINED);
        }
    }
    JS_FreeValue(ctx, owners);
    return JS_UNDEFINED;
}
CTX_IMPL(beginPath)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::beginPath(c);
    return JS_UNDEFINED;
}
CTX_IMPL(closePath)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::closePath(c);
    return JS_UNDEFINED;
}
CTX_IMPL(rect)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 4) return JS_UNDEFINED;
    double x, y, w, h;
    if (JS_ToFloat64(ctx, &x, argv[0]) || JS_ToFloat64(ctx, &y, argv[1]) ||
        JS_ToFloat64(ctx, &w, argv[2]) || JS_ToFloat64(ctx, &h, argv[3]))
        return JS_EXCEPTION;
    canvas2d::rectPath(c, (float)x, (float)y, (float)w, (float)h);
    return JS_UNDEFINED;
}
CTX_IMPL(moveTo)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_UNDEFINED;
    double x, y;
    if (JS_ToFloat64(ctx, &x, argv[0]) || JS_ToFloat64(ctx, &y, argv[1]))
        return JS_EXCEPTION;
    canvas2d::moveToPath(c, (float)x, (float)y);
    return JS_UNDEFINED;
}
CTX_IMPL(lineTo)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_UNDEFINED;
    double x, y;
    if (JS_ToFloat64(ctx, &x, argv[0]) || JS_ToFloat64(ctx, &y, argv[1]))
        return JS_EXCEPTION;
    canvas2d::lineToPath(c, (float)x, (float)y);
    return JS_UNDEFINED;
}
CTX_IMPL(arc)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 5) return JS_UNDEFINED;
    double x, y, r, a0, a1;
    if (JS_ToFloat64(ctx, &x, argv[0]) || JS_ToFloat64(ctx, &y, argv[1]) ||
        JS_ToFloat64(ctx, &r, argv[2]) || JS_ToFloat64(ctx, &a0, argv[3]) ||
        JS_ToFloat64(ctx, &a1, argv[4]))
        return JS_EXCEPTION;
    const bool ccw = argc > 5 && JS_ToBool(ctx, argv[5]) > 0;
    canvas2d::arcPath(c, (float)x, (float)y, (float)r, (float)a0, (float)a1, ccw);
    return JS_UNDEFINED;
}
// fill()/clip() take an optional "nonzero" | "evenodd" (Path2D arguments are
// not supported: such a call uses the current path).
static bool evenOddArg(JSContext *ctx, int argc, JSValueConst *argv) {
    for (int i = 0; i < argc && i < 2; ++i)
        if (JS_IsString(argv[i])) return toStr(ctx, argv[i]) == "evenodd";
    return false;
}
CTX_IMPL(fill)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::fillPath(c, evenOddArg(ctx, argc, argv));
    return JS_UNDEFINED;
}
CTX_IMPL(stroke)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::strokePath(c);
    return JS_UNDEFINED;
}
CTX_IMPL(clip)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::clipPath(c, evenOddArg(ctx, argc, argv));
    return JS_UNDEFINED;
}
CTX_IMPL(setTransform)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c && argc == 0) {
        canvas2d::setTransform(c, 1, 0, 0, 1, 0, 0);
        return JS_UNDEFINED;
    }
    if (c && argc < 6 && JS_IsObject(argv[0])) {
        // setTransform(DOMMatrix-like {a, b, c, d, e, f})
        static const char *keys[6] = {"a", "b", "c", "d", "e", "f"};
        double m[6] = {1, 0, 0, 1, 0, 0};
        for (int i = 0; i < 6; ++i) {
            JSValue v = JS_GetPropertyStr(ctx, argv[0], keys[i]);
            if (!JS_IsUndefined(v)) JS_ToFloat64(ctx, &m[i], v);
            JS_FreeValue(ctx, v);
        }
        canvas2d::setTransform(c, (float)m[0], (float)m[1], (float)m[2],
                               (float)m[3], (float)m[4], (float)m[5]);
        return JS_UNDEFINED;
    }
    if (!c || argc < 6) return JS_UNDEFINED;
    double a, b, cc, d, e, f;
    if (JS_ToFloat64(ctx, &a, argv[0]) || JS_ToFloat64(ctx, &b, argv[1]) ||
        JS_ToFloat64(ctx, &cc, argv[2]) || JS_ToFloat64(ctx, &d, argv[3]) ||
        JS_ToFloat64(ctx, &e, argv[4]) || JS_ToFloat64(ctx, &f, argv[5]))
        return JS_EXCEPTION;
    canvas2d::setTransform(c, (float)a, (float)b, (float)cc,
                           (float)d, (float)e, (float)f);
    return JS_UNDEFINED;
}
// Reads argv[first .. first+n) as numbers; false when there are fewer.
static bool numberArgs(JSContext *ctx, int argc, JSValueConst *argv, int first, int n,
                       double *out) {
    if (argc < first + n) return false;
    for (int i = 0; i < n; ++i)
        if (JS_ToFloat64(ctx, &out[i], argv[first + i])) return false;
    return true;
}
CTX_IMPL(ellipse)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[7];
    if (!c || !numberArgs(ctx, argc, argv, 0, 7, v)) return JS_UNDEFINED;
    if (v[2] < 0 || v[3] < 0) return JS_ThrowRangeError(ctx, "ellipse radius is negative");
    const bool ccw = argc > 7 && JS_ToBool(ctx, argv[7]) > 0;
    canvas2d::ellipsePath(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3],
                          (float)v[4], (float)v[5], (float)v[6], ccw);
    return JS_UNDEFINED;
}
CTX_IMPL(arcTo)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[5];
    if (!c || !numberArgs(ctx, argc, argv, 0, 5, v)) return JS_UNDEFINED;
    if (v[4] < 0) return JS_ThrowRangeError(ctx, "arcTo radius is negative");
    canvas2d::arcToPath(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3], (float)v[4]);
    return JS_UNDEFINED;
}
CTX_IMPL(quadraticCurveTo)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[4];
    if (!c || !numberArgs(ctx, argc, argv, 0, 4, v)) return JS_UNDEFINED;
    canvas2d::quadraticCurvePath(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3]);
    return JS_UNDEFINED;
}
CTX_IMPL(bezierCurveTo)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[6];
    if (!c || !numberArgs(ctx, argc, argv, 0, 6, v)) return JS_UNDEFINED;
    canvas2d::bezierCurvePath(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3],
                              (float)v[4], (float)v[5]);
    return JS_UNDEFINED;
}
// roundRect(x, y, w, h, radii): radii is a number, or 1-4 numbers or {x, y}.
CTX_IMPL(roundRect)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[4];
    if (!c || !numberArgs(ctx, argc, argv, 0, 4, v)) return JS_UNDEFINED;
    std::vector<std::pair<double, double>> list;
    auto readRadius = [&](JSValueConst r) {
        double rx = 0, ry = 0;
        if (JS_IsObject(r)) {
            JSValue xv = JS_GetPropertyStr(ctx, r, "x"), yv = JS_GetPropertyStr(ctx, r, "y");
            JS_ToFloat64(ctx, &rx, xv);
            JS_ToFloat64(ctx, &ry, yv);
            JS_FreeValue(ctx, xv);
            JS_FreeValue(ctx, yv);
        } else {
            JS_ToFloat64(ctx, &rx, r);
            ry = rx;
        }
        list.push_back({rx, ry});
    };
    if (argc > 4 && !JS_IsUndefined(argv[4])) {
        if (JS_IsArray(ctx, argv[4])) {
            JSValue lenVal = JS_GetPropertyStr(ctx, argv[4], "length");
            uint32_t len = 0;
            JS_ToUint32(ctx, &len, lenVal);
            JS_FreeValue(ctx, lenVal);
            if (len < 1 || len > 4) return JS_ThrowRangeError(ctx, "roundRect needs 1 to 4 radii");
            for (uint32_t i = 0; i < len; ++i) {
                JSValue r = JS_GetPropertyUint32(ctx, argv[4], i);
                readRadius(r);
                JS_FreeValue(ctx, r);
            }
        } else {
            readRadius(argv[4]);
        }
    } else {
        list.push_back({0, 0});
    }
    for (auto &r : list)
        if (r.first < 0 || r.second < 0) return JS_ThrowRangeError(ctx, "roundRect radius is negative");
    // Corner order: upper-left, upper-right, lower-right, lower-left.
    std::pair<double, double> q[4];
    switch (list.size()) {
    case 1: q[0] = q[1] = q[2] = q[3] = list[0]; break;
    case 2: q[0] = q[2] = list[0]; q[1] = q[3] = list[1]; break;
    case 3: q[0] = list[0]; q[1] = q[3] = list[1]; q[2] = list[2]; break;
    default: for (int i = 0; i < 4; ++i) q[i] = list[i]; break;
    }
    float radii[8];
    for (int i = 0; i < 4; ++i) {
        radii[i * 2] = (float)q[i].first;
        radii[i * 2 + 1] = (float)q[i].second;
    }
    canvas2d::roundRectPath(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3], radii);
    return JS_UNDEFINED;
}
CTX_IMPL(strokeRect)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[4];
    if (!c || !numberArgs(ctx, argc, argv, 0, 4, v)) return JS_UNDEFINED;
    canvas2d::strokeRect(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3]);
    return JS_UNDEFINED;
}
// isPointInPath(x, y [, fillRule]); a Path2D first argument is not supported.
CTX_IMPL(isPointInPath)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[2];
    if (!c || argc < 2 || JS_IsObject(argv[0]) || !numberArgs(ctx, argc, argv, 0, 2, v)) return JS_FALSE;
    const bool evenOdd = argc > 2 && JS_IsString(argv[2]) && toStr(ctx, argv[2]) == "evenodd";
    return JS_NewBool(ctx, canvas2d::isPointInPath(c, (float)v[0], (float)v[1], evenOdd));
}
CTX_IMPL(isPointInStroke)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[2];
    if (!c || argc < 2 || JS_IsObject(argv[0]) || !numberArgs(ctx, argc, argv, 0, 2, v)) return JS_FALSE;
    return JS_NewBool(ctx, canvas2d::isPointInStroke(c, (float)v[0], (float)v[1]));
}
CTX_IMPL(rotate)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double a;
    if (!c || !numberArgs(ctx, argc, argv, 0, 1, &a)) return JS_UNDEFINED;
    canvas2d::rotateTransform(c, (float)a);
    return JS_UNDEFINED;
}
CTX_IMPL(transform)
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v[6];
    if (!c || !numberArgs(ctx, argc, argv, 0, 6, v)) return JS_UNDEFINED;
    canvas2d::multiplyTransform(c, (float)v[0], (float)v[1], (float)v[2], (float)v[3],
                                (float)v[4], (float)v[5]);
    return JS_UNDEFINED;
}
CTX_IMPL(resetTransform)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) canvas2d::setTransform(c, 1, 0, 0, 1, 0, 0);
    return JS_UNDEFINED;
}
// getTransform(): a plain DOMMatrix-like object (a-f and m11-m42).
CTX_IMPL(getTransform)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    const dom::CanvasStyle &s = c->state;
    const double m[6] = {s.m00, s.m01, s.m10, s.m11, s.m02, s.m12};
    static const char *ab[6] = {"a", "b", "c", "d", "e", "f"};
    static const char *mm[6] = {"m11", "m12", "m21", "m22", "m41", "m42"};
    JSValue o = JS_NewObject(ctx);
    for (int i = 0; i < 6; ++i) {
        JS_SetPropertyStr(ctx, o, ab[i], JS_NewFloat64(ctx, m[i]));
        JS_SetPropertyStr(ctx, o, mm[i], JS_NewFloat64(ctx, m[i]));
    }
    static const char *zero[] = {"m13", "m14", "m23", "m24", "m31", "m32", "m34", "m43"};
    for (const char *k : zero) JS_SetPropertyStr(ctx, o, k, JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, o, "m33", JS_NewFloat64(ctx, 1));
    JS_SetPropertyStr(ctx, o, "m44", JS_NewFloat64(ctx, 1));
    JS_SetPropertyStr(ctx, o, "is2D", JS_NewBool(ctx, 1));
    JS_SetPropertyStr(ctx, o, "isIdentity", JS_NewBool(ctx, !s.hasTransform));
    return o;
}
CTX_IMPL(setLineDash)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 1 || !JS_IsArray(ctx, argv[0])) return JS_UNDEFINED;
    JSValue lenVal = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lenVal);
    JS_FreeValue(ctx, lenVal);
    std::vector<float> dash;
    for (uint32_t i = 0; i < len && i < 1024; ++i) {
        JSValue v = JS_GetPropertyUint32(ctx, argv[0], i);
        double d = -1;
        JS_ToFloat64(ctx, &d, v);
        JS_FreeValue(ctx, v);
        if (!std::isfinite(d) || d < 0) return JS_UNDEFINED;  // the whole call is ignored
        dash.push_back((float)d);
    }
    if (dash.size() % 2) dash.insert(dash.end(), dash.begin(), dash.end());
    c->state.lineDash = std::move(dash);
    return JS_UNDEFINED;
}
CTX_IMPL(getLineDash)
    dom::Canvas *c = getCanvas(ctx, this_val);
    JSValue arr = JS_NewArray(ctx);
    if (!c) return arr;
    for (size_t i = 0; i < c->state.lineDash.size(); ++i)
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewFloat64(ctx, c->state.lineDash[i]));
    return arr;
}
// createImageData(w, h) or createImageData(imageData): transparent pixels.
CTX_IMPL(createImageData)
    int w = 0, h = 0;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        JSValue wv = JS_GetPropertyStr(ctx, argv[0], "width");
        JSValue hv = JS_GetPropertyStr(ctx, argv[0], "height");
        JS_ToInt32(ctx, &w, wv);
        JS_ToInt32(ctx, &h, hv);
        JS_FreeValue(ctx, wv);
        JS_FreeValue(ctx, hv);
    } else if (argc >= 2) {
        double dw = 0, dh = 0;
        JS_ToFloat64(ctx, &dw, argv[0]);
        JS_ToFloat64(ctx, &dh, argv[1]);
        w = (int)std::fabs(dw);
        h = (int)std::fabs(dh);
    }
    if (w <= 0 || h <= 0) return JS_ThrowRangeError(ctx, "createImageData size is zero");
    JSValue lenArg = JS_NewInt64(ctx, (int64_t)w * h * 4);
    JSValue arr = JS_NewTypedArray(ctx, 1, &lenArg, JS_TYPED_ARRAY_UINT8C);
    JS_FreeValue(ctx, lenArg);
    if (JS_IsException(arr)) return arr;
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "data", arr);
    JS_SetPropertyStr(ctx, obj, "width", JS_NewInt32(ctx, w));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewInt32(ctx, h));
    return obj;
}
CTX_IMPL(reset)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    canvas2d::resetContext(c);
    JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner", JS_UNDEFINED);
    JSValue owners = JS_GetPropertyStr(ctx, this_val, "__patternOwnerStack");
    if (JS_IsArray(ctx, owners)) JS_SetPropertyStr(ctx, owners, "length", JS_NewUint32(ctx, 0));
    JS_FreeValue(ctx, owners);
    return JS_UNDEFINED;
}
CTX_IMPL(__hrpgBitmapText)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 9) return JS_UNDEFINED;
    double x, y, width, thickness;
    if (JS_ToFloat64(ctx, &x, argv[1]) || JS_ToFloat64(ctx, &y, argv[2]) ||
        JS_ToFloat64(ctx, &width, argv[3]) || JS_ToFloat64(ctx, &thickness, argv[7]))
        return JS_EXCEPTION;
    canvas2d::drawBitmapText(c, toStr(ctx, argv[0]), (float)x, (float)y,
                            (float)width, toStr(ctx, argv[4]), toStr(ctx, argv[5]),
                            toStr(ctx, argv[6]), (float)thickness, toStr(ctx, argv[8]));
    return JS_UNDEFINED;
}
CTX_IMPL(fillText)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 3) return JS_UNDEFINED;
    std::string text = toStr(ctx, argv[0]);
    double x, y; double mw = -1;
    JS_ToFloat64(ctx, &x, argv[1]);
    JS_ToFloat64(ctx, &y, argv[2]);
    if (argc > 3) JS_ToFloat64(ctx, &mw, argv[3]);
    canvas2d::fillText(c, text, (float)x, (float)y, (float)mw);
    return JS_UNDEFINED;
}
CTX_IMPL(strokeText)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 3) return JS_UNDEFINED;
    std::string text = toStr(ctx, argv[0]);
    double x, y; double mw = -1;
    JS_ToFloat64(ctx, &x, argv[1]);
    JS_ToFloat64(ctx, &y, argv[2]);
    if (argc > 3) JS_ToFloat64(ctx, &mw, argv[3]);
    canvas2d::strokeText(c, text, (float)x, (float)y, (float)mw);
    return JS_UNDEFINED;
}
// Stock MV measureTextWidth saves state only to change the font. Keep
// the original font locally and avoid traversing the JS pattern owner stack.
CTX_IMPL(__hrpgMeasureWidth)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_UNDEFINED;
    auto font = toStr(ctx, argv[0]);
    const auto text = toStr(ctx, argv[1]);
    font.swap(c->state.font);
    const float width = canvas2d::measureText(c, text);
    font.swap(c->state.font);
    return JS_NewFloat64(ctx, width);
}
CTX_IMPL(measureText)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 1) return JS_UNDEFINED;
    std::string text = toStr(ctx, argv[0]);
    float w = canvas2d::measureText(c, text);
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "width", JS_NewFloat64(ctx, w));
    return obj;
}

static JSValue js_ctx_addColorStop(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv);

CTX_IMPL(createLinearGradient)
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 4) return JS_UNDEFINED;
    double x0, y0, x1, y1;
    JS_ToFloat64(ctx, &x0, argv[0]);
    JS_ToFloat64(ctx, &y0, argv[1]);
    JS_ToFloat64(ctx, &x1, argv[2]);
    JS_ToFloat64(ctx, &y1, argv[3]);
    c->state.gx0 = (float)x0; c->state.gy0 = (float)y0;
    c->state.gx1 = (float)x1; c->state.gy1 = (float)y1;
    c->state.gradientVertical = (y0 != y1);
    c->state.isRadial = false;
    c->state.gradientStops.clear();
    // gradient object carries the context so addColorStop can reach the state
    JSValue grad = JS_NewObject(ctx);
    JSValue addStop = JS_NewCFunction(ctx, js_ctx_addColorStop, "addColorStop", 2);
    JS_SetPropertyStr(ctx, grad, "addColorStop", addStop);
    JS_SetPropertyStr(ctx, grad, "__ctx", JS_DupValue(ctx, this_val));
    return grad;
}

// createRadialGradient (TerraxLighting): radii stored in canvas state.
static JSValue js_ctx_createRadialGradient(JSContext *ctx, JSValueConst this_val,
                                           int argc, JSValueConst *argv) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 6) return JS_UNDEFINED;
    double x0, y0, r0, x1, y1, r1;
    JS_ToFloat64(ctx, &x0, argv[0]);
    JS_ToFloat64(ctx, &y0, argv[1]);
    JS_ToFloat64(ctx, &r0, argv[2]);
    JS_ToFloat64(ctx, &x1, argv[3]);
    JS_ToFloat64(ctx, &y1, argv[4]);
    JS_ToFloat64(ctx, &r1, argv[5]);
    c->state.gx0 = (float)x0; c->state.gy0 = (float)y0;
    c->state.gx1 = (float)x1; c->state.gy1 = (float)y1;
    c->state.gradRadius0 = (float)r0;
    c->state.gradRadius1 = (float)r1;
    c->state.isRadial = true;
    c->state.gradientStops.clear();
    JSValue grad = JS_NewObject(ctx);
    JSValue addStop = JS_NewCFunction(ctx, js_ctx_addColorStop, "addColorStop", 2);
    JS_SetPropertyStr(ctx, grad, "addColorStop", addStop);
    JS_SetPropertyStr(ctx, grad, "__ctx", JS_DupValue(ctx, this_val));
    return grad;
}

static JSValue js_ctx_addColorStop(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    JSValue ctxVal = JS_GetPropertyStr(ctx, this_val, "__ctx");
    dom::Canvas *c = getCanvas(ctx, ctxVal);
    JS_FreeValue(ctx, ctxVal);
    if (!c) return JS_UNDEFINED;
    double pos = 0;
    JS_ToFloat64(ctx, &pos, argv[0]);
    std::string color = toStr(ctx, argv[1]);

    dom::GradientStop stop;
    stop.offset = (float)std::max(0.0, std::min(1.0, pos));
    canvas2d::parseColor(color, stop.color.r, stop.color.g,
                         stop.color.b, stop.color.a);
    c->state.gradientStops.push_back(stop);
    std::stable_sort(c->state.gradientStops.begin(), c->state.gradientStops.end(),
        [](const dom::GradientStop &a, const dom::GradientStop &b) {
            return a.offset < b.offset;
        });

    if (!c->state.gradientStops.empty()) {
        const auto &first = c->state.gradientStops.front().color;
        const auto &last = c->state.gradientStops.back().color;
        c->state.gradR0 = first.r; c->state.gradG0 = first.g;
        c->state.gradB0 = first.b; c->state.gradA0 = first.a;
        c->state.gradR1 = last.r; c->state.gradG1 = last.g;
        c->state.gradB1 = last.b; c->state.gradA1 = last.a;
        c->state.gradColor0 = color;
        c->state.gradColor1 = color;
    }
    return JS_UNDEFINED;
}

// Pixi CanvasRenderer uses CanvasPattern for TilingSprite (fog/overlays).
// scale/translate establish the pattern's user-space transform.
static JSValue js_ctx_scale(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_UNDEFINED;
    double sx, sy;
    JS_ToFloat64(ctx, &sx, argv[0]);
    JS_ToFloat64(ctx, &sy, argv[1]);
    canvas2d::scaleTransform(c, (float)sx, (float)sy);
    return JS_UNDEFINED;
}
static JSValue js_ctx_translate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c || argc < 2) return JS_UNDEFINED;
    double tx, ty;
    JS_ToFloat64(ctx, &tx, argv[0]);
    JS_ToFloat64(ctx, &ty, argv[1]);
    canvas2d::translateTransform(c, (float)tx, (float)ty);
    return JS_UNDEFINED;
}
static JSValue js_ctx_createPattern(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    dom::Canvas *src = nullptr;
    if (!resolveSource(ctx, argv[0], src) || !src) return JS_NULL;

    JSValue pat = JS_NewObject(ctx);
    // CanvasPattern does not need a back-reference to its creating context.
    // fillStyle/save()/restore() retain the pattern while native style state
    // points at its source, and the pattern itself retains that source below.
    // Keeping __ctx here creates Context -> Pattern -> Context and defeats
    // QuickJS reference-count reclamation of both associated native canvases.
    JS_SetPropertyStr(ctx, pat, "__patternSource", JS_DupValue(ctx, argv[0]));
    const std::string repetition = argc >= 2 ? toStr(ctx, argv[1]) : "repeat";
    JS_SetPropertyStr(ctx, pat, "__patternRepeat",
                      JS_NewString(ctx, repetition.c_str()));
    return pat;
}

// dump a canvas as raw RGBA (debug helper)
static JSValue js_ctx_debugDump(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    canvas2d::syncToCpu(c);
    std::string name = argc >= 1 ? toStr(ctx, argv[0]) : "dump";
    std::string path = "dbg_" + name + ".raw";
    FILE *f = fopen(path.c_str(), "wb");
    if (f) {
        fwrite(c->pixels.data(), 4, (size_t)c->width * c->height, f);
        fclose(f);
        printf("[debugDump] %s (%dx%d)\n", path.c_str(), c->width, c->height);
    }
    return JS_UNDEFINED;
}

// ---- context property getters/setters ----------------------------------------

static JSValue js_ctx_get_fillStyle(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.fillStyle.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_fillStyle(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    if (JS_IsString(val)) {
        c->state.fillStyle = toStr(ctx, val);
        c->state.hasGradientFill = false;
        c->state.hasPatternFill = false;
        c->state.patternCanvas = nullptr;
        JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner", JS_UNDEFINED);
        canvas2d::parseColor(c->state.fillStyle, c->state.fillR,
                             c->state.fillG, c->state.fillB, c->state.fillA);
    } else if (JS_IsObject(val)) {
        JSValue sourceVal = JS_GetPropertyStr(ctx, val, "__patternSource");
        dom::Canvas *pattern = nullptr;
        if (!JS_IsUndefined(sourceVal) && !JS_IsNull(sourceVal) &&
            resolveSource(ctx, sourceVal, pattern) && pattern) {
            c->state.hasPatternFill = true;
            c->state.hasGradientFill = false;
            c->state.patternCanvas = pattern;
            // Retain the CanvasPattern object for as long as this context state
            // points at its source Canvas. CanvasPattern already retains
            // __patternSource, so this closes the native raw-pointer lifetime.
            JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner",
                              JS_DupValue(ctx, val));

            JSValue repeatVal = JS_GetPropertyStr(ctx, val, "__patternRepeat");
            const std::string repetition = toStr(ctx, repeatVal);
            JS_FreeValue(ctx, repeatVal);
            c->state.patternRepeatX =
                repetition == "repeat" || repetition == "repeat-x" || repetition.empty();
            c->state.patternRepeatY =
                repetition == "repeat" || repetition == "repeat-y" || repetition.empty();
        } else {
            c->state.hasGradientFill = true;
            c->state.hasPatternFill = false;
            c->state.patternCanvas = nullptr;
            JS_SetPropertyStr(ctx, this_val, "__fillPatternOwner", JS_UNDEFINED);
        }
        JS_FreeValue(ctx, sourceVal);
    }
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_strokeStyle(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.strokeStyle.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_strokeStyle(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    c->state.strokeStyle = toStr(ctx, val);
    canvas2d::parseColor(c->state.strokeStyle, c->state.strokeR,
                         c->state.strokeG, c->state.strokeB, c->state.strokeA);
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_globalAlpha(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewFloat64(ctx, c->state.globalAlpha) : JS_UNDEFINED;
}
static JSValue js_ctx_set_globalAlpha(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    double d;
    if (c && JS_ToFloat64(ctx, &d, val) == 0) c->state.globalAlpha = (float)d;
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_gco(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.globalCompositeOperation.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_gco(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    c->state.globalCompositeOperation = toStr(ctx, val);
    const std::string &op = c->state.globalCompositeOperation;
    if (op == "source-over")        c->state.gco = dom::Gco::SOURCE_OVER;
    else if (op == "lighter")       c->state.gco = dom::Gco::LIGHTER;
    else if (op == "multiply")      c->state.gco = dom::Gco::MULTIPLY;
    else if (op == "screen")        c->state.gco = dom::Gco::SCREEN;
    else if (op == "difference")    c->state.gco = dom::Gco::DIFFERENCE;
    else if (op == "darken" || op == "darker")
                                    c->state.gco = dom::Gco::DARKEN;
    else if (op == "copy")          c->state.gco = dom::Gco::COPY;
    else if (op == "source-atop")   c->state.gco = dom::Gco::SOURCE_ATOP;
    else if (op == "destination-in")
                                    c->state.gco = dom::Gco::DESTINATION_IN;
    else if (op == "__hrpg-subtract")
                                    c->state.gco = dom::Gco::SUBTRACT;
    else if (op == "saturation")    c->state.gco = dom::Gco::SATURATION;
    else                            c->state.gco = dom::Gco::OTHER;
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_font(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.font.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_font(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) c->state.font = toStr(ctx, val);
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_textAlign(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.textAlign.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_textAlign(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) c->state.textAlign = toStr(ctx, val);
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_textBaseline(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.textBaseline.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_textBaseline(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) c->state.textBaseline = toStr(ctx, val);
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_lineWidth(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewFloat64(ctx, c->state.lineWidth) : JS_UNDEFINED;
}
static JSValue js_ctx_set_lineWidth(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    double v;
    if (c && JS_ToFloat64(ctx, &v, val) == 0 && std::isfinite(v) && v > 0)
        c->state.lineWidth = (float)v;
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_lineJoin(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.lineJoin.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_lineJoin(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    const std::string v = c ? toStr(ctx, val) : std::string();
    if (c && (v == "miter" || v == "round" || v == "bevel")) c->state.lineJoin = v;
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_imageSmoothingEnabled(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return JS_NewBool(ctx, !c || c->state.imageSmoothingEnabled);
}
static JSValue js_ctx_set_imageSmoothingEnabled(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    // Stored only: images are always drawn the same way.
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (c) c->state.imageSmoothingEnabled = JS_ToBool(ctx, val) > 0;
    return JS_UNDEFINED;
}

// Plain stored properties (save/restore keep them).
#define CTX_STRING_PROP(name, field, ...) \
static JSValue js_ctx_get_##name(JSContext *ctx, JSValueConst this_val) { \
    dom::Canvas *c = getCanvas(ctx, this_val); \
    return c ? JS_NewString(ctx, c->state.field.c_str()) : JS_UNDEFINED; \
} \
static JSValue js_ctx_set_##name(JSContext *ctx, JSValueConst this_val, JSValueConst val) { \
    dom::Canvas *c = getCanvas(ctx, this_val); \
    if (!c) return JS_UNDEFINED; \
    const std::string v = toStr(ctx, val); \
    static const char *allowed[] = {__VA_ARGS__}; \
    bool ok = sizeof(allowed) / sizeof(allowed[0]) == 1 && !allowed[0][0]; \
    for (const char *a : allowed) ok = ok || v == a; \
    if (ok) c->state.field = v; \
    return JS_UNDEFINED; \
}
#define CTX_NUMBER_PROP(name, field, positive) \
static JSValue js_ctx_get_##name(JSContext *ctx, JSValueConst this_val) { \
    dom::Canvas *c = getCanvas(ctx, this_val); \
    return c ? JS_NewFloat64(ctx, c->state.field) : JS_UNDEFINED; \
} \
static JSValue js_ctx_set_##name(JSContext *ctx, JSValueConst this_val, JSValueConst val) { \
    dom::Canvas *c = getCanvas(ctx, this_val); \
    double v; \
    /* positive: 0 any value, 1 above zero, 2 zero or above */ \
    if (c && JS_ToFloat64(ctx, &v, val) == 0 && std::isfinite(v) && \
        ((positive) == 0 || ((positive) == 1 ? v > 0 : v >= 0))) \
        c->state.field = (float)v; \
    return JS_UNDEFINED; \
}
CTX_STRING_PROP(lineCap, lineCap, "butt", "round", "square")
// shadowColor and filter: a value the browser would reject is ignored.
static JSValue js_ctx_get_shadowColor(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.shadowColor.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_shadowColor(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    const std::string v = toStr(ctx, val);
    dom::RGBA col;
    if (canvas2d::parseColorStrict(v, col)) {
        c->state.shadowColor = v;
        c->state.shadowRGBA = col;
    }
    return JS_UNDEFINED;
}
static JSValue js_ctx_get_filter(JSContext *ctx, JSValueConst this_val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    return c ? JS_NewString(ctx, c->state.filter.c_str()) : JS_UNDEFINED;
}
static JSValue js_ctx_set_filter(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    dom::Canvas *c = getCanvas(ctx, this_val);
    if (!c) return JS_UNDEFINED;
    const std::string v = toStr(ctx, val);
    if (canvas2d::validFilter(v)) c->state.filter = v;
    return JS_UNDEFINED;
}
CTX_STRING_PROP(imageSmoothingQuality, imageSmoothingQuality, "low", "medium", "high")
CTX_STRING_PROP(direction, direction, "ltr", "rtl", "inherit")
CTX_NUMBER_PROP(miterLimit, miterLimit, 1)
CTX_NUMBER_PROP(lineDashOffset, lineDashOffset, 0)
CTX_NUMBER_PROP(shadowBlur, shadowBlur, 2)
CTX_NUMBER_PROP(shadowOffsetX, shadowOffsetX, 0)
CTX_NUMBER_PROP(shadowOffsetY, shadowOffsetY, 0)

// ---- document / element --------------------------------------------------------

static JSValue js_noop(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    return JS_UNDEFINED;
}

// Event listener registry: document.addEventListener('keydown'|'keyup'|'keypress'|'blur', fn)
// pushes fn onto __keyListeners so dispatchKeyEvent can invoke it.
static JSValue js_doc_addEventListener(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    std::string type = toStr(ctx, argv[0]);
    // Mouse listeners too: TouchInput (MV and MZ) registers mousedown,
    // mousemove and mouseup on document, and dispatchPointerEvent feeds them
    // the Vita's touch screen and the control profile's pointer.
    if (type != "keydown" && type != "keyup" && type != "keypress" &&
        type != "blur" && type != "mousedown" && type != "mousemove" &&
        type != "mouseup")
        return JS_UNDEFINED;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue arr = JS_GetPropertyStr(ctx, global, "__keyListeners");
    if (JS_IsUndefined(arr)) {
        JS_FreeValue(ctx, arr);
        arr = JS_NewArray(ctx);
        // JS_SetPropertyStr transfers its ref; give the global a dup so our
        // local ref stays valid for the SetPropertyUint32 below.
        JS_SetPropertyStr(ctx, global, "__keyListeners", JS_DupValue(ctx, arr));
    }
    JSValue fn = JS_DupValue(ctx, argv[1]);
    JS_SetPropertyStr(ctx, fn, "__evtType", JS_NewString(ctx, type.c_str()));
    JSValue lenVal = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lenVal);
    JS_FreeValue(ctx, lenVal);
    JS_SetPropertyUint32(ctx, arr, len, fn);
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, global);
    return JS_UNDEFINED;
}

std::string currentSceneName(JSContext *ctx) {
    if (!ctx) return {};
    auto clearException = [ctx]() {
        if (JS_HasException(ctx)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        }
    };

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue manager = JS_GetPropertyStr(ctx, global, "SceneManager");
    if (JS_IsException(manager)) {
        clearException();
        manager = JS_UNDEFINED;
    }
    if (JS_IsUndefined(manager) || JS_IsNull(manager)) {
        JS_FreeValue(ctx, manager);
        JSValue win = JS_GetPropertyStr(ctx, global, "window");
        if (!JS_IsException(win) && JS_IsObject(win))
            manager = JS_GetPropertyStr(ctx, win, "SceneManager");
        else
            manager = JS_UNDEFINED;
        if (JS_IsException(win)) clearException();
        JS_FreeValue(ctx, win);
    }
    JS_FreeValue(ctx, global);
    if (!JS_IsObject(manager)) {
        if (JS_IsException(manager)) clearException();
        JS_FreeValue(ctx, manager);
        return {};
    }

    JSValue scene = JS_GetPropertyStr(ctx, manager, "_scene");
    JS_FreeValue(ctx, manager);
    if (!JS_IsObject(scene)) {
        if (JS_IsException(scene)) clearException();
        JS_FreeValue(ctx, scene);
        return {};
    }
    JSValue ctor = JS_GetPropertyStr(ctx, scene, "constructor");
    JS_FreeValue(ctx, scene);
    if (!JS_IsObject(ctor) && !JS_IsFunction(ctx, ctor)) {
        if (JS_IsException(ctor)) clearException();
        JS_FreeValue(ctx, ctor);
        return {};
    }
    JSValue nameV = JS_GetPropertyStr(ctx, ctor, "name");
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(nameV)) {
        clearException();
        JS_FreeValue(ctx, nameV);
        return {};
    }
    const char *name = JS_ToCString(ctx, nameV);
    std::string out = name ? name : "";
    if (name) JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, nameV);
    clearException();
    return out;
}


static void harnessClearException(JSContext *ctx) {
    if (ctx && JS_HasException(ctx)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
}

static JSValue harnessGlobalObject(JSContext *ctx, const char *name) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue v = JS_GetPropertyStr(ctx, global, name);
    JS_FreeValue(ctx, global);
    if (JS_IsException(v)) {
        harnessClearException(ctx);
        return JS_UNDEFINED;
    }
    return v;
}

static JSValue harnessSceneObject(JSContext *ctx) {
    JSValue manager = harnessGlobalObject(ctx, "SceneManager");
    if (!JS_IsObject(manager)) {
        JS_FreeValue(ctx, manager);
        return JS_UNDEFINED;
    }
    JSValue scene = JS_GetPropertyStr(ctx, manager, "_scene");
    JS_FreeValue(ctx, manager);
    if (JS_IsException(scene)) {
        harnessClearException(ctx);
        return JS_UNDEFINED;
    }
    return scene;
}

static bool harnessCallBool0(JSContext *ctx, JSValueConst obj,
                             const char *method, bool fallback = false) {
    if (!JS_IsObject(obj)) return fallback;
    JSValue fn = JS_GetPropertyStr(ctx, obj, method);
    if (!JS_IsFunction(ctx, fn)) {
        if (JS_IsException(fn)) harnessClearException(ctx);
        JS_FreeValue(ctx, fn);
        return fallback;
    }
    JSValue ret = JS_Call(ctx, fn, obj, 0, nullptr);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(ret)) {
        harnessClearException(ctx);
        JS_FreeValue(ctx, ret);
        return fallback;
    }
    const bool out = JS_ToBool(ctx, ret) == 1;
    JS_FreeValue(ctx, ret);
    return out;
}

static int harnessCallInt0(JSContext *ctx, JSValueConst obj,
                           const char *method, int fallback = 0) {
    if (!JS_IsObject(obj)) return fallback;
    JSValue fn = JS_GetPropertyStr(ctx, obj, method);
    if (!JS_IsFunction(ctx, fn)) {
        if (JS_IsException(fn)) harnessClearException(ctx);
        JS_FreeValue(ctx, fn);
        return fallback;
    }
    JSValue ret = JS_Call(ctx, fn, obj, 0, nullptr);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(ret)) {
        harnessClearException(ctx);
        JS_FreeValue(ctx, ret);
        return fallback;
    }
    int32_t out = fallback;
    if (JS_ToInt32(ctx, &out, ret) != 0) {
        harnessClearException(ctx);
        out = fallback;
    }
    JS_FreeValue(ctx, ret);
    return out;
}

static int harnessIntProperty(JSContext *ctx, JSValueConst obj,
                              const char *name, int fallback = 0) {
    if (!JS_IsObject(obj)) return fallback;
    JSValue v = JS_GetPropertyStr(ctx, obj, name);
    int32_t out = fallback;
    if (!JS_IsException(v) && JS_ToInt32(ctx, &out, v) != 0)
        out = fallback;
    if (JS_IsException(v)) harnessClearException(ctx);
    JS_FreeValue(ctx, v);
    return out;
}

static std::string harnessStringProperty(JSContext *ctx, JSValueConst obj,
                                         const char *name) {
    if (!JS_IsObject(obj)) return {};
    JSValue v = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(v)) {
        harnessClearException(ctx);
        JS_FreeValue(ctx, v);
        return {};
    }
    std::string out;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) out = toStr(ctx, v);
    JS_FreeValue(ctx, v);
    return out;
}

static void harnessReadInterpreter(JSContext *ctx, JSValueConst interp,
                                   int &eventId, int &index, int &code,
                                   int &waitCount, std::string &waitMode) {
    if (!JS_IsObject(interp)) return;
    eventId = harnessIntProperty(ctx, interp, "_eventId", 0);
    index = harnessIntProperty(ctx, interp, "_index", -1);
    waitCount = harnessIntProperty(ctx, interp, "_waitCount", 0);
    waitMode = harnessStringProperty(ctx, interp, "_waitMode");

    JSValue list = JS_GetPropertyStr(ctx, interp, "_list");
    if (JS_IsArray(ctx, list) && index >= 0) {
        JSValue cmd = JS_GetPropertyUint32(ctx, list, (uint32_t)index);
        if (JS_IsObject(cmd))
            code = harnessIntProperty(ctx, cmd, "code", 0);
        JS_FreeValue(ctx, cmd);
    } else if (JS_IsException(list)) {
        harnessClearException(ctx);
    }
    JS_FreeValue(ctx, list);
}

static void harnessReadMapEvent(JSContext *ctx, JSValueConst gameMap, int eventId,
                                int &pageIndex, int &index, int &code,
                                int &waitCount, std::string &waitMode) {
    if (!JS_IsObject(gameMap)) return;
    JSValue eventFn = JS_GetPropertyStr(ctx, gameMap, "event");
    if (!JS_IsFunction(ctx, eventFn)) {
        if (JS_IsException(eventFn)) harnessClearException(ctx);
        JS_FreeValue(ctx, eventFn);
        return;
    }
    JSValue arg = JS_NewInt32(ctx, eventId);
    JSValue ev = JS_Call(ctx, eventFn, gameMap, 1, &arg);
    JS_FreeValue(ctx, arg);
    JS_FreeValue(ctx, eventFn);
    if (JS_IsException(ev)) {
        harnessClearException(ctx);
        JS_FreeValue(ctx, ev);
        return;
    }
    if (JS_IsObject(ev)) {
        pageIndex = harnessIntProperty(ctx, ev, "_pageIndex", -1);
        JSValue interp = JS_GetPropertyStr(ctx, ev, "_interpreter");
        int ignoredEventId = 0;
        harnessReadInterpreter(ctx, interp, ignoredEventId, index, code,
                               waitCount, waitMode);
        if (JS_IsException(interp)) harnessClearException(ctx);
        JS_FreeValue(ctx, interp);
    }
    JS_FreeValue(ctx, ev);
}

static JSValue harnessFindChoiceWindow(JSContext *ctx, JSValueConst scene);

HarnessState harnessState(JSContext *ctx) {
    HarnessState st;
    if (!ctx) return st;
    st.scene = currentSceneName(ctx);

    // Scene_Title can exist for one host frame before SceneManager.start()
    // has run. The autoroute must not click New Game in that gap: otherwise
    // commandNewGame()->fadeOutAll() runs before playTitleMusic(), then the
    // title stream starts afterward and leaks under the opening.
    JSValue globalTitle = JS_GetGlobalObject(ctx);
    JSValue smTitle = JS_GetPropertyStr(ctx, globalTitle, "SceneManager");
    if (JS_IsObject(smTitle)) {
        JSValue startedV = JS_GetPropertyStr(ctx, smTitle, "_sceneStarted");
        if (!JS_IsException(startedV))
            st.titleSceneStarted = JS_ToBool(ctx, startedV) == 1;
        else
            harnessClearException(ctx);
        JS_FreeValue(ctx, startedV);
    }
    JS_FreeValue(ctx, smTitle);
    JS_FreeValue(ctx, globalTitle);

    if (st.scene == "Scene_Title") {
        JSValue titleScene = harnessSceneObject(ctx);
        if (JS_IsObject(titleScene)) {
            JSValue commandWin =
                JS_GetPropertyStr(ctx, titleScene, "_commandWindow");
            if (JS_IsObject(commandWin))
                st.titleCommandOpenness =
                    harnessIntProperty(ctx, commandWin, "_openness", -1);
            else if (JS_IsException(commandWin))
                harnessClearException(ctx);
            JS_FreeValue(ctx, commandWin);
        }
        JS_FreeValue(ctx, titleScene);
    }

    JSValue gameMap = harnessGlobalObject(ctx, "$gameMap");
    if (JS_IsObject(gameMap)) {
        st.mapId = harnessCallInt0(ctx, gameMap, "mapId", 0);
        st.eventRunning = harnessCallBool0(ctx, gameMap, "isEventRunning", false);

        JSValue interp = JS_GetPropertyStr(ctx, gameMap, "_interpreter");
        harnessReadInterpreter(ctx, interp, st.mapEventId,
                               st.mapInterpreterIndex, st.mapInterpreterCode,
                               st.mapWaitCount, st.mapWaitMode);
        if (JS_IsException(interp)) harnessClearException(ctx);
        JS_FreeValue(ctx, interp);

        if (st.mapId == 10) {
            harnessReadMapEvent(ctx, gameMap, 1,
                                st.event1PageIndex, st.event1InterpreterIndex,
                                st.event1InterpreterCode, st.event1WaitCount,
                                st.event1WaitMode);
            harnessReadMapEvent(ctx, gameMap, 3,
                                st.event3PageIndex, st.event3InterpreterIndex,
                                st.event3InterpreterCode, st.event3WaitCount,
                                st.event3WaitMode);
        }
    }
    JS_FreeValue(ctx, gameMap);

    JSValue player = harnessGlobalObject(ctx, "$gamePlayer");
    if (JS_IsObject(player)) {
        st.playerCanMove = harnessCallBool0(ctx, player, "canMove", false);
        st.playerX = harnessIntProperty(ctx, player, "_x", -1);
        st.playerY = harnessIntProperty(ctx, player, "_y", -1);
        st.playerDirection = harnessIntProperty(ctx, player, "_direction", 0);
    }
    JS_FreeValue(ctx, player);

    JSValue graphics = harnessGlobalObject(ctx, "Graphics");
    if (JS_IsObject(graphics)) {
        JSValue loadingV = JS_GetPropertyStr(ctx, graphics, "_videoLoading");
        if (!JS_IsException(loadingV))
            st.videoLoading = JS_ToBool(ctx, loadingV) == 1;
        else
            harnessClearException(ctx);
        JS_FreeValue(ctx, loadingV);
        st.videoVisible = harnessCallBool0(ctx, graphics, "_isVideoVisible", false);
    }
    JS_FreeValue(ctx, graphics);

    JSValue switches = harnessGlobalObject(ctx, "$gameSwitches");
    if (JS_IsObject(switches)) {
        JSValue fn = JS_GetPropertyStr(ctx, switches, "value");
        if (JS_IsFunction(ctx, fn)) {
            const int ids[4] = {296, 214, 295, 246};
            bool *outs[4] = {
                &st.selectorReady, &st.selectorAccepted,
                &st.introReady, &st.mercenarySelected
            };
            for (int i = 0; i < 4; ++i) {
                JSValue arg = JS_NewInt32(ctx, ids[i]);
                JSValue ret = JS_Call(ctx, fn, switches, 1, &arg);
                JS_FreeValue(ctx, arg);
                if (!JS_IsException(ret))
                    *outs[i] = JS_ToBool(ctx, ret) == 1;
                else
                    harnessClearException(ctx);
                JS_FreeValue(ctx, ret);
            }
        } else {
            if (JS_IsException(fn)) harnessClearException(ctx);
        }
        JS_FreeValue(ctx, fn);
    }
    JS_FreeValue(ctx, switches);

    JSValue message = harnessGlobalObject(ctx, "$gameMessage");
    if (JS_IsObject(message)) {
        st.messageBusy = harnessCallBool0(ctx, message, "isBusy", false);
        st.choiceActive = harnessCallBool0(ctx, message, "isChoice", false);
        JSValue choices = JS_GetPropertyStr(ctx, message, "_choices");
        if (JS_IsArray(ctx, choices)) {
            JSValue lenV = JS_GetPropertyStr(ctx, choices, "length");
            uint32_t n = 0;
            JS_ToUint32(ctx, &n, lenV);
            JS_FreeValue(ctx, lenV);
            st.choiceCount = (int)n;
            if (n > 0) {
                JSValue first = JS_GetPropertyUint32(ctx, choices, 0);
                st.firstChoice = toStr(ctx, first);
                JS_FreeValue(ctx, first);
            }
        }
        JS_FreeValue(ctx, choices);
    }
    JS_FreeValue(ctx, message);

    // Choice text is intentionally hidden by RPG Maker until the opening
    // animation reaches openness=255. The semantic autoroute used to press OK
    // immediately when $gameMessage.isChoice() became true, so operators saw a
    // blank choice rectangle and the window was dismissed before its contents
    // sprite was ever allowed to become visible.
    JSValue scene = harnessSceneObject(ctx);
    if (JS_IsObject(scene)) {
        JSValue choiceWin = harnessFindChoiceWindow(ctx, scene);
        if (JS_IsObject(choiceWin)) {
            st.choiceOpenness =
                harnessIntProperty(ctx, choiceWin, "_openness", -1);
            JSValue contentsSprite =
                JS_GetPropertyStr(ctx, choiceWin, "_windowContentsSprite");
            if (JS_IsObject(contentsSprite)) {
                JSValue visible =
                    JS_GetPropertyStr(ctx, contentsSprite, "visible");
                if (!JS_IsException(visible))
                    st.choiceContentsVisible = JS_ToBool(ctx, visible) == 1;
                else
                    harnessClearException(ctx);
                JS_FreeValue(ctx, visible);
            } else if (JS_IsException(contentsSprite)) {
                harnessClearException(ctx);
            }
            JS_FreeValue(ctx, contentsSprite);
        }
        JS_FreeValue(ctx, choiceWin);
    }
    JS_FreeValue(ctx, scene);

    harnessClearException(ctx);
    return st;
}

static JSValue harnessFindChoiceWindow(JSContext *ctx, JSValueConst scene) {
    JSValue direct = JS_GetPropertyStr(ctx, scene, "_choiceWindow");
    if (JS_IsObject(direct)) return direct;
    if (JS_IsException(direct)) harnessClearException(ctx);
    JS_FreeValue(ctx, direct);

    JSValue msgWindow = JS_GetPropertyStr(ctx, scene, "_messageWindow");
    if (!JS_IsObject(msgWindow)) {
        if (JS_IsException(msgWindow)) harnessClearException(ctx);
        JS_FreeValue(ctx, msgWindow);
        return JS_UNDEFINED;
    }
    JSValue choice = JS_GetPropertyStr(ctx, msgWindow, "_choiceWindow");
    JS_FreeValue(ctx, msgWindow);
    if (JS_IsException(choice)) {
        harnessClearException(ctx);
        return JS_UNDEFINED;
    }
    return choice;
}

static bool harnessSelectAndOk(JSContext *ctx, JSValueConst window, int index) {
    if (!JS_IsObject(window)) return false;
    JSValue select = JS_GetPropertyStr(ctx, window, "select");
    JSValue ok = JS_GetPropertyStr(ctx, window, "processOk");
    if (!JS_IsFunction(ctx, select) || !JS_IsFunction(ctx, ok)) {
        if (JS_IsException(select) || JS_IsException(ok))
            harnessClearException(ctx);
        JS_FreeValue(ctx, select);
        JS_FreeValue(ctx, ok);
        return false;
    }
    JSValue arg = JS_NewInt32(ctx, index);
    JSValue r1 = JS_Call(ctx, select, window, 1, &arg);
    JS_FreeValue(ctx, arg);
    bool success = !JS_IsException(r1);
    if (!success) harnessClearException(ctx);
    JS_FreeValue(ctx, r1);
    if (success) {
        JSValue r2 = JS_Call(ctx, ok, window, 0, nullptr);
        success = !JS_IsException(r2);
        if (!success) harnessClearException(ctx);
        JS_FreeValue(ctx, r2);
    }
    JS_FreeValue(ctx, select);
    JS_FreeValue(ctx, ok);
    return success;
}

bool harnessTitleNewGame(JSContext *ctx) {
    // Do not invoke commandNewGame until Scene_Title.start() has completed and
    // its command window has actually opened. This guarantees title BGM exists
    // before commandNewGame()->fadeOutAll(), matching a real player's timing.
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue sm = JS_GetPropertyStr(ctx, global, "SceneManager");
    JSValue startedV = JS_IsObject(sm)
        ? JS_GetPropertyStr(ctx, sm, "_sceneStarted")
        : JS_UNDEFINED;
    const bool started = JS_ToBool(ctx, startedV) == 1;
    JS_FreeValue(ctx, startedV);
    JS_FreeValue(ctx, sm);
    JS_FreeValue(ctx, global);
    if (!started) return false;

    JSValue scene = harnessSceneObject(ctx);
    if (!JS_IsObject(scene)) {
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue win = JS_GetPropertyStr(ctx, scene, "_commandWindow");
    const int openness = JS_IsObject(win)
        ? harnessIntProperty(ctx, win, "_openness", -1)
        : -1;
    if (openness >= 0 && openness < 255) {
        JS_FreeValue(ctx, win);
        JS_FreeValue(ctx, scene);
        return false;
    }
    const bool ok = harnessSelectAndOk(ctx, win, 0);
    JS_FreeValue(ctx, win);
    JS_FreeValue(ctx, scene);
    return ok;
}

bool harnessChoose(JSContext *ctx, int index) {
    JSValue scene = harnessSceneObject(ctx);
    if (!JS_IsObject(scene)) {
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue win = harnessFindChoiceWindow(ctx, scene);
    if (!JS_IsObject(win)) {
        JS_FreeValue(ctx, win);
        JS_FreeValue(ctx, scene);
        return false;
    }

    const int openness = harnessIntProperty(ctx, win, "_openness", -1);
    if (openness >= 0 && openness < 255) {
        JS_FreeValue(ctx, win);
        JS_FreeValue(ctx, scene);
        return false; // choice window has not finished opening; text is hidden
    }

    // Window.updateTransform() sets the contents sprite visible after the
    // opening animation reaches 255. On Vita the scene update and render can
    // be separated by a very long host frame, so openness==255 alone is not a
    // sufficient proof that the player-visible choice labels exist yet.
    JSValue contentsSprite =
        JS_GetPropertyStr(ctx, win, "_windowContentsSprite");
    bool contentsVisible = false;
    if (JS_IsObject(contentsSprite)) {
        JSValue visibleV =
            JS_GetPropertyStr(ctx, contentsSprite, "visible");
        if (!JS_IsException(visibleV))
            contentsVisible = JS_ToBool(ctx, visibleV) == 1;
        else
            harnessClearException(ctx);
        JS_FreeValue(ctx, visibleV);
    } else if (JS_IsException(contentsSprite)) {
        harnessClearException(ctx);
    }
    JS_FreeValue(ctx, contentsSprite);
    if (!contentsVisible) {
        JS_FreeValue(ctx, win);
        JS_FreeValue(ctx, scene);
        return false; // wait through at least one render/updateTransform pass
    }

    int maxItems = harnessCallInt0(ctx, win, "maxItems", 0);
    if (maxItems <= 0) {
        JS_FreeValue(ctx, win);
        JS_FreeValue(ctx, scene);
        return false; // choice data exists but Window_ChoiceList has not started yet
    }
    if (maxItems > 0) {
        if (index < 0) index = 0;
        if (index >= maxItems) index = maxItems - 1;

        // HIME_DisabledChoiceConditions can mark commands unavailable. Keep the
        // deterministic "first path" policy, but never force processOk() on a
        // disabled entry; scan forward then wrap for the first enabled command.
        JSValue enabledFn = JS_GetPropertyStr(ctx, win, "isCommandEnabled");
        if (JS_IsFunction(ctx, enabledFn)) {
            int picked = -1;
            for (int pass = 0; pass < 2 && picked < 0; ++pass) {
                const int begin = pass == 0 ? index : 0;
                const int end = pass == 0 ? maxItems : index;
                for (int i = begin; i < end; ++i) {
                    JSValue arg = JS_NewInt32(ctx, i);
                    JSValue ret = JS_Call(ctx, enabledFn, win, 1, &arg);
                    JS_FreeValue(ctx, arg);
                    if (JS_IsException(ret)) {
                        harnessClearException(ctx);
                        JS_FreeValue(ctx, ret);
                        continue;
                    }
                    const bool enabled = JS_ToBool(ctx, ret) == 1;
                    JS_FreeValue(ctx, ret);
                    if (enabled) { picked = i; break; }
                }
            }
            if (picked >= 0) index = picked;
        } else if (JS_IsException(enabledFn)) {
            harnessClearException(ctx);
        }
        JS_FreeValue(ctx, enabledFn);
    }
    const bool ok = harnessSelectAndOk(ctx, win, index);
    JS_FreeValue(ctx, win);
    JS_FreeValue(ctx, scene);
    return ok;
}

bool harnessAdvanceMessage(JSContext *ctx) {
    JSValue scene = harnessSceneObject(ctx);
    if (!JS_IsObject(scene)) {
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue msg = JS_GetPropertyStr(ctx, scene, "_messageWindow");
    if (!JS_IsObject(msg)) {
        if (JS_IsException(msg)) harnessClearException(ctx);
        JS_FreeValue(ctx, msg);
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue fn = JS_GetPropertyStr(ctx, msg, "terminateMessage");
    bool ok = false;
    if (JS_IsFunction(ctx, fn)) {
        JSValue ret = JS_Call(ctx, fn, msg, 0, nullptr);
        ok = !JS_IsException(ret);
        if (!ok) harnessClearException(ctx);
        JS_FreeValue(ctx, ret);
    } else if (JS_IsException(fn)) {
        harnessClearException(ctx);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, msg);
    JS_FreeValue(ctx, scene);
    return ok;
}

bool harnessConfirmName(JSContext *ctx, const std::string &name) {
    JSValue scene = harnessSceneObject(ctx);
    if (!JS_IsObject(scene)) {
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue actor = JS_GetPropertyStr(ctx, scene, "_actor");
    if (!JS_IsObject(actor)) {
        if (JS_IsException(actor)) harnessClearException(ctx);
        JS_FreeValue(ctx, actor);
        JS_FreeValue(ctx, scene);
        return false;
    }
    JSValue setName = JS_GetPropertyStr(ctx, actor, "setName");
    bool ok = false;
    if (JS_IsFunction(ctx, setName)) {
        JSValue arg = JS_NewString(ctx, name.c_str());
        JSValue ret = JS_Call(ctx, setName, actor, 1, &arg);
        JS_FreeValue(ctx, arg);
        ok = !JS_IsException(ret);
        if (!ok) harnessClearException(ctx);
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, setName);
    JS_FreeValue(ctx, actor);

    if (ok) {
        JSValue pop = JS_GetPropertyStr(ctx, scene, "popScene");
        if (JS_IsFunction(ctx, pop)) {
            JSValue ret = JS_Call(ctx, pop, scene, 0, nullptr);
            ok = !JS_IsException(ret);
            if (!ok) harnessClearException(ctx);
            JS_FreeValue(ctx, ret);
        } else {
            ok = false;
            if (JS_IsException(pop)) harnessClearException(ctx);
        }
        JS_FreeValue(ctx, pop);
    }
    JS_FreeValue(ctx, scene);
    return ok;
}

bool harnessSaveSlot(JSContext *ctx, int slot, bool popCurrentScene) {
    JSValue system = harnessGlobalObject(ctx, "$gameSystem");
    if (JS_IsObject(system)) {
        JSValue before = JS_GetPropertyStr(ctx, system, "onBeforeSave");
        if (JS_IsFunction(ctx, before)) {
            JSValue ret = JS_Call(ctx, before, system, 0, nullptr);
            if (JS_IsException(ret)) harnessClearException(ctx);
            JS_FreeValue(ctx, ret);
        } else if (JS_IsException(before)) {
            harnessClearException(ctx);
        }
        JS_FreeValue(ctx, before);
    }
    JS_FreeValue(ctx, system);

    JSValue dm = harnessGlobalObject(ctx, "DataManager");
    bool ok = false;
    if (JS_IsObject(dm)) {
        JSValue save = JS_GetPropertyStr(ctx, dm, "saveGame");
        if (JS_IsFunction(ctx, save)) {
            JSValue arg = JS_NewInt32(ctx, slot);
            JSValue ret = JS_Call(ctx, save, dm, 1, &arg);
            JS_FreeValue(ctx, arg);
            if (!JS_IsException(ret)) {
                ok = JS_ToBool(ctx, ret) == 1;
            } else {
                harnessClearException(ctx);
            }
            JS_FreeValue(ctx, ret);
        } else if (JS_IsException(save)) {
            harnessClearException(ctx);
        }
        JS_FreeValue(ctx, save);
    }
    JS_FreeValue(ctx, dm);

    if (ok && popCurrentScene) {
        JSValue scene = harnessSceneObject(ctx);
        if (JS_IsObject(scene)) {
            JSValue pop = JS_GetPropertyStr(ctx, scene, "popScene");
            if (JS_IsFunction(ctx, pop)) {
                JSValue ret = JS_Call(ctx, pop, scene, 0, nullptr);
                if (JS_IsException(ret)) {
                    harnessClearException(ctx);
                    ok = false;
                }
                JS_FreeValue(ctx, ret);
            }
            JS_FreeValue(ctx, pop);
        }
        JS_FreeValue(ctx, scene);
    }
    return ok;
}


static int harnessClearInterpreterWait(JSContext *ctx, JSValueConst interp) {
    if (!JS_IsObject(interp)) return 0;
    const int wait = harnessIntProperty(ctx, interp, "_waitCount", 0);
    if (wait <= 0) return 0;
    JS_SetPropertyStr(ctx, interp, "_waitCount", JS_NewInt32(ctx, 0));
    return 1;
}

int harnessClearNumericWaits(JSContext *ctx) {
    if (!ctx) return 0;
    int cleared = 0;
    JSValue gameMap = harnessGlobalObject(ctx, "$gameMap");
    if (!JS_IsObject(gameMap)) {
        JS_FreeValue(ctx, gameMap);
        return 0;
    }

    JSValue mainInterp = JS_GetPropertyStr(ctx, gameMap, "_interpreter");
    cleared += harnessClearInterpreterWait(ctx, mainInterp);
    if (JS_IsException(mainInterp)) harnessClearException(ctx);
    JS_FreeValue(ctx, mainInterp);

    JSValue events = JS_GetPropertyStr(ctx, gameMap, "_events");
    if (JS_IsArray(ctx, events)) {
        JSValue lenV = JS_GetPropertyStr(ctx, events, "length");
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, lenV);
        JS_FreeValue(ctx, lenV);
        for (uint32_t i = 0; i < n; ++i) {
            JSValue ev = JS_GetPropertyUint32(ctx, events, i);
            if (JS_IsObject(ev)) {
                JSValue interp = JS_GetPropertyStr(ctx, ev, "_interpreter");
                cleared += harnessClearInterpreterWait(ctx, interp);
                if (JS_IsException(interp)) harnessClearException(ctx);
                JS_FreeValue(ctx, interp);
            }
            JS_FreeValue(ctx, ev);
        }
    } else if (JS_IsException(events)) {
        harnessClearException(ctx);
    }
    JS_FreeValue(ctx, events);
    JS_FreeValue(ctx, gameMap);
    return cleared;
}

void dispatchKeyEvent(JSContext *ctx, bool isDown, int keyCode) {
    // Controller/navigation keys are not text input. Real browsers dispatch
    // keydown/keyup for arrows, Enter, Escape, etc. without synthesizing a
    // printable keypress. Generating keypress here made DK_Name_Input treat
    // D-pad Up (keyCode 38) as the printable '&' character.
    const char *type = isDown ? "keydown" : "keyup";
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue arr = JS_GetPropertyStr(ctx, global, "__keyListeners");
    if (JS_IsArray(ctx, arr)) {
        JSValue lenVal = JS_GetPropertyStr(ctx, arr, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, lenVal);
        JS_FreeValue(ctx, lenVal);
        for (uint32_t i = 0; i < len; i++) {
            JSValue fn = JS_GetPropertyUint32(ctx, arr, i);
            JSValue evtType = JS_GetPropertyStr(ctx, fn, "__evtType");
            std::string t = toStr(ctx, evtType);
            JS_FreeValue(ctx, evtType);
            if (t == type && JS_IsFunction(ctx, fn)) {
                JSValue ev = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, ev, "keyCode", JS_NewInt32(ctx, keyCode));
                JS_SetPropertyStr(ctx, ev, "charCode", JS_NewInt32(ctx, 0));
                JS_SetPropertyStr(ctx, ev, "ctrlKey", JS_FALSE);
                JS_SetPropertyStr(ctx, ev, "altKey", JS_FALSE);
                JS_SetPropertyStr(ctx, ev, "preventDefault",
                    JS_NewCFunction(ctx, js_noop, "preventDefault", 0));
                JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &ev);
                if (JS_IsException(ret)) {
                    JSValue exc = JS_GetException(ctx);
                    const char *msg = JS_ToCString(ctx, exc);
                    printf("[input] error in %s handler: %s\n", type,
                           msg ? msg : "?");
                    if (msg) JS_FreeCString(ctx, msg);
                    JS_FreeValue(ctx, exc);
                }
                JS_FreeValue(ctx, ret);
                JS_FreeValue(ctx, ev);
            }
            JS_FreeValue(ctx, fn);
        }
    }
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, global);
}

// Builds a browser mouse event at a point of the game picture (u, v in 0..1)
// and calls the document listeners of that type. pageX/pageY are chosen so
// the game's own Graphics.pageToCanvasX/Y gives back the canvas pixel.
static const char kPointerEventJs[] =
    // PIXI's interaction manager tests `event instanceof MouseEvent`, so the
    // events are MouseEvent objects (a minimal one when the page has none).
    "(function(){var g=globalThis;"
    "if(typeof g.MouseEvent!=='function'){g.MouseEvent=function MouseEvent(type,init){"
    "this.type=type;if(init)for(var k in init)this[k]=init[k];};}"
    "g.__hrpgPointerEvent=function(type,u,v,button,buttons){"
    "var G=typeof Graphics!=='undefined'?Graphics:null;"
    "var w=(G&&(G._width||G.width))||816,h=(G&&(G._height||G.height))||624;"
    "var cx=Math.min(w-1,Math.max(0,u*w)),cy=Math.min(h-1,Math.max(0,v*h));"
    "var c=G&&G._canvas;"
    "if(c&&typeof c.offsetLeft!=='number'){try{c.offsetLeft=0;c.offsetTop=0;}catch(e){}}"
    "var s=(G&&G._realScale)||1,ox=(c&&c.offsetLeft)||0,oy=(c&&c.offsetTop)||0;"
    "var px=cx*s+ox,py=cy*s+oy,nop=function(){};"
    "var ev=Object.create(g.MouseEvent.prototype),f0={type:type,pageX:px,pageY:py,clientX:px,clientY:py,screenX:px,screenY:py,"
    "x:px,y:py,offsetX:cx,offsetY:cy,button:button,buttons:buttons,which:button+1,"
    "target:c||null,currentTarget:document,ctrlKey:false,shiftKey:false,altKey:false,"
    "metaKey:false,defaultPrevented:false,preventDefault:nop,stopPropagation:nop,"
    "stopImmediatePropagation:nop};for(var k in f0)ev[k]=f0[k];"
    "var L=g.__keyListeners;if(!L)return;"
    "for(var i=0;i<L.length;i++){var f=L[i];if(f&&f.__evtType===type){"
    "try{f.call(document,ev);}catch(e){console.log('[input] error in '+type+' handler: '+e);}}}"
    "};})();";

void dispatchPointerEvent(JSContext *ctx, const char *type, float u, float v,
                          int button, int buttons) {
    if (!ctx) return;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, global, "__hrpgPointerEvent");
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        JSValue r = JS_Eval(ctx, kPointerEventJs, sizeof(kPointerEventJs) - 1,
                            "<pointer-event>", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(r)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, r);
        fn = JS_GetPropertyStr(ctx, global, "__hrpgPointerEvent");
    }
    if (JS_IsFunction(ctx, fn)) {
        JSValue args[5] = {
            JS_NewString(ctx, type), JS_NewFloat64(ctx, u), JS_NewFloat64(ctx, v),
            JS_NewInt32(ctx, button), JS_NewInt32(ctx, buttons)};
        JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 5, args);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            printf("[input] pointer %s failed: %s\n", type, msg ? msg : "?");
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
        for (JSValue &a : args) JS_FreeValue(ctx, a);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, global);
}

void clearGameInput(JSContext *ctx) {
    if (!ctx) return;
    static const char kCode[] =
        "(function(){try{"
        "if(typeof Input!=='undefined'&&Input&&typeof Input.clear==='function')Input.clear();"
        "if(typeof TouchInput!=='undefined'&&TouchInput&&typeof TouchInput.clear==='function')TouchInput.clear();"
        "}catch(_){}})();";
    JSValue ret = JS_Eval(ctx, kCode, sizeof(kCode) - 1, "<clear-input>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    JS_FreeValue(ctx, ret);
}

static OskCallback g_oskCallback;

void setOskCallback(OskCallback cb) {
    g_oskCallback = std::move(cb);
}

void dispatchCharEvent(JSContext *ctx, uint32_t codePoint) {
    if (!ctx || codePoint < 0x20) return;
    std::string keyUtf8;
    if (codePoint < 0x80) {
        keyUtf8.push_back(static_cast<char>(codePoint));
    } else if (codePoint < 0x800) {
        keyUtf8.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        keyUtf8.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint < 0x10000) {
        keyUtf8.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        keyUtf8.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        keyUtf8.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        keyUtf8.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        keyUtf8.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        keyUtf8.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        keyUtf8.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue arr = JS_GetPropertyStr(ctx, global, "__keyListeners");
    if (JS_IsArray(ctx, arr)) {
        JSValue lenVal = JS_GetPropertyStr(ctx, arr, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, lenVal);
        JS_FreeValue(ctx, lenVal);
        for (uint32_t i = 0; i < len; ++i) {
            JSValue fn = JS_GetPropertyUint32(ctx, arr, i);
            JSValue evtType = JS_GetPropertyStr(ctx, fn, "__evtType");
            std::string t = toStr(ctx, evtType);
            JS_FreeValue(ctx, evtType);
            if (t == "keypress" && JS_IsFunction(ctx, fn)) {
                JSValue ev = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, ev, "keyCode", JS_NewInt32(ctx, (int32_t)codePoint));
                JS_SetPropertyStr(ctx, ev, "charCode", JS_NewInt32(ctx, (int32_t)codePoint));
                JS_SetPropertyStr(ctx, ev, "which", JS_NewInt32(ctx, (int32_t)codePoint));
                JS_SetPropertyStr(ctx, ev, "key", JS_NewString(ctx, keyUtf8.c_str()));
                JS_SetPropertyStr(ctx, ev, "ctrlKey", JS_FALSE);
                JS_SetPropertyStr(ctx, ev, "altKey", JS_FALSE);
                JS_SetPropertyStr(ctx, ev, "preventDefault",
                    JS_NewCFunction(ctx, js_noop, "preventDefault", 0));
                JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &ev);
                if (JS_IsException(ret)) {
                    JSValue exc = JS_GetException(ctx);
                    JS_FreeValue(ctx, exc);
                }
                JS_FreeValue(ctx, ret);
                JS_FreeValue(ctx, ev);
            }
            JS_FreeValue(ctx, fn);
        }
    }
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, global);
}

bool callCheat(JSContext *ctx, const char *cmd, int row, std::string &reply) {
    if (!ctx || !cmd) return false;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue cheats = JS_GetPropertyStr(ctx, global, "HardRPGCheats");
    bool ok = false;
    if (JS_IsObject(cheats)) {
        JSValue req = JS_GetPropertyStr(ctx, cheats, "request");
        if (JS_IsFunction(ctx, req)) {
            JSValue argv[2] = { JS_NewString(ctx, cmd), JS_NewInt32(ctx, row) };
            JSValue ret = JS_Call(ctx, req, cheats, 2, argv);
            JS_FreeValue(ctx, argv[0]);
            JS_FreeValue(ctx, argv[1]);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                const char *msg = JS_ToCString(ctx, exc);
                vlogf("[cheats] JS exception in request(%s,%d): %s\n", cmd, row, msg ? msg : "?");
                if (msg) JS_FreeCString(ctx, msg);
                JS_FreeValue(ctx, exc);
            } else if (JS_IsString(ret)) {
                const char *s = JS_ToCString(ctx, ret);
                if (s) {
                    reply = s;
                    JS_FreeCString(ctx, s);
                    ok = true;
                }
            }
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, req);
    }
    JS_FreeValue(ctx, cheats);
    JS_FreeValue(ctx, global);
    return ok;
}

bool triggerOskFromHost(JSContext *ctx) {
    if (!ctx) return false;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, global, "__hrpgTriggerOsk");
    bool handled = false;
    if (JS_IsFunction(ctx, fn)) {
        JSValue ret = JS_Call(ctx, fn, global, 0, nullptr);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            handled = (JS_ToBool(ctx, ret) == 1);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, global);
    return handled;
}

void resetClockAfterPause(JSContext *ctx) {
    if (!ctx) return;
    static const char kReset[] =
        "(function(){try{if(typeof SceneManager!=='undefined'){"
        "var now=(typeof SceneManager.getTimeInMs==='function')?SceneManager.getTimeInMs():"
        "(typeof SceneManager._getTimeInMsWithoutMobileSafari==='function')?SceneManager._getTimeInMsWithoutMobileSafari():"
        "(typeof performance!=='undefined'&&typeof performance.now==='function'?performance.now():Date.now());"
        "if(typeof SceneManager._currentTime==='number')SceneManager._currentTime=now;"
        "if(typeof SceneManager._accumulator==='number')SceneManager._accumulator=0;}"
        "if(typeof Graphics!=='undefined'&&Graphics.app&&Graphics.app.ticker){"
        "Graphics.app.ticker.lastTime=performance.now();}"
        "}catch(_){}})();";
    JSValue v = JS_Eval(ctx, kReset, sizeof(kReset) - 1, "<pause-clock-reset>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    JS_FreeValue(ctx, v);
}

bool callRescueQuickExit(JSContext *ctx) {
    if (!ctx) return false;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue rescue = JS_GetPropertyStr(ctx, global, "HardRPGRescue");
    bool ok = false;
    if (JS_IsObject(rescue)) {
        JSValue fn = JS_GetPropertyStr(ctx, rescue, "quickExit");
        if (JS_IsFunction(ctx, fn)) {
            JSValue ret = JS_Call(ctx, fn, rescue, 0, nullptr);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else {
                ok = (JS_ToBool(ctx, ret) == 1);
            }
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, fn);
    }
    JS_FreeValue(ctx, rescue);
    JS_FreeValue(ctx, global);
    return ok;
}

void callRescueReport(JSContext *ctx, const std::string &errorMsg) {
    if (!ctx) return;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue rescue = JS_GetPropertyStr(ctx, global, "HardRPGRescue");
    bool called = false;
    if (JS_IsObject(rescue)) {
        JSValue fn = JS_GetPropertyStr(ctx, rescue, "report");
        if (JS_IsFunction(ctx, fn)) {
            JSValue arg = JS_NewString(ctx, errorMsg.c_str());
            JSValue ret = JS_Call(ctx, fn, rescue, 1, &arg);
            JS_FreeValue(ctx, arg);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
            called = true;
        }
        JS_FreeValue(ctx, fn);
    }
    JS_FreeValue(ctx, rescue);
    JS_FreeValue(ctx, global);
#ifdef VITA
    if (!called)
        vita_rescue::flushSync("", "", "", false, errorMsg);
#else
    (void)called;
#endif
}

static JSValue js_audio_canPlayType(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    // WebAudio handles Ogg/Vorbis game audio. Native HTML video is backed by
    // SceAvPlayer, whose reliable homebrew path is H.264/AAC in MP4. Do not
    // claim WebM support: RPG Maker MV then selects the prepared .mp4 sibling.
    std::string type = argc >= 1 ? toStr(ctx, argv[0]) : "";
    if (type.find("ogg") != std::string::npos) return JS_NewString(ctx, "probably");
#ifdef VITA
    if (type.find("video/mp4") != std::string::npos ||
        type.find("video/h264") != std::string::npos ||
        type.find("video/avc") != std::string::npos)
        return JS_NewString(ctx, "probably");
#endif
    return JS_NewString(ctx, "");
}

static std::string js_media_tag(JSContext *ctx, JSValueConst elem) {
    JSValue tagV = JS_GetPropertyStr(ctx, elem, "__tagName");
    const std::string tag = toStr(ctx, tagV);
    JS_FreeValue(ctx, tagV);
    return tag;
}

static JSValue resolvedUndefinedPromise(JSContext *ctx) {
    JSValue resolvers[2] = { JS_UNDEFINED, JS_UNDEFINED };
    JSValue promise = JS_NewPromiseCapability(ctx, resolvers);
    if (JS_IsException(promise)) return JS_UNDEFINED;
    JSValue undef = JS_UNDEFINED;
    JSValue r = JS_Call(ctx, resolvers[0], JS_UNDEFINED, 1, &undef);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, resolvers[0]);
    JS_FreeValue(ctx, resolvers[1]);
    return promise;
}

static JSValue js_media_play(JSContext *ctx, JSValueConst this_val,
                             int, JSValueConst *) {
    const std::string tag = js_media_tag(ctx, this_val);
#ifdef VITA
    if (tag == "video") {
        JSValue srcV = JS_GetPropertyStr(ctx, this_val, "src");
        const std::string src = toStr(ctx, srcV);
        JS_FreeValue(ctx, srcV);
        if (src.empty()) {
            JS_SetPropertyStr(ctx, this_val, "paused", JS_TRUE);
            return resolvedUndefinedPromise(ctx);
        }
        const bool ok = vita_video::play();
        JS_SetPropertyStr(ctx, this_val, "paused", ok ? JS_FALSE : JS_TRUE);
        if (ok) {
            JS_SetPropertyStr(ctx, this_val, "ended", JS_FALSE);
            vlogf("[media] native video play\n");
        } else {
            vlogf("[media] native video play FAILED\n");
        }
        return resolvedUndefinedPromise(ctx);
    }
#endif
    JS_SetPropertyStr(ctx, this_val, "paused", JS_FALSE);
    return resolvedUndefinedPromise(ctx);
}

static JSValue js_media_pause(JSContext *ctx, JSValueConst this_val,
                              int, JSValueConst *) {
    const std::string tag = js_media_tag(ctx, this_val);
#ifdef VITA
    if (tag == "video") {
        const bool ok = vita_video::pause();
        if (ok) JS_SetPropertyStr(ctx, this_val, "paused", JS_TRUE);
        return JS_UNDEFINED;
    }
#endif
    JS_SetPropertyStr(ctx, this_val, "paused", JS_TRUE);
    return JS_UNDEFINED;
}

static JSValue js_media_load(JSContext *ctx, JSValueConst this_val,
                             int, JSValueConst *) {
    const std::string tag = js_media_tag(ctx, this_val);
    if (tag != "video") return JS_UNDEFINED;

    JSValue srcV = JS_GetPropertyStr(ctx, this_val, "src");
    const std::string src = toStr(ctx, srcV);
    JS_FreeValue(ctx, srcV);
    JSValue loopV = JS_GetPropertyStr(ctx, this_val, "loop");
    const bool loop = JS_ToBool(ctx, loopV) == 1;
    JS_FreeValue(ctx, loopV);

#ifdef VITA
    if (!JS_IsUndefined(g_activeVideoElement)) {
        JS_FreeValue(ctx, g_activeVideoElement);
        g_activeVideoElement = JS_UNDEFINED;
    }
    g_activeVideoLoadedEvent = false;
    g_activeVideoTerminalEvent = false;
    JS_SetPropertyStr(ctx, this_val, "readyState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, this_val, "networkState", JS_NewInt32(ctx, 2));
    JS_SetPropertyStr(ctx, this_val, "paused", JS_TRUE);
    JS_SetPropertyStr(ctx, this_val, "ended", JS_FALSE);

    // Map010 arrives at the movie with very little newlib headroom. Large
    // GPU-authoritative canvases often still have duplicate CPU RGBA vectors;
    // compress those once at the transition so AVPlayer and the post-video map
    // both have breathing room. Pixel state remains losslessly restorable.
    const uint64_t movieTrim =
        vita_canvas_backend::trimCpuBackingForMovie();
    vlogf("[media] movie canvas trim released=%.1fMB\n",
          movieTrim / (1024.0 * 1024.0));

    // Movie AAC is drained by the existing BGM mixer. Ensure that output
    // thread exists even for games that play a movie before creating WebAudio.
    const bool movieAudioReady = vita_audio::init();
    vlogf("[media] movie audio output ready=%d\n", movieAudioReady ? 1 : 0);

    // SceAvPlayer only plays MP4/H.264; for .webm (e.g. OMORI cutscenes), check
    // for a sibling .mp4 with the same basename first before falling back to onerror.
    std::string loadSrc = src;
    if (loadSrc.size() >= 5) {
        std::string tail = loadSrc.substr(loadSrc.size() - 5);
        for (char &ch : tail) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        if (tail == ".webm") {
            std::string mp4Cand = loadSrc.substr(0, loadSrc.size() - 5) + ".mp4";
            if (host::fileExists(mp4Cand)) {
                vlogf("[media] webm sibling mp4 found: %s -> %s\n", loadSrc.c_str(), mp4Cand.c_str());
                loadSrc = mp4Cand;
            }
        }
    }

    if (vita_video::load(loadSrc, loop)) {
        g_activeVideoElement = JS_DupValue(ctx, this_val);
        vlogf("[media] native video load queued src=%s loop=%d\n",
              loadSrc.c_str(), loop ? 1 : 0);
        return JS_UNDEFINED;
    }

    // Native open failure still follows browser ordering: Graphics._playVideo
    // sets _videoLoading=true after load() returns, so report onerror later.
    vlogf("[media] native video load failed; queue onerror src=%s\n", src.c_str());
#endif

    g_deferredMediaLoads.push_back(JS_DupValue(ctx, this_val));
    return JS_UNDEFINED;
}

static JSValue js_doc_createElement(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    std::string tag = toStr(ctx, argv[0]);
    if (tag == "canvas") {
        dom::Canvas *c = new dom::Canvas();
        c->width = 1;
        c->height = 1;
        c->pixels.assign(4, dom::RGBA{0, 0, 0, 0});
        // Do not retain every temporary canvas in Document. Pixi creates many
        // short-lived offscreen canvases; their JS wrappers are collectible and
        // the Canvas finalizer deletes the native object. Keeping those raw
        // pointers in allCanvases leaves dangling entries that the presentation
        // loop later dereferences. Only body.appendChild() registers visible
        // DOM canvases below.
        JSValue obj = JS_NewObjectClass(ctx, g_canvasClassId);
        JS_SetOpaque(obj, c);
        JSValue style = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, style, "zIndex", JS_NewInt32(ctx, 0));
        JS_SetPropertyStr(ctx, style, "position", JS_NewString(ctx, "absolute"));
        JS_SetPropertyStr(ctx, obj, "style", style);
        // pixi's InteractionManager attaches pointer/mouse listeners
        JS_SetPropertyStr(ctx, obj, "addEventListener",
            JS_NewCFunction(ctx, js_noop, "addEventListener", 3));
        JS_SetPropertyStr(ctx, obj, "removeEventListener",
            JS_NewCFunction(ctx, js_noop, "removeEventListener", 3));
        JS_SetPropertyStr(ctx, obj, "getBoundingClientRect",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                JSValue rect = JS_NewObject(c2);
                JS_SetPropertyStr(c2, rect, "left", JS_NewInt32(c2, 0));
                JS_SetPropertyStr(c2, rect, "top", JS_NewInt32(c2, 0));
                JS_SetPropertyStr(c2, rect, "width", JS_NewInt32(c2, 816));
                JS_SetPropertyStr(c2, rect, "height", JS_NewInt32(c2, 624));
                return rect;
            }, "getBoundingClientRect", 0));
        return obj;
    }
    // generic elements (p, div, style, script...) all get a style object
    JSValue obj = JS_NewObject(ctx);
    std::string upperTag = tag;
    for (char &ch : upperTag) if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    JS_SetPropertyStr(ctx, obj, "tagName", JS_NewString(ctx, upperTag.c_str()));
    JS_SetPropertyStr(ctx, obj, "__tagName", JS_NewString(ctx, tag.c_str()));
    JS_SetPropertyStr(ctx, obj, "style", JS_NewObject(ctx));
    if (tag == "style") {
        JSValue sheet = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, sheet, "insertRule",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
                if (argc < 1) return JS_NewInt32(c2, 0);
                std::string rule = toStr(c2, argv[0]);
                std::string lo = rule;
                for (char &ch : lo)
                    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
                if (lo.find("@font-face") != std::string::npos) {
                    auto trimQ = [](std::string s) {
                        size_t a = 0, b = s.size();
                        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' || s[a] == '\'' || s[a] == '"')) a++;
                        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n' || s[b - 1] == '\'' || s[b - 1] == '"')) b--;
                        return s.substr(a, b - a);
                    };
                    std::string fam, url;
                    size_t fp = lo.find("font-family");
                    if (fp != std::string::npos) {
                        size_t col = rule.find(':', fp);
                        if (col != std::string::npos) {
                            size_t end = rule.find_first_of(";}", col + 1);
                            fam = trimQ(end == std::string::npos ? rule.substr(col + 1) : rule.substr(col + 1, end - col - 1));
                        }
                    }
                    size_t up = lo.find("url(");
                    if (up != std::string::npos) {
                        size_t close = rule.find(')', up + 4);
                        if (close != std::string::npos)
                            url = trimQ(rule.substr(up + 4, close - (up + 4)));
                    }
                    if (!fam.empty() && !url.empty()) {
                        while (url.size() >= 3 && url.compare(0, 3, "../") == 0) url.erase(0, 3);
                        while (!url.empty() && url[0] == '/') url.erase(0, 1);
                        std::string full = host::resolvePath(url);
                        if (!host::fileExists(full) && url.find('/') == std::string::npos) {
                            std::string alt = host::resolvePath("fonts/" + url);
                            if (host::fileExists(alt)) full = alt;
                        }
                        if (host::fileExists(full)) {
                            canvas2d::loadFont(fam, full);
                            vlogf("[font] insertRule loaded family=%s path=%s\n",
                                  fam.c_str(), full.c_str());
                        } else {
                            vlogf("[font] insertRule missing family=%s url=%s\n",
                                  fam.c_str(), url.c_str());
                        }
                    }
                }
                return JS_NewInt32(c2, 0);
            }, "insertRule", 2));
        JS_SetPropertyStr(ctx, sheet, "cssRules", JS_NewArray(ctx));
        JS_SetPropertyStr(ctx, obj, "sheet", sheet);
    }
    // common element API: setAttribute, addEventListener, classList
    JS_SetPropertyStr(ctx, obj, "setAttribute",
        JS_NewCFunction(ctx, js_noop, "setAttribute", 2));
    if (tag == "input" || tag == "textarea") {
        JS_SetPropertyStr(ctx, obj, "value", JS_NewString(ctx, ""));
        JS_SetPropertyStr(ctx, obj, "type", JS_NewString(ctx, "text"));
        JS_SetPropertyStr(ctx, obj, "maxLength", JS_NewInt32(ctx, 128));
        JS_SetPropertyStr(ctx, obj, "__listeners", JS_NewArray(ctx));
        JS_SetPropertyStr(ctx, obj, "addEventListener",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst thisVal, int a2, JSValueConst *av) -> JSValue {
                if (a2 < 2 || !JS_IsFunction(c2, av[1])) return JS_UNDEFINED;
                JSValue arr = JS_GetPropertyStr(c2, thisVal, "__listeners");
                if (JS_IsArray(c2, arr)) {
                    JSValue entry = JS_NewObject(c2);
                    JS_SetPropertyStr(c2, entry, "type", JS_DupValue(c2, av[0]));
                    JS_SetPropertyStr(c2, entry, "fn", JS_DupValue(c2, av[1]));
                    JSValue lenV = JS_GetPropertyStr(c2, arr, "length");
                    uint32_t n = 0;
                    JS_ToUint32(c2, &n, lenV);
                    JS_FreeValue(c2, lenV);
                    JS_SetPropertyUint32(c2, arr, n, entry);
                }
                JS_FreeValue(c2, arr);
                return JS_UNDEFINED;
            }, "addEventListener", 3));
        JS_SetPropertyStr(ctx, obj, "removeEventListener",
            JS_NewCFunction(ctx, js_noop, "removeEventListener", 3));
        JS_SetPropertyStr(ctx, obj, "blur", JS_NewCFunction(ctx, js_noop, "blur", 0));
        JS_SetPropertyStr(ctx, obj, "select", JS_NewCFunction(ctx, js_noop, "select", 0));
        JS_SetPropertyStr(ctx, obj, "focus",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst thisVal, int, JSValueConst *) -> JSValue {
                if (!g_oskCallback) return JS_UNDEFINED;
                JSValue valV = JS_GetPropertyStr(c2, thisVal, "value");
                JSValue maxV = JS_GetPropertyStr(c2, thisVal, "maxLength");
                JSValue typeV = JS_GetPropertyStr(c2, thisVal, "type");
                std::string cur = toStr(c2, valV);
                std::string tp = toStr(c2, typeV);
                int32_t ml = 128;
                JS_ToInt32(c2, &ml, maxV);
                JS_FreeValue(c2, valV);
                JS_FreeValue(c2, maxV);
                JS_FreeValue(c2, typeV);
                if (ml <= 0 || ml > 128) ml = 128;
                std::string out;
                if (g_oskCallback("Input", cur, ml, tp == "number", out)) {
                    JS_SetPropertyStr(c2, thisVal, "value", JS_NewString(c2, out.c_str()));
                    auto fire = [&](const char *evtName) {
                        JSValue ev = JS_NewObject(c2);
                        JS_SetPropertyStr(c2, ev, "target", JS_DupValue(c2, thisVal));
                        JSValue arr = JS_GetPropertyStr(c2, thisVal, "__listeners");
                        if (JS_IsArray(c2, arr)) {
                            JSValue lenV = JS_GetPropertyStr(c2, arr, "length");
                            uint32_t n = 0;
                            JS_ToUint32(c2, &n, lenV);
                            JS_FreeValue(c2, lenV);
                            for (uint32_t i = 0; i < n; ++i) {
                                JSValue entry = JS_GetPropertyUint32(c2, arr, i);
                                JSValue et = JS_GetPropertyStr(c2, entry, "type");
                                JSValue fn = JS_GetPropertyStr(c2, entry, "fn");
                                if (toStr(c2, et) == evtName && JS_IsFunction(c2, fn)) {
                                    JSValue r = JS_Call(c2, fn, thisVal, 1, &ev);
                                    if (JS_IsException(r)) JS_FreeValue(c2, JS_GetException(c2));
                                    JS_FreeValue(c2, r);
                                }
                                JS_FreeValue(c2, fn);
                                JS_FreeValue(c2, et);
                                JS_FreeValue(c2, entry);
                            }
                        }
                        JS_FreeValue(c2, arr);
                        JS_FreeValue(c2, ev);
                    };
                    fire("input");
                    fire("change");
                }
                return JS_UNDEFINED;
            }, "focus", 0));
    } else {
        JS_SetPropertyStr(ctx, obj, "addEventListener",
            JS_NewCFunction(ctx, js_noop, "addEventListener", 2));
        JS_SetPropertyStr(ctx, obj, "removeEventListener",
            JS_NewCFunction(ctx, js_noop, "removeEventListener", 2));
    }
    JS_SetPropertyStr(ctx, obj, "removeAttribute",
        JS_NewCFunction(ctx, js_noop, "removeAttribute", 1));
    // audio/video elements: WebAudio._detectCodecs reads canPlayType
    JS_SetPropertyStr(ctx, obj, "canPlayType",
        JS_NewCFunction(ctx, js_audio_canPlayType, "canPlayType", 1));
    JSValue classList = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, classList, "add", JS_NewCFunction(ctx, js_noop, "add", 1));
    JS_SetPropertyStr(ctx, classList, "remove", JS_NewCFunction(ctx, js_noop, "remove", 1));
    JS_SetPropertyStr(ctx, obj, "classList", classList);
    JS_SetPropertyStr(ctx, obj, "appendChild",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int a2, JSValueConst *av) {
            return a2 >= 1 ? JS_DupValue(c2, av[0]) : JS_UNDEFINED;
        }, "appendChild", 1));
    // media element stubs (video/audio)
    JS_SetPropertyStr(ctx, obj, "play", JS_NewCFunction(ctx, js_media_play, "play", 0));
    JS_SetPropertyStr(ctx, obj, "pause", JS_NewCFunction(ctx, js_media_pause, "pause", 0));
    JS_SetPropertyStr(ctx, obj, "load", JS_NewCFunction(ctx, js_media_load, "load", 0));
    // HTMLMediaElement.volume defaults to 1. Stock MV sets it from the master
    // volume, but plugins such as YSP_VideoPlayer never touch it; a 0 default
    // played their movies silent.
    JS_SetPropertyStr(ctx, obj, "volume", JS_NewFloat64(ctx, 1.0));
    JS_SetPropertyStr(ctx, obj, "paused", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "muted", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "currentTime", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "playbackRate", JS_NewFloat64(ctx, 1));
    JS_SetPropertyStr(ctx, obj, "duration", JS_NewFloat64(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "ended", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "loop", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "readyState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "networkState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "crossOrigin", JS_NULL);
    return obj;
}

static JSValue js_doc_getElementsByTagName(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    std::string tag = toStr(ctx, argv[0]);
    JSValue arr = JS_NewArray(ctx);
    if (tag == "script") {
        printf("[dom] getElementsByTagName('script') -> %zu entries\n", g_scriptSrcs.size());
        for (size_t i = 0; i < g_scriptSrcs.size(); i++) {
            JSValue s = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, s, "src", JS_NewString(ctx, g_scriptSrcs[i].c_str()));
            JS_SetPropertyStr(ctx, s, "type", JS_NewString(ctx, "text/javascript"));
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, s);
        }
        // push last script src also as the XHR target for canReadGameFiles;
        // the engine reads scripts[scripts.length - 1].src
    } else if (tag == "head") {
        JSValue item = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, item, "appendChild",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int a2, JSValueConst *av) {
                return a2 >= 1 ? JS_DupValue(c2, av[0]) : JS_UNDEFINED;
            }, "appendChild", 1));
        JS_SetPropertyUint32(ctx, arr, 0, item);
        // HTMLCollection-style item()
        JS_SetPropertyStr(ctx, arr, "item",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst this_val, int a2, JSValueConst *av) {
                uint32_t i = 0;
                JS_ToUint32(c2, &i, av[0]);
                return JS_GetPropertyUint32(c2, this_val, i);  // returns a dup
            }, "item", 1));
    }
    return arr;
}

static JSValue js_doc_bodyAppendChild(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc >= 1 && JS_IsObject(argv[0])) {
        // canvas elements appended to <body> become the visible output
        // (GameCanvas, UpperCanvas). Bitmap-internal canvases are not DOM
        // children and must not be presented to the screen.
        dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(argv[0], g_canvasClassId);
        if (c) {
            dom::Window *win = (dom::Window *)JS_GetContextOpaque(ctx);
            if (!c->attachedToDOM && win)
                win->doc.allCanvases.push_back(c);
            c->attachedToDOM = true;
            // Wire CSS opacity and mixBlendMode accessors only on DOM-attached screen canvases
            // (typically GameCanvas and UpperCanvas) to avoid allocating closures on offscreen bitmaps.
            JSValue stObj = JS_GetPropertyStr(ctx, argv[0], "style");
            if (JS_IsObject(stObj)) {
                JSValue prevOp = JS_GetPropertyStr(ctx, stObj, "opacity");
                if (!JS_IsUndefined(prevOp) && !JS_IsNull(prevOp)) {
                    double v = 1.0;
                    if (JS_IsString(prevOp)) {
                        std::string s = toStr(ctx, prevOp);
                        if (!s.empty()) {
                            char *end = nullptr;
                            double p = strtod(s.c_str(), &end);
                            if (end && end != s.c_str()) v = p;
                        }
                    } else {
                        JS_ToFloat64(ctx, &v, prevOp);
                    }
                    c->alpha = (float)(v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v));
                }
                JS_FreeValue(ctx, prevOp);
                JSValue prevMb = JS_GetPropertyStr(ctx, stObj, "mixBlendMode");
                if (JS_IsString(prevMb)) {
                    std::string s = toStr(ctx, prevMb);
                    c->cssMixBlendMode = s.empty() ? "normal" : s;
                    c->cssScreenBlend = (s == "screen");
                }
                JS_FreeValue(ctx, prevMb);
                JS_DefinePropertyValueStr(ctx, stObj, "__ownerCanvas", JS_DupValue(ctx, argv[0]),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
                JSAtom opAtom = JS_NewAtom(ctx, "opacity");
                JSValue opGet = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst this_val, int, JSValueConst *) -> JSValue {
                    JSValue ow = JS_GetPropertyStr(c2, this_val, "__ownerCanvas");
                    dom::Canvas *cv = (dom::Canvas *)JS_GetOpaque(ow, g_canvasClassId);
                    JS_FreeValue(c2, ow);
                    return JS_NewFloat64(c2, cv ? (double)cv->alpha : 1.0);
                }, "get opacity", 0);
                JSValue opSet = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst this_val, int argc, JSValueConst *argv) -> JSValue {
                    if (argc >= 1) {
                        JSValue ow = JS_GetPropertyStr(c2, this_val, "__ownerCanvas");
                        dom::Canvas *cv = (dom::Canvas *)JS_GetOpaque(ow, g_canvasClassId);
                        JS_FreeValue(c2, ow);
                        if (cv) {
                            double v = 1.0;
                            if (JS_IsString(argv[0])) {
                                std::string s = toStr(c2, argv[0]);
                                if (!s.empty()) {
                                    char *end = nullptr;
                                    double p = strtod(s.c_str(), &end);
                                    if (end && end != s.c_str()) v = p;
                                }
                            } else if (!JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0])) {
                                JS_ToFloat64(c2, &v, argv[0]);
                            }
                            if (v < 0.0) v = 0.0;
                            if (v > 1.0) v = 1.0;
                            cv->alpha = (float)v;
                        }
                    }
                    return JS_UNDEFINED;
                }, "set opacity", 1);
                JS_DefinePropertyGetSet(ctx, stObj, opAtom, opGet, opSet,
                                        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
                JS_FreeAtom(ctx, opAtom);

                JSAtom mbAtom = JS_NewAtom(ctx, "mixBlendMode");
                JSValue mbGet = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst this_val, int, JSValueConst *) -> JSValue {
                    JSValue ow = JS_GetPropertyStr(c2, this_val, "__ownerCanvas");
                    dom::Canvas *cv = (dom::Canvas *)JS_GetOpaque(ow, g_canvasClassId);
                    JS_FreeValue(c2, ow);
                    return JS_NewString(c2, cv ? cv->cssMixBlendMode.c_str() : "normal");
                }, "get mixBlendMode", 0);
                JSValue mbSet = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst this_val, int argc, JSValueConst *argv) -> JSValue {
                    if (argc >= 1) {
                        JSValue ow = JS_GetPropertyStr(c2, this_val, "__ownerCanvas");
                        dom::Canvas *cv = (dom::Canvas *)JS_GetOpaque(ow, g_canvasClassId);
                        JS_FreeValue(c2, ow);
                        if (cv) {
                            std::string s = toStr(c2, argv[0]);
                            cv->cssMixBlendMode = s.empty() ? "normal" : s;
                            cv->cssScreenBlend = (s == "screen");
                        }
                    }
                    return JS_UNDEFINED;
                }, "set mixBlendMode", 1);
                JS_DefinePropertyGetSet(ctx, stObj, mbAtom, mbGet, mbSet,
                                        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
                JS_FreeAtom(ctx, mbAtom);
            }
            JS_FreeValue(ctx, stObj);
            JSValue idV = JS_GetPropertyStr(ctx, argv[0], "id");
            c->id = toStr(ctx, idV);
            JS_FreeValue(ctx, idV);
            printf("[dom] body.appendChild canvas id=%s %dx%d\n",
                   c->id.c_str(), c->width, c->height);
            fflush(stdout);
        }
        JSValue tagV = JS_GetPropertyStr(ctx, argv[0], "tagName");
        std::string tag = JS_IsString(tagV) ? toStr(ctx, tagV) : "";
        JS_FreeValue(ctx, tagV);
        if (tag.empty()) {
            JSValue tagV2 = JS_GetPropertyStr(ctx, argv[0], "__tagName");
            tag = JS_IsString(tagV2) ? toStr(ctx, tagV2) : "";
            JS_FreeValue(ctx, tagV2);
        }
        for (char &ch : tag) if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
        const bool isScriptElem = (tag == "SCRIPT" || tag.empty());

        JSValue src = isScriptElem ? JS_GetPropertyStr(ctx, argv[0], "src") : JS_UNDEFINED;
        std::string url = JS_IsString(src) ? toStr(ctx, src) : "";
        if (isScriptElem && !url.empty()) {
            g_scriptSrcs.push_back(url);
            vlogf("[plugin] eval %s\n", url.c_str());
            // script tags are blocking: evaluate synchronously
            JSValue prevScript = g_currentScript;
            g_currentScript = JS_DupValue(ctx, argv[0]);
            BootResult r = evalFile(ctx, url);
            JS_FreeValue(ctx, g_currentScript);
            g_currentScript = prevScript;
            if (!r.ok) {
                vlogf("[jsbridge] script error in %s: %s\n", url.c_str(), r.error.c_str());
            }
            printf("[plugin] done %s\n", url.c_str());
            fflush(stdout);
            JSValue onload = JS_GetPropertyStr(ctx, argv[0], "onload");
            if (JS_IsFunction(ctx, onload)) {
                JS_Call(ctx, onload, JS_UNDEFINED, 0, nullptr);
            }
            JS_FreeValue(ctx, onload);
        } else if (tag == "SCRIPT") {
            // Inline <script> element (textContent or innerHTML): used by
            // unmodified Steam TCOAAL (zlib.inflateSync) and OMORI (AES-256-CTR).
            {
                JSValue codeV = JS_GetPropertyStr(ctx, argv[0], "textContent");
                size_t codeLen = 0;
                const char *codePtr = JS_IsString(codeV) ? JS_ToCStringLen(ctx, &codeLen, codeV) : nullptr;
                if (!codePtr || codeLen == 0) {
                    if (codePtr) JS_FreeCString(ctx, codePtr);
                    JS_FreeValue(ctx, codeV);
                    codeV = JS_GetPropertyStr(ctx, argv[0], "innerHTML");
                    codeLen = 0;
                    codePtr = JS_IsString(codeV) ? JS_ToCStringLen(ctx, &codeLen, codeV) : nullptr;
                }
                if (codePtr && codeLen > 0) {
                    {
                        JSValue urlV = JS_GetPropertyStr(ctx, argv[0], "_url");
                        std::string fname = JS_IsString(urlV) ? toStr(ctx, urlV) : "<inline-script>";
                        JS_FreeValue(ctx, urlV);
                        vlogf("[plugin] eval inline %s (%u bytes)\n", fname.c_str(), (unsigned)codeLen);
                        std::string rewrittenBuf;
                        const char *evalPtr = codePtr;
                        size_t evalLen = codeLen;
                        if (fname.find("plugins/") != std::string::npos) {
                            JSValue global = JS_GetGlobalObject(ctx);
                            bool needRewrite = false;
                            JSValue pred = JS_GetPropertyStr(ctx, global, "__hrpgHasPluginRewrite");
                            if (JS_IsFunction(ctx, pred)) {
                                JSValue pArg = JS_NewString(ctx, fname.c_str());
                                JSValue pOut = JS_Call(ctx, pred, global, 1, &pArg);
                                if (JS_IsException(pOut)) {
                                    JSValue exc = JS_GetException(ctx);
                                    JS_FreeValue(ctx, exc);
                                } else {
                                    needRewrite = JS_ToBool(ctx, pOut) != 0;
                                }
                                JS_FreeValue(ctx, pOut);
                                JS_FreeValue(ctx, pArg);
                            }
                            JS_FreeValue(ctx, pred);
                            if (needRewrite) {
                                JSValue fn = JS_GetPropertyStr(ctx, global, "__hrpgRewritePluginSource");
                                if (JS_IsFunction(ctx, fn)) {
                                    JSValue rwArgs[2] = {JS_NewString(ctx, fname.c_str()),
                                                         JS_NewStringLen(ctx, codePtr, codeLen)};
                                    JSValue out = JS_Call(ctx, fn, global, 2, rwArgs);
                                    if (JS_IsException(out)) {
                                        JSValue exc = JS_GetException(ctx);
                                        JS_FreeValue(ctx, exc);
                                    } else if (JS_IsString(out)) {
                                        size_t rwLen = 0;
                                        const char *rwTxt = JS_ToCStringLen(ctx, &rwLen, out);
                                        if (rwTxt) {
                                            if (rwLen != codeLen || memcmp(rwTxt, codePtr, rwLen) != 0) {
                                                rewrittenBuf.assign(rwTxt, rwLen);
                                                evalPtr = rewrittenBuf.c_str();
                                                evalLen = rewrittenBuf.size();
                                                vlogf("[rewrite] inline %s rewritten (%u -> %u bytes)\n",
                                                      fname.c_str(), (unsigned)codeLen, (unsigned)evalLen);
                                            }
                                            JS_FreeCString(ctx, rwTxt);
                                        }
                                    }
                                    JS_FreeValue(ctx, out);
                                    JS_FreeValue(ctx, rwArgs[0]);
                                    JS_FreeValue(ctx, rwArgs[1]);
                                }
                                JS_FreeValue(ctx, fn);
                            }
                            JS_FreeValue(ctx, global);
                        }
                        JSValue prevScript = g_currentScript;
                        g_currentScript = JS_DupValue(ctx, argv[0]);
                        JSValue rv = JS_Eval(ctx, evalPtr, evalLen, fname.c_str(), JS_EVAL_TYPE_GLOBAL);
                        JS_FreeValue(ctx, g_currentScript);
                        g_currentScript = prevScript;
                        if (JS_IsException(rv)) {
                            JSValue exc = JS_GetException(ctx);
                            const char *msg = JS_ToCString(ctx, exc);
                            vlogf("[jsbridge] inline script error in %s: %s\n",
                                  fname.c_str(), msg ? msg : "unknown");
                            if (msg) JS_FreeCString(ctx, msg);
                            JS_FreeValue(ctx, exc);
                        } else {
                            JS_FreeValue(ctx, rv);
                        }
                        JSValue onload = JS_GetPropertyStr(ctx, argv[0], "onload");
                        if (JS_IsFunction(ctx, onload)) {
                            JS_Call(ctx, onload, JS_UNDEFINED, 0, nullptr);
                        }
                        JS_FreeValue(ctx, onload);
                    }
                }
                if (codePtr) JS_FreeCString(ctx, codePtr);
                JS_FreeValue(ctx, codeV);
            }
        }
        JS_FreeValue(ctx, src);
    }
    // appendChild returns the appended node (borrowed reference -> dup)
    return argc >= 1 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
}

static JSValue js_doc_createTextNode(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    return JS_NewObject(ctx);
}

static JSValue js_doc_currentScript(JSContext *ctx, JSValueConst,
                                    int, JSValueConst *) {
    if (JS_IsUndefined(g_currentScript) || JS_IsNull(g_currentScript))
        return JS_NULL;
    return JS_DupValue(ctx, g_currentScript);
}

// ---- window / globals ------------------------------------------------------------

static void queueDeferred(JSContext *ctx, JSValueConst fn) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue queue = JS_GetPropertyStr(ctx, global, "__rafQueue");
    JSValue lenV = JS_GetPropertyStr(ctx, queue, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    JS_SetPropertyUint32(ctx, queue, n, JS_DupValue(ctx, fn));
    JS_FreeValue(ctx, queue);
    JS_FreeValue(ctx, global);
    static bool gcIntervalLoaded = false;
    if (!gcIntervalLoaded) {
        gcIntervalLoaded = true;
        g_gcIntervalFrames = loadGcInterval();
        vlogf("[gc] interval = %d frames (0 disables)\n", g_gcIntervalFrames);
    }

}

struct JsTimer {
    int32_t id = 0;
    uint64_t dueUs = 0;
    uint64_t intervalUs = 0;
    bool repeat = false;
    bool cancelled = false;
    JSValue fn = JS_UNDEFINED;
};
static std::vector<JsTimer> g_timers;
static int32_t g_nextTimerId = 1;
static uint64_t g_audioCtxStartUs = 0;

static uint64_t timerNowUs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static JSValue scheduleTimer(JSContext *ctx, int argc, JSValueConst *argv, bool repeat) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
    double delayMs = 0.0;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        JS_ToFloat64(ctx, &delayMs, argv[1]);
        if (!(delayMs > 0.0)) delayMs = 0.0;
    }
    const uint64_t now = timerNowUs();
    const uint64_t delayUs = (uint64_t)(delayMs * 1000.0);
    const int32_t id = g_nextTimerId++;
    if (g_nextTimerId <= 0) g_nextTimerId = 1;
    JsTimer t;
    t.id = id;
    t.dueUs = now + delayUs;
    t.intervalUs = repeat ? std::max<uint64_t>(1000ull, delayUs) : 0ull;
    t.repeat = repeat;
    t.cancelled = false;
    t.fn = JS_DupValue(ctx, argv[0]);
    g_timers.push_back(t);
    return JS_NewInt32(ctx, id);
}

static void cancelTimerById(int32_t id) {
    if (id <= 0) return;
    for (auto &t : g_timers) {
        if (t.id == id) {
            t.cancelled = true;
            break;
        }
    }
}

static void pumpTimers(JSContext *ctx) {
    if (g_timers.empty()) return;
    const uint64_t now = timerNowUs();
    // Snapshot IDs/callbacks due now; callbacks may call setTimeout/clearTimeout.
    std::vector<int32_t> dueIds;
    dueIds.reserve(g_timers.size());
    for (const auto &t : g_timers) {
        if (!t.cancelled && t.dueUs <= now) dueIds.push_back(t.id);
    }
    // Cap per-frame timer bursts so large queues (e.g. 200+ async fs.readFile
    // callbacks) yield back to the frame loop and let V8's ArrayBuffer sweeper
    // reclaim backing stores between batches instead of hitting OOM.
    int ranTimers = 0;
    const uint64_t pumpStartUs = now;
    for (int32_t id : dueIds) {
        if (ranTimers >= 16 || (ranTimers > 0 && (timerNowUs() - pumpStartUs) >= 16000u)) {
            break;
        }
        JSValue fn = JS_UNDEFINED;
        bool shouldCall = false;
        for (auto &t : g_timers) {
            if (t.id != id) continue;
            if (t.cancelled) break;
            fn = JS_DupValue(ctx, t.fn);
            shouldCall = true;
            if (t.repeat) {
                t.dueUs = now + t.intervalUs;
            } else {
                t.cancelled = true;
            }
            break;
        }
        if (shouldCall) {
            ++ranTimers;
            JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                vlogf("[timer] callback error: %s\n", toStr(ctx, exc).c_str());
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
            JS_FreeValue(ctx, fn);
        }
    }
    // Compact cancelled/completed timers and release their JS callbacks.
    size_t writeIdx = 0;
    for (size_t i = 0; i < g_timers.size(); ++i) {
        if (g_timers[i].cancelled) {
            JS_FreeValue(ctx, g_timers[i].fn);
        } else {
            if (writeIdx != i) g_timers[writeIdx] = g_timers[i];
            ++writeIdx;
        }
    }
    g_timers.resize(writeIdx);
}

static JSValue js_win_setTimeout(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    return scheduleTimer(ctx, argc, argv, false);
}
static JSValue js_win_clearTimeout(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int32_t id = 0;
    if (argc >= 1 && JS_ToInt32(ctx, &id, argv[0]) == 0) cancelTimerById(id);
    return JS_UNDEFINED;
}
static JSValue js_win_setInterval(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    return scheduleTimer(ctx, argc, argv, true);
}
static JSValue js_win_clearInterval(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int32_t id = 0;
    if (argc >= 1 && JS_ToInt32(ctx, &id, argv[0]) == 0) cancelTimerById(id);
    return JS_UNDEFINED;
}
static JSValue js_win_raf(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc >= 1 && JS_IsFunction(ctx, argv[0])) queueDeferred(ctx, argv[0]);
    return JS_NewInt32(ctx, 1);
}

// ---- XMLHttpRequest --------------------------------------------------------------

static const char *xhrMimeForUrl(const std::string &url) {
    std::string low = url;
    const size_t q = low.find_first_of("?#");
    if (q != std::string::npos) low.resize(q);
    for (char &c : low) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    auto endsWith = [&](const char *suf) {
        const size_t n = strlen(suf);
        return low.size() >= n && low.compare(low.size() - n, n, suf) == 0;
    };
    if (endsWith(".json")) return "application/json";
    if (endsWith(".png") || endsWith(".rpgmvp") || endsWith(".png_")) return "image/png";
    if (endsWith(".gif")) return "image/gif";
    if (endsWith(".jpg") || endsWith(".jpeg")) return "image/jpeg";
    if (endsWith(".ogg") || endsWith(".rpgmvo") || endsWith(".ogg_")) return "audio/ogg";
    if (endsWith(".m4a") || endsWith(".rpgmvm")) return "audio/mp4";
    if (endsWith(".xml")) return "application/xml";
    if (endsWith(".txt") || endsWith(".csv")) return "text/plain";
    if (endsWith(".js")) return "application/javascript";
    return "application/octet-stream";
}

static JSValue js_xhr_new(JSContext *ctx, JSValueConst, int, JSValueConst *) {
    JSValue obj = JS_NewObjectClass(ctx, g_xhrClassId);
    JS_SetPropertyStr(ctx, obj, "readyState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "status", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "statusText", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, obj, "responseURL", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, obj, "responseText", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, obj, "responseType", JS_NewString(ctx, ""));
    return obj;
}
static JSValue js_xhr_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc >= 2) {
        JS_SetPropertyStr(ctx, this_val, "__method", JS_DupValue(ctx, argv[0]));
        JS_SetPropertyStr(ctx, this_val, "__url", JS_DupValue(ctx, argv[1]));
        JS_SetPropertyStr(ctx, this_val, "responseURL", JS_DupValue(ctx, argv[1]));
    }
    // open(method, url, async): async unless the third argument is false.
    JS_SetPropertyStr(ctx, this_val, "__async",
                      JS_NewBool(ctx, argc < 3 || JS_ToBool(ctx, argv[2]) != 0));
    JS_SetPropertyStr(ctx, this_val, "__aborted", JS_FALSE);
    JS_SetPropertyStr(ctx, this_val, "readyState", JS_NewInt32(ctx, 1));
    JS_SetPropertyStr(ctx, this_val, "status", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, this_val, "statusText", JS_NewString(ctx, ""));
    return JS_UNDEFINED;
}
static JSValue js_xhr_abort(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
    JS_SetPropertyStr(ctx, this_val, "__aborted", JS_TRUE);
    JS_SetPropertyStr(ctx, this_val, "readyState", JS_NewInt32(ctx, 0));
    return JS_UNDEFINED;
}
static JSValue js_xhr_setRequestHeader(JSContext *, JSValueConst, int, JSValueConst *) {
    return JS_UNDEFINED;
}
static JSValue js_xhr_getResponseHeader(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    std::string key = toStr(ctx, argv[0]);
    for (char &c : key) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (key == "content-type") {
        JSValue urlV = JS_GetPropertyStr(ctx, this_val, "__url");
        const std::string url = toStr(ctx, urlV);
        JS_FreeValue(ctx, urlV);
        return JS_NewString(ctx, xhrMimeForUrl(url));
    }
    return JS_NULL;
}
static JSValue js_xhr_getAllResponseHeaders(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
    JSValue urlV = JS_GetPropertyStr(ctx, this_val, "__url");
    const std::string url = toStr(ctx, urlV);
    JS_FreeValue(ctx, urlV);
    std::string hdr = std::string("content-type: ") + xhrMimeForUrl(url) + "\r\n";
    return JS_NewString(ctx, hdr.c_str());
}
static JSValue js_xhr_overrideMimeType(JSContext *, JSValueConst, int, JSValueConst *) {
    return JS_UNDEFINED;
}

// addEventListener('load'|'error', fn): the async worker bootstrap uses
// addEventListener, not .onload. Listeners fire in the deferred dispatch
// right after .onload.
static JSValue js_xhr_addEventListener(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv) {
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) return JS_UNDEFINED;
    JSValue list = JS_GetPropertyStr(ctx, this_val, "__xhrListeners");
    if (!JS_IsArray(ctx, list)) {
        JS_FreeValue(ctx, list);
        // NOTE: SetPropertyStr/SetPropertyUint32 take ownership (they assign
        // without dup), so values passed to them must NOT be freed after.
        JS_SetPropertyStr(ctx, this_val, "__xhrListeners", JS_NewArray(ctx));
        list = JS_GetPropertyStr(ctx, this_val, "__xhrListeners");
    }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t i = 0;
    JS_ToUint32(ctx, &i, lenV);
    JS_FreeValue(ctx, lenV);
    JSValue entry = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, entry, "type", JS_DupValue(ctx, argv[0]));
    JS_SetPropertyStr(ctx, entry, "fn", JS_DupValue(ctx, argv[1]));
    JS_SetPropertyUint32(ctx, list, i, entry);
    JS_FreeValue(ctx, list);
    return JS_UNDEFINED;
}

static JSValue js_xhr_removeEventListener(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    JSValue list = JS_GetPropertyStr(ctx, this_val, "__xhrListeners");
    if (!JS_IsArray(ctx, list)) { JS_FreeValue(ctx, list); return JS_UNDEFINED; }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    uint32_t w = 0;
    for (uint32_t i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, list, i);
        bool drop = false;
        if (JS_IsObject(e)) {
            JSValue t = JS_GetPropertyStr(ctx, e, "type");
            JSValue fn = JS_GetPropertyStr(ctx, e, "fn");
            drop = JS_StrictEq(ctx, t, argv[0]) && JS_StrictEq(ctx, fn, argv[1]);
            JS_FreeValue(ctx, t);
            JS_FreeValue(ctx, fn);
        }
        if (!drop) {
            // SetPropertyUint32 takes ownership: free only when not moved.
            if (w != i) JS_SetPropertyUint32(ctx, list, w, e);
            else JS_FreeValue(ctx, e);
            w++;
        } else {
            JS_FreeValue(ctx, e);
        }
    }
    JS_SetPropertyStr(ctx, list, "length", JS_NewUint32(ctx, w));
    JS_FreeValue(ctx, list);
    return JS_UNDEFINED;
}

static void js_xhr_fireListeners(JSContext *ctx, JSValueConst xhr, const char *type) {
    JSValue list = JS_GetPropertyStr(ctx, xhr, "__xhrListeners");
    if (!JS_IsArray(ctx, list)) { JS_FreeValue(ctx, list); return; }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    for (uint32_t i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, list, i);
        if (!JS_IsObject(e)) { JS_FreeValue(ctx, e); continue; }
        JSValue t = JS_GetPropertyStr(ctx, e, "type");
        std::string ts = toStr(ctx, t);
        JS_FreeValue(ctx, t);
        JSValue fn = JS_GetPropertyStr(ctx, e, "fn");
        if (ts == type && JS_IsFunction(ctx, fn)) {
            JSValue ret = JS_Call(ctx, fn, xhr, 0, nullptr);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                vlogf("[xhr] %s listener error: %s\n", type, toStr(ctx, exc).c_str());
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, list);
}
static bool js_xhr_isAborted(JSContext *ctx, JSValueConst xhr) {
    JSValue ab = JS_GetPropertyStr(ctx, xhr, "__aborted");
    const bool res = JS_ToBool(ctx, ab) == 1;
    JS_FreeValue(ctx, ab);
    return res;
}

static void js_xhr_markDone(JSContext *ctx, JSValueConst xhr, const std::string &url) {
    JSValue stV = JS_GetPropertyStr(ctx, xhr, "status");
    int32_t st = 0;
    JS_ToInt32(ctx, &st, stV);
    JS_FreeValue(ctx, stV);
    JS_SetPropertyStr(ctx, xhr, "readyState", JS_NewInt32(ctx, 4));
    JS_SetPropertyStr(ctx, xhr, "statusText",
        JS_NewString(ctx, (st >= 200 && st < 300) ? "OK" : (st == 404 ? "Not Found" : "Error")));
    JS_SetPropertyStr(ctx, xhr, "responseURL", JS_NewString(ctx, url.c_str()));
    JSValue rsc = JS_GetPropertyStr(ctx, xhr, "onreadystatechange");
    if (JS_IsFunction(ctx, rsc)) {
        JSValue ret = JS_Call(ctx, rsc, xhr, 0, nullptr);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[xhr] onreadystatechange error for %s: %s\n", url.c_str(), toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, rsc);
    js_xhr_fireListeners(ctx, xhr, "readystatechange");
}

static void js_xhr_fireError(JSContext *ctx, JSValueConst xhr, const std::string &url) {
    JSValue onerr = JS_GetPropertyStr(ctx, xhr, "onerror");
    if (JS_IsFunction(ctx, onerr)) {
        JSValue ret = JS_Call(ctx, onerr, xhr, 0, nullptr);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[xhr] onerror handler error for %s: %s\n", url.c_str(), toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, onerr);
    js_xhr_fireListeners(ctx, xhr, "error");
}

// deferred XHR onload: browsers fire onload asynchronously AFTER send()
// returns and the engine attaches .onload. Queue {onload, xhr} pairs.
struct DeferredXhrOnload {
    JSValue onload;
    JSValue xhr;
};
static std::vector<DeferredXhrOnload> g_deferredXhr;

// The browser would complete image XHRs asynchronously.  Our compatibility
// layer performs decrypt -> Blob -> Image.src -> STB decode -> GPU preupload
// synchronously inside the XHR onload callback.  On Vita, allow only one
// encrypted PNG callback per frame so deferred Image load handlers can run and
// revoke the previous Blob before the next large sheet is decoded.
static bool isEncryptedImageUrl(const std::string &url) {
    return (url.size() >= 7 && url.compare(url.size() - 7, 7, ".rpgmvp") == 0) ||
           (url.size() >= 5 && url.compare(url.size() - 5, 5, ".png_") == 0);
}

#ifdef VITA
static constexpr size_t kEncryptedImageXhrPerFrame = 4;
#else
static constexpr size_t kEncryptedImageXhrPerFrame = static_cast<size_t>(-1);
#endif

// host::xhrGet() allocates XHR payloads with new[]. Binary XHRs can hand that
// allocation directly to QuickJS instead of duplicating the entire file with
// JS_NewArrayBufferCopy. QuickJS invokes this callback when the ArrayBuffer is
// collected/detached.
static void js_xhr_arraybuffer_free(JSRuntime *, void *, void *ptr) {
    delete[] static_cast<uint8_t *>(ptr);
}

#ifdef VITA
struct DeferredImageResponseSlot {
    void *ptr;
    size_t bytes;
};
static DeferredImageResponseSlot g_deferredImageResponseSlots[64] = {};
static size_t g_deferredImageResponseLiveBytes = 0;
static size_t g_deferredImageResponsePeakBytes = 0;
static unsigned g_deferredImageResponseLiveCount = 0;
static unsigned g_deferredImageResponsePeakCount = 0;
static unsigned g_deferredImageResponseTrackerErrors = 0;

static void js_xhr_track_deferred_image_response(void *ptr, size_t bytes) {
    if (!ptr || !bytes) return;
    for (const auto &slot : g_deferredImageResponseSlots) {
        if (slot.ptr == ptr) {
            ++g_deferredImageResponseTrackerErrors;
            vlogf("[xhr-response] tracker-error duplicate ptr=%p errors=%u\n",
                  ptr, g_deferredImageResponseTrackerErrors);
            return;
        }
    }
    for (auto &slot : g_deferredImageResponseSlots) {
        if (!slot.ptr) {
            slot.ptr = ptr;
            slot.bytes = bytes;
            ++g_deferredImageResponseLiveCount;
            g_deferredImageResponseLiveBytes += bytes;
            if (g_deferredImageResponseLiveCount > g_deferredImageResponsePeakCount)
                g_deferredImageResponsePeakCount = g_deferredImageResponseLiveCount;
            if (g_deferredImageResponseLiveBytes > g_deferredImageResponsePeakBytes)
                g_deferredImageResponsePeakBytes = g_deferredImageResponseLiveBytes;
            vlogf("[xhr-response] retain ptr=%p bytes=%u live=%u/%uB peak=%u/%uB\n",
                  ptr, (unsigned)bytes,
                  g_deferredImageResponseLiveCount,
                  (unsigned)g_deferredImageResponseLiveBytes,
                  g_deferredImageResponsePeakCount,
                  (unsigned)g_deferredImageResponsePeakBytes);
            return;
        }
    }
    ++g_deferredImageResponseTrackerErrors;
    vlogf("[xhr-response] tracker-error overflow ptr=%p bytes=%u errors=%u\n",
          ptr, (unsigned)bytes, g_deferredImageResponseTrackerErrors);
}

static void js_xhr_deferred_image_arraybuffer_free(JSRuntime *, void *, void *ptr) {
    size_t bytes = 0;
    bool found = false;
    for (auto &slot : g_deferredImageResponseSlots) {
        if (slot.ptr == ptr) {
            bytes = slot.bytes;
            slot.ptr = nullptr;
            slot.bytes = 0;
            found = true;
            break;
        }
    }
    if (found) {
        if (g_deferredImageResponseLiveCount > 0)
            --g_deferredImageResponseLiveCount;
        else
            ++g_deferredImageResponseTrackerErrors;
        if (bytes <= g_deferredImageResponseLiveBytes)
            g_deferredImageResponseLiveBytes -= bytes;
        else {
            g_deferredImageResponseLiveBytes = 0;
            ++g_deferredImageResponseTrackerErrors;
        }
        vlogf("[xhr-response] release ptr=%p bytes=%u live=%u/%uB\n",
              ptr, (unsigned)bytes,
              g_deferredImageResponseLiveCount,
              (unsigned)g_deferredImageResponseLiveBytes);
    } else {
        ++g_deferredImageResponseTrackerErrors;
        vlogf("[xhr-response] tracker-error unknown-release ptr=%p errors=%u\n",
              ptr, g_deferredImageResponseTrackerErrors);
    }
    delete[] static_cast<uint8_t *>(ptr);
}
#endif

#ifdef VITA
static bool js_xhr_finish_deferred_image(JSContext *ctx, JSValueConst xhr,
                                         const std::string &url,
                                         host::XhrResult *preloaded = nullptr) {
    host::XhrResult *r = preloaded ? preloaded : host::xhrGet(url);
    if (!preloaded)
        vlogf("[xhr-mem] fetch image %s -> %d (%d bytes)\n",
              url.c_str(), r ? r->status : 404, (int)(r ? r->size : 0));
    JS_SetPropertyStr(ctx, xhr, "status", JS_NewInt32(ctx, r ? r->status : 404));

    bool ok = true;
    if (r && r->status < 400 && r->data) {
        JSValue rtV = JS_GetPropertyStr(ctx, xhr, "responseType");
        std::string rt = toStr(ctx, rtV);
        JS_FreeValue(ctx, rtV);
        if (rt == "arraybuffer") {
            JSValue ab = JS_NewArrayBuffer(ctx, r->data, r->size,
                                           js_xhr_deferred_image_arraybuffer_free, nullptr, 0);
            if (JS_IsException(ab)) {
                // Ownership was not transferred. Clear/log the native-created
                // exception because there is no JS send() stack to receive it
                // on this deferred completion frame.
                JSValue exc = JS_GetException(ctx);
                vlogf("[xhr-mem] deferred ArrayBuffer failed for %s (%d bytes): %s\n",
                      url.c_str(), (int)r->size, toStr(ctx, exc).c_str());
                JS_FreeValue(ctx, exc);
                ok = false;
            } else {
                js_xhr_track_deferred_image_response(r->data, r->size);
                r->data = nullptr;
                JS_SetPropertyStr(ctx, xhr, "response", ab);
            }
        } else {
            const char *tp = (const char *)r->data;
            size_t tn = r->size;
            if (tn >= 3 && (uint8_t)tp[0] == 0xEF && (uint8_t)tp[1] == 0xBB && (uint8_t)tp[2] == 0xBF) {
                tp += 3; tn -= 3;
            }
            JS_SetPropertyStr(ctx, xhr, "responseText", JS_NewStringLen(ctx, tp, tn));
        }
    }
    if (r) host::freeXhr(r);
    JS_SetPropertyStr(ctx, xhr, "__deferredImageFetch", JS_FALSE);
    return ok;
}
#endif

static bool endsWithJson(const std::string &url) {
    return url.size() > 5 && url.compare(url.size() - 5, 5, ".json") == 0;
}

// Async .json requests read their file when the onload is about to fire, not
// in send(). MV/MZ request every database file in the same frame, so building
// each text in send() kept all of them alive at once before the first
// JSON.parse (Look Outside: ~58 MB of text, over V8's heap limit).
static bool xhrWantsDeferredText(JSContext *ctx, JSValueConst xhr, const std::string &url) {
    if (!endsWithJson(url)) return false;
    JSValue a = JS_GetPropertyStr(ctx, xhr, "__async");
    const bool async = JS_IsUndefined(a) || JS_ToBool(ctx, a) != 0;
    JS_FreeValue(ctx, a);
    if (!async) return false;
    JSValue rtV = JS_GetPropertyStr(ctx, xhr, "responseType");
    const std::string rt = JS_IsUndefined(rtV) ? std::string() : toStr(ctx, rtV);
    JS_FreeValue(ctx, rtV);
    return rt.empty() || rt == "text";
}

static void js_xhr_finish_deferred_text(JSContext *ctx, JSValueConst xhr,
                                        const std::string &url) {
    const uint64_t readStart = splitNowUs();
    host::XhrResult *r = host::xhrGet(url);
    const uint64_t readUs = splitNowUs() - readStart;
    vlogf("[xhr] GET %s -> %d (%d bytes, at onload)\n", url.c_str(), r->status, (int)r->size);
    JS_SetPropertyStr(ctx, xhr, "status", JS_NewInt32(ctx, r->status));
    if (r->status < 400 && r->data) {
        const uint64_t textStart = splitNowUs();
        const char *tp = (const char *)r->data;
        size_t tn = r->size;
        if (tn >= 3 && (uint8_t)tp[0] == 0xEF && (uint8_t)tp[1] == 0xBB && (uint8_t)tp[2] == 0xBF) {
            tp += 3; tn -= 3;
        }
        // Big texts live outside the JS heap: Look Outside's 11 MB
        // CommonEvents.json alone is 22 MB as a two-byte V8 string.
#ifdef QUICKJS_ON_V8
        JSValue text = tn >= 256 * 1024
            ? JS_V8_NewExternalStringUtf8(ctx, tp, tn)
            : JS_NewStringLen(ctx, tp, tn);
#else
        JSValue text = JS_NewStringLen(ctx, tp, tn);
#endif
        const uint64_t textUs = splitNowUs() - textStart;
        lazy_json::registerXhrText(ctx, host::resolvePath(url), (const uint8_t *)tp, tn, text);
        if (readUs + textUs >= 50000)
            vlogf("[xhr-time] %s read_ms=%.1f text_ms=%.1f bytes=%d\n", url.c_str(),
                  readUs / 1000.0, textUs / 1000.0, (int)r->size);
        JS_SetPropertyStr(ctx, xhr, "responseText", JS_DupValue(ctx, text));
        JS_SetPropertyStr(ctx, xhr, "response", text);
    }
    host::freeXhr(r);
    JS_SetPropertyStr(ctx, xhr, "__deferredTextFetch", JS_FALSE);
}

#ifdef VITA
// Off-thread audio XHR reader: reads .rpgmvo/.rpgmvm/.ogg/.m4a payloads off the
// main 60 Hz thread at lower priority (175 vs main 160) so cold SD2Vita SE reads
// (e.g. 400 KB sound effects) never stall gameplay frames.
static bool isAudioAssetUrl(const std::string &url) {
    auto hasExt = [&](const char *ext) {
        const size_t n = std::strlen(ext);
        if (url.size() < n) return false;
        const size_t off = url.size() - n;
        for (size_t i = 0; i < n; ++i) {
            char a = url[off + i], b = ext[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (a != b) return false;
        }
        return true;
    };
    return hasExt(".rpgmvo") || hasExt(".rpgmvm") || hasExt(".ogg") || hasExt(".m4a") ||
           hasExt(".ogg_") || hasExt(".m4a_");
}

enum class BgFileXhrKind : uint8_t { Audio, EncryptedImage, DeferredJson };

struct BgAudioXhrJob {
    BgFileXhrKind kind = BgFileXhrKind::Audio;
    std::string url;
    JSValue xhr = JS_UNDEFINED;
    host::XhrResult *result = nullptr;
    lazy_json::PreparedXhr *lazyPrep = nullptr;
    uint64_t readUs = 0;
};
static SceUID g_bgAudXhrMu = -1;
static SceUID g_bgAudXhrSema = -1;
static std::deque<BgAudioXhrJob *> g_bgAudXhrPending;
static std::deque<BgAudioXhrJob *> g_bgAudXhrDone;
static std::deque<BgAudioXhrJob *> g_bgEncImgDone;
static std::deque<BgAudioXhrJob *> g_bgJsonDone;
static size_t g_bgEncImgDoneBytes = 0;
static size_t g_bgJsonDoneBytes = 0;
static bool g_bgAudXhrStarted = false;

// Main-thread-only staging queues for memory-bounded off-thread XHR I/O.
static std::deque<std::pair<std::string, JSValue>> g_bgEncImgWaiting;
static std::deque<std::pair<std::string, JSValue>> g_bgJsonWaiting;
static size_t g_bgEncImgInFlight = 0;
static size_t g_bgJsonInFlight = 0;

static void *bgAudioXhrWorkerEntry(void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 175);
    for (;;) {
        if (g_bgAudXhrSema >= 0) sceKernelWaitSema(g_bgAudXhrSema, 1, nullptr);
        else sceKernelDelayThread(5000);
        BgAudioXhrJob *job = nullptr;
        sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
        if (!g_bgAudXhrPending.empty()) {
            job = g_bgAudXhrPending.front();
            g_bgAudXhrPending.pop_front();
        }
        sceKernelUnlockMutex(g_bgAudXhrMu, 1);
        if (!job) continue;
        const uint64_t t0 = splitNowUs();
        job->result = host::xhrGet(job->url);
        job->readUs = splitNowUs() - t0;
        if (job->kind == BgFileXhrKind::DeferredJson &&
            job->result && job->result->status < 400 && job->result->data &&
            job->result->size >= 256u * 1024u) {
            const uint8_t *tp = job->result->data;
            size_t tn = job->result->size;
            if (tn >= 3 && tp[0] == 0xEF && tp[1] == 0xBB && tp[2] == 0xBF) {
                tp += 3; tn -= 3;
            }
            job->lazyPrep = lazy_json::prepareXhrText(host::resolvePath(job->url), tp, tn);
        }
        sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
        if (job->kind == BgFileXhrKind::Audio) {
            g_bgAudXhrDone.push_back(job);
        } else if (job->kind == BgFileXhrKind::EncryptedImage) {
            if (job->result && job->result->data)
                g_bgEncImgDoneBytes += job->result->size;
            g_bgEncImgDone.push_back(job);
        } else {
            if (job->result && job->result->data)
                g_bgJsonDoneBytes += job->result->size;
            g_bgJsonDone.push_back(job);
        }
        sceKernelUnlockMutex(g_bgAudXhrMu, 1);
    }
    return nullptr;
}

static void ensureBgAudioXhrWorker() {
    if (g_bgAudXhrStarted) return;
    g_bgAudXhrStarted = true;
    g_bgAudXhrMu = sceKernelCreateMutex("bgxhr_mu", 0, 0, nullptr);
    g_bgAudXhrSema = sceKernelCreateSema("bgxhr_sem", 0, 0, 4096, nullptr);
    pthread_t th{};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    const int rc = pthread_create(&th, &attr, bgAudioXhrWorkerEntry, nullptr);
    pthread_attr_destroy(&attr);
    if (rc == 0 && g_bgAudXhrMu >= 0 && g_bgAudXhrSema >= 0) {
        pthread_detach(th);
        vlogf("[xhr-async] background file XHR worker started (mu=0x%x sem=0x%x)\n",
              (unsigned)g_bgAudXhrMu, (unsigned)g_bgAudXhrSema);
    } else {
        vlogf("[xhr-async] worker init failed (rc=%d mu=0x%x sem=0x%x)\n",
              rc, (unsigned)g_bgAudXhrMu, (unsigned)g_bgAudXhrSema);
        g_bgAudXhrStarted = false;
    }
}

static void kickBgFileXhrQueues() {
    if (!g_bgAudXhrStarted) return;
    int pushed = 0;
    size_t doneBytes = 0;
    sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
    doneBytes = g_bgEncImgDoneBytes;
    while (!g_bgEncImgWaiting.empty() && g_bgEncImgInFlight < 4u &&
           doneBytes < (4u << 20) &&
           (g_blobs.size() + g_bgEncImgInFlight) < 8u) {
        auto item = std::move(g_bgEncImgWaiting.front());
        g_bgEncImgWaiting.pop_front();
        BgAudioXhrJob *job = new BgAudioXhrJob();
        job->kind = BgFileXhrKind::EncryptedImage;
        job->url = std::move(item.first);
        job->xhr = item.second;
        g_bgAudXhrPending.push_back(job);
        ++g_bgEncImgInFlight;
        ++pushed;
    }
    const size_t jsonDoneBytes = g_bgJsonDoneBytes;
    while (!g_bgJsonWaiting.empty() && g_bgJsonInFlight < 4u &&
           jsonDoneBytes < (4u << 20)) {
        auto item = std::move(g_bgJsonWaiting.front());
        g_bgJsonWaiting.pop_front();
        BgAudioXhrJob *job = new BgAudioXhrJob();
        job->kind = BgFileXhrKind::DeferredJson;
        job->url = std::move(item.first);
        job->xhr = item.second;
        g_bgAudXhrPending.push_back(job);
        ++g_bgJsonInFlight;
        ++pushed;
    }
    sceKernelUnlockMutex(g_bgAudXhrMu, 1);
    if (pushed > 0) sceKernelSignalSema(g_bgAudXhrSema, pushed);
}

static void pumpBgAudioXhrJobs(JSContext *ctx) {
    if (!g_bgAudXhrStarted) return;
    for (;;) {
        BgAudioXhrJob *job = nullptr;
        sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
        if (!g_bgAudXhrDone.empty()) {
            job = g_bgAudXhrDone.front();
            g_bgAudXhrDone.pop_front();
        }
        sceKernelUnlockMutex(g_bgAudXhrMu, 1);
        if (!job) break;
        host::XhrResult *r = job->result;
        const int status = r ? r->status : 404;
        const size_t sz = (r && r->data) ? r->size : 0;
        vlogf("[xhr-audio-async] GET %s -> %d (%d bytes, read_ms=%.1f)\n",
              job->url.c_str(), status, (int)sz, job->readUs / 1000.0);
        JS_SetPropertyStr(ctx, job->xhr, "status", JS_NewInt32(ctx, status));
        if (r && r->status < 400 && r->data) {
            JSValue ab = JS_NewArrayBuffer(ctx, r->data, r->size,
                                           js_xhr_arraybuffer_free, nullptr, 0);
            if (!JS_IsException(ab)) {
                r->data = nullptr;
                JS_SetPropertyStr(ctx, job->xhr, "response", ab);
            } else {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
                JS_SetPropertyStr(ctx, job->xhr, "status", JS_NewInt32(ctx, 500));
            }
        }
        if (r) host::freeXhr(r);
        g_deferredXhr.push_back({JS_DupValue(ctx, JS_UNDEFINED), job->xhr});
        delete job;
    }
}
#endif

static JSValue js_xhr_send(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JSValue urlV = JS_GetPropertyStr(ctx, this_val, "__url");
    std::string url = toStr(ctx, urlV);
    JS_FreeValue(ctx, urlV);

#ifdef VITA
    // Read encrypted image payloads off the 60 Hz main thread in bounded batches
    // so map-load SD2Vita reads never stall gameplay frames or spike RAM.
    if (isEncryptedImageUrl(url)) {
        ensureBgAudioXhrWorker();
        if (g_bgAudXhrStarted) {
            g_bgEncImgWaiting.emplace_back(url, JS_DupValue(ctx, this_val));
            kickBgFileXhrQueues();
            return JS_UNDEFINED;
        }
        JS_SetPropertyStr(ctx, this_val, "__deferredImageFetch", JS_TRUE);
        g_deferredXhr.push_back({JS_DupValue(ctx, JS_UNDEFINED),
                                 JS_DupValue(ctx, this_val)});
        vlogf("[xhr-mem] queue image fetch %s pending=%u\n",
              url.c_str(), (unsigned)g_deferredXhr.size());
        return JS_UNDEFINED;
    }
    if (isAudioAssetUrl(url)) {
        JSValue rtV = JS_GetPropertyStr(ctx, this_val, "responseType");
        const std::string rt = toStr(ctx, rtV);
        JS_FreeValue(ctx, rtV);
        if (rt == "arraybuffer") {
            ensureBgAudioXhrWorker();
            if (g_bgAudXhrStarted) {
                BgAudioXhrJob *job = new BgAudioXhrJob();
                job->kind = BgFileXhrKind::Audio;
                job->url = url;
                job->xhr = JS_DupValue(ctx, this_val);
                sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
                g_bgAudXhrPending.push_front(job);
                sceKernelUnlockMutex(g_bgAudXhrMu, 1);
                sceKernelSignalSema(g_bgAudXhrSema, 1);
                return JS_UNDEFINED;
            }
        }
    }
#endif
    if (xhrWantsDeferredText(ctx, this_val, url)) {
#ifdef VITA
        ensureBgAudioXhrWorker();
        if (g_bgAudXhrStarted) {
            g_bgJsonWaiting.emplace_back(url, JS_DupValue(ctx, this_val));
            kickBgFileXhrQueues();
            return JS_UNDEFINED;
        }
#endif
        JS_SetPropertyStr(ctx, this_val, "__deferredTextFetch", JS_TRUE);
        g_deferredXhr.push_back({JS_DupValue(ctx, JS_UNDEFINED), JS_DupValue(ctx, this_val)});
        return JS_UNDEFINED;
    }

    // WebAudio is currently a compatibility stub: decodeAudioData() never
    // inspects or plays the supplied bytes. Loading a multi-megabyte encrypted
    // BGM/BGS into the Vita heap is therefore pure memory pressure and can fail
    // before the map finishes loading (Map029's minor_terror.rpgmvo is ~11 MB).
    //
    // Preserve RPG Maker MV's normal Decrypter path instead of special-casing
    // game JS: for an existing encrypted audio asset, return a tiny valid RPGMV
    // container (16-byte header + 16-byte payload). Decrypter validates/strips
    // the header and XORs the payload, then our decodeAudioData stub reports a
    // synthetic AudioBuffer. Missing files still go through xhrGet() and remain
    // real 404s, so this does not hide bad asset paths. Remove this shortcut
    // when real Vita audio decoding/playback replaces the WebAudio stub.
    host::XhrResult *r = nullptr;
    const bool encryptedAudio = // kept for the log line only
        url.size() >= 7 &&
        (url.compare(url.size() - 7, 7, ".rpgmvo") == 0 ||
         url.compare(url.size() - 7, 7, ".rpgmvm") == 0);
    (void)encryptedAudio;
    // Encrypted MV audio used to be answered with a 32-byte stub so the loader
    // would not allocate a multi-megabyte track. That was only sane while
    // decodeAudioData() was fake: with a real decoder the game receives a stub,
    // fails to decrypt it and never plays anything. The real bytes are served now
    // and the decoded PCM is what the engine keeps.
    if (encryptedAudio) {
        vlogf("[xhr] audio-full %s (real bytes for the decoder)\n", url.c_str());
    }
    const uint64_t xhrReadStart = splitNowUs();
    r = host::xhrGet(url);
    const uint64_t xhrReadUs = splitNowUs() - xhrReadStart;

    // Log every asset request, not just the database/encrypted-image ones: the
    // absence of an audio request is itself diagnostic (it means the game never
    // asks for a track, rather than that decoding failed).
    vlogf("[xhr] GET %s -> %d (%d bytes)\n", url.c_str(), r->status, (int)r->size);
    const bool bootFileProbe = url.find("/js/main.js") != std::string::npos ||
                               url == "js/main.js";
    if (bootFileProbe) vlogf("[xhr-probe] main.js status-set begin\n");
    JS_SetPropertyStr(ctx, this_val, "status", JS_NewInt32(ctx, r->status));
    if (bootFileProbe) vlogf("[xhr-probe] main.js status-set done\n");
    if (r->status < 400 && r->data) {
        JSValue rtV = JS_GetPropertyStr(ctx, this_val, "responseType");
        std::string rt = toStr(ctx, rtV);
        JS_FreeValue(ctx, rtV);
        if (rt == "arraybuffer") {
            JSValue ab = JS_NewArrayBuffer(ctx, r->data, r->size,
                                           js_xhr_arraybuffer_free, nullptr, 0);
            if (JS_IsException(ab)) {
                // JS_NewArrayBuffer does not take ownership on constructor
                // failure. Keep r->data attached so freeXhr() reclaims it.
                vlogf("[xhr] ArrayBuffer ownership handoff failed for %s (%d bytes)\n",
                      url.c_str(), (int)r->size);
                host::freeXhr(r);
                return ab;
            }
            // QuickJS owns the allocation from here. freeXhr() must only free
            // the XhrResult wrapper, otherwise the ArrayBuffer would dangle.
            r->data = nullptr;
            JS_SetPropertyStr(ctx, this_val, "response", ab);
        } else {
            // Default responseType is text: browsers expose it as both
            // responseText and response. Async worker bootstraps read .response.
            // (SetPropertyStr takes ownership: do not free after setting.)
            if (bootFileProbe) vlogf("[xhr-probe] main.js text-create begin\n");
            const uint64_t textStart = splitNowUs();
            const char *tp = (const char *)r->data;
            size_t tn = r->size;
            if (tn >= 3 && (uint8_t)tp[0] == 0xEF && (uint8_t)tp[1] == 0xBB && (uint8_t)tp[2] == 0xBF) {
                tp += 3; tn -= 3;
            }
            JSValue text = JS_NewStringLen(ctx, tp, tn);
            const uint64_t textUs = splitNowUs() - textStart;
            if (url.size() > 5 && url.compare(url.size() - 5, 5, ".json") == 0)
                lazy_json::registerXhrText(ctx, host::resolvePath(url), (const uint8_t *)tp, tn, text);
            if (xhrReadUs + textUs >= 50000)
                vlogf("[xhr-time] %s read_ms=%.1f text_ms=%.1f bytes=%d\n", url.c_str(),
                      xhrReadUs / 1000.0, textUs / 1000.0, (int)r->size);
            if (bootFileProbe) vlogf("[xhr-probe] main.js text-create done\n");
            JS_SetPropertyStr(ctx, this_val, "responseText", JS_DupValue(ctx, text));
            if (bootFileProbe) vlogf("[xhr-probe] main.js responseText-set done\n");
            JS_SetPropertyStr(ctx, this_val, "response", text);
            if (bootFileProbe) vlogf("[xhr-probe] main.js response-set done\n");
        }
    }
    if (bootFileProbe) vlogf("[xhr-probe] main.js free-native begin\n");
    host::freeXhr(r);
    if (bootFileProbe) vlogf("[xhr-probe] main.js free-native done\n");

    // The engine may attach .onload AFTER send() (decryptImg does exactly
    // this), so defer firing by one frame tick.
    if (bootFileProbe) vlogf("[xhr-probe] main.js defer begin\n");
    g_deferredXhr.push_back({JS_DupValue(ctx, JS_UNDEFINED), JS_DupValue(ctx, this_val)});
    if (bootFileProbe) vlogf("[xhr-probe] main.js send return\n");
    return JS_UNDEFINED;
}

// ---- Image -----------------------------------------------------------------------

static JSValue js_image_new(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    JSValue obj = JS_NewObjectClass(ctx, g_imageClassId);
    JS_SetPropertyStr(ctx, obj, "width", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "complete", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "onload", JS_NULL);
    JS_SetPropertyStr(ctx, obj, "onerror", JS_NULL);
    JS_SetPropertyStr(ctx, obj, "__canvas", JS_NULL);
    return obj;
}

// Largest block malloc can hand out right now, to tell fragmentation from a
// full heap when a big image fails (diagnostic, failure path only).
static unsigned largestFreeBlockMB() {
    unsigned lo = 0, hi = 256;
    while (lo < hi) {
        const unsigned mid = (lo + hi + 1) / 2;
        void *p = malloc((size_t)mid << 20);
        if (p) { free(p); lo = mid; } else { hi = mid - 1; }
    }
    return lo;
}

static uint8_t *allocCanvasPixels(void *ctx, int w, int h) {
    dom::Canvas *c = (dom::Canvas *)ctx;
    // The Vita build has no exceptions: a failed operator new runs the abort
    // handler. Probe first so a too-big image fails softly.
    const size_t bytes = (size_t)w * h * sizeof(dom::RGBA);
#ifdef VITA
    if (!vita_mem::canAlloc(bytes)) return nullptr;
#else
    void *probe = malloc(bytes);
    if (!probe) return nullptr;
    free(probe);
#endif
    c->pixels.resize((size_t)w * h);
    c->width = w;
    c->height = h;
    return reinterpret_cast<uint8_t *>(c->pixels.data());
}

#ifdef VITA
// Big PNGs go straight into 512x512 GPU tiles, strip by strip, so no
// full-size pixel block is ever needed (heap fragmentation made those fail).
static constexpr size_t kTiledImageMinBytes = 4u << 20;

struct TiledDecode {
    dom::Canvas *c;
    const uint8_t *encodedData = nullptr;
    size_t encodedSize = 0;
    bool begun = false;
};

static int tiledBegin(void *ctx, int w, int h) {
    TiledDecode *t = (TiledDecode *)ctx;
    if ((size_t)w * h * 4 < kTiledImageMinBytes) return 0;
    if (!canvas2d::backend()->beginTiledImage(t->c, w, h, t->encodedData, t->encodedSize)) return 0;
    t->c->width = w;
    t->c->height = h;
    t->begun = true;
    return 1;
}

static int tiledRows(void *ctx, int y, int n, uint8_t *rows) {
    TiledDecode *t = (TiledDecode *)ctx;
    dom::RGBA *px = reinterpret_cast<dom::RGBA *>(rows);
    const size_t count = (size_t)t->c->width * n;
    for (size_t i = 0; i < count; ++i) {   // canvas storage is premultiplied
        px[i].r = (unsigned(px[i].r) * px[i].a + 127) / 255;
        px[i].g = (unsigned(px[i].g) * px[i].a + 127) / 255;
        px[i].b = (unsigned(px[i].b) * px[i].a + 127) / 255;
    }
    return canvas2d::backend()->tiledImageRows(t->c, y, n, px) ? 1 : 0;
}

static bool decodeTiled(dom::Canvas *c, const uint8_t *data, size_t size) {
    if (!canvas2d::backend()) return false;
    TiledDecode t{c, data, size, false};
    const int rc = host::decodePngStrips(data, size, 64, tiledBegin, tiledRows, &t);
    if (!t.begun) return false;
    if (rc == 1 && canvas2d::backend()->endTiledImage(c, true)) return true;
    canvas2d::backend()->endTiledImage(c, false);
    vlogf("[img] tiled decode failed %dx%d: %s\n", c->width, c->height,
          host::lastDecodeFailure());
    c->width = 0;
    c->height = 0;
    return false;
}
#endif

static bool decodeToCanvas(JSContext *ctx, JSValueConst imgObj,
                           const uint8_t *data, size_t size) {
    int w = 0, h = 0;
    dom::Canvas *c = new dom::Canvas();
#ifdef VITA
    if (decodeTiled(c, data, size)) {
        JS_SetPropertyStr(ctx, imgObj, "width", JS_NewInt32(ctx, c->width));
        JS_SetPropertyStr(ctx, imgObj, "height", JS_NewInt32(ctx, c->height));
        JS_SetPropertyStr(ctx, imgObj, "complete", JS_TRUE);
        JSValue canvasObj = JS_NewObjectClass(ctx, g_canvasClassId);
        JS_SetOpaque(canvasObj, c);
        JS_SetPropertyStr(ctx, imgObj, "__canvas", canvasObj);
        vlogf("[img] tiled %dx%d\n", c->width, c->height);
        return true;
    }
#endif
    // PNG and WebP can decode into the canvas buffer without a separate
    // full-size RGBA buffer to copy from.
    int streamed = host::decodeImageInto(data, size, &w, &h, allocCanvasPixels, c);
    if (streamed == 0) {
        const struct mallinfo mi = mallinfo();
        vlogf("[img] stream decode failed: %s (%u bytes in, heap used=%uMB free=%uMB largest=%uMB)\n",
              host::lastDecodeFailure(), (unsigned)size,
              (unsigned)(mi.uordblks >> 20), (unsigned)(mi.fordblks >> 20),
              largestFreeBlockMB());
#ifdef VITA
        if (canvas2d::backend()) {
#ifdef QUICKJS_ON_V8
            // V8 frees dead canvases only in a GC (QuickJS did it at once);
            // collect them before giving up on this image.
            JS_RunGC(JS_GetRuntime(ctx));
#endif
            const uint64_t tex = vita_canvas_backend::flushRetiredForSceneTransition();
            const uint64_t cpu = vita_canvas_backend::trimRedundantMirrorsForSceneTransition();
            streamed = host::decodeImageInto(data, size, &w, &h, allocCanvasPixels, c);
            vlogf("[img] retry after freeing tex=%lluKB cpu=%lluKB: %s (largest=%uMB)\n",
                  (unsigned long long)(tex >> 10), (unsigned long long)(cpu >> 10),
                  streamed > 0 ? "ok" : host::lastDecodeFailure(), largestFreeBlockMB());
        }
#endif
    }
    if (streamed <= 0) {
        // Other formats use the allocating decoder. A failed direct decode
        // can also retry with the decoder's own allocation.
        std::vector<dom::RGBA>().swap(c->pixels);
        uint8_t *pixels = nullptr;
        if (host::decodeImage(data, size, &w, &h, &pixels) <= 0) {
            const struct mallinfo mi = mallinfo();
            vlogf("[img] decode failed: %s (%u bytes in, heap used=%uMB free=%uMB)\n",
                  host::lastDecodeFailure(), (unsigned)size,
                  (unsigned)(mi.uordblks >> 20), (unsigned)(mi.fordblks >> 20));
            delete c;
            return false;
        }
        if (!allocCanvasPixels(c, w, h)) {
            host::freeImage(pixels);
            vlogf("[img] canvas alloc failed %dx%d\n", w, h);
            delete c;
            return false;
        }
        memcpy(c->pixels.data(), pixels, (size_t)w * h * 4);
        host::freeImage(pixels);
    }
    JS_SetPropertyStr(ctx, imgObj, "width", JS_NewInt32(ctx, w));
    JS_SetPropertyStr(ctx, imgObj, "height", JS_NewInt32(ctx, h));
    JS_SetPropertyStr(ctx, imgObj, "complete", JS_TRUE);
    // Canvas storage is premultiplied; decoded bytes are straight RGBA.
    tex16::premultiplyAndClassify(reinterpret_cast<uint8_t *>(c->pixels.data()),
                                  c->pixels.size());
    JSValue canvasObj = JS_NewObjectClass(ctx, g_canvasClassId);
    JS_SetOpaque(canvasObj, c);
    JS_SetPropertyStr(ctx, imgObj, "__canvas", canvasObj);

    // ImageManager loads a whole map's sprite sheets before Scene_Map starts.
    // Waiting until the first Pixi draw to upload them keeps every decoded
    // RGBA surface resident at once and can exhaust the Vita heap before the
    // scene becomes ready.  If the Vita GPU backend is active, make the GPU
    // copy authoritative immediately.  nativeTexture() uploads the pixels and
    // the backend evicts large CPU backing; CPU fallback has no backend and
    // therefore keeps the existing resident-pixel behavior unchanged.
    if (canvas2d::backend()) {
        canvas2d::backend()->imageLoading(c);
        const uint32_t texture = canvas2d::nativeTexture(c);
        if (texture) {
            canvas2d::backend()->imageDecoded(c, data, size);
            vlogf("[img] preupload %dx%d tex=%u cpu_after=%u bytes\n",
                  w, h, (unsigned)texture,
                  (unsigned)(c->pixels.capacity() * sizeof(dom::RGBA)));
        } else {
            vlogf("[img] preupload FAILED %dx%d\n", w, h);
        }
    }
    return true;
}

static JSValue js_image_get_src(JSContext *ctx, JSValueConst this_val) {
    return JS_GetPropertyStr(ctx, this_val, "__src");
}

#ifdef VITA
namespace {
struct BgImageJob {
    JSValue imgObj = JS_UNDEFINED;
    std::string src;
    bool isBlob = false;
    std::vector<uint8_t> encoded;
    int w = 0, h = 0;
    int texW = 0, texH = 0;
    uint8_t texFmt = tex16::kRgba8;
    std::vector<dom::RGBA> pixels;
    std::vector<uint8_t> packed16;
    int tileCols = 0, tileRows = 0;
    std::vector<canvas2d::PrepackedTile> prepackedTiles;
    bool needsMainDecode = false;
    bool loadFailed = false;
};

static SceUID g_bgImgMu = -1;
static SceUID g_bgImgSema = -1;
static SceUID g_bgImgDoneSema = -1;
static std::deque<BgImageJob *> g_bgImgPending;
static std::deque<BgImageJob *> g_bgImgDone;
static bool g_bgImgStarted = false;
static int g_bgImgEnabled = -1;

static bool bgImgAsyncEnabled() {
    if (g_bgImgEnabled < 0) {
        const bool syncImg = vita_mem::ux0DataMayExist("ux0:/data/runtime_sync_img.flag") &&
                             host::fileExists("ux0:/data/runtime_sync_img.flag");
        const bool tex32 = vita_mem::ux0DataMayExist("ux0:/data/runtime_tex32.flag") &&
                           host::fileExists("ux0:/data/runtime_tex32.flag");
        g_bgImgEnabled = (!syncImg && !tex32) ? 1 : 0;
    }
    return g_bgImgEnabled == 1 && canvas2d::backend() != nullptr;
}

static bool peekPngDimensions(const uint8_t *data, size_t size, int &w, int &h) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (!data || size < 24 || memcmp(data, sig, 8) != 0) return false;
    if (memcmp(data + 12, "IHDR", 4) != 0) return false;
    w = (int)((uint32_t(data[16]) << 24) | (uint32_t(data[17]) << 16) |
              (uint32_t(data[18]) << 8)  |  uint32_t(data[19]));
    h = (int)((uint32_t(data[20]) << 24) | (uint32_t(data[21]) << 16) |
              (uint32_t(data[22]) << 8)  |  uint32_t(data[23]));
    return w > 0 && h > 0;
}

static uint8_t *allocBgPixels(void *opaque, int w, int h) {
    auto *job = (BgImageJob *)opaque;
    if (w <= 0 || h <= 0) return nullptr;
    const size_t n = (size_t)w * (size_t)h;
    if (!vita_mem::canAlloc(n * sizeof(dom::RGBA))) return nullptr;
    job->pixels.resize(n);
    job->w = w;
    job->h = h;
    return reinterpret_cast<uint8_t *>(job->pixels.data());
}

static bool runBgTiledPngJob(BgImageJob *job, int pw, int ph) {
    static constexpr int kTile = 512;
    const int cols = (pw + kTile - 1) / kTile;
    const int rows = (ph + kTile - 1) / kTile;
    const int bandH = std::min(kTile, ph);
    const size_t bandPx = (size_t)pw * (size_t)bandH;
    const size_t bandBytes = bandPx * sizeof(dom::RGBA);
    if (bandBytes > (16u << 20)) return false;
    if (!vita_mem::canAlloc(bandBytes)) return false;

    struct WorkerTiledCtx {
        int w, h, cols, rows;
        int bandY = 0;
        std::vector<dom::RGBA> bandRows;
        std::vector<uint8_t> fmt;
        std::vector<canvas2d::PrepackedTile> tiles;
        bool ok = true;
    };
    WorkerTiledCtx tc;
    tc.w = pw;
    tc.h = ph;
    tc.cols = cols;
    tc.rows = rows;
    tc.bandRows.resize(bandPx);
    tc.fmt.assign((size_t)cols, tex16::k565);
    tc.tiles.resize((size_t)cols * (size_t)rows);

    auto onBegin = [](void *p, int iw, int ih) -> int {
        WorkerTiledCtx *s = static_cast<WorkerTiledCtx *>(p);
        return (iw == s->w && ih == s->h) ? 1 : 0;
    };
    auto onRows = [](void *p, int y, int n, uint8_t *rgba) -> int {
        WorkerTiledCtx *s = static_cast<WorkerTiledCtx *>(p);
        if (!s->ok || n <= 0 || (y % kTile) + n > kTile) { s->ok = false; return 0; }
        dom::RGBA *px = reinterpret_cast<dom::RGBA *>(rgba);
        const size_t count = (size_t)s->w * (size_t)n;
        for (size_t i = 0; i < count; ++i) {
            const uint32_t a = px[i].a;
            if (a == 0u) {
                px[i] = {0, 0, 0, 0};
            } else if (a < 255u) {
                const uint32_t tr = (uint32_t)px[i].r * a + 128u;
                const uint32_t tg = (uint32_t)px[i].g * a + 128u;
                const uint32_t tb = (uint32_t)px[i].b * a + 128u;
                px[i].r = (uint8_t)((tr + (tr >> 8)) >> 8);
                px[i].g = (uint8_t)((tg + (tg >> 8)) >> 8);
                px[i].b = (uint8_t)((tb + (tb >> 8)) >> 8);
            }
        }
        for (int tx = 0; tx < s->cols; ++tx) {
            const int x0 = tx * kTile, tw = std::min(kTile, s->w - x0);
            for (int r = 0; r < n && s->fmt[tx] != tex16::k4444; ++r) {
                const uint8_t f = tex16::classify(
                    reinterpret_cast<const uint8_t *>(px + (size_t)r * (size_t)s->w + x0),
                    (size_t)tw);
                if (f > s->fmt[tx]) s->fmt[tx] = f;
            }
        }
        const int localY = y - s->bandY;
        std::memcpy(s->bandRows.data() + (size_t)localY * (size_t)s->w,
                    px, count * sizeof(dom::RGBA));
        const bool bandEnd = (y % kTile) + n == kTile || y + n == s->h;
        if (bandEnd) {
            const int ty = s->bandY / kTile;
            const int th = (y + n) - s->bandY;
            for (int tx = 0; tx < s->cols; ++tx) {
                const int x0 = tx * kTile;
                const int tw = std::min(kTile, s->w - x0);
                const uint8_t f = s->fmt[tx];
                const size_t tileBytes = (size_t)tw * (size_t)th * 2u;
                if (!vita_mem::canAlloc(tileBytes)) { s->ok = false; return 0; }
                canvas2d::PrepackedTile &pt = s->tiles[(size_t)ty * (size_t)s->cols + tx];
                pt.tw = tw;
                pt.th = th;
                pt.texFmt = f;
                pt.packed16.resize(tileBytes);
                for (int r = 0; r < th; ++r) {
                    const uint8_t *srcRow = reinterpret_cast<const uint8_t *>(
                        s->bandRows.data() + (size_t)r * (size_t)s->w + x0);
                    tex16::pack(srcRow, pt.packed16.data() + (size_t)r * (size_t)tw * 2u,
                                tw, 1, s->bandY + r, f);
                }
            }
            s->bandY = y + n;
            s->fmt.assign((size_t)s->cols, tex16::k565);
        }
        return 1;
    };

    const int rc = host::decodePngStrips(job->encoded.data(), job->encoded.size(),
                                         64, onBegin, onRows, &tc);
    std::vector<dom::RGBA>().swap(tc.bandRows);
    if (rc != 1 || !tc.ok || tc.bandY != ph) return false;
    job->w = pw;
    job->h = ph;
    job->tileCols = cols;
    job->tileRows = rows;
    job->prepackedTiles.swap(tc.tiles);
    return true;
}

static bool shouldDownscaleArtwork(const std::string &src, int w, int h, float rs,
                                   int &outTw, int &outTh) {
    if (rs >= 0.96f || rs <= 0.1f) return false;
    if (w < 512 && h < 512) return false;
    if ((int64_t)w * (int64_t)h < 262144) return false;
    std::string lo = src;
    for (char &ch : lo)
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
    // Never downscale sprite/tile/UI sheets where cell boundaries must stay pixel-exact.
    if (lo.find("tilesets/") != std::string::npos ||
        lo.find("characters/") != std::string::npos ||
        lo.find("system/") != std::string::npos ||
        lo.find("animations/") != std::string::npos)
        return false;
    const bool isArt =
        lo.find("pictures/") != std::string::npos ||
        lo.find("parallaxes/") != std::string::npos ||
        lo.find("battlebacks1/") != std::string::npos ||
        lo.find("battlebacks2/") != std::string::npos ||
        lo.find("titles1/") != std::string::npos ||
        lo.find("titles2/") != std::string::npos ||
        lo.find("[bust]") != std::string::npos ||
        // Custom/hashed loaders (e.g. Coffin encrypted blobs) pass opaque blob:
        // URLs; downscale only HD non-square artwork (>= 960x544) so square
        // tilesets and small sprite/UI sheets stay pixel-exact.
        (lo.rfind("blob:", 0) == 0 && w >= 960 && h >= 544 && w != h);
    if (!isArt) return false;
    int tw = std::max(1, (int)std::ceil(w * rs));
    int th = std::max(1, (int)std::ceil(h * rs));
    if (tw > 2048 || th > 2048) {
        const float cap = std::min(2048.f / (float)tw, 2048.f / (float)th);
        tw = std::max(1, (int)std::floor(tw * cap));
        th = std::max(1, (int)std::floor(th * cap));
    }
    if (tw >= w && th >= h) return false;
    outTw = tw;
    outTh = th;
    return true;
}

static bool runBgScaledPngJob(BgImageJob *job, int pw, int ph, int tw, int th) {
    if (tw <= 0 || th <= 0 || tw > 2048 || th > 2048) return false;
    const size_t dstBytes = (size_t)tw * (size_t)th * 4u;

    struct ScaleCtx {
        int sw, sh, tw, th;
        int nextDstY = 0;
        bool hasPrev = false;
        int prevSrcY = -1;
        std::vector<uint8_t> prevRow;
        // malloc, not a vector: a vector of up to 16 MB that the heap cannot
        // give aborts the app (Felvidek's 3240x3240 collision map after a
        // save, with a probe malloc of the same size passing just before).
        // A refused malloc only falls back to the tiled decode.
        uint8_t *dstRgba = nullptr;
        ~ScaleCtx() { delete[] dstRgba; }
        std::vector<int> ix0, ix1;
        std::vector<uint16_t> fx;
        bool ok = true;
    };
    ScaleCtx sc;
    sc.sw = pw; sc.sh = ph; sc.tw = tw; sc.th = th;
    sc.prevRow.resize((size_t)pw * 4u);
    sc.dstRgba = new (std::nothrow) uint8_t[dstBytes];
    if (!sc.dstRgba) return false;
    sc.ix0.resize((size_t)tw);
    sc.ix1.resize((size_t)tw);
    sc.fx.resize((size_t)tw);
    for (int x = 0; x < tw; ++x) {
        float u = (x + 0.5f) * (float)pw / (float)tw - 0.5f;
        if (u < 0.f) u = 0.f;
        int i0 = (int)u;
        if (i0 > pw - 1) i0 = pw - 1;
        sc.ix0[x] = i0;
        sc.ix1[x] = std::min(i0 + 1, pw - 1);
        sc.fx[x] = (uint16_t)((u - i0) * 256.f);
    }

    auto onBegin = [](void *ctx, int w, int h) -> int {
        ScaleCtx *s = (ScaleCtx *)ctx;
        return (w == s->sw && h == s->sh) ? 1 : 0;
    };
    auto onRows = [](void *ctx, int y, int n, uint8_t *rows) -> int {
        ScaleCtx *s = (ScaleCtx *)ctx;
        const size_t rowBytes = (size_t)s->sw * 4u;
        tex16::premultiplyAndClassify(rows, (size_t)s->sw * (size_t)n);
        const int stripEnd = y + n;
        while (s->nextDstY < s->th) {
            float v = (s->nextDstY + 0.5f) * (float)s->sh / (float)s->th - 0.5f;
            if (v < 0.f) v = 0.f;
            int iy0 = (int)v;
            if (iy0 > s->sh - 1) iy0 = s->sh - 1;
            int iy1 = std::min(iy0 + 1, s->sh - 1);
            if (iy1 >= stripEnd) break;
            const uint8_t *r0 = (iy0 < y && s->hasPrev && iy0 == s->prevSrcY)
                ? s->prevRow.data()
                : rows + (size_t)std::max(0, iy0 - y) * rowBytes;
            const uint8_t *r1 = (iy1 < y && s->hasPrev && iy1 == s->prevSrcY)
                ? s->prevRow.data()
                : rows + (size_t)std::max(0, iy1 - y) * rowBytes;
            const unsigned fy = (unsigned)((v - iy0) * 256.f);
            const unsigned ify = 256u - fy;
            uint8_t *out = s->dstRgba + (size_t)s->nextDstY * (size_t)s->tw * 4u;
            for (int x = 0; x < s->tw; ++x) {
                const unsigned fx = s->fx[x], ifx = 256u - fx;
                const uint8_t *a = r0 + (size_t)s->ix0[x] * 4u;
                const uint8_t *b = r0 + (size_t)s->ix1[x] * 4u;
                const uint8_t *c = r1 + (size_t)s->ix0[x] * 4u;
                const uint8_t *d = r1 + (size_t)s->ix1[x] * 4u;
                for (int k = 0; k < 4; ++k) {
                    const unsigned top = a[k] * ifx + b[k] * fx;
                    const unsigned bot = c[k] * ifx + d[k] * fx;
                    out[x * 4 + k] = (uint8_t)((top * ify + bot * fy + 32768u) >> 16);
                }
            }
            s->nextDstY++;
        }
        if (n > 0) {
            std::memcpy(s->prevRow.data(), rows + (size_t)(n - 1) * rowBytes, rowBytes);
            s->prevSrcY = stripEnd - 1;
            s->hasPrev = true;
        }
        return 1;
    };

    const int rc = host::decodePngStrips(job->encoded.data(), job->encoded.size(),
                                         64, onBegin, onRows, &sc);
    if (rc != 1 || !sc.ok || sc.nextDstY != th) return false;
    const size_t dstCount = (size_t)tw * (size_t)th;
    const uint8_t fmt = tex16::classify(sc.dstRgba, dstCount);
    try {
        job->packed16.resize(dstCount * 2u);
        tex16::pack(sc.dstRgba, job->packed16.data(), tw, th, 0, fmt);
        job->w = pw;
        job->h = ph;
        job->texW = tw;
        job->texH = th;
        job->texFmt = fmt;
        return true;
    } catch (...) {
        std::vector<uint8_t>().swap(job->packed16);
        return false;
    }
}

static void runBgImageJob(BgImageJob *job) {
    if (!job->isBlob) {
        host::XhrResult *r = host::xhrGet(job->src);
        if (!r || r->status >= 400 || !r->data || r->size <= 0) {
            if (r) host::freeXhr(r);
            job->loadFailed = true;
            return;
        }
        job->encoded.assign(r->data, r->data + r->size);
        host::freeXhr(r);
    }
    if (job->encoded.empty()) {
        job->loadFailed = true;
        return;
    }
    int pw = 0, ph = 0;
    const bool isPng = peekPngDimensions(job->encoded.data(), job->encoded.size(), pw, ph);
    const float rs = vita_canvas_backend::renderScale();
    int artTw = 0, artTh = 0;
    // On-device decode-time downscale for large standalone artwork when the game
    // runs above Vita screen resolution (e.g. 1280x720 -> 960x540 at 0.75x):
    // streams PNG strips directly into the smaller texture so full-res RGBA is
    // never kept in RAM and texture memory/bandwidth drops ~44%.
    if (isPng && shouldDownscaleArtwork(job->src, pw, ph, rs, artTw, artTh)) {
        if (runBgScaledPngJob(job, pw, ph, artTw, artTh)) return;
    }
    // Decode and prepack large tiled PNGs (>=4 MB RGBA, e.g. battle animation
    // sheets, 1920x1080 CGs, 512x2368 IconSets) on the background worker thread
    // strip-by-strip so the main thread only uploads pre-packed 16-bit tiles.
    if (isPng && (int64_t)pw * (int64_t)ph * 4 >= (int64_t)kTiledImageMinBytes) {
        if (runBgTiledPngJob(job, pw, ph)) return;
        std::vector<canvas2d::PrepackedTile>().swap(job->prepackedTiles);
        job->needsMainDecode = true;
        return;
    }
    if (isPng && (pw > 2048 || ph > 2048 || (int64_t)pw * ph > 1048576)) {
        job->needsMainDecode = true;
        return;
    }
    int w = 0, h = 0;
    int rc = host::decodeImageInto(job->encoded.data(), job->encoded.size(),
                                   &w, &h, allocBgPixels, job);
    if (rc <= 0) {
        std::vector<dom::RGBA>().swap(job->pixels);
        uint8_t *px = nullptr;
        if (host::decodeImage(job->encoded.data(), job->encoded.size(), &w, &h, &px) <= 0) {
            job->needsMainDecode = true;
            return;
        }
        if (!allocBgPixels(job, w, h)) {
            host::freeImage(px);
            job->needsMainDecode = true;
            return;
        }
        memcpy(job->pixels.data(), px, (size_t)w * (size_t)h * 4u);
        host::freeImage(px);
    }
    const size_t count = (size_t)job->w * (size_t)job->h;
    if (count == 0 || job->pixels.size() < count) {
        job->needsMainDecode = true;
        return;
    }
    uint8_t *raw = reinterpret_cast<uint8_t *>(job->pixels.data());
    uint8_t fmt = tex16::premultiplyAndClassify(raw, count);
    // Also downscale standalone artwork decoded outside the PNG strip path.
    if (shouldDownscaleArtwork(job->src, job->w, job->h, rs, artTw, artTh)) {
        try {
            const size_t dstCount = (size_t)artTw * (size_t)artTh;
            std::vector<uint8_t> scaled(dstCount * 4u);
            upscaleBilinear(raw, job->w, job->h, scaled.data(), artTw, artTh);
            fmt = tex16::classify(scaled.data(), dstCount);
            job->packed16.resize(dstCount * 2u);
            tex16::pack(scaled.data(), job->packed16.data(), artTw, artTh, 0, fmt);
            job->texW = artTw;
            job->texH = artTh;
            job->texFmt = fmt;
            std::vector<dom::RGBA>().swap(job->pixels);
            return;
        } catch (...) {
            std::vector<uint8_t>().swap(job->packed16);
            job->texW = job->texH = 0;
        }
    }
    // Match vita_canvas_backend's kTex16MinPixels (16384): pack 16-bit on the
    // worker thread and drop the 32-bit RGBA immediately to keep RAM low.
    if (count >= 16384u) {
        try {
            job->packed16.resize(count * 2u);
            tex16::pack(raw, job->packed16.data(), job->w, job->h, 0, fmt);
            job->texFmt = fmt;
            std::vector<dom::RGBA>().swap(job->pixels);
        } catch (...) {
            std::vector<uint8_t>().swap(job->packed16);
            job->texFmt = tex16::kRgba8;
        }
    }
}

static void *bgImageWorkerEntry(void *arg) {
    const int workerIdx = (int)(intptr_t)arg;
    sceKernelChangeThreadCpuAffinityMask(
        0, workerIdx == 0 ? SCE_KERNEL_CPU_MASK_USER_1 : SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 175);
    for (;;) {
        if (g_bgImgDoneSema >= 0) sceKernelWaitSema(g_bgImgDoneSema, 1, nullptr);
        if (g_bgImgSema >= 0) sceKernelWaitSema(g_bgImgSema, 1, nullptr);
        else sceKernelDelayThread(5000);
        BgImageJob *job = nullptr;
        sceKernelLockMutex(g_bgImgMu, 1, nullptr);
        if (!g_bgImgPending.empty()) {
            job = g_bgImgPending.front();
            g_bgImgPending.pop_front();
        }
        sceKernelUnlockMutex(g_bgImgMu, 1);
        if (!job) {
            if (g_bgImgDoneSema >= 0) sceKernelSignalSema(g_bgImgDoneSema, 1);
            continue;
        }
        runBgImageJob(job);
        sceKernelLockMutex(g_bgImgMu, 1, nullptr);
        g_bgImgDone.push_back(job);
        sceKernelUnlockMutex(g_bgImgMu, 1);
    }
    return nullptr;
}

static void ensureBgImageWorkers() {
    if (g_bgImgStarted) return;
    g_bgImgStarted = true;
    // Initialize native Vita kernel sync primitives single-threaded BEFORE
    // spawning workers (avoids pthread-embedded std::condition_variable/mutex
    // lazy-init deadlock when multiple workers wait concurrently on real Vita).
    g_bgImgMu = sceKernelCreateMutex("bgimg_mu", 0, 0, nullptr);
    g_bgImgSema = sceKernelCreateSema("bgimg_sem", 0, 0, 4096, nullptr);
    g_bgImgDoneSema = sceKernelCreateSema("bgimg_done", 0, 6, 6, nullptr);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    for (int i = 0; i < 2; ++i) {
        pthread_t th{};
        if (pthread_create(&th, &attr, bgImageWorkerEntry, (void *)(intptr_t)i) == 0) {
            pthread_detach(th);
        }
    }
    pthread_attr_destroy(&attr);
    vlogf("[img-async] 2 background PNG decode/prepack workers started (mu=0x%x sem=0x%x done=0x%x)\n",
          (unsigned)g_bgImgMu, (unsigned)g_bgImgSema, (unsigned)g_bgImgDoneSema);
}

static void finalizeBgImageJob(JSContext *ctx, BgImageJob *job) {
    bool ok = false;
    if (job->loadFailed) {
        vlogf("[img] LOAD FAIL %s\n", job->src.c_str());
    } else if (job->needsMainDecode) {
        ok = decodeToCanvas(ctx, job->imgObj, job->encoded.data(), job->encoded.size());
        if (!ok) vlogf("[img] DECODE FAIL %s\n", job->src.c_str());
    } else if (!job->prepackedTiles.empty() && canvas2d::backend()) {
        dom::Canvas *c = new dom::Canvas();
        c->width = job->w;
        c->height = job->h;
        if (canvas2d::backend()->uploadPrepackedTiledImage(
                c, job->w, job->h, 512, job->tileCols, job->tileRows,
                job->prepackedTiles, job->encoded)) {
            JS_SetPropertyStr(ctx, job->imgObj, "width", JS_NewInt32(ctx, job->w));
            JS_SetPropertyStr(ctx, job->imgObj, "height", JS_NewInt32(ctx, job->h));
            JS_SetPropertyStr(ctx, job->imgObj, "complete", JS_TRUE);
            JSValue canvasObj = JS_NewObjectClass(ctx, g_canvasClassId);
            JS_SetOpaque(canvasObj, c);
            JS_SetPropertyStr(ctx, job->imgObj, "__canvas", canvasObj);
            vlogf("[img] tiled-bg %dx%d\n", job->w, job->h);
            ok = true;
        } else {
            delete c;
            ok = decodeToCanvas(ctx, job->imgObj, job->encoded.data(), job->encoded.size());
        }
    } else if (!job->packed16.empty() && canvas2d::backend()) {
        dom::Canvas *c = new dom::Canvas();
        c->width = job->w;
        c->height = job->h;
        if (canvas2d::backend()->uploadPrepackedImage(
                c, job->texFmt, job->packed16.data(), job->packed16.size(),
                job->encoded.data(), job->encoded.size(),
                job->texW, job->texH)) {
            if (job->texW > 0) {
                vlogf("[img] art-scale %dx%d -> %dx%d %s\n",
                      job->w, job->h, job->texW, job->texH, job->src.c_str());
            }
            JS_SetPropertyStr(ctx, job->imgObj, "width", JS_NewInt32(ctx, job->w));
            JS_SetPropertyStr(ctx, job->imgObj, "height", JS_NewInt32(ctx, job->h));
            JS_SetPropertyStr(ctx, job->imgObj, "complete", JS_TRUE);
            JSValue canvasObj = JS_NewObjectClass(ctx, g_canvasClassId);
            JS_SetOpaque(canvasObj, c);
            JS_SetPropertyStr(ctx, job->imgObj, "__canvas", canvasObj);
            ok = true;
        } else {
            delete c;
            ok = decodeToCanvas(ctx, job->imgObj, job->encoded.data(), job->encoded.size());
        }
    } else if (!job->pixels.empty()) {
        dom::Canvas *c = new dom::Canvas();
        c->width = job->w;
        c->height = job->h;
        c->pixels.swap(job->pixels);
        JS_SetPropertyStr(ctx, job->imgObj, "width", JS_NewInt32(ctx, job->w));
        JS_SetPropertyStr(ctx, job->imgObj, "height", JS_NewInt32(ctx, job->h));
        JS_SetPropertyStr(ctx, job->imgObj, "complete", JS_TRUE);
        JSValue canvasObj = JS_NewObjectClass(ctx, g_canvasClassId);
        JS_SetOpaque(canvasObj, c);
        JS_SetPropertyStr(ctx, job->imgObj, "__canvas", canvasObj);
        if (canvas2d::backend()) {
            canvas2d::backend()->imageLoading(c);
            const uint32_t tex = canvas2d::nativeTexture(c);
            if (tex) canvas2d::backend()->imageDecoded(c, job->encoded.data(), job->encoded.size());
        }
        ok = true;
    }
    (void)ok;
    g_deferredImageLoads.push_back(job->imgObj);
    delete job;
}

static void pumpBgImageJobs(JSContext *ctx, int frameCount) {
    if (!g_bgImgStarted) return;
    const uint64_t t0 = timerNowUs();
    int drained = 0;
    const int maxPerFrame = (frameCount <= 30) ? 16 : 6;
    while (drained < maxPerFrame) {
        BgImageJob *job = nullptr;
        sceKernelLockMutex(g_bgImgMu, 1, nullptr);
        if (!g_bgImgDone.empty()) {
            job = g_bgImgDone.front();
            g_bgImgDone.pop_front();
        }
        sceKernelUnlockMutex(g_bgImgMu, 1);
        if (!job) break;
        ++drained;
        sceKernelSignalSema(g_bgImgDoneSema, 1);
        finalizeBgImageJob(ctx, job);
        if (frameCount > 30 && (timerNowUs() - t0) >= 12000ull) break;
    }
}
} // namespace
#endif

static bool decodeBase64DataUri(const std::string &src, std::vector<uint8_t> &out) {
    const size_t comma = src.find(',');
    if (comma == std::string::npos) return false;
    const std::string meta = src.substr(0, comma);
    if (meta.find(";base64") == std::string::npos) return false;
    if (meta.find("svg") != std::string::npos) return false;
    static const int8_t kDec[128] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
    };
    out.clear();
    out.reserve((src.size() - comma) * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = comma + 1; i < src.size(); ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 128) continue;
        int8_t v = kDec[c];
        if (v == -2) break;
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)((acc >> bits) & 0xff));
        }
    }
    return !out.empty();
}

static JSValue js_image_set_src(JSContext *ctx, JSValueConst this_val, JSValueConst val) {
    std::string src = toStr(ctx, val);
    JS_SetPropertyStr(ctx, this_val, "__src", JS_NewString(ctx, src.c_str()));

    if (src.rfind("data:", 0) == 0) {
        vlogf("[img] src data:... (%u bytes)\n", (unsigned)src.size());
        std::vector<uint8_t> decoded;
        if (decodeBase64DataUri(src, decoded) &&
            decodeToCanvas(ctx, this_val, decoded.data(), decoded.size())) {
            g_deferredImageLoads.push_back(JS_DupValue(ctx, this_val));
        } else {
            vlogf("[img] unsupported data URI (%u bytes)\n", (unsigned)src.size());
            g_deferredImageErrors.push_back(JS_DupValue(ctx, this_val));
        }
        return JS_UNDEFINED;
    }

    vlogf("[img] src %s\n", src.c_str());

#ifdef VITA
    if (bgImgAsyncEnabled()) {
        ensureBgImageWorkers();
        BgImageJob *job = new BgImageJob();
        job->imgObj = JS_DupValue(ctx, this_val);
        job->src = src;
        if (src.rfind("blob:", 0) == 0) {
            job->isBlob = true;
            auto it = g_blobs.find(src);
            if (it != g_blobs.end()) {
                job->encoded = it->second;
            } else {
                vlogf("[img] UNKNOWN blob src %s\n", src.c_str());
                job->loadFailed = true;
            }
            JSValue urlHint = JS_GetPropertyStr(ctx, this_val, "__hrpgUrl");
            if (JS_IsString(urlHint)) {
                std::string hs = toStr(ctx, urlHint);
                if (!hs.empty()) job->src = hs;
            }
            JS_FreeValue(ctx, urlHint);
        }
        sceKernelLockMutex(g_bgImgMu, 1, nullptr);
        g_bgImgPending.push_back(job);
        sceKernelUnlockMutex(g_bgImgMu, 1);
        sceKernelSignalSema(g_bgImgSema, 1);
        return JS_UNDEFINED;
    }
#endif

    if (src.rfind("blob:", 0) == 0) {
        auto it = g_blobs.find(src);
        if (it != g_blobs.end()) {
            vlogf("[img] blob src %s (%u bytes)\n", src.c_str(), (unsigned)it->second.size());
            if (!decodeToCanvas(ctx, this_val, it->second.data(), it->second.size()))
                vlogf("[img] DECODE FAIL %s\n", src.c_str());
        } else {
            vlogf("[img] UNKNOWN blob src %s\n", src.c_str());
        }
    } else {
        host::XhrResult *r = host::xhrGet(src);
        if (r->status < 400 && r->data) {
            // The Decrypter path goes through Blob/createObjectURL, so a
            // direct .src assignment (plain png/ogg) needs no decryption.
            if (!decodeToCanvas(ctx, this_val, r->data, r->size))
                vlogf("[img] DECODE FAIL %s (%d bytes)\n", src.c_str(), (int)r->size);
        } else {
            vlogf("[img] LOAD FAIL %s -> %d\n", src.c_str(), r->status);
        }
        host::freeXhr(r);
    }

    // fire onload on the next frame tick: the engine sets .src first, then
    // attaches the load listener (browser behavior is async).
    g_deferredImageLoads.push_back(JS_DupValue(ctx, this_val));
    return JS_UNDEFINED;
}

static JSValue js_image_addEventListener(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc >= 2) {
        std::string evt = toStr(ctx, argv[0]);
        if (evt == "load" && JS_IsFunction(ctx, argv[1])) {
            JS_SetPropertyStr(ctx, this_val, "onload", JS_DupValue(ctx, argv[1]));
        } else if (evt == "error" && JS_IsFunction(ctx, argv[1])) {
            JS_SetPropertyStr(ctx, this_val, "onerror", JS_DupValue(ctx, argv[1]));
        }
    }
    return JS_UNDEFINED;
}

static JSValue js_image_removeEventListener(JSContext *ctx,
                                            JSValueConst this_val,
                                            int argc, JSValueConst *argv) {
    if (argc >= 1) {
        const std::string evt = toStr(ctx, argv[0]);
        // The shim supports one listener slot per event, matching the existing
        // addEventListener implementation. MV removes the exact function it
        // previously installed, so clearing that slot reproduces the required
        // lifetime behavior without retaining the bound Bitmap callback.
        if (evt == "load") {
            JS_SetPropertyStr(ctx, this_val, "onload", JS_NULL);
            vlogf("[img-life] listener-clear load\n");
        } else if (evt == "error") {
            JS_SetPropertyStr(ctx, this_val, "onerror", JS_NULL);
            vlogf("[img-life] listener-clear error\n");
        }
    }
    return JS_UNDEFINED;
}

// ---- native HTML audio --------------------------------------------------------

static JSClassID g_audioElementClassId;

static void installAudioElementClass(JSContext *ctx) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    if (!g_audioElementClassId) JS_NewClassID(&g_audioElementClassId);
    if (!JS_IsRegisteredClass(rt, g_audioElementClassId)) {
        JSClassDef def{};
        def.class_name = "NativeAudioElement";
        def.finalizer = [](JSRuntime *, JSValue value) {
#ifdef VITA
            vita_audio::closeStream((int)(intptr_t)JS_GetOpaque(value, g_audioElementClassId));
#endif
        };
        JS_NewClass(rt, g_audioElementClassId, &def);
    }
    JSValue proto = JS_GetClassProto(ctx, g_audioElementClassId);
    if (JS_IsNull(proto) || JS_IsUndefined(proto))
        JS_SetClassProto(ctx, g_audioElementClassId, JS_NewObject(ctx));
    JS_FreeValue(ctx, proto);
}

static void callAudioElementHandler(JSContext *ctx, JSValueConst elem,
                                    const char *eventName) {
    std::string prop = "__audio_";
    prop += eventName;
    JSValue fn = JS_GetPropertyStr(ctx, elem, prop.c_str());
    if (JS_IsFunction(ctx, fn)) {
        JSValue event = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, event, "type", JS_NewString(ctx, eventName));
        JSValueConst args[1] = { event };
        JSValue ret = JS_Call(ctx, fn, elem, 1, args);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[audio-stream] %s listener exception: %s\n",
                  eventName, toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
        JS_FreeValue(ctx, event);
    }
    JS_FreeValue(ctx, fn);

    char onProp[48];
    snprintf(onProp, sizeof(onProp), "on%s", eventName);
    JSValue onfn = JS_GetPropertyStr(ctx, elem, onProp);
    if (JS_IsFunction(ctx, onfn)) {
        JSValue ret = JS_Call(ctx, onfn, elem, 0, nullptr);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[audio-stream] %s property handler exception: %s\n",
                  eventName, toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, onfn);
}

static JSValue js_audio_element_add_listener(JSContext *ctx,
                                             JSValueConst this_val,
                                             int argc, JSValueConst *argv) {
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) return JS_UNDEFINED;
    const std::string type = toStr(ctx, argv[0]);
    const std::string prop = "__audio_" + type;
    JS_SetPropertyStr(ctx, (JSValue)this_val, prop.c_str(),
                      JS_DupValue(ctx, argv[1]));
    return JS_UNDEFINED;
}

static JSValue js_audio_element_remove_listener(JSContext *ctx,
                                                JSValueConst this_val,
                                                int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    const std::string type = toStr(ctx, argv[0]);
    const std::string prop = "__audio_" + type;
    JS_SetPropertyStr(ctx, (JSValue)this_val, prop.c_str(), JS_NULL);
    return JS_UNDEFINED;
}

static int audioElementStreamId(JSContext *ctx, JSValueConst elem) {
    (void)ctx;
    return (int)(intptr_t)JS_GetOpaque(elem, g_audioElementClassId);
}

static void retainActiveAudioElement(JSContext *ctx, JSValueConst elem) {
#ifdef VITA
    for (const JSValue &v : g_activeAudioElements) {
        if (JS_StrictEq(ctx, v, elem)) return;
    }
    g_activeAudioElements.push_back(JS_DupValue(ctx, elem));
#else
    (void)ctx; (void)elem;
#endif
}

static void releaseActiveAudioElement(JSContext *ctx, JSValueConst elem) {
#ifdef VITA
    for (size_t i = 0; i < g_activeAudioElements.size(); ++i) {
        if (JS_StrictEq(ctx, g_activeAudioElements[i], elem)) {
            JS_FreeValue(ctx, g_activeAudioElements[i]);
            g_activeAudioElements.erase(g_activeAudioElements.begin() + i);
            return;
        }
    }
#else
    (void)ctx; (void)elem;
#endif
}

static double audioContextNowSec() {
    if (!g_audioCtxStartUs) g_audioCtxStartUs = timerNowUs();
    const uint64_t now = timerNowUs();
    return now >= g_audioCtxStartUs ? (now - g_audioCtxStartUs) / 1e6 : 0.0;
}

static double evalAudioParam(JSContext *ctx, JSValueConst param, double nowSec) {
    if (!JS_IsObject(param)) return 1.0;
    double v = 1.0;
    JSValue valV = JS_GetPropertyStr(ctx, param, "value");
    if (JS_IsNumber(valV)) JS_ToFloat64(ctx, &v, valV);
    JS_FreeValue(ctx, valV);

    int32_t mode = 0;
    JSValue modeV = JS_GetPropertyStr(ctx, param, "__rampMode");
    if (JS_IsNumber(modeV)) JS_ToInt32(ctx, &mode, modeV);
    JS_FreeValue(ctx, modeV);
    if (mode == 0) return v;

    // If JS directly assigned `param.value = x`, cancel any pending ramp.
    double lastEval = v;
    JSValue lastV = JS_GetPropertyStr(ctx, param, "__lastEvalVal");
    if (JS_IsNumber(lastV)) JS_ToFloat64(ctx, &lastEval, lastV);
    JS_FreeValue(ctx, lastV);
    if (std::fabs(v - lastEval) > 1e-6) {
        JS_SetPropertyStr(ctx, (JSValue)param, "__rampMode", JS_NewInt32(ctx, 0));
        return v;
    }

    double t0 = 0.0, t1 = 0.0, v0 = v, v1 = v;
    JSValue t0V = JS_GetPropertyStr(ctx, param, "__rampT0");
    JSValue t1V = JS_GetPropertyStr(ctx, param, "__rampT1");
    JSValue v0V = JS_GetPropertyStr(ctx, param, "__rampV0");
    JSValue v1V = JS_GetPropertyStr(ctx, param, "__rampV1");
    JS_ToFloat64(ctx, &t0, t0V);
    JS_ToFloat64(ctx, &t1, t1V);
    JS_ToFloat64(ctx, &v0, v0V);
    JS_ToFloat64(ctx, &v1, v1V);
    JS_FreeValue(ctx, t0V);
    JS_FreeValue(ctx, t1V);
    JS_FreeValue(ctx, v0V);
    JS_FreeValue(ctx, v1V);

    double out = v;
    bool done = false;
    if (mode == 1) {
        if (nowSec >= t1) { out = v1; done = true; }
        else { out = v0; }
    } else {
        if (nowSec >= t1 || t1 <= t0) {
            out = v1;
            done = true;
        } else if (nowSec <= t0) {
            out = v0;
        } else {
            const double frac = (nowSec - t0) / (t1 - t0);
            if (mode == 3 && v0 > 1e-6 && v1 > 1e-6)
                out = v0 * std::pow(v1 / v0, frac);
            else
                out = v0 + (v1 - v0) * frac;
        }
    }
    JS_SetPropertyStr(ctx, (JSValue)param, "value", JS_NewFloat64(ctx, out));
    JS_SetPropertyStr(ctx, (JSValue)param, "__lastEvalVal", JS_NewFloat64(ctx, out));
    if (done)
        JS_SetPropertyStr(ctx, (JSValue)param, "__rampMode", JS_NewInt32(ctx, 0));
    return out;
}

static double audioElementVolume(JSContext *ctx, JSValueConst elem) {
    const double nowSec = audioContextNowSec();
    double volume = 1.0;
    JSValue gain = JS_GetPropertyStr(ctx, elem, "__nativeGain");
    const bool graphGain = JS_IsObject(gain);
    if (graphGain) {
        volume = evalAudioParam(ctx, gain, nowSec);
    } else {
        JSValue value = JS_GetPropertyStr(ctx, elem, "volume");
        if (JS_IsNumber(value)) JS_ToFloat64(ctx, &volume, value);
        JS_FreeValue(ctx, value);
    }
    JS_FreeValue(ctx, gain);
    if (graphGain) {
        JSValue master = JS_GetPropertyStr(ctx, elem, "__nativeMasterGain");
        if (JS_IsObject(master)) {
            volume *= evalAudioParam(ctx, master, nowSec);
        }
        JS_FreeValue(ctx, master);
    }
    return volume >= 0.0 ? (volume > 1.0 ? 1.0 : volume) : 0.0;
}

#ifdef VITA
static JSValue js_audio_bgm_load(JSContext *, JSValueConst, int, JSValueConst *);

static JSValue publishAudioStream(JSContext *ctx, JSValueConst this_val, const std::string &src,
                                  int id, const vita_audio::StreamInfo &info) {
    JS_SetOpaque(this_val, (void *)(intptr_t)id);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "__streamId",
                      JS_NewInt32(ctx, id));
    if (id <= 0) {
        JS_SetPropertyStr(ctx, (JSValue)this_val, "networkState",
                          JS_NewInt32(ctx, 3));
        JS_SetPropertyStr(ctx, (JSValue)this_val, "readyState",
                          JS_NewInt32(ctx, 0));
        vlogf("[audio-stream] element load FAILED src=%s\n", src.c_str());
        callAudioElementHandler(ctx, this_val, "error");
        return JS_UNDEFINED;
    }

    JS_SetPropertyStr(ctx, (JSValue)this_val, "duration",
                      JS_NewFloat64(ctx, info.duration));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "__nativeSampleRate",
                      JS_NewInt32(ctx, info.sampleRate));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "currentTime",
                      JS_NewFloat64(ctx, 0.0));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "networkState",
                      JS_NewInt32(ctx, 1));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "readyState",
                      JS_NewInt32(ctx, 4));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "paused", JS_TRUE);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "ended", JS_FALSE);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "__nativeLoopStart",
                      JS_NewFloat64(ctx,
                          info.sampleRate > 0 ?
                          (double)info.loopStartFrame / info.sampleRate : 0.0));
    JS_SetPropertyStr(ctx, (JSValue)this_val, "__nativeLoopLength",
                      JS_NewFloat64(ctx,
                          info.sampleRate > 0 ?
                          (double)info.loopLengthFrames / info.sampleRate : 0.0));
    vlogf("[audio-stream] element loaded id=%d src=%s duration=%.2fs\n",
          id, src.c_str(), info.duration);
    callAudioElementHandler(ctx, this_val, "loadeddata");
    return JS_UNDEFINED;
}
#endif

static JSValue js_audio_element_load(JSContext *ctx, JSValueConst this_val,
                                     int, JSValueConst *) {
#ifdef VITA
    JS_SetPropertyStr(ctx, (JSValue)this_val, "__bgmTicket", JS_UNDEFINED);
    JSValue srcV = JS_GetPropertyStr(ctx, this_val, "src");
    const std::string src = toStr(ctx, srcV);
    JS_FreeValue(ctx, srcV);

    const int oldId = audioElementStreamId(ctx, this_val);
    if (oldId > 0) vita_audio::closeStream(oldId);
    releaseActiveAudioElement(ctx, this_val);
    JS_SetOpaque(this_val, nullptr);

    vita_audio::StreamInfo info;
    const int id = vita_audio::createStream(src, &info);
    return publishAudioStream(ctx, this_val, src, id, info);
#else
    (void)ctx; (void)this_val;
#endif
    return JS_UNDEFINED;
}

static JSValue js_audio_element_play(JSContext *ctx, JSValueConst this_val,
                                     int, JSValueConst *) {
#ifdef VITA
    int id = audioElementStreamId(ctx, this_val);
    if (id <= 0) {
        js_audio_element_load(ctx, this_val, 0, nullptr);
        id = audioElementStreamId(ctx, this_val);
    }
    if (id <= 0) return JS_UNDEFINED;

    JSValue loopV = JS_GetPropertyStr(ctx, this_val, "loop");
    const bool loop = JS_ToBool(ctx, loopV) == 1;
    JS_FreeValue(ctx, loopV);
    JSValue mutedV = JS_GetPropertyStr(ctx, this_val, "muted");
    const bool muted = JS_ToBool(ctx, mutedV) == 1;
    JS_FreeValue(ctx, mutedV);
    const double volume = audioElementVolume(ctx, this_val);
    double offset = 0.0;
    JSValue timeV = JS_GetPropertyStr(ctx, this_val, "currentTime");
    JS_ToFloat64(ctx, &offset, timeV);
    JS_FreeValue(ctx, timeV);
    double rate = 1.0;
    JSValue rateV = JS_GetPropertyStr(ctx, this_val, "playbackRate");
    if (JS_IsNumber(rateV)) JS_ToFloat64(ctx, &rate, rateV);
    JS_FreeValue(ctx, rateV);

    vita_audio::playStream(id, loop, muted ? 0.0f : (float)volume, offset);
    vita_audio::setStreamRate(id, (float)rate);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "paused", JS_FALSE);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "ended", JS_FALSE);
    retainActiveAudioElement(ctx, this_val);
    vlogf("[audio-stream] element play id=%d loop=%d volume=%.3f offset=%.2f\n",
          id, loop ? 1 : 0, muted ? 0.0 : volume, offset);
#else
    (void)ctx; (void)this_val;
#endif
    return JS_UNDEFINED;
}

static JSValue js_audio_element_pause(JSContext *ctx, JSValueConst this_val,
                                      int, JSValueConst *) {
#ifdef VITA
    const int id = audioElementStreamId(ctx, this_val);
    if (id > 0) vita_audio::pauseStream(id);
    JS_SetPropertyStr(ctx, (JSValue)this_val, "paused", JS_TRUE);
    releaseActiveAudioElement(ctx, this_val);
#else
    (void)ctx; (void)this_val;
#endif
    return JS_UNDEFINED;
}

static JSValue js_audio_element_new(JSContext *ctx, JSValueConst,
                                    int, JSValueConst *) {
    installAudioElementClass(ctx);
    JSValue obj = JS_NewObjectClass(ctx, g_audioElementClassId);
    if (JS_IsException(obj)) return obj;
    JS_SetPropertyStr(ctx, obj, "__tagName", JS_NewString(ctx, "audio"));
    JS_SetPropertyStr(ctx, obj, "__streamId", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "src", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, obj, "canPlayType",
        JS_NewCFunction(ctx, js_audio_canPlayType, "canPlayType", 1));
    JS_SetPropertyStr(ctx, obj, "addEventListener",
        JS_NewCFunction(ctx, js_audio_element_add_listener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, obj, "removeEventListener",
        JS_NewCFunction(ctx, js_audio_element_remove_listener, "removeEventListener", 2));
    JS_SetPropertyStr(ctx, obj, "load",
        JS_NewCFunction(ctx, js_audio_element_load, "load", 0));
#ifdef VITA
    JS_SetPropertyStr(ctx, obj, "__loadBgm",
        JS_NewCFunction(ctx, js_audio_bgm_load, "__loadBgm", 0));
#endif
    JS_SetPropertyStr(ctx, obj, "play",
        JS_NewCFunction(ctx, js_audio_element_play, "play", 0));
    JS_SetPropertyStr(ctx, obj, "pause",
        JS_NewCFunction(ctx, js_audio_element_pause, "pause", 0));
    JS_SetPropertyStr(ctx, obj, "dispose", JS_NewCFunction(ctx,
        [](JSContext *c, JSValueConst audio, int, JSValueConst *) {
#ifdef VITA
            JS_SetPropertyStr(c, (JSValue)audio, "__bgmTicket", JS_UNDEFINED);
            vita_audio::closeStream(audioElementStreamId(c, audio));
#endif
            JS_SetOpaque(audio, nullptr);
            JS_SetPropertyStr(c, (JSValue)audio, "__streamId", JS_NewInt32(c, 0));
            JS_SetPropertyStr(c, (JSValue)audio, "paused", JS_TRUE);
            releaseActiveAudioElement(c, audio);
            return JS_UNDEFINED;
        }, "dispose", 0));
    JS_SetPropertyStr(ctx, obj, "volume", JS_NewFloat64(ctx, 1.0));
    JS_SetPropertyStr(ctx, obj, "muted", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "currentTime", JS_NewFloat64(ctx, 0.0));
    JS_SetPropertyStr(ctx, obj, "duration", JS_NewFloat64(ctx, 0.0));
    JS_SetPropertyStr(ctx, obj, "playbackRate", JS_NewFloat64(ctx, 1.0));
    JS_SetPropertyStr(ctx, obj, "defaultPlaybackRate", JS_NewFloat64(ctx, 1.0));
    JS_SetPropertyStr(ctx, obj, "loop", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "paused", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "ended", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "readyState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "networkState", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, obj, "autoplay", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "preservesPitch", JS_FALSE);
    return obj;
}

static void pumpNativeAudioElements(JSContext *ctx) {
#ifdef VITA
    for (size_t i = 0; i < g_activeAudioElements.size();) {
        JSValue elem = g_activeAudioElements[i];
        const int id = audioElementStreamId(ctx, elem);
        if (id <= 0) {
            JS_FreeValue(ctx, elem);
            g_activeAudioElements.erase(g_activeAudioElements.begin() + i);
            continue;
        }

        JSValue loopV = JS_GetPropertyStr(ctx, elem, "loop");
        const bool loop = JS_ToBool(ctx, loopV) == 1;
        JS_FreeValue(ctx, loopV);
        JSValue mutedV = JS_GetPropertyStr(ctx, elem, "muted");
        const bool muted = JS_ToBool(ctx, mutedV) == 1;
        JS_FreeValue(ctx, mutedV);
        const double volume = audioElementVolume(ctx, elem);
        double rate = 1.0;
        JSValue rateV = JS_GetPropertyStr(ctx, elem, "playbackRate");
        if (JS_IsNumber(rateV)) JS_ToFloat64(ctx, &rate, rateV);
        JS_FreeValue(ctx, rateV);

        vita_audio::setStreamLoop(id, loop);
        vita_audio::setStreamVolume(id, muted ? 0.0f : (float)volume);
        vita_audio::setStreamRate(id, (float)rate);
        JS_SetPropertyStr(ctx, elem, "currentTime",
                          JS_NewFloat64(ctx, vita_audio::streamPosition(id)));

        if (!vita_audio::streamIsPlaying(id)) {
            // Remove from the active vector *before* invoking JS. DSE's ended
            // handler can synchronously call stop()->pause(), which otherwise
            // re-enters releaseActiveAudioElement and double-erases this value.
            g_activeAudioElements.erase(g_activeAudioElements.begin() + i);
            JS_SetPropertyStr(ctx, elem, "paused", JS_TRUE);
            JS_SetPropertyStr(ctx, elem, "ended", JS_TRUE);
            callAudioElementHandler(ctx, elem, "ended");
            JS_FreeValue(ctx, elem);
            continue;
        }
        ++i;
    }
#else
    (void)ctx;
#endif
}

// ---- audio: real playback (BGM port output, stb_vorbis decode) --------------
#ifdef VITA
static JSClassID g_audioBufferClassId;

static void installAudioBufferClass(JSContext *ctx) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    if (!g_audioBufferClassId) JS_NewClassID(&g_audioBufferClassId);
    if (!JS_IsRegisteredClass(rt, g_audioBufferClassId)) {
        JSClassDef def = {"AudioBuffer", [](JSRuntime *, JSValue value) {
            const int id = (int)(intptr_t)JS_GetOpaque(value, g_audioBufferClassId);
            if (id) vita_audio::freeBuffer(id);
        }, nullptr, nullptr, nullptr};
        JS_NewClass(rt, g_audioBufferClassId, &def);
    }
    // Class prototypes belong to the context, even when the runtime already
    // registered the class. Preserve ordinary Object methods on each wrapper.
    JS_SetClassProto(ctx, g_audioBufferClassId, JS_NewObject(ctx));
}
#endif

// Takes the native owner acquired by createBuffer/createEmptyBuffer, including
// on JS allocation failure. The finalizer releases only that owner, not voices.
static JSValue newAudioBuffer(JSContext *ctx, int id) {
#ifdef VITA
    JSValue buffer = JS_NewObjectClass(ctx, g_audioBufferClassId);
    if (JS_IsException(buffer)) {
        if (id) vita_audio::freeBuffer(id);
    } else {
        JS_SetOpaque(buffer, (void *)(intptr_t)id);
    }
    return buffer;
#else
    (void)id;
    return JS_NewObject(ctx);
#endif
}

static int audioBufferIdOf(JSContext *ctx, JSValueConst buffer) {
#ifdef VITA
    (void)ctx;
    return (int)(intptr_t)JS_GetOpaque(buffer, g_audioBufferClassId);
#else
    int32_t id = 0;
    JSValue value = JS_GetPropertyStr(ctx, buffer, "__bufferId");
    JS_ToInt32(ctx, &id, value);
    JS_FreeValue(ctx, value);
    return id;
#endif
}

static JSValue js_source_start(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv);
static JSValue js_source_stop(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv);
static JSValue js_node_connect(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv);
static JSValue js_node_disconnect(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv);
static JSValue makeAudioParam(JSContext *ctx, double initialValue);

static JSValue js_create_buffer_source(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    // Fresh node per call: MV does context.createBufferSource() every time.
    JSValue src = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, src, "buffer", JS_NULL);
    JS_SetPropertyStr(ctx, src, "loop", JS_FALSE);
    JS_SetPropertyStr(ctx, src, "__voiceId", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, src, "connect", JS_NewCFunction(ctx, js_node_connect, "connect", 1));
    JS_SetPropertyStr(ctx, src, "disconnect", JS_NewCFunction(ctx, js_node_disconnect, "disconnect", 1));
    JS_SetPropertyStr(ctx, src, "start", JS_NewCFunction(ctx, js_source_start, "start", 3));
    JS_SetPropertyStr(ctx, src, "stop", JS_NewCFunction(ctx, js_source_stop, "stop", 1));
    JS_SetPropertyStr(ctx, src, "gain", makeAudioParam(ctx, 1.0));
    // playbackRate is an AudioParam (the streaming plugin calls
    // setValueAtTime on it per chunk); a bare number throws.
    JS_SetPropertyStr(ctx, src, "playbackRate", makeAudioParam(ctx, 1.0));
    return src;
}

#ifdef VITA
// Background audio decode worker: moves stb_vorbis OGG decoding off the main
// thread so SE loads (footsteps, doors, horror chords, battle SFX) never stall
// gameplay frames. Already-cached OGGs resolve synchronously in <0.1 ms.
struct BgAudioJob {
    int ticket = 0;
    JSValue element = JS_UNDEFINED;
    std::string src;
    host::VorbisOpen vorbis;
    std::vector<uint8_t> encoded;
    JSValue onSuccess = JS_UNDEFINED;
    JSValue onError = JS_UNDEFINED;
    JSValue resolve = JS_UNDEFINED;
    JSValue reject = JS_UNDEFINED;
    int bufferId = 0;
    double duration = 0.0;
    uint64_t decodeUs = 0;
};
static SceUID g_bgAudMu = -1;
static SceUID g_bgAudSema = -1;
static std::deque<BgAudioJob *> g_bgAudPending;
static std::deque<BgAudioJob *> g_bgAudDone;
static bool g_bgAudStarted = false;
static int g_pendingBgm = 0; // JS thread only

static void *bgAudioWorkerEntry(void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 175);
    for (;;) {
        if (g_bgAudSema >= 0) sceKernelWaitSema(g_bgAudSema, 1, nullptr);
        else sceKernelDelayThread(5000);
        BgAudioJob *job = nullptr;
        sceKernelLockMutex(g_bgAudMu, 1, nullptr);
        if (!g_bgAudPending.empty()) {
            job = g_bgAudPending.front();
            g_bgAudPending.pop_front();
        }
        sceKernelUnlockMutex(g_bgAudMu, 1);
        if (!job) continue;
        const uint64_t t0 = timerNowUs();
        if (job->ticket) {
            vita_audio::prepareStream(job->vorbis);
        } else {
            job->bufferId = vita_audio::createBuffer(job->encoded.data(), job->encoded.size());
            if (job->bufferId > 0) job->duration = vita_audio::bufferDuration(job->bufferId);
        }
        job->decodeUs = timerNowUs() - t0;
        std::vector<uint8_t>().swap(job->encoded);
        sceKernelLockMutex(g_bgAudMu, 1, nullptr);
        g_bgAudDone.push_back(job);
        sceKernelUnlockMutex(g_bgAudMu, 1);
    }
    return nullptr;
}

static void ensureBgAudioWorker() {
    if (g_bgAudStarted) return;
    g_bgAudStarted = true;
    g_bgAudMu = sceKernelCreateMutex("bgaud_mu", 0, 0, nullptr);
    g_bgAudSema = sceKernelCreateSema("bgaud_sem", 0, 0, 4096, nullptr);
    pthread_t th{};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    const int rc = pthread_create(&th, &attr, bgAudioWorkerEntry, nullptr);
    pthread_attr_destroy(&attr);
    if (rc == 0 && g_bgAudMu >= 0 && g_bgAudSema >= 0) {
        pthread_detach(th);
        vlogf("[audio-async] background OGG decode worker started (mu=0x%x sem=0x%x)\n",
              (unsigned)g_bgAudMu, (unsigned)g_bgAudSema);
    } else {
        g_bgAudStarted = false;
    }
}

// Called only for a fresh Audio object by the stock WebAudio BGM shim.
// Other audio elements retain their synchronous load() contract.
static JSValue js_audio_bgm_load(JSContext *ctx, JSValueConst elem, int, JSValueConst *) {
    if (g_pendingBgm >= 2 || audioElementStreamId(ctx, elem)) return JS_FALSE;
    ensureBgAudioWorker();
    if (!g_bgAudStarted) return JS_FALSE;
    BgAudioJob *job = new (std::nothrow) BgAudioJob();
    if (!job) return JS_FALSE;
    JSValue src = JS_GetPropertyStr(ctx, elem, "src");
    job->src = toStr(ctx, src);
    JS_FreeValue(ctx, src);
    if (!job->vorbis.capture(job->src)) {
        delete job;
        return JS_FALSE;
    }
    static int nextTicket = 0;
    if (nextTicket == 0x7fffffff) nextTicket = 0;
    job->ticket = ++nextTicket;
    JS_SetPropertyStr(ctx, (JSValue)elem, "__bgmTicket", JS_NewInt32(ctx, job->ticket));
    job->element = JS_DupValue(ctx, elem);
    ++g_pendingBgm;
    sceKernelLockMutex(g_bgAudMu, 1, nullptr);
    g_bgAudPending.push_back(job);
    sceKernelUnlockMutex(g_bgAudMu, 1);
    sceKernelSignalSema(g_bgAudSema, 1);
    return JS_TRUE;
}

static void finishBgmJob(JSContext *ctx, BgAudioJob *job) {
    --g_pendingBgm;
    JSValue elem = job->element;
    JSValue val = JS_GetPropertyStr(ctx, elem, "__bgmTicket");
    int32_t ticket = 0;
    if (JS_IsNumber(val)) JS_ToInt32(ctx, &ticket, val);
    JS_FreeValue(ctx, val);
    JSValue src = JS_GetPropertyStr(ctx, elem, "src");
    const bool current = ticket == job->ticket && toStr(ctx, src) == job->src;
    JS_FreeValue(ctx, src);
    if (current) {
        JS_SetPropertyStr(ctx, elem, "__bgmTicket", JS_UNDEFINED);
        if (job->vorbis.decoder) {
            vita_audio::StreamInfo info;
            const uint64_t start = timerNowUs();
            const int id = vita_audio::finishStream(job->vorbis, job->src, &info);
            vlogf("[audio-async] BGM %s worker=%.1fms admit=%.1fms id=%d\n",
                  job->src.c_str(), job->decodeUs / 1000.0, (timerNowUs()-start)/1000.0, id);
            publishAudioStream(ctx, elem, job->src, id, info);
        } else {
            // Retain the original fallback for MP3 data with a Vorbis extension.
            js_audio_element_load(ctx, elem, 0, nullptr);
        }
    }
    JS_FreeValue(ctx, elem);
}

static void pumpBgAudioJobs(JSContext *ctx) {
    if (!g_bgAudStarted) return;
    for (;;) {
        BgAudioJob *job = nullptr;
        sceKernelLockMutex(g_bgAudMu, 1, nullptr);
        if (!g_bgAudDone.empty()) {
            job = g_bgAudDone.front();
            g_bgAudDone.pop_front();
        }
        sceKernelUnlockMutex(g_bgAudMu, 1);
        if (!job) break;
        if (job->ticket) {
            finishBgmJob(ctx, job);
            delete job;
            continue;
        }
        vlogf("[audio-async] decodeAudioData -> buffer %d (%.2fs, offthread=%.1fms)\n",
              job->bufferId, job->duration, job->decodeUs / 1000.0);
        if (job->bufferId > 0) {
            JSValue buf = newAudioBuffer(ctx, job->bufferId);
            if (!JS_IsException(buf)) {
                JS_SetPropertyStr(ctx, buf, "__bufferId", JS_NewInt32(ctx, job->bufferId));
                JS_SetPropertyStr(ctx, buf, "duration", JS_NewFloat64(ctx, job->duration));
                if (JS_IsFunction(ctx, job->onSuccess)) {
                    JSValue r = JS_Call(ctx, job->onSuccess, JS_UNDEFINED, 1, &buf);
                    if (JS_IsException(r)) {
                        JSValue exc = JS_GetException(ctx);
                        vlogf("[audio-async] onSuccess threw: %s\n", toStr(ctx, exc).c_str());
                        JS_FreeValue(ctx, exc);
                    }
                    JS_FreeValue(ctx, r);
                }
                if (JS_IsFunction(ctx, job->resolve)) {
                    JSValue r = JS_Call(ctx, job->resolve, JS_UNDEFINED, 1, &buf);
                    JS_FreeValue(ctx, r);
                }
                JS_FreeValue(ctx, buf);
            } else {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
                vita_audio::freeBuffer(job->bufferId);
            }
        } else {
            JSValue error = JS_NewError(ctx);
            JS_SetPropertyStr(ctx, error, "message", JS_NewString(ctx, "audio decode failed"));
            if (JS_IsFunction(ctx, job->onError)) {
                JSValue r = JS_Call(ctx, job->onError, JS_UNDEFINED, 1, &error);
                JS_FreeValue(ctx, r);
            }
            if (JS_IsFunction(ctx, job->reject)) {
                JSValue r = JS_Call(ctx, job->reject, JS_UNDEFINED, 1, &error);
                JS_FreeValue(ctx, r);
            }
            JS_FreeValue(ctx, error);
        }
        JS_FreeValue(ctx, job->onSuccess);
        JS_FreeValue(ctx, job->onError);
        JS_FreeValue(ctx, job->resolve);
        JS_FreeValue(ctx, job->reject);
        delete job;
    }
}
#endif

static JSValue js_decode_audio_data(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int id = 0;
    double duration = 0.0;
#ifdef VITA
    if (argc >= 1) {
        size_t len = 0;
        uint8_t *data = JS_GetArrayBuffer(ctx, &len, argv[0]);
        if (data && len > 0) {
            if (vita_audio::init()) {
                id = vita_audio::findCachedBuffer(data, len);
                if (id > 0) {
                    duration = vita_audio::bufferDuration(id);
                } else {
                    ensureBgAudioWorker();
                    if (g_bgAudStarted) {
                        JSValue resolvers[2] = { JS_UNDEFINED, JS_UNDEFINED };
                        JSValue promise = JS_NewPromiseCapability(ctx, resolvers);
                        if (JS_IsException(promise)) return promise;
                        BgAudioJob *job = new BgAudioJob();
                        job->encoded.assign(data, data + len);
                        if (argc >= 2 && JS_IsFunction(ctx, argv[1]))
                            job->onSuccess = JS_DupValue(ctx, argv[1]);
                        if (argc >= 3 && JS_IsFunction(ctx, argv[2]))
                            job->onError = JS_DupValue(ctx, argv[2]);
                        job->resolve = resolvers[0];
                        job->reject = resolvers[1];
                        sceKernelLockMutex(g_bgAudMu, 1, nullptr);
                        g_bgAudPending.push_back(job);
                        sceKernelUnlockMutex(g_bgAudMu, 1);
                        sceKernelSignalSema(g_bgAudSema, 1);
                        return promise;
                    }
                    id = vita_audio::createBuffer(data, len);
                    if (id > 0) duration = vita_audio::bufferDuration(id);
                }
            }
        } else {
            vlogf("[audio] decodeAudioData: no ArrayBuffer bytes (argc=%d)\n", argc);
        }
    }
#else
    duration = 1.0;
#endif
    JSValue buf = newAudioBuffer(ctx, id);
    if (JS_IsException(buf)) return buf;
    JS_SetPropertyStr(ctx, buf, "__bufferId", JS_NewInt32(ctx, id));
    JS_SetPropertyStr(ctx, buf, "duration", JS_NewFloat64(ctx, duration));
    vlogf("[audio] decodeAudioData -> buffer %d (%.2fs)\n", id, duration);
    // RPG Maker MZ calls decodeAudioData(bytes).then(onDecode). The former
    // callback-only stub returned undefined, causing a TypeError on every SE
    // and leaking decoded PCM that the game never received. Resolve a genuine
    // QuickJS Promise with the same native-backed AudioBuffer object. Preserve
    // the legacy success callback when provided by an MV plugin.
    JSValue resolvers[2] = { JS_UNDEFINED, JS_UNDEFINED };
    JSValue promise = JS_NewPromiseCapability(ctx, resolvers);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, buf);
        return promise;
    }
    if (id > 0) {
        if (argc >= 2 && JS_IsFunction(ctx, argv[1])) {
            JSValue result = JS_Call(ctx, argv[1], JS_UNDEFINED, 1, &buf);
            JS_FreeValue(ctx, result);
        }
        JSValue result = JS_Call(ctx, resolvers[0], JS_UNDEFINED, 1, &buf);
        JS_FreeValue(ctx, result);
    } else {
        JSValue error = JS_NewError(ctx);
        JS_SetPropertyStr(ctx, error, "message", JS_NewString(ctx, "audio decode failed"));
        if (argc >= 3 && JS_IsFunction(ctx, argv[2])) {
            JSValue result = JS_Call(ctx, argv[2], JS_UNDEFINED, 1, &error);
            JS_FreeValue(ctx, result);
        }
        JSValue result = JS_Call(ctx, resolvers[1], JS_UNDEFINED, 1, &error);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, error);
    }
    JS_FreeValue(ctx, resolvers[0]);
    JS_FreeValue(ctx, resolvers[1]);
    JS_FreeValue(ctx, buf);
    return promise;
}

// ---------------------------------------------------------------- WebAudio graph
// AudioStreaming.js decodes ogg in JS (stbvorbis) and builds AudioBuffers through
// the graph: createBuffer -> copyToChannel -> createBufferSource -> connect chain.
// Without these the game's decode callback throws inside a promise and audio is
// silent with nothing in the log.
#define STB_VORBIS_HEADER_ONLY
#include "../third_party/stb/stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

// Native fast path for the stbvorbis-stream decode protocol. The scripted
// asm.js decoder needs ~15 s per 64 KiB chunk on this CPU, which starves boot.
// This keeps the exact inCallback/outCallback protocol (accumulate chunks,
// emit whole-track PCM, then eof) but decodes once in C: milliseconds.
// Game-agnostic: it keys on the stbvorbis library entry point, not any game.
static uint8_t *tryGetBuffer(JSContext *ctx, size_t *plen, JSValueConst v);
static bool appendChunkBytes(JSContext *ctx, JSValueConst part,
                             std::vector<uint8_t> &out) {
    // Typed-array views first: a view may cover only part of its buffer
    // (decrypters return new Uint8Array(buf, headerLength)), and taking the
    // whole backing store would put the header back in front of the data.
    JSValue buf = JS_GetPropertyStr(ctx, part, "buffer");
    if (!JS_IsObject(buf)) {
        JS_FreeValue(ctx, buf);
        size_t len = 0;
        uint8_t *data = tryGetBuffer(ctx, &len, part);
        if (data && len > 0) {
            out.insert(out.end(), data, data + len);
            return true;
        }
        return false;
    }
    size_t blen = 0;
    uint8_t *bdata = tryGetBuffer(ctx, &blen, buf);
    JSValue offV = JS_GetPropertyStr(ctx, part, "byteOffset");
    JSValue lenV = JS_GetPropertyStr(ctx, part, "byteLength");
    uint32_t off = 0, n = 0;
    JS_ToUint32(ctx, &off, offV);
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, offV);
    JS_FreeValue(ctx, lenV);
    bool ok = false;
    if (bdata && n > 0 && (size_t)off + n <= blen) {
        out.insert(out.end(), bdata + off, bdata + off + n);
        ok = true;
    }
    JS_FreeValue(ctx, buf);
    return ok;
}

static JSValue js_native_vorbis_decode(JSContext *ctx, JSValueConst,
                                       int argc, JSValueConst *argv) {
    JSValue result = JS_NewObject(ctx);
    if (argc < 1 || !JS_IsArray(ctx, argv[0])) {
        JS_SetPropertyStr(ctx, result, "error", JS_NewString(ctx, "no chunks"));
        return result;
    }
    JSValue lenV = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < n; i++) {
        JSValue part = JS_GetPropertyUint32(ctx, argv[0], i);
        appendChunkBytes(ctx, part, bytes);
        JS_FreeValue(ctx, part);
        if (bytes.size() > (size_t)64 * 1024 * 1024) break;
    }
    int channels = 0, rate = 0;
    short *decoded = nullptr;
    int frames = 0;
    if (!bytes.empty() && bytes.size() <= (size_t)64 * 1024 * 1024) {
        frames = stb_vorbis_decode_memory(bytes.data(), (int)bytes.size(),
                                          &channels, &rate, &decoded);
    }
    if (frames <= 0 || !decoded || channels < 1 || channels > 8) {
        if (decoded) free(decoded);
        JS_SetPropertyStr(ctx, result, "error", JS_NewString(ctx, "decode failed"));
        vlogf("[audio] native decode %u bytes failed\n", (unsigned)bytes.size());
        return result;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue f32ctor = JS_GetPropertyStr(ctx, global, "Float32Array");
    JS_FreeValue(ctx, global);
    JSValue data = JS_NewArray(ctx);
    bool ok = !JS_IsException(data) && JS_IsFunction(ctx, f32ctor);
    for (int ch = 0; ok && ch < channels; ch++) {
        std::vector<float> chan((size_t)frames);
        for (int f = 0; f < frames; f++)
            chan[f] = (float)decoded[(size_t)f * channels + ch] / 32768.0f;
        JSValue ab = JS_NewArrayBufferCopy(
            ctx, (const uint8_t *)chan.data(), (size_t)frames * sizeof(float));
        // Constructor call (not plain call): typed arrays require new.
        JSValue argv[1] = { ab };
        JSValue arr = JS_CallConstructor(ctx, f32ctor, 1, argv);
        JS_FreeValue(ctx, ab);
        if (JS_IsException(arr)) {
            ok = false;
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            JS_SetPropertyUint32(ctx, data, (uint32_t)ch, arr);
        }
    }
    free(decoded);
    JS_FreeValue(ctx, f32ctor);
    if (!ok) {
        JS_FreeValue(ctx, data);
        JS_FreeValue(ctx, result);
        result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "error", JS_NewString(ctx, "output failed"));
        return result;
    }
    JS_SetPropertyStr(ctx, result, "channels", JS_NewInt32(ctx, channels));
    JS_SetPropertyStr(ctx, result, "sampleRate", JS_NewInt32(ctx, rate));
    JS_SetPropertyStr(ctx, result, "frames", JS_NewInt32(ctx, frames));
    JS_SetPropertyStr(ctx, result, "data", data);
    vlogf("[audio] native decode %u bytes -> %dch %dHz %d frames\n",
          (unsigned)bytes.size(), channels, rate, frames);
    return result;
}
// Chunked native Ogg decode for streaming plugins (AudioStreaming). The whole-
// track decode above needs one block for the full song as 16-bit samples plus
// a full float copy; a 1.5 MB BGM in The Coffin of Andy and Leyley failed it,
// and the scripted fallback then filled the heap. Here the compressed bytes
// stay in C and each read returns about a second of float samples.
struct NativeVorbisStream {
    std::vector<uint8_t> bytes;
    stb_vorbis *v = nullptr;
    int channels = 0, rate = 0;
};
static std::map<int, NativeVorbisStream *> g_vorbisStreams;
static int g_vorbisNextId = 1;

static void closeVorbisStream(int id) {
    auto it = g_vorbisStreams.find(id);
    if (it == g_vorbisStreams.end()) return;
    if (it->second->v) stb_vorbis_close(it->second->v);
    delete it->second;
    g_vorbisStreams.erase(it);
}

// __nativeVorbisOpen(chunks) -> handle (> 0) or {error}
static JSValue js_native_vorbis_open(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    auto fail = [&](const char *why) {
        JSValue r = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, why));
        return r;
    };
    if (argc < 1 || !JS_IsArray(ctx, argv[0])) return fail("no chunks");
    JSValue lenV = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    NativeVorbisStream *st = new (std::nothrow) NativeVorbisStream();
    if (!st) return fail("no memory");
    try {
        for (uint32_t i = 0; i < n; i++) {
            JSValue part = JS_GetPropertyUint32(ctx, argv[0], i);
            appendChunkBytes(ctx, part, st->bytes);
            JS_FreeValue(ctx, part);
        }
    } catch (...) {
        delete st;
        return fail("no memory");
    }
    int err = 0;
    if (!st->bytes.empty())
        st->v = stb_vorbis_open_memory(st->bytes.data(), (int)st->bytes.size(), &err, nullptr);
    if (!st->v) {
        const uint8_t *b = st->bytes.data();
        vlogf("[audio] native stream open failed err=%d bytes=%u head=%02x%02x%02x%02x\n", err,
              (unsigned)st->bytes.size(), st->bytes.size() > 0 ? b[0] : 0,
              st->bytes.size() > 1 ? b[1] : 0, st->bytes.size() > 2 ? b[2] : 0,
              st->bytes.size() > 3 ? b[3] : 0);
        delete st;
        return fail("open failed");
    }
    stb_vorbis_info info = stb_vorbis_get_info(st->v);
    st->channels = info.channels;
    st->rate = (int)info.sample_rate;
    if (st->channels < 1 || st->channels > 8) {
        stb_vorbis_close(st->v);
        delete st;
        return fail("bad channels");
    }
    const int id = g_vorbisNextId++;
    g_vorbisStreams[id] = st;
    vlogf("[audio] native stream open id=%d %u bytes %dch %dHz\n", id,
          (unsigned)st->bytes.size(), st->channels, st->rate);
    return JS_NewInt32(ctx, id);
}

// Memory-backed native streams for long songs that a plugin decrypts in JS
// (AudioStreaming.js). The mixer thread decodes them, so playback does not
// depend on the game frame rate and no whole-song PCM is kept.
// __nativeStreamOpenBytes(chunks, label) -> {id, duration, sampleRate,
// loopStart, loopLength} (seconds) or null.
static JSValue js_native_stream_open_bytes(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
#ifdef VITA
    if (argc < 1 || !JS_IsArray(ctx, argv[0])) return JS_NULL;
    std::string label = argc >= 2 ? toStr(ctx, argv[1]) : std::string("memory");
    JSValue lenV = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    std::vector<uint8_t> bytes;
    try {
        for (uint32_t i = 0; i < n; i++) {
            JSValue part = JS_GetPropertyUint32(ctx, argv[0], i);
            appendChunkBytes(ctx, part, bytes);
            JS_FreeValue(ctx, part);
        }
    } catch (...) { return JS_NULL; }
    vita_audio::StreamInfo info;
    const int id = vita_audio::createMemoryStream(std::move(bytes), label, &info);
    if (id <= 0) return JS_NULL;
    JSValue r = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, r, "id", JS_NewInt32(ctx, id));
    JS_SetPropertyStr(ctx, r, "duration", JS_NewFloat64(ctx, info.duration));
    JS_SetPropertyStr(ctx, r, "sampleRate", JS_NewInt32(ctx, info.sampleRate));
    const double rate = info.sampleRate > 0 ? (double)info.sampleRate : 1.0;
    JS_SetPropertyStr(ctx, r, "loopStart", JS_NewFloat64(ctx, info.loopStartFrame / rate));
    JS_SetPropertyStr(ctx, r, "loopLength", JS_NewFloat64(ctx, info.loopLengthFrames / rate));
    return r;
#else
    (void)ctx; (void)argc; (void)argv;
    return JS_NULL;
#endif
}

// __nativeStreamCtl(op, id, a, b, c): one entry point for the small controls.
// op: 0 play(loop=a, volume=b, offset=c), 1 stop, 2 volume(a), 3 position,
// 4 isPlaying, 5 close.
static JSValue js_native_stream_ctl(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int32_t op = -1, id = 0;
    double a = 0, b = 0, c = 0;
    if (argc >= 1) JS_ToInt32(ctx, &op, argv[0]);
    if (argc >= 2) JS_ToInt32(ctx, &id, argv[1]);
    if (argc >= 3) JS_ToFloat64(ctx, &a, argv[2]);
    if (argc >= 4) JS_ToFloat64(ctx, &b, argv[3]);
    if (argc >= 5) JS_ToFloat64(ctx, &c, argv[4]);
#ifdef VITA
    switch (op) {
    case 0: vita_audio::playStream(id, a != 0, (float)b, c); return JS_UNDEFINED;
    case 1: vita_audio::stopStream(id); return JS_UNDEFINED;
    case 2: vita_audio::setStreamVolume(id, (float)a); return JS_UNDEFINED;
    case 3: return JS_NewFloat64(ctx, vita_audio::streamPosition(id));
    case 4: return JS_NewBool(ctx, vita_audio::streamIsPlaying(id));
    case 5: vita_audio::closeStream(id); return JS_UNDEFINED;
    default: break;
    }
#else
    (void)id; (void)a; (void)b; (void)c;
#endif
    return op == 3 ? JS_NewFloat64(ctx, 0) : (op == 4 ? JS_FALSE : JS_UNDEFINED);
}

// __nativeVorbisRead(handle, maxFrames) -> {data:[Float32Array..], sampleRate}
// or null at the end (the handle is closed then).
static JSValue js_native_vorbis_read(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int32_t id = 0, maxFrames = 44100;
    if (argc >= 1) JS_ToInt32(ctx, &id, argv[0]);
    if (argc >= 2) JS_ToInt32(ctx, &maxFrames, argv[1]);
    if (maxFrames < 1024) maxFrames = 1024;
    if (maxFrames > 441000) maxFrames = 441000;
    auto it = g_vorbisStreams.find(id);
    if (it == g_vorbisStreams.end()) return JS_NULL;
    NativeVorbisStream *st = it->second;
    std::vector<std::vector<float>> chans;
    std::vector<float *> ptrs;
    try {
        chans.assign((size_t)st->channels, std::vector<float>((size_t)maxFrames));
    } catch (...) {
        JSValue r = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, "no memory"));
        return r;
    }
    for (auto &c : chans) ptrs.push_back(c.data());
    int got = 0;
    while (got < maxFrames) {
        std::vector<float *> at;
        for (auto *p : ptrs) at.push_back(p + got);
        const int k = stb_vorbis_get_samples_float(st->v, st->channels, at.data(), maxFrames - got);
        if (k <= 0) break;
        got += k;
    }
    if (got <= 0) {
        closeVorbisStream(id);
        return JS_NULL;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue f32ctor = JS_GetPropertyStr(ctx, global, "Float32Array");
    JS_FreeValue(ctx, global);
    JSValue data = JS_NewArray(ctx);
    for (int ch = 0; ch < st->channels; ch++) {
        JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t *)chans[ch].data(),
                                           (size_t)got * sizeof(float));
        JSValue a1[1] = {ab};
        JSValue arr = JS_CallConstructor(ctx, f32ctor, 1, a1);
        JS_FreeValue(ctx, ab);
        if (JS_IsException(arr)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            JS_FreeValue(ctx, data);
            JS_FreeValue(ctx, f32ctor);
            JSValue r = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, "output failed"));
            return r;
        }
        JS_SetPropertyUint32(ctx, data, (uint32_t)ch, arr);
    }
    JS_FreeValue(ctx, f32ctor);
    JSValue r = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, r, "data", data);
    JS_SetPropertyStr(ctx, r, "sampleRate", JS_NewInt32(ctx, st->rate));
    return r;
}

static JSValue js_native_vorbis_close(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    int32_t id = 0;
    if (argc >= 1) JS_ToInt32(ctx, &id, argv[0]);
    closeVorbisStream(id);
    return JS_UNDEFINED;
}

static JSValue js_node_connect(JSContext *ctx, JSValueConst thisV, int argc,
                               JSValueConst *argv) {
    if (argc >= 1) {
        // Volume chain: remember the downstream node so a gain value set on any
        // node in the chain can still reach the mixer's master volume.
        JS_SetPropertyStr(ctx, (JSValue)thisV, "__out", JS_DupValue(ctx, argv[0]));
        JSValue v = JS_GetPropertyStr(ctx, (JSValue)thisV, "value");
        double vol = 0;
        if (JS_ToFloat64(ctx, &vol, v) == 0 && vol >= 0.0) {
            JS_SetPropertyStr(ctx, argv[0], "__gainFromUpstream", JS_NewFloat64(ctx, vol));
        }
        JS_FreeValue(ctx, v);
    }
    return JS_UNDEFINED;
}

static JSValue js_node_disconnect(JSContext *ctx, JSValueConst thisV, int,
                                  JSValueConst *) {
    JS_SetPropertyStr(ctx, (JSValue)thisV, "__out", JS_NULL);
    return JS_UNDEFINED;
}

static JSValue js_audio_param_set_at(JSContext *ctx, JSValueConst thisV, int argc,
                                     JSValueConst *argv) {
    if (argc >= 1) {
        double v = 0.0;
        if (JS_ToFloat64(ctx, &v, argv[0]) == 0) {
            const double now = audioContextNowSec();
            double t = now;
            if (argc >= 2 && JS_IsNumber(argv[1])) JS_ToFloat64(ctx, &t, argv[1]);
            if (t <= now + 0.001) {
                JS_SetPropertyStr(ctx, (JSValue)thisV, "value", JS_NewFloat64(ctx, v));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, v));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 0));
            } else {
                const double v0 = evalAudioParam(ctx, thisV, now);
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 1));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT0", JS_NewFloat64(ctx, now));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT1", JS_NewFloat64(ctx, t));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV0", JS_NewFloat64(ctx, v0));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV1", JS_NewFloat64(ctx, v));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, v0));
            }
        }
    }
    return JS_DupValue(ctx, thisV);
}

static JSValue js_audio_param_ramp_impl(JSContext *ctx, JSValueConst thisV, int argc,
                                        JSValueConst *argv, int mode) {
    if (argc >= 1) {
        double v1 = 0.0;
        if (JS_ToFloat64(ctx, &v1, argv[0]) == 0) {
            const double now = audioContextNowSec();
            double t1 = now;
            if (argc >= 2 && JS_IsNumber(argv[1])) JS_ToFloat64(ctx, &t1, argv[1]);
            const double v0 = evalAudioParam(ctx, thisV, now);
            if (t1 <= now + 0.001) {
                JS_SetPropertyStr(ctx, (JSValue)thisV, "value", JS_NewFloat64(ctx, v1));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, v1));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 0));
            } else {
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, mode));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT0", JS_NewFloat64(ctx, now));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT1", JS_NewFloat64(ctx, t1));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV0", JS_NewFloat64(ctx, v0));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV1", JS_NewFloat64(ctx, v1));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, v0));
            }
        }
    }
    return JS_DupValue(ctx, thisV);
}

static JSValue js_audio_param_linear_ramp(JSContext *ctx, JSValueConst thisV, int argc,
                                          JSValueConst *argv) {
    return js_audio_param_ramp_impl(ctx, thisV, argc, argv, 2);
}

static JSValue js_audio_param_exp_ramp(JSContext *ctx, JSValueConst thisV, int argc,
                                       JSValueConst *argv) {
    return js_audio_param_ramp_impl(ctx, thisV, argc, argv, 3);
}

static JSValue js_audio_param_set_target(JSContext *ctx, JSValueConst thisV, int argc,
                                         JSValueConst *argv) {
    if (argc >= 1) {
        double target = 0.0;
        if (JS_ToFloat64(ctx, &target, argv[0]) == 0) {
            const double now = audioContextNowSec();
            double tStart = now, tau = 0.05;
            if (argc >= 2 && JS_IsNumber(argv[1])) JS_ToFloat64(ctx, &tStart, argv[1]);
            if (argc >= 3 && JS_IsNumber(argv[2])) JS_ToFloat64(ctx, &tau, argv[2]);
            if (tau < 0.0) tau = 0.0;
            const double tEnd = std::max(now, tStart) + tau * 3.0;
            const double v0 = evalAudioParam(ctx, thisV, now);
            if (tEnd <= now + 0.001) {
                JS_SetPropertyStr(ctx, (JSValue)thisV, "value", JS_NewFloat64(ctx, target));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, target));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 0));
            } else {
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 2));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT0", JS_NewFloat64(ctx, now));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampT1", JS_NewFloat64(ctx, tEnd));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV0", JS_NewFloat64(ctx, v0));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampV1", JS_NewFloat64(ctx, target));
                JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, v0));
            }
        }
    }
    return JS_DupValue(ctx, thisV);
}

static JSValue js_audio_param_cancel(JSContext *ctx, JSValueConst thisV, int,
                                     JSValueConst *) {
    // Freeze the param at its current evaluated value and drop scheduled ramps.
    // Never overwrite `value` with the cancelTime argument.
    const double now = audioContextNowSec();
    const double cur = evalAudioParam(ctx, thisV, now);
    JS_SetPropertyStr(ctx, (JSValue)thisV, "value", JS_NewFloat64(ctx, cur));
    JS_SetPropertyStr(ctx, (JSValue)thisV, "__lastEvalVal", JS_NewFloat64(ctx, cur));
    JS_SetPropertyStr(ctx, (JSValue)thisV, "__rampMode", JS_NewInt32(ctx, 0));
    return JS_DupValue(ctx, thisV);
}

static JSValue makeAudioParam(JSContext *ctx, double initialValue) {
    JSValue param = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, param, "value", JS_NewFloat64(ctx, initialValue));
    JS_SetPropertyStr(ctx, param, "__lastEvalVal", JS_NewFloat64(ctx, initialValue));
    JS_SetPropertyStr(ctx, param, "__rampMode", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, param, "setValueAtTime",
                      JS_NewCFunction(ctx, js_audio_param_set_at, "setValueAtTime", 2));
    JS_SetPropertyStr(ctx, param, "linearRampToValueAtTime",
                      JS_NewCFunction(ctx, js_audio_param_linear_ramp, "linearRampToValueAtTime", 2));
    JS_SetPropertyStr(ctx, param, "exponentialRampToValueAtTime",
                      JS_NewCFunction(ctx, js_audio_param_exp_ramp, "exponentialRampToValueAtTime", 2));
    JS_SetPropertyStr(ctx, param, "setTargetAtTime",
                      JS_NewCFunction(ctx, js_audio_param_set_target, "setTargetAtTime", 3));
    JS_SetPropertyStr(ctx, param, "cancelScheduledValues",
                      JS_NewCFunction(ctx, js_audio_param_cancel, "cancelScheduledValues", 1));
    JS_SetPropertyStr(ctx, param, "cancelAndHoldAtTime",
                      JS_NewCFunction(ctx, js_audio_param_cancel, "cancelAndHoldAtTime", 1));
    return param;
}

static JSValue js_make_node(JSContext *ctx, const char *kind) {
    JSValue node = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, node, "kind", JS_NewString(ctx, kind));
    JS_SetPropertyStr(ctx, node, "connect",
                      JS_NewCFunction(ctx, js_node_connect, "connect", 1));
    JS_SetPropertyStr(ctx, node, "disconnect",
                      JS_NewCFunction(ctx, js_node_disconnect, "disconnect", 0));
    JS_SetPropertyStr(ctx, node, "channelCount", JS_NewInt32(ctx, 2));
    if (strcmp(kind, "gain") == 0) {
        JS_SetPropertyStr(ctx, node, "gain", makeAudioParam(ctx, 1.0));
    } else if (strcmp(kind, "panner") == 0) {
        JS_SetPropertyStr(ctx, node, "panningModel", JS_NewString(ctx, "equalpower"));
        JS_SetPropertyStr(ctx, node, "positionX", makeAudioParam(ctx, 0.0));
        JS_SetPropertyStr(ctx, node, "positionY", makeAudioParam(ctx, 0.0));
        JS_SetPropertyStr(ctx, node, "positionZ", makeAudioParam(ctx, 0.0));
        // MV's _updatePanner calls setPosition(x, y, z); no 3D stage here.
        JS_SetPropertyStr(ctx, node, "setPosition",
                          JS_NewCFunction(ctx, js_noop, "setPosition", 3));
    }
    // NOTE: source nodes come from js_create_buffer_source (which binds
    // start/stop); no source branch here, to avoid a definition-order reference.
    return node;
}

static JSValue js_buffer_copy_to_channel(JSContext *ctx, JSValueConst thisV, int argc,
                                         JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    JSValue idv = JS_GetPropertyStr(ctx, (JSValue)thisV, "__bufferId");
    int32_t id = 0;
    JS_ToInt32(ctx, &id, idv);
    JS_FreeValue(ctx, idv);
    int32_t channel = 0;
    JS_ToInt32(ctx, &channel, argv[1]);
    size_t len = 0;
    const float *src = nullptr;
    size_t byte_offset = 0, byte_length = 0, bytes_per_element = 0;
    // This quickjs build only exposes the ArrayBuffer-level typed-array accessor,
    // so read the Float32Array through its backing buffer (zero copy).
    JSValue backing = JS_GetTypedArrayBuffer(ctx, argv[0], &byte_offset, &byte_length,
                                             &bytes_per_element);
    if (!JS_IsException(backing) && bytes_per_element == sizeof(float)) {
        size_t ab_len = 0;
        uint8_t *base = JS_GetArrayBuffer(ctx, &ab_len, backing);
        if (base && byte_offset + byte_length <= ab_len) {
            src = (const float *)(base + byte_offset);
            len = byte_length / sizeof(float);
        }
    }
    JS_FreeValue(ctx, backing);
    float *tmp = nullptr;
    if (src) {
        tmp = (float *)src;
    } else {
        JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
        int32_t n = 0;
        JS_ToInt32(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        if (n < 0) n = 0;
        len = (size_t)n;
        tmp = (float *)malloc((len ? len : 1) * sizeof(float));
        if (!tmp) return JS_UNDEFINED;
        for (size_t k = 0; k < len; k++) {
            JSValue e = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)k);
            double d = 0;
            JS_ToFloat64(ctx, &d, e);
            tmp[k] = (float)d;
            JS_FreeValue(ctx, e);
        }
    }
#ifdef VITA
    vita_audio::setChannelFloat((int)id, (int)channel, tmp, (int)len);
#else
    (void)id; (void)channel;
#endif
    if (!src) free(tmp);
    return JS_UNDEFINED;
}

static JSValue js_buffer_get_channel_data(JSContext *ctx, JSValueConst thisV, int argc,
                                          JSValueConst *argv) {
    int32_t channel = 0;
    if (argc >= 1) JS_ToInt32(ctx, &channel, argv[0]);
    JSValue idv = JS_GetPropertyStr(ctx, (JSValue)thisV, "__bufferId");
    int32_t id = 0;
    JS_ToInt32(ctx, &id, idv);
    JS_FreeValue(ctx, idv);
#ifdef VITA
    const int length = vita_audio::bufferLength((int)id);
#else
    const int length = 0;
    (void)id;
#endif
    JSValue arr = JS_UNDEFINED;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "Float32Array");
    if (JS_IsFunction(ctx, ctor)) {
        JSValue largs[1];
        largs[0] = JS_NewInt32(ctx, length > 0 ? length : 0);
        arr = JS_CallConstructor(ctx, ctor, 1, largs);
        JS_FreeValue(ctx, largs[0]);
    }
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, global);
    if (JS_IsException(arr))
        arr = JS_NewArray(ctx);
    (void)channel;  // the interleaved store is written through copyToChannel
    return arr;
}

static JSValue js_context_create_buffer(JSContext *ctx, JSValueConst, int argc,
                                        JSValueConst *argv) {
    int32_t channels = 1, length = 0, rate = 44100;
    if (argc >= 1) JS_ToInt32(ctx, &channels, argv[0]);
    if (argc >= 2) JS_ToInt32(ctx, &length, argv[1]);
    if (argc >= 3) JS_ToInt32(ctx, &rate, argv[2]);
    bool audioReady = true;
    int id = 0;
#ifdef VITA
    vlogf("[audio-init] createBuffer request ch=%d len=%d rate=%d\n",
          (int)channels, (int)length, (int)rate);
    try {
        audioReady = vita_audio::init();
        if (audioReady)
            id = vita_audio::createEmptyBuffer((int)channels, (int)length, (int)rate);
    } catch (...) {
        audioReady = false;
        id = 0;
        vlogf("[audio-init] createBuffer native exception caught\n");
    }
#else
    (void)audioReady;
#endif
#ifdef VITA
    if (!id) return JS_ThrowRangeError(ctx, "AudioBuffer allocation failed or PCM budget exceeded");
#endif
    JSValue buf = newAudioBuffer(ctx, id);
    if (JS_IsException(buf)) return buf;
    JS_SetPropertyStr(ctx, buf, "__bufferId", JS_NewInt32(ctx, id));
    JS_SetPropertyStr(ctx, buf, "length", JS_NewInt32(ctx, length));
    JS_SetPropertyStr(ctx, buf, "sampleRate", JS_NewInt32(ctx, rate));
    JS_SetPropertyStr(ctx, buf, "numberOfChannels", JS_NewInt32(ctx, channels));
    JS_SetPropertyStr(ctx, buf, "duration",
                      JS_NewFloat64(ctx, rate > 0 ? (double)length / rate : 0.0));
    JS_SetPropertyStr(ctx, buf, "copyToChannel",
                      JS_NewCFunction(ctx, js_buffer_copy_to_channel, "copyToChannel", 2));
    JS_SetPropertyStr(ctx, buf, "getChannelData",
                      JS_NewCFunction(ctx, js_buffer_get_channel_data, "getChannelData", 1));
    vlogf("[audio] createBuffer ch=%d len=%d rate=%d -> %d\n", (int)channels, (int)length,
          (int)rate, id);
    return buf;
}

static JSValue js_source_start(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv) {
    JSValue bv = JS_GetPropertyStr(ctx, thisV, "buffer");
    const int bufId = audioBufferIdOf(ctx, bv);
    JS_FreeValue(ctx, bv);
    JSValue lv = JS_GetPropertyStr(ctx, thisV, "loop");
    const bool loop = JS_ToBool(ctx, lv) == 1;
    JS_FreeValue(ctx, lv);

    // Walk connected AudioNode chain (source -> gain -> panner -> masterGain)
    // so WebAudio SE playback honors both per-sound and master volume.
    const double nowSec = audioContextNowSec();
    double vol = 1.0;
    JSValue cur = JS_DupValue(ctx, thisV);
    for (int hop = 0; hop < 6 && JS_IsObject(cur); ++hop) {
        JSValue g = JS_GetPropertyStr(ctx, cur, "gain");
        if (JS_IsObject(g)) vol *= evalAudioParam(ctx, g, nowSec);
        JS_FreeValue(ctx, g);
        JSValue next = JS_GetPropertyStr(ctx, cur, "__out");
        JS_FreeValue(ctx, cur);
        cur = next;
    }
    JS_FreeValue(ctx, cur);
    if (vol < 0.0) vol = 0.0;
    if (vol > 1.0) vol = 1.0;

    int voice = 0;
#ifdef VITA
    if (bufId > 0) vita_audio::playBuffer(bufId, loop, (float)vol, &voice);
#endif
    JS_SetPropertyStr(ctx, thisV, "__voiceId", JS_NewInt32(ctx, voice));
    vlogf("[audio] source start buffer=%d loop=%d vol=%.3f voice=%d\n",
          bufId, loop ? 1 : 0, vol, voice);
    return JS_UNDEFINED;
}

static JSValue js_source_stop(JSContext *ctx, JSValueConst thisV, int argc, JSValueConst *argv) {
    JSValue vv = JS_GetPropertyStr(ctx, thisV, "__voiceId");
    int32_t voice = 0;
    if (JS_ToInt32(ctx, &voice, vv) == 0 && voice > 0) {
#ifdef VITA
        vita_audio::stopVoice((int)voice);
#endif
    }
    JS_FreeValue(ctx, vv);
    return JS_UNDEFINED;
}

static JSValue js_audioContext_new(JSContext *ctx, JSValueConst new_target,
                                   int argc, JSValueConst *argv) {
    bool outputReady = true;
#ifdef VITA
    vlogf("[audio-init] AudioContext ctor begin\n");
    try {
        outputReady = vita_audio::init();
    } catch (...) {
        outputReady = false;
        vlogf("[audio-init] AudioContext native exception caught\n");
    }
    vlogf("[audio-init] AudioContext ctor end ready=%d\n", outputReady ? 1 : 0);
#endif
    JSValue obj = JS_NewObject(ctx);
    if (!g_audioCtxStartUs) g_audioCtxStartUs = timerNowUs();
    {
        JSAtom ctAtom = JS_NewAtom(ctx, "currentTime");
        JSValue ctGetter = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            const uint64_t now = timerNowUs();
            const double sec = now >= g_audioCtxStartUs ? (now - g_audioCtxStartUs) / 1e6 : 0.0;
            return JS_NewFloat64(c2, sec);
        }, "get currentTime", 0);
        JS_DefinePropertyGetSet(ctx, obj, ctAtom, ctGetter, JS_UNDEFINED,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
        JS_FreeAtom(ctx, ctAtom);
    }
    JS_SetPropertyStr(ctx, obj, "sampleRate", JS_NewInt32(ctx, 44100));
    JS_SetPropertyStr(ctx, obj, "state",
                      JS_NewString(ctx, outputReady ? "running" : "suspended"));
    JS_SetPropertyStr(ctx, obj, "destination", js_make_node(ctx, "destination"));

    JSValue makeNode = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
        JSValue node = JS_NewObject(c2);
        JSValue param = JS_NewObject(c2);
        JS_SetPropertyStr(c2, param, "setValueAtTime", JS_NewCFunction(c2, js_noop, "setValueAtTime", 2));
        JS_SetPropertyStr(c2, param, "linearRampToValueAtTime", JS_NewCFunction(c2, js_noop, "linearRampToValueAtTime", 2));
        JS_SetPropertyStr(c2, node, "gain", param);
        JS_SetPropertyStr(c2, node, "playbackRate", JS_DupValue(c2, param));
        JS_SetPropertyStr(c2, node, "connect", JS_NewCFunction(c2, js_noop, "connect", 1));
        JS_SetPropertyStr(c2, node, "disconnect", JS_NewCFunction(c2, js_noop, "disconnect", 1));
        JS_SetPropertyStr(c2, node, "start", JS_NewCFunction(c2, js_noop, "start", 2));
        JS_SetPropertyStr(c2, node, "stop", JS_NewCFunction(c2, js_noop, "stop", 1));
        JS_SetPropertyStr(c2, node, "setPosition", JS_NewCFunction(c2, js_noop, "setPosition", 3));
        JS_SetPropertyStr(c2, node, "loop", JS_FALSE);
        JS_SetPropertyStr(c2, node, "loopStart", JS_NewFloat64(c2, 0));
        JS_SetPropertyStr(c2, node, "loopEnd", JS_NewFloat64(c2, 0));
        JS_SetPropertyStr(c2, node, "buffer", JS_NULL);
        return node;
    }, "makeNode", 0);
    // JS_SetPropertyStr consumes val: dup for each additional assignment
    JS_SetPropertyStr(ctx, obj, "createGain",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            return js_make_node(c2, "gain");
        }, "createGain", 0));
    JS_SetPropertyStr(ctx, obj, "createPanner",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            return js_make_node(c2, "panner");
        }, "createPanner", 0));
    JS_SetPropertyStr(ctx, obj, "createBuffer",
        JS_NewCFunction(ctx, js_context_create_buffer, "createBuffer", 3));
    JS_SetPropertyStr(ctx, obj, "createBufferSource",
        JS_NewCFunction(ctx, js_create_buffer_source, "createBufferSource", 0));

    JS_SetPropertyStr(ctx, obj, "decodeAudioData",
        JS_NewCFunction(ctx, js_decode_audio_data, "decodeAudioData", 2));
    JS_SetPropertyStr(ctx, obj, "resume",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            JSValue p = JS_NewObject(c2);
            JS_SetPropertyStr(c2, p, "then",
                JS_NewCFunction(c2, [](JSContext *c3, JSValueConst, int, JSValueConst *av) {
                    if (JS_IsFunction(c3, av[0])) JS_Call(c3, av[0], JS_UNDEFINED, 0, nullptr);
                    return JS_UNDEFINED;
                }, "then", 1));
            return p;
        }, "resume", 0));
    return obj;
}

// ---- URL / Blob ---------------------------------------------------------------------

// JS_GetArrayBuffer throws a TypeError when the value is not an ArrayBuffer.
// Speculative probing (Blob parts may be strings or views) must consume that
// exception or it poisons the context.
static uint8_t *tryGetBuffer(JSContext *ctx, size_t *plen, JSValueConst v) {
    bool had = JS_HasException(ctx) != 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, plen, v);
    if (!p && !had && JS_HasException(ctx)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    return p;
}

static JSValue js_blob_new(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    // Blob(parts) - capture bytes for createObjectURL. Parts may be strings
    // (worker scripts from XHR text), ArrayBuffers, or typed-array views.
    JSValue obj = JS_NewObject(ctx);
    if (argc >= 1 && JS_IsArray(ctx, argv[0])) {
        JSValue lenV = JS_GetPropertyStr(ctx, argv[0], "length");
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, lenV);
        JS_FreeValue(ctx, lenV);
        std::vector<uint8_t> bytes;
        for (uint32_t i = 0; i < n; i++) {
            JSValue part = JS_GetPropertyUint32(ctx, argv[0], i);
            size_t plen = 0;
            uint8_t *pdata = tryGetBuffer(ctx, &plen, part);
            if (pdata && plen > 0) {
                bytes.insert(bytes.end(), pdata, pdata + plen);
            } else if (JS_IsString(part)) {
                size_t slen = 0;
                const char *s = JS_ToCStringLen(ctx, &slen, part);
                if (s) {
                    bytes.insert(bytes.end(), s, s + slen);
                    JS_FreeCString(ctx, s);
                }
            } else {
                // Typed-array view: slice its byte range out of the buffer.
                JSValue buf = JS_GetPropertyStr(ctx, part, "buffer");
                size_t blen = 0;
                uint8_t *bdata = tryGetBuffer(ctx, &blen, buf);
                JSValue offV = JS_GetPropertyStr(ctx, part, "byteOffset");
                JSValue len2V = JS_GetPropertyStr(ctx, part, "byteLength");
                uint32_t off = 0, len2 = 0;
                JS_ToUint32(ctx, &off, offV);
                JS_ToUint32(ctx, &len2, len2V);
                JS_FreeValue(ctx, offV);
                JS_FreeValue(ctx, len2V);
                if (bdata && len2 > 0 && (size_t)off + len2 <= blen)
                    bytes.insert(bytes.end(), bdata + off, bdata + off + len2);
                JS_FreeValue(ctx, buf);
            }
            JS_FreeValue(ctx, part);
        }
        if (!bytes.empty()) {
            std::string key = "blob:" + std::to_string(g_blobCounter++);
            g_blobs[key] = std::move(bytes);
            vlogf("[blob] create %s bytes=%u remaining=%u\n",
                  key.c_str(), (unsigned)g_blobs[key].size(),
                  (unsigned)g_blobs.size());
            JSValue keyV = JS_NewString(ctx, key.c_str());
            JS_SetPropertyStr(ctx, obj, "__blobKey", keyV);
        }
    }
    return obj;
}
static JSValue js_url_createObjectURL(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc >= 1) {
        JSValue keyV = JS_GetPropertyStr(ctx, argv[0], "__blobKey");
        if (JS_IsString(keyV)) {
            const char *key = JS_ToCString(ctx, keyV);
            if (!key) {
                JS_FreeValue(ctx, keyV);
                return JS_EXCEPTION;
            }
            JSValue ret = JS_NewString(ctx, key);
            JS_FreeCString(ctx, key);
            JS_FreeValue(ctx, keyV);
            return ret;
        }
        JS_FreeValue(ctx, keyV);
    }
    return JS_NewString(ctx, "blob:empty");
}
static JSValue js_url_revokeObjectURL(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc >= 1) {
        const std::string key = toStr(ctx, argv[0]);
        auto it = g_blobs.find(key);
        if (it != g_blobs.end()) {
            const size_t bytes = it->second.size();
            g_blobs.erase(it);
            vlogf("[blob] revoke %s freed=%u remaining=%u\n",
                  key.c_str(), (unsigned)bytes, (unsigned)g_blobs.size());
#ifdef VITA
            kickBgFileXhrQueues();
#endif
        }
    }
    return JS_UNDEFINED;
}

// ---- Web Worker (same-thread) ------------------------------------------------
// The AudioStreaming plugin decodes ogg inside a Worker built from a blob URL
// (stbvorbis asm.js). Threads would force cross-context marshaling; the jobs
// are small audio chunks on a strict request/response protocol, so the worker
// source evaluates in an IIFE scope on this thread with a worker-local
// `self`. postMessage in, 'message' events out, delivered synchronously.
// Game-agnostic DOM API.
static void js_wCallListeners(JSContext *ctx, JSValueConst owner, JSValueConst holder,
                              const char *type, JSValueConst event) {
    char prop[32];
    snprintf(prop, sizeof(prop), "on%s", type);
    JSValue handler = JS_GetPropertyStr(ctx, holder, prop);
    if (JS_IsFunction(ctx, handler)) {
        JSValueConst args[1] = { event };
        JSValue ret = JS_Call(ctx, handler, owner, 1, args);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[worker] on%s handler error: %s\n", type, toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, handler);
    JSValue list = JS_GetPropertyStr(ctx, holder, "__wListeners");
    if (!JS_IsArray(ctx, list)) { JS_FreeValue(ctx, list); return; }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    if (n == 0) vlogf("[worker] no %s listeners\n", type);
    for (uint32_t i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, list, i);
        if (!JS_IsObject(e)) { JS_FreeValue(ctx, e); continue; }
        JSValue t = JS_GetPropertyStr(ctx, e, "type");
        std::string ts = toStr(ctx, t);
        JS_FreeValue(ctx, t);
        JSValue fn = JS_GetPropertyStr(ctx, e, "fn");
        if (ts == type && JS_IsFunction(ctx, fn)) {
            JSValueConst args[1] = { event };
            JSValue ret = JS_Call(ctx, fn, owner, 1, args);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                vlogf("[worker] %s listener error: %s\n", type, toStr(ctx, exc).c_str());
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, list);
}

static JSValue js_wAddListener(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv) {
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) return JS_UNDEFINED;
    JSValue list = JS_GetPropertyStr(ctx, this_val, "__wListeners");
    if (!JS_IsArray(ctx, list)) {
        JS_FreeValue(ctx, list);
        JS_SetPropertyStr(ctx, this_val, "__wListeners", JS_NewArray(ctx));
        list = JS_GetPropertyStr(ctx, this_val, "__wListeners");
    }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t i = 0;
    JS_ToUint32(ctx, &i, lenV);
    JS_FreeValue(ctx, lenV);
    JSValue entry = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, entry, "type", JS_DupValue(ctx, argv[0]));
    JS_SetPropertyStr(ctx, entry, "fn", JS_DupValue(ctx, argv[1]));
    JS_SetPropertyUint32(ctx, list, i, entry);
    JS_FreeValue(ctx, list);
    return JS_UNDEFINED;
}

static JSValue js_wRemoveEventListener(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    JSValue list = JS_GetPropertyStr(ctx, this_val, "__wListeners");
    if (!JS_IsArray(ctx, list)) { JS_FreeValue(ctx, list); return JS_UNDEFINED; }
    JSValue lenV = JS_GetPropertyStr(ctx, list, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lenV);
    JS_FreeValue(ctx, lenV);
    uint32_t w = 0;
    for (uint32_t i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, list, i);
        bool drop = false;
        if (JS_IsObject(e)) {
            JSValue t = JS_GetPropertyStr(ctx, e, "type");
            JSValue fn = JS_GetPropertyStr(ctx, e, "fn");
            drop = JS_StrictEq(ctx, t, argv[0]) && JS_StrictEq(ctx, fn, argv[1]);
            JS_FreeValue(ctx, t);
            JS_FreeValue(ctx, fn);
        }
        if (!drop) {
            // SetPropertyUint32 takes ownership: free only when not moved.
            if (w != i) JS_SetPropertyUint32(ctx, list, w, e);
            else JS_FreeValue(ctx, e);
            w++;
        } else {
            JS_FreeValue(ctx, e);
        }
    }
    JS_SetPropertyStr(ctx, list, "length", JS_NewUint32(ctx, w));
    JS_FreeValue(ctx, list);
    return JS_UNDEFINED;
}

// Worker-side postMessage (this = worker-local `self`): deliver to the
// game-side Worker's message listeners + onmessage, same thread.
static JSValue js_wSelfPostMessage(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv) {
    JSValue owner = JS_GetPropertyStr(ctx, this_val, "__wOwner");
    if (!JS_IsObject(owner)) {
        vlogf("[worker] self.postMessage with no owner\n");
        JS_FreeValue(ctx, owner);
        return JS_UNDEFINED;
    }
    JSValue dead = JS_GetPropertyStr(ctx, owner, "__wDead");
    bool isDead = JS_ToBool(ctx, dead) == 1;
    JS_FreeValue(ctx, dead);
    if (isDead || argc < 1) {
        JS_FreeValue(ctx, owner);
        return JS_UNDEFINED;
    }
    JSValue event = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, event, "data", JS_DupValue(ctx, argv[0]));
    vlogf("[worker] worker->game message\n");
    js_wCallListeners(ctx, owner, owner, "message", event);
    JS_FreeValue(ctx, event);
    JS_FreeValue(ctx, owner);
    return JS_UNDEFINED;
}

// Game-side postMessage (this = Worker): deliver into the worker scope.
static JSValue js_wPostMessage(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv) {
    JSValue dead = JS_GetPropertyStr(ctx, this_val, "__wDead");
    bool isDead = JS_ToBool(ctx, dead) == 1;
    JS_FreeValue(ctx, dead);
    if (isDead || argc < 1) {
        vlogf("[worker] postMessage to dead worker\n");
        return JS_UNDEFINED;
    }
    JSValue self = JS_GetPropertyStr(ctx, this_val, "__wSelf");
    if (!JS_IsObject(self)) {
        vlogf("[worker] postMessage with no scope\n");
        JS_FreeValue(ctx, self);
        return JS_UNDEFINED;
    }
    JSValue data = (argc >= 1) ? argv[0] : JS_UNDEFINED;
    JSValue idV = JS_GetPropertyStr(ctx, data, "id");
    JSValue eofV = JS_GetPropertyStr(ctx, data, "eof");
    JSValue bufV = JS_GetPropertyStr(ctx, data, "buf");
    uint32_t id = 0;
    JS_ToUint32(ctx, &id, idV);
    int eof = JS_ToBool(ctx, eofV);
    size_t bytes = 0;
    if (JS_IsObject(bufV)) {
        JSValue blen = JS_GetPropertyStr(ctx, bufV, "byteLength");
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, blen);
        JS_FreeValue(ctx, blen);
        bytes = n;
    }
    JS_FreeValue(ctx, idV);
    JS_FreeValue(ctx, eofV);
    JS_FreeValue(ctx, bufV);
    vlogf("[worker] game->worker id=%u eof=%d bytes=%u\n",
          id, eof ? 1 : 0, (unsigned)bytes);
    JSValue event = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, event, "data", JS_DupValue(ctx, argv[0]));
    // Transfer lists are accepted and ignored: same thread, no neutering.
    js_wCallListeners(ctx, self, self, "message", event);
    JS_FreeValue(ctx, event);
    JS_FreeValue(ctx, self);
    return JS_UNDEFINED;
}

static JSValue js_wTerminate(JSContext *ctx, JSValueConst this_val,
                             int, JSValueConst *) {
    vlogf("[worker] terminate (same-thread worker, nothing to stop)\n");
    JS_SetPropertyStr(ctx, this_val, "__wDead", JS_TRUE);
    return JS_UNDEFINED;
}

static JSValue js_worker_new(JSContext *ctx, JSValueConst newTarget,
                             int argc, JSValueConst *argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "Worker requires a URL");
    const std::string url = toStr(ctx, argv[0]);
    std::vector<uint8_t> src;
    auto it = g_blobs.find(url);
    if (it != g_blobs.end()) {
        src = it->second;
    } else {
        // Non-blob URL: fetch synchronously like a browser resolving the
        // worker script. One-shot; failures are fatal to this worker.
        host::XhrResult *r = host::xhrGet(url);
        vlogf("[worker] fetch %s -> %d (%d bytes)\n",
              url.c_str(), r->status, (int)r->size);
        if (r->status < 400 && r->data && r->size > 0)
            src.assign(r->data, r->data + r->size);
        host::freeXhr(r);
    }
    if (src.empty()) {
        vlogf("[worker] no source for %s\n", url.c_str());
        return JS_ThrowTypeError(ctx, "Worker: empty source");
    }

    JSValue proto = JS_GetPropertyStr(ctx, newTarget, "prototype");
    JSValue worker = JS_NewObjectProtoClass(ctx, proto, g_workerClassId);
    JS_FreeValue(ctx, proto);
    JSValue self = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, self, "__wOwner", JS_DupValue(ctx, worker));
    JSValue loc = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, loc, "href", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, self, "location", loc);
    JS_SetPropertyStr(ctx, self, "postMessage",
                      JS_NewCFunction(ctx, js_wSelfPostMessage, "postMessage", 2));
    JS_SetPropertyStr(ctx, self, "addEventListener",
                      JS_NewCFunction(ctx, js_wAddListener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, self, "removeEventListener",
                      JS_NewCFunction(ctx, js_wRemoveEventListener, "removeEventListener", 2));
    JS_SetPropertyStr(ctx, self, "__wListeners", JS_NewArray(ctx));
    JS_SetPropertyStr(ctx, worker, "__wSelf", JS_DupValue(ctx, self));
    JS_SetPropertyStr(ctx, worker, "__wDead", JS_FALSE);
    JS_SetPropertyStr(ctx, worker, "__wListeners", JS_NewArray(ctx));
    JS_SetPropertyStr(ctx, worker, "postMessage",
                      JS_NewCFunction(ctx, js_wPostMessage, "postMessage", 2));
    JS_SetPropertyStr(ctx, worker, "addEventListener",
                      JS_NewCFunction(ctx, js_wAddListener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, worker, "removeEventListener",
                      JS_NewCFunction(ctx, js_wRemoveEventListener, "removeEventListener", 2));
    JS_SetPropertyStr(ctx, worker, "terminate",
                      JS_NewCFunction(ctx, js_wTerminate, "terminate", 0));

    // Evaluate in an IIFE scope: the bundle's top-level `var Module` and
    // helpers stay worker-local, and window/process/require shadow to
    // undefined so Emscripten env detection takes the worker/shell path
    // instead of misdetecting node (bare __dirname would throw).
    // Bare postMessage/addEventListener calls arrive with this=global, not
    // self, so rebind them as scope locals closed over self. (A bare call
    // into the raw C function reads __wOwner off the global and dies.)
    const char pre[] =
        "(function(self,__add,__rem,window,process,require){\n"
        "var postMessage=function(m,t){return self.postMessage(m,t);};\n"
        "var addEventListener=function(t,f){return self.addEventListener(t,f);};\n"
        "var removeEventListener=function(t,f){return self.removeEventListener(t,f);};\n";
    const char post[] = "\n})";
    std::string wrapped;
    wrapped.reserve(sizeof(pre) + src.size() + sizeof(post) + 64);
    wrapped.append(pre);
    wrapped.append((const char *)src.data(), src.size());
    wrapped.append(post);
    JSValue fn = JS_Eval(ctx, wrapped.c_str(), wrapped.size(), url.c_str(),
                         JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(fn)) {
        JSValue exc = JS_GetException(ctx);
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        const char *s = JS_ToCString(ctx, stack);
        vlogf("[worker] scope eval failed for %s: %s\n%s\n",
              url.c_str(), toStr(ctx, exc).c_str(), s ? s : "");
        if (s) JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, stack);
        JS_FreeValue(ctx, exc);
        JS_SetPropertyStr(ctx, worker, "__wDead", JS_TRUE);
        JS_FreeValue(ctx, self);
        JS_FreeValue(ctx, fn);
        return worker;
    }
    JSValue addFn = JS_GetPropertyStr(ctx, self, "addEventListener");
    JSValue remFn = JS_GetPropertyStr(ctx, self, "removeEventListener");
    JSValue args[6] = { self, addFn, remFn,
                        JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED };
    JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 6, args);
    JS_FreeValue(ctx, addFn);
    JS_FreeValue(ctx, remFn);
    JS_FreeValue(ctx, self);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        const char *s = JS_ToCString(ctx, stack);
        vlogf("[worker] scope init failed for %s: %s\n%s\n",
              url.c_str(), toStr(ctx, exc).c_str(), s ? s : "");
        if (s) JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, stack);
        JS_FreeValue(ctx, exc);
        JS_SetPropertyStr(ctx, worker, "__wDead", JS_TRUE);
    } else {
        vlogf("[worker] constructed %s (%u bytes)\n",
              url.c_str(), (unsigned)src.size());
    }
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, fn);
    return worker;
}

// ---- require shim ---------------------------------------------------------------------

#if defined(VITA) && defined(QUICKJS_ON_V8)
static size_t newlibHeapRoom();
#endif

static JSValue js_require(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    std::string mod = toStr(ctx, argv[0]);
    if (mod == "fs") {
        JSValue fs = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, fs, "existsSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *av) {
                return JS_NewBool(c2, host::fileExists(toStr(c2, av[0])));
            }, "existsSync", 1));
        JS_SetPropertyStr(ctx, fs, "mkdirSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *av) {
                host::mkdirs(toStr(c2, av[0]));
                return JS_UNDEFINED;
            }, "mkdirSync", 1));
        JS_SetPropertyStr(ctx, fs, "writeFileSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 2)
                    return JS_ThrowTypeError(c2, "writeFileSync requires path and data");

                std::string p = toStr(c2, av[0]);
                auto maybeTrimMemoryForSave = [&](size_t writeLen) {
#if defined(VITA) && defined(QUICKJS_ON_V8)
                    if (writeLen >= 65536u && newlibHeapRoom() < 28u * 1024u * 1024u) {
                        vita_canvas_backend::evictIdleImagesAtFrameBoundary();
                        JS_V8_StartIncrementalGc(c2);
                    }
#else
                    (void)writeLen;
#endif
                };
                if (JS_IsString(av[1])) {
                    size_t len = 0;
                    const char *data = JS_ToCStringLen(c2, &len, av[1]);
                    if (!data) return JS_EXCEPTION;
                    maybeTrimMemoryForSave(len);
                    bool ok = host::writeFile(
                        p, reinterpret_cast<const uint8_t *>(data), len);
                    JS_FreeCString(c2, data);
                    if (!ok)
                        return JS_ThrowInternalError(c2, "writeFileSync failed: %s", p.c_str());
                    return JS_UNDEFINED;
                }

                // Accept ArrayBuffer, TypedArray, or polyfills.js Buf ({_b: Uint8Array}).
                JSValue rawVal = av[1];
                JSValue innerBuf = JS_UNDEFINED;
                if (JS_IsObject(av[1])) {
                    JSValue bProp = JS_GetPropertyStr(c2, av[1], "_b");
                    if (!JS_IsUndefined(bProp) && !JS_IsNull(bProp)) {
                        innerBuf = bProp;
                        rawVal = innerBuf;
                    } else {
                        JS_FreeValue(c2, bProp);
                    }
                }
                const uint8_t *ptr = nullptr;
                size_t len = 0;
                JSValue backing = JS_UNDEFINED;
                uint8_t *ab = JS_GetArrayBuffer(c2, &len, rawVal);
                if (ab) {
                    ptr = ab;
                } else {
                    size_t bo = 0, bl = 0, bpe = 0;
                    backing = JS_GetTypedArrayBuffer(c2, rawVal, &bo, &bl, &bpe);
                    if (!JS_IsException(backing)) {
                        size_t backingLen = 0;
                        uint8_t *base = JS_GetArrayBuffer(c2, &backingLen, backing);
                        if (base && bo + bl <= backingLen) {
                            ptr = base + bo;
                            len = bl;
                        }
                    } else {
                        JSValue exc = JS_GetException(c2);
                        JS_FreeValue(c2, exc);
                        backing = JS_UNDEFINED;
                    }
                }
                if (!ptr) {
                    if (!JS_IsUndefined(backing)) JS_FreeValue(c2, backing);
                    if (!JS_IsUndefined(innerBuf)) JS_FreeValue(c2, innerBuf);
                    return JS_ThrowTypeError(c2, "writeFileSync data must be a string, Buffer, TypedArray, or ArrayBuffer");
                }
                maybeTrimMemoryForSave(len);
                const bool ok = host::writeFile(p, ptr, len);
                if (!JS_IsUndefined(backing)) JS_FreeValue(c2, backing);
                if (!JS_IsUndefined(innerBuf)) JS_FreeValue(c2, innerBuf);
                if (!ok)
                    return JS_ThrowInternalError(c2, "writeFileSync failed: %s", p.c_str());
                return JS_UNDEFINED;
            }, "writeFileSync", 2));
        JS_SetPropertyStr(ctx, fs, "appendFileSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 2)
                    return JS_ThrowTypeError(c2, "appendFileSync requires path and data");
                std::string p = toStr(c2, av[0]);
                if (JS_IsString(av[1])) {
                    size_t len = 0;
                    const char *data = JS_ToCStringLen(c2, &len, av[1]);
                    if (!data) return JS_EXCEPTION;
                    bool ok = host::appendFile(
                        p, reinterpret_cast<const uint8_t *>(data), len);
                    JS_FreeCString(c2, data);
                    if (!ok)
                        return JS_ThrowInternalError(c2, "appendFileSync failed: %s", p.c_str());
                    return JS_UNDEFINED;
                }
                size_t len = 0;
                uint8_t *data = JS_GetArrayBuffer(c2, &len, av[1]);
                if (!data)
                    return JS_ThrowTypeError(c2, "appendFileSync data must be a string or ArrayBuffer");
                if (!host::appendFile(p, data, len))
                    return JS_ThrowInternalError(c2, "appendFileSync failed: %s", p.c_str());
                return JS_UNDEFINED;
            }, "appendFileSync", 2));
        JS_SetPropertyStr(ctx, fs, "statSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 1)
                    return JS_ThrowTypeError(c2, "statSync requires a path");
                std::string p = toStr(c2, av[0]);
                host::StatInfo st = host::statPath(p);
                if (!st.exists)
                    return JS_ThrowInternalError(c2, "ENOENT: %s", p.c_str());
                JSValue o = JS_NewObject(c2);
                JS_SetPropertyStr(c2, o, "size", JS_NewInt64(c2, st.size));
                JS_SetPropertyStr(c2, o, "__isDir", JS_NewBool(c2, st.isDir));
                auto isDirFn = [](JSContext *c3, JSValueConst thisVal, int, JSValueConst *) {
                    JSValue d = JS_GetPropertyStr(c3, thisVal, "__isDir");
                    bool isDir = JS_ToBool(c3, d) != 0;
                    JS_FreeValue(c3, d);
                    return JS_NewBool(c3, isDir);
                };
                auto isFileFn = [](JSContext *c3, JSValueConst thisVal, int, JSValueConst *) {
                    JSValue d = JS_GetPropertyStr(c3, thisVal, "__isDir");
                    bool isDir = JS_ToBool(c3, d) != 0;
                    JS_FreeValue(c3, d);
                    return JS_NewBool(c3, !isDir);
                };
                JS_SetPropertyStr(c2, o, "isFile", JS_NewCFunction(c2, isFileFn, "isFile", 0));
                JS_SetPropertyStr(c2, o, "isDirectory", JS_NewCFunction(c2, isDirFn, "isDirectory", 0));
                return o;
            }, "statSync", 1));
        JS_SetPropertyStr(ctx, fs, "readFileSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                std::string p = toStr(c2, av[0]);
                host::FileData *f = host::readFile(p);
                if (!f) return JS_NULL;
                bool utf8 = false;
                auto isUtf8Name = [](const std::string &s) {
                    return s == "utf8" || s == "utf-8" || s == "UTF8" || s == "UTF-8";
                };
                if (argc2 >= 2 && JS_IsString(av[1])) {
                    utf8 = isUtf8Name(toStr(c2, av[1]));
                } else if (argc2 >= 2 && JS_IsObject(av[1])) {
                    JSValue enc = JS_GetPropertyStr(c2, av[1], "encoding");
                    utf8 = isUtf8Name(toStr(c2, enc));
                    JS_FreeValue(c2, enc);
                }
                JSValue ret;
                if (utf8) {
                    const char *tp = (const char *)f->data;
                    size_t tn = f->size;
                    if (tn >= 3 && (uint8_t)tp[0] == 0xEF && (uint8_t)tp[1] == 0xBB && (uint8_t)tp[2] == 0xBF) {
                        tp += 3; tn -= 3;
                    }
                    // Large text files (e.g. 10+ MB localization CSVs) live outside
                    // the V8 JS heap so reading them never triggers heap OOM.
#ifdef QUICKJS_ON_V8
                    ret = tn >= 256u * 1024u
                        ? JS_V8_NewExternalStringUtf8(c2, tp, tn)
                        : JS_NewStringLen(c2, tp, tn);
#else
                    ret = JS_NewStringLen(c2, tp, tn);
#endif
                } else {
                    ret = JS_NewArrayBufferCopy(c2, f->data, f->size);
                }
                host::freeFile(f);
                return ret;
            }, "readFileSync", 2));
        JS_SetPropertyStr(ctx, fs, "unlinkSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 1)
                    return JS_ThrowTypeError(c2, "unlinkSync requires a path");
                std::string p = toStr(c2, av[0]);
                if (!host::removeFile(p))
                    return JS_ThrowInternalError(c2, "unlinkSync failed: %s", p.c_str());
                return JS_UNDEFINED;
            }, "unlinkSync", 1));
        JS_SetPropertyStr(ctx, fs, "accessSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 1)
                    return JS_ThrowTypeError(c2, "accessSync requires a path");
                std::string p = toStr(c2, av[0]);
                if (!host::fileExists(p))
                    return JS_ThrowInternalError(c2, "ENOENT: %s", p.c_str());
                return JS_UNDEFINED;
            }, "accessSync", 1));
        JS_SetPropertyStr(ctx, fs, "copyFileSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 2)
                    return JS_ThrowTypeError(c2, "copyFileSync requires src and dst");
                std::string src = toStr(c2, av[0]), dst = toStr(c2, av[1]);
                host::FileData *f = host::readFile(src);
                if (!f)
                    return JS_ThrowInternalError(c2, "ENOENT: %s", src.c_str());
                bool ok = host::writeFile(dst, f->data, f->size);
                host::freeFile(f);
                if (!ok)
                    return JS_ThrowInternalError(c2, "copyFileSync failed: %s", dst.c_str());
                return JS_UNDEFINED;
            }, "copyFileSync", 2));
        JS_SetPropertyStr(ctx, fs, "__renameFreshSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 2)
                    return JS_ThrowTypeError(c2, "rename requires source and destination");
                if (!host::renameFreshFile(toStr(c2, av[0]), toStr(c2, av[1])))
                    return JS_ThrowInternalError(c2, "fresh file rename failed");
                return JS_UNDEFINED;
            }, "__renameFreshSync", 2));
        JS_SetPropertyStr(ctx, fs, "renameSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 2)
                    return JS_ThrowTypeError(c2, "renameSync requires old and new paths");
                std::string src = toStr(c2, av[0]), dst = toStr(c2, av[1]);
                host::FileData *f = host::readFile(src);
                if (!f)
                    return JS_ThrowInternalError(c2, "ENOENT: %s", src.c_str());
                bool ok = host::writeFile(dst, f->data, f->size);
                host::freeFile(f);
                if (ok) host::removeFile(src);
                if (!ok)
                    return JS_ThrowInternalError(c2, "renameSync failed: %s", dst.c_str());
                return JS_UNDEFINED;
            }, "renameSync", 2));
        JS_SetPropertyStr(ctx, fs, "readdirSync",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 < 1)
                    return JS_ThrowTypeError(c2, "readdirSync requires a path");
                std::vector<std::string> names = host::listDir(toStr(c2, av[0]));
                JSValue arr = JS_NewArray(c2);
                for (size_t i = 0; i < names.size(); i++)
                    JS_SetPropertyUint32(c2, arr, (uint32_t)i, JS_NewString(c2, names[i].c_str()));
                return arr;
            }, "readdirSync", 1));
        return fs;
    }
    if (mod == "path") {
        JSValue path = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, path, "dirname",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *av) {
                std::string p = toStr(c2, av[0]);
                size_t slash = p.find_last_of("/\\");
                return JS_NewString(c2, (slash == std::string::npos ? "." : p.substr(0, slash)).c_str());
            }, "dirname", 1));
        JS_SetPropertyStr(ctx, path, "join",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                std::string out;
                for (int i = 0; i < argc2; i++) {
                    if (i > 0) out += "/";
                    out += toStr(c2, av[i]);
                }
                return JS_NewString(c2, out.c_str());
            }, "join", 2));
        return path;
    }
    if (mod == "nw.gui") {
        JSValue gui = JS_NewObject(ctx);
        JSValue win = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, win, "get",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewObject(c2);
            }, "get", 0));
        JS_SetPropertyStr(ctx, gui, "Window", win);
        JS_SetPropertyStr(ctx, gui, "Menu",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewObject(c2);
            }, "Menu", 0));
        return gui;
    }
    if (mod.find("greenworks") != std::string::npos) {
        // No Steam on Vita. Titles that gate their boot on greenworks (TCoAaL:
        // SceneManager.run does `if (requiresSteam() && !Steam.init()) return`)
        // need a self-consistent API surface, so report a running client and
        // accept achievements silently instead of failing.
        JSValue gw = JS_NewObject(ctx);
        auto retTrue = [](JSContext *, JSValueConst, int, JSValueConst *) { return JS_TRUE; };
        auto retFalse = [](JSContext *, JSValueConst, int, JSValueConst *) { return JS_FALSE; };
        JS_SetPropertyStr(ctx, gw, "initAPI", JS_NewCFunction(ctx, retTrue, "initAPI", 0));
        JS_SetPropertyStr(ctx, gw, "init", JS_NewCFunction(ctx, retTrue, "init", 0));
        JS_SetPropertyStr(ctx, gw, "isSteamRunning", JS_NewCFunction(ctx, retTrue, "isSteamRunning", 0));
        JS_SetPropertyStr(ctx, gw, "restartAppIfNecessary", JS_NewCFunction(ctx, retFalse, "restartAppIfNecessary", 1));
        JS_SetPropertyStr(ctx, gw, "shutdown", JS_NewCFunction(ctx, retTrue, "shutdown", 0));
        JS_SetPropertyStr(ctx, gw, "getSteamId",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                JSValue o = JS_NewObject(c2);
                JS_SetPropertyStr(c2, o, "steamId", JS_NewString(c2, "0"));
                JS_SetPropertyStr(c2, o, "screenName", JS_NewString(c2, "VitaPlayer"));
                return o;
            }, "getSteamId", 0));
        JS_SetPropertyStr(ctx, gw, "getCurrentGameLanguage",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewString(c2, "english");
            }, "getCurrentGameLanguage", 0));
        JS_SetPropertyStr(ctx, gw, "getAchievementNames",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewArray(c2);
            }, "getAchievementNames", 0));
        const char *noops[] = {"awardAchievement", "clearAchievement", "getAchievement",
                               "clearAllAchievements", "activateAchievement",
                               "indicateAchievementProgress", "getNumberOfPlayers"};
        for (const char *n : noops)
            JS_SetPropertyStr(ctx, gw, n, JS_NewCFunction(ctx, retTrue, n, 1));
        // Stats API (Cyclone-Steam / OrangeGreenworks call these after a
        // successful initAPI; without them LO's intro event throws every
        // frame at setGamestat and soft-locks). Inert zeros/acks.
        auto retZero = [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            return JS_NewInt32(c2, 0);
        };
        const char *statInts[] = {"getStatInt", "getStatFloat",
                                  "getNumberOfAchievements", "getFriendCount",
                                  "getDLCCount"};
        for (const char *n : statInts)
            JS_SetPropertyStr(ctx, gw, n, JS_NewCFunction(ctx, retZero, n, 1));
        const char *statAcks[] = {"setStat", "setStatInt", "setStatFloat",
                                  "resetAllStats", "installDLC", "uninstallDLC",
                                  "activateGameOverlay",
                                  "activateGameOverlayToWebPage"};
        for (const char *n : statAcks)
            JS_SetPropertyStr(ctx, gw, n, JS_NewCFunction(ctx, retTrue, n, 2));
        const char *statFalses[] = {"isDLCInstalled", "isSubscribedApp",
                                    "isGameOverlayEnabled", "isCloudEnabled",
                                    "isCloudEnabledForUser"};
        for (const char *n : statFalses)
            JS_SetPropertyStr(ctx, gw, n, JS_NewCFunction(ctx, retFalse, n, 1));
        JS_SetPropertyStr(ctx, gw, "getCurrentUILanguage",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewString(c2, "english");
            }, "getCurrentUILanguage", 0));
        JS_SetPropertyStr(ctx, gw, "storeStats",
            JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc2, JSValueConst *av) {
                if (argc2 > 0 && JS_IsFunction(c2, av[0])) {
                    JSValue r = JS_Call(c2, av[0], JS_UNDEFINED, 0, nullptr);
                    if (JS_IsException(r)) {
                        JSValue e = JS_GetException(c2);
                        JS_FreeValue(c2, e);
                    }
                    JS_FreeValue(c2, r);
                }
                return JS_TRUE;
            }, "storeStats", 2));
        {
            JSValue flags = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, flags, "None", JS_NewInt32(ctx, 0));
            JS_SetPropertyStr(ctx, flags, "Blocked", JS_NewInt32(ctx, 1));
            JS_SetPropertyStr(ctx, flags, "FriendshipRequested", JS_NewInt32(ctx, 2));
            JS_SetPropertyStr(ctx, flags, "Immediate", JS_NewInt32(ctx, 4));
            JS_SetPropertyStr(ctx, flags, "ClanMember", JS_NewInt32(ctx, 8));
            JS_SetPropertyStr(ctx, flags, "OnGameServer", JS_NewInt32(ctx, 16));
            JS_SetPropertyStr(ctx, gw, "FriendFlags", flags);
        }
        return gw;
    }
    return JS_NewObject(ctx);
}

// ---- console ----------------------------------------------------------------------------

static JSValue js_console_log(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    for (int i = 0; i < argc; i++) {
        std::string s = toStr(ctx, argv[i]);
        if (s.empty() && JS_IsObject(argv[i])) {
            // try Error.message
            JSValue msg = JS_GetPropertyStr(ctx, argv[i], "message");
            if (JS_IsString(msg)) {
                JSValue name = JS_GetPropertyStr(ctx, argv[i], "name");
                std::string n = toStr(ctx, name);
                JS_FreeValue(ctx, name);
                s = n + ": " + toStr(ctx, msg);
            }
            JS_FreeValue(ctx, msg);
        }
        vlogf("[js] %s\n", s.c_str());
    }
    return JS_UNDEFINED;
}
static JSValue js_console_warn(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
    printf("[js warn] ");
    return js_console_log(ctx, t, argc, argv);
}
static JSValue js_console_error(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
    for (int i = 0; i < argc; i++) {
        std::string s = toStr(ctx, argv[i]);
        if (s.empty() && JS_IsObject(argv[i])) {
            JSValue stack = JS_GetPropertyStr(ctx, argv[i], "stack");
            if (JS_IsString(stack)) s = toStr(ctx, stack);
            JS_FreeValue(ctx, stack);
            if (s.empty()) {
                JSValue msg = JS_GetPropertyStr(ctx, argv[i], "message");
                s = toStr(ctx, msg);
                JS_FreeValue(ctx, msg);
            }
        }
        if (s.empty()) {
            const char *dump = JS_ToCString(ctx, argv[i]);
            s = dump ? dump : "(unprintable)";
            if (dump) JS_FreeCString(ctx, dump);
        }
        vlogf("[js error] %s\n", s.c_str());
    }
    return JS_UNDEFINED;
}

// canvas.__hrpgRelease(): drop the pixels and GPU texture of an offscreen
// canvas nothing will draw again (an MV window part that was just replaced).
// QuickJS freed those at once by refcount; V8 keeps them until its next full
// GC, and MV makes hundreds while a battle scene starts. The canvas stays a
// valid blank 1x1 canvas, so a late use draws nothing instead of crashing.
static uint64_t g_releasedCanvases = 0;
static JSValue js_canvas_hrpgRelease(JSContext *ctx, JSValueConst this_val,
                                     int, JSValueConst *) {
    dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(this_val, g_canvasClassId);
    if (!c || c->attachedToDOM) return JS_FALSE;
    canvas2d::freeCanvas(c);
    c->width = 0;
    c->height = 0;
    canvas2d::createCanvas(c, 1, 1);
    g_releasedCanvases++;
    return JS_TRUE;
}

static JSValue js_canvas_hrpgSetPreferCpu(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv) {
    dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(this_val, g_canvasClassId);
    if (!c || c->attachedToDOM) return JS_FALSE;
    c->preferCpu = (argc < 1) ? true : (JS_ToBool(ctx, argv[0]) == 1);
    return JS_TRUE;
}

// ---- class registration --------------------------------------------------------------------

static const JSCFunctionListEntry g_canvasProto[] = {
    JS_CFUNC_DEF("getContext", 1, js_canvas_getContext),
    JS_CFUNC_DEF("__hrpgRelease", 0, js_canvas_hrpgRelease),
    JS_CFUNC_DEF("__hrpgSetPreferCpu", 1, js_canvas_hrpgSetPreferCpu),
    JS_CGETSET_DEF("width", js_canvas_get_width, js_canvas_set_width),
    JS_CGETSET_DEF("height", js_canvas_get_height, js_canvas_set_height),
};
static const JSCFunctionListEntry g_contextProto[] = {
    JS_CFUNC_DEF("fillRect", 4, js_ctx_fillRect),
    JS_CFUNC_DEF("clearRect", 4, js_ctx_clearRect),
    JS_CFUNC_DEF("drawImage", 9, js_ctx_drawImage),
    JS_CFUNC_DEF("__hrpgDrawBatch", 3, js_ctx___hrpgDrawBatch),
    JS_CFUNC_DEF("__hrpgClearAndDrawBatch", 5, js_ctx___hrpgClearAndDrawBatch),
    JS_CFUNC_DEF("__hrpgDrawRadialLights", 5, js_ctx___hrpgDrawRadialLights),
    JS_CFUNC_DEF("getImageData", 4, js_ctx_getImageData),
    JS_CFUNC_DEF("putImageData", 3, js_ctx_putImageData),
    JS_CFUNC_DEF("__hrpgAdjustTone", 3, js_ctx___hrpgAdjustTone),
    JS_CFUNC_DEF("__hrpgRotateHue", 1, js_ctx___hrpgRotateHue),
    JS_CFUNC_DEF("__hrpgPixel", 2, js_ctx___hrpgPixel),
    JS_CFUNC_DEF("__hrpgReadRGB", 2, js_ctx___hrpgReadRGB),
    JS_CFUNC_DEF("__hrpgApngLoad", 1, js_ctx___hrpgApngLoad),
    JS_CFUNC_DEF("__hrpgApngShow", 2, js_ctx___hrpgApngShow),
    JS_CFUNC_DEF("__hrpgApngForget", 0, js_ctx___hrpgApngForget),
    JS_CFUNC_DEF("save", 0, js_ctx_save),
    JS_CFUNC_DEF("restore", 0, js_ctx_restore),
    JS_CFUNC_DEF("beginPath", 0, js_ctx_beginPath),
    JS_CFUNC_DEF("closePath", 0, js_ctx_closePath),
    JS_CFUNC_DEF("rect", 4, js_ctx_rect),
    JS_CFUNC_DEF("moveTo", 2, js_ctx_moveTo),
    JS_CFUNC_DEF("lineTo", 2, js_ctx_lineTo),
    JS_CFUNC_DEF("arc", 5, js_ctx_arc),
    JS_CFUNC_DEF("fill", 0, js_ctx_fill),
    JS_CFUNC_DEF("stroke", 0, js_ctx_stroke),
    JS_CFUNC_DEF("clip", 0, js_ctx_clip),
    JS_CFUNC_DEF("setTransform", 6, js_ctx_setTransform),
    JS_CFUNC_DEF("scale", 2, js_ctx_scale),
    JS_CFUNC_DEF("translate", 2, js_ctx_translate),
    JS_CFUNC_DEF("createPattern", 2, js_ctx_createPattern),
    JS_CFUNC_DEF("__hrpgBitmapText", 9, js_ctx___hrpgBitmapText),
    JS_CFUNC_DEF("fillText", 3, js_ctx_fillText),
    JS_CFUNC_DEF("strokeText", 3, js_ctx_strokeText),
    JS_CFUNC_DEF("__hrpgMeasureWidth", 2, js_ctx___hrpgMeasureWidth),
    JS_CFUNC_DEF("measureText", 1, js_ctx_measureText),
    JS_CFUNC_DEF("createLinearGradient", 4, js_ctx_createLinearGradient),
    JS_CFUNC_DEF("createRadialGradient", 6, js_ctx_createRadialGradient),
    JS_CFUNC_DEF("debugDump", 1, js_ctx_debugDump),
    JS_CFUNC_DEF("ellipse", 8, js_ctx_ellipse),
    JS_CFUNC_DEF("arcTo", 5, js_ctx_arcTo),
    JS_CFUNC_DEF("quadraticCurveTo", 4, js_ctx_quadraticCurveTo),
    JS_CFUNC_DEF("bezierCurveTo", 6, js_ctx_bezierCurveTo),
    JS_CFUNC_DEF("roundRect", 5, js_ctx_roundRect),
    JS_CFUNC_DEF("strokeRect", 4, js_ctx_strokeRect),
    JS_CFUNC_DEF("isPointInPath", 3, js_ctx_isPointInPath),
    JS_CFUNC_DEF("isPointInStroke", 2, js_ctx_isPointInStroke),
    JS_CFUNC_DEF("rotate", 1, js_ctx_rotate),
    JS_CFUNC_DEF("transform", 6, js_ctx_transform),
    JS_CFUNC_DEF("resetTransform", 0, js_ctx_resetTransform),
    JS_CFUNC_DEF("getTransform", 0, js_ctx_getTransform),
    JS_CFUNC_DEF("setLineDash", 1, js_ctx_setLineDash),
    JS_CFUNC_DEF("getLineDash", 0, js_ctx_getLineDash),
    JS_CFUNC_DEF("createImageData", 2, js_ctx_createImageData),
    JS_CFUNC_DEF("reset", 0, js_ctx_reset),
    JS_CGETSET_DEF("fillStyle", js_ctx_get_fillStyle, js_ctx_set_fillStyle),
    JS_CGETSET_DEF("strokeStyle", js_ctx_get_strokeStyle, js_ctx_set_strokeStyle),
    JS_CGETSET_DEF("globalAlpha", js_ctx_get_globalAlpha, js_ctx_set_globalAlpha),
    JS_CGETSET_DEF("globalCompositeOperation", js_ctx_get_gco, js_ctx_set_gco),
    JS_CGETSET_DEF("font", js_ctx_get_font, js_ctx_set_font),
    JS_CGETSET_DEF("textAlign", js_ctx_get_textAlign, js_ctx_set_textAlign),
    JS_CGETSET_DEF("textBaseline", js_ctx_get_textBaseline, js_ctx_set_textBaseline),
    JS_CGETSET_DEF("lineWidth", js_ctx_get_lineWidth, js_ctx_set_lineWidth),
    JS_CGETSET_DEF("lineJoin", js_ctx_get_lineJoin, js_ctx_set_lineJoin),
    JS_CGETSET_DEF("lineCap", js_ctx_get_lineCap, js_ctx_set_lineCap),
    JS_CGETSET_DEF("miterLimit", js_ctx_get_miterLimit, js_ctx_set_miterLimit),
    JS_CGETSET_DEF("lineDashOffset", js_ctx_get_lineDashOffset, js_ctx_set_lineDashOffset),
    JS_CGETSET_DEF("shadowColor", js_ctx_get_shadowColor, js_ctx_set_shadowColor),
    JS_CGETSET_DEF("shadowBlur", js_ctx_get_shadowBlur, js_ctx_set_shadowBlur),
    JS_CGETSET_DEF("shadowOffsetX", js_ctx_get_shadowOffsetX, js_ctx_set_shadowOffsetX),
    JS_CGETSET_DEF("shadowOffsetY", js_ctx_get_shadowOffsetY, js_ctx_set_shadowOffsetY),
    JS_CGETSET_DEF("filter", js_ctx_get_filter, js_ctx_set_filter),
    JS_CGETSET_DEF("imageSmoothingQuality", js_ctx_get_imageSmoothingQuality, js_ctx_set_imageSmoothingQuality),
    JS_CGETSET_DEF("direction", js_ctx_get_direction, js_ctx_set_direction),
    JS_CGETSET_DEF("imageSmoothingEnabled", js_ctx_get_imageSmoothingEnabled, js_ctx_set_imageSmoothingEnabled),
};

// ---- public API ----------------------------------------------------------------------------

#ifdef VITA
static int g_sceneGcAlwaysFlag = -1;
static int g_pressureGcEnabledFlag = -1;
static void preloadJsRuntimeFlags() {
    if (g_sceneGcAlwaysFlag < 0) {
        if (!vita_mem::ux0DataMayExist("ux0:/data/runtime_scene_gc_always.flag")) {
            g_sceneGcAlwaysFlag = 0;
        } else {
            FILE *f = fopen("ux0:/data/runtime_scene_gc_always.flag", "rb");
            g_sceneGcAlwaysFlag = f ? 1 : 0;
            if (f) fclose(f);
        }
    }
    if (g_pressureGcEnabledFlag < 0) {
        if (!vita_mem::ux0DataMayExist("ux0:/data/runtime_no_pressure_gc.flag")) {
            g_pressureGcEnabledFlag = 1;
        } else {
            FILE *f = fopen("ux0:/data/runtime_no_pressure_gc.flag", "rb");
            g_pressureGcEnabledFlag = f ? 0 : 1;
            if (f) fclose(f);
        }
    }
    (void)bgImgAsyncEnabled();
}
#endif

void install(JSContext *ctx, dom::Window *win) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    JS_SetContextOpaque(ctx, win);
    ctxLogInit();
#ifdef VITA
    preloadJsRuntimeFlags();
#endif
    // Event command lists stay compressed until an event first reads them
    // (see lazy_json.h). The flag restores plain JSON.parse for comparisons.
#ifdef VITA
    const bool eagerJson = vita_mem::ux0DataMayExist("ux0:/data/runtime_eager_json.flag") &&
                           host::fileExists("ux0:/data/runtime_eager_json.flag");
    lazy_json::setEnabled(!eagerJson);
#else
    lazy_json::setEnabled(!host::fileExists("ux0:/data/runtime_eager_json.flag"));
#endif
    lazy_json::install(ctx, vita_log);
    // __mvNatives for mv_natives.js (native stock MV methods).
    mv_natives::install(ctx, vita_log);
#ifdef VITA
    installAudioBufferClass(ctx);
#endif

    // classes
    g_canvasClassId = JS_NewClassID(&g_canvasClassId);
    // Free native offscreen canvases when JS collects the wrapper. Only
    // canvases actually appended to <body> are retained in doc.allCanvases;
    // those visible canvases must outlive JS because the native presentation
    // loop keeps their raw pointers.
    JSClassDef canvasDef = {"Canvas", [](JSRuntime *rt, JSValue val) {
        dom::Canvas *c = (dom::Canvas *)JS_GetOpaque(val, g_canvasClassId);
        if (c && !c->attachedToDOM) {
            // Release backend-owned texture/FBO state before deleting the
            // native Canvas. Without this, Pixi temporary canvases disappear
            // from QuickJS but remain forever in VitaBackend::g_canvases,
            // leaking GPU surfaces and leaving dangling Canvas* keys.
            canvas2d::freeCanvas(c);
            delete c;
        }
    }, nullptr, nullptr, nullptr};
    JS_NewClass(rt, g_canvasClassId, &canvasDef);
    JSValue canvasProto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, canvasProto, g_canvasProto,
                               sizeof(g_canvasProto) / sizeof(g_canvasProto[0]));
    // SetClassProto takes ownership (set_value frees old, stores new).
    // The proto object is also reachable via ctx->class_proto; pass as-is
    // and do NOT free locally.
    JS_SetClassProto(ctx, g_canvasClassId, canvasProto);

    g_contextClassId = JS_NewClassID(&g_contextClassId);
    JSClassDef contextDef = {"CanvasRenderingContext2D", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(rt, g_contextClassId, &contextDef);
    JSValue contextProto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, contextProto, g_contextProto,
                               sizeof(g_contextProto) / sizeof(g_contextProto[0]));
    JS_SetClassProto(ctx, g_contextClassId, contextProto);

    g_imageClassId = JS_NewClassID(&g_imageClassId);
    JSClassDef imageDef = {"Image", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(rt, g_imageClassId, &imageDef);

    g_xhrClassId = JS_NewClassID(&g_xhrClassId);
    JSClassDef xhrDef = {"XMLHttpRequest", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(rt, g_xhrClassId, &xhrDef);

    g_workerClassId = JS_NewClassID(&g_workerClassId);
    JSClassDef workerDef = {"Worker", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(rt, g_workerClassId, &workerDef);

    // window must alias the global object (top-level vars are window props),
    // window getter: DefinePropertyGetSet takes ownership of getter, so no free
    JSValue global = JS_GetGlobalObject(ctx);
    {
        JSCFunctionType getterFt = { .getter = [](JSContext *c2, JSValueConst this_val) {
            return JS_DupValue(c2, this_val);
        } };
        JSValue getter = JS_NewCFunction2(ctx, getterFt.generic, "get_window", 0,
                                          JS_CFUNC_getter, 0);
        JSAtom winAtom = JS_NewAtom(ctx, "window");
        JS_DefinePropertyGetSet(ctx, global, winAtom, getter, JS_UNDEFINED,
                                JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, winAtom);
        // DefinePropertyGetSet freed the getter (and its stored dup); our
        // local reference is gone. No further free needed.
    }
    JS_SetPropertyStr(ctx, global, "innerWidth", JS_NewInt32(ctx, 816));
    JS_SetPropertyStr(ctx, global, "innerHeight", JS_NewInt32(ctx, 624));
    JS_SetPropertyStr(ctx, global, "setTimeout",
        JS_NewCFunction(ctx, js_win_setTimeout, "setTimeout", 2));
    JS_SetPropertyStr(ctx, global, "clearTimeout",
        JS_NewCFunction(ctx, js_win_clearTimeout, "clearTimeout", 1));
    JS_SetPropertyStr(ctx, global, "setInterval",
        JS_NewCFunction(ctx, js_win_setInterval, "setInterval", 2));
    JS_SetPropertyStr(ctx, global, "clearInterval",
        JS_NewCFunction(ctx, js_win_clearInterval, "clearInterval", 1));
    JS_SetPropertyStr(ctx, global, "requestAnimationFrame",
        JS_NewCFunction(ctx, js_win_raf, "requestAnimationFrame", 1));
    JS_SetPropertyStr(ctx, global, "__rafQueue", JS_NewArray(ctx));
    JS_SetPropertyStr(ctx, global, "addEventListener",
        JS_NewCFunction(ctx, js_noop, "addEventListener", 2));
    JS_SetPropertyStr(ctx, global, "removeEventListener",
        JS_NewCFunction(ctx, js_noop, "removeEventListener", 2));

    // document
    JSValue doc = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, doc, "createElement",
        JS_NewCFunction(ctx, js_doc_createElement, "createElement", 1));
    JS_SetPropertyStr(ctx, doc, "getElementsByTagName",
        JS_NewCFunction(ctx, js_doc_getElementsByTagName, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, doc, "createTextNode",
        JS_NewCFunction(ctx, js_doc_createTextNode, "createTextNode", 1));
    // currentScript: getter over the synchronously-evaluating script slot.
    JSCFunctionType curFt = { .generic = js_doc_currentScript };
    JSValue curGetter = JS_NewCFunction2(ctx, curFt.generic, "get_currentScript", 0,
                                         JS_CFUNC_getter, 0);
    JSAtom curAtom = JS_NewAtom(ctx, "currentScript");
    JS_DefinePropertyGetSet(ctx, doc, curAtom, curGetter, JS_UNDEFINED,
                            JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, curAtom);
    g_currentScript = JS_NULL;
    JS_SetPropertyStr(ctx, doc, "addEventListener",
        JS_NewCFunction(ctx, js_doc_addEventListener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, doc, "removeEventListener",
        JS_NewCFunction(ctx, js_noop, "removeEventListener", 2));
    JSValue head = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, head, "appendChild",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int a2, JSValueConst *av) {
            return a2 >= 1 ? JS_DupValue(c2, av[0]) : JS_UNDEFINED;
        }, "appendChild", 1));
    JS_SetPropertyStr(ctx, head, "append",
        JS_NewCFunction(ctx, js_noop, "append", 1));
    JS_SetPropertyStr(ctx, head, "prepend",
        JS_NewCFunction(ctx, js_noop, "prepend", 1));
    JS_SetPropertyStr(ctx, head, "style", JS_NewObject(ctx));
    JS_SetPropertyStr(ctx, doc, "head", head);
    JSValue body = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, body, "appendChild",
        JS_NewCFunction(ctx, js_doc_bodyAppendChild, "appendChild", 1));
    JS_SetPropertyStr(ctx, body, "append",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst thisVal, int a2, JSValueConst *av) {
            for (int i = 0; i < a2; ++i) {
                if (JS_IsObject(av[i])) {
                    JSValue r = js_doc_bodyAppendChild(c2, thisVal, 1, &av[i]);
                    JS_FreeValue(c2, r);
                }
            }
            return JS_UNDEFINED;
        }, "append", 1));
    JS_SetPropertyStr(ctx, body, "prepend",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst thisVal, int a2, JSValueConst *av) {
            for (int i = 0; i < a2; ++i) {
                if (JS_IsObject(av[i])) {
                    JSValue r = js_doc_bodyAppendChild(c2, thisVal, 1, &av[i]);
                    JS_FreeValue(c2, r);
                }
            }
            return JS_UNDEFINED;
        }, "prepend", 1));
    JS_SetPropertyStr(ctx, body, "removeChild",
        JS_NewCFunction(ctx, js_noop, "removeChild", 1));
    // getElementsByTagName('*') returns an empty array-like (no elements)
    JS_SetPropertyStr(ctx, body, "getElementsByTagName",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            return JS_NewArray(c2);
        }, "getElementsByTagName", 1));
    JS_SetPropertyStr(ctx, body, "style", JS_NewObject(ctx));
    JS_SetPropertyStr(ctx, doc, "body", body);
    JS_SetPropertyStr(ctx, global, "document", doc);

    // document.fonts: stub a FontFaceSet that reports the game font as loaded.
    // The engine does: document.fonts.ready.then(fn).catch(fn)
    {
        JSValue fonts = JS_NewObject(ctx);
        JSValue ready = JS_NewObject(ctx);
        // both then() and catch() resolve immediately with a FontFaceSet
        JSValue thenFn = JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *av) {
            if (JS_IsFunction(c2, av[0])) {
                JSValue set = JS_NewObject(c2);
                JS_SetPropertyStr(c2, set, "check",
                    JS_NewCFunction(c2, [](JSContext *c3, JSValueConst, int, JSValueConst *) {
                        return JS_TRUE;
                    }, "check", 1));
                JS_Call(c2, av[0], JS_UNDEFINED, 1, &set);
                JS_FreeValue(c2, set);
            }
            // return a thenable so .catch() chains work
            JSValue p = JS_NewObject(c2);
            JS_SetPropertyStr(c2, p, "catch", JS_NewCFunction(c2,
                [](JSContext *c3, JSValueConst, int, JSValueConst *) {
                    return JS_UNDEFINED;
                }, "catch", 1));
            return p;
        }, "then", 1);
        JS_SetPropertyStr(ctx, ready, "then", thenFn);
        JS_SetPropertyStr(ctx, fonts, "ready", ready);
        JS_SetPropertyStr(ctx, doc, "fonts", fonts);
    }
    // __hrpgFontLoaded(name): true when the native canvas has that font
    // family registered. MV before 1.5 checks fonts by comparing
    // measureText of "GameFont, sans-serif" with "sans-serif", but the
    // canvas has no separate system sans-serif (it falls back to the game
    // font), so the widths always match; Graphics.isFontLoaded asks this.
    JS_SetPropertyStr(ctx, global, "__hrpgFontLoaded",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int argc, JSValueConst *av) {
            if (argc < 1) return JS_FALSE;
            const char *s = JS_ToCString(c2, av[0]);
            if (!s) return JS_FALSE;
            std::string name(s);
            JS_FreeCString(c2, s);
            while (!name.empty() && (name.front() == '"' || name.front() == '\'' || name.front() == ' '))
                name.erase(name.begin());
            while (!name.empty() && (name.back() == '"' || name.back() == '\'' || name.back() == ' '))
                name.pop_back();
            return JS_NewBool(c2, canvas2d::isFontLoaded(name));
        }, "__hrpgFontLoaded", 1));

    // Image constructor (must be constructible: engine uses `new Image()`)
    JSCFunctionType imageCtorFt = { .generic = js_image_new };
    JSValue imageCtor = JS_NewCFunction2(ctx, imageCtorFt.generic, "Image", 0,
                                          JS_CFUNC_constructor, 0);
    JSValue imageProto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, imageProto, "addEventListener",
        JS_NewCFunction(ctx, js_image_addEventListener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, imageProto, "removeEventListener",
        JS_NewCFunction(ctx, js_image_removeEventListener, "removeEventListener", 2));
    // src: plain property; the engine assigns image.src = url and our shim
    // intercepts via a setter defined with DefinePropertyGetSet.
    {
        JSAtom srcAtom = JS_NewAtom(ctx, "src");
        JSCFunctionType getterFt = { .getter = js_image_get_src };
        JSCFunctionType setterFt = { .setter = js_image_set_src };
        JSValue getter = JS_NewCFunction2(ctx, getterFt.generic, "get_src", 0,
                                          JS_CFUNC_getter, 0);
        JSValue setter = JS_NewCFunction2(ctx, setterFt.generic, "set_src", 1,
                                          JS_CFUNC_setter, 0);
        JS_DefinePropertyGetSet(ctx, imageProto, srcAtom, getter, setter,
                                JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
        JS_FreeAtom(ctx, srcAtom);
    }
    JS_SetConstructor(ctx, imageCtor, imageProto);
    // SetClassProto takes ownership of imageProto (set_value semantics),
    // so pass a dup and keep our own reference to free.
    JS_SetClassProto(ctx, g_imageClassId, JS_DupValue(ctx, imageProto));
    JS_FreeValue(ctx, imageProto);
    JS_SetPropertyStr(ctx, global, "Image", imageCtor);

    // XMLHttpRequest constructor
    JSCFunctionType xhrCtorFt = { .generic = js_xhr_new };
    JSValue xhrCtor = JS_NewCFunction2(ctx, xhrCtorFt.generic, "XMLHttpRequest", 0,
                                        JS_CFUNC_constructor, 0);
    JSValue xhrProto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, xhrProto, "open", JS_NewCFunction(ctx, js_xhr_open, "open", 2));
    JS_SetPropertyStr(ctx, xhrProto, "abort", JS_NewCFunction(ctx, js_xhr_abort, "abort", 0));
    JS_SetPropertyStr(ctx, xhrProto, "setRequestHeader",
        JS_NewCFunction(ctx, js_xhr_setRequestHeader, "setRequestHeader", 2));
    JS_SetPropertyStr(ctx, xhrProto, "getResponseHeader",
        JS_NewCFunction(ctx, js_xhr_getResponseHeader, "getResponseHeader", 1));
    JS_SetPropertyStr(ctx, xhrProto, "getAllResponseHeaders",
        JS_NewCFunction(ctx, js_xhr_getAllResponseHeaders, "getAllResponseHeaders", 0));
    JS_SetPropertyStr(ctx, xhrProto, "overrideMimeType",
        JS_NewCFunction(ctx, js_xhr_overrideMimeType, "overrideMimeType", 1));
    JS_SetPropertyStr(ctx, xhrProto, "send", JS_NewCFunction(ctx, js_xhr_send, "send", 0));
    JS_SetPropertyStr(ctx, xhrProto, "addEventListener",
        JS_NewCFunction(ctx, js_xhr_addEventListener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, xhrProto, "removeEventListener",
        JS_NewCFunction(ctx, js_xhr_removeEventListener, "removeEventListener", 2));
    for (JSValueConst tgt : {xhrProto, xhrCtor}) {
        JS_SetPropertyStr(ctx, tgt, "UNSENT", JS_NewInt32(ctx, 0));
        JS_SetPropertyStr(ctx, tgt, "OPENED", JS_NewInt32(ctx, 1));
        JS_SetPropertyStr(ctx, tgt, "HEADERS_RECEIVED", JS_NewInt32(ctx, 2));
        JS_SetPropertyStr(ctx, tgt, "LOADING", JS_NewInt32(ctx, 3));
        JS_SetPropertyStr(ctx, tgt, "DONE", JS_NewInt32(ctx, 4));
    }
    JS_SetConstructor(ctx, xhrCtor, xhrProto);
    JS_SetClassProto(ctx, g_xhrClassId, JS_DupValue(ctx, xhrProto));
    JS_FreeValue(ctx, xhrProto);
    JS_SetPropertyStr(ctx, global, "XMLHttpRequest", xhrCtor);

    // Web Worker constructor (same-thread; see js_worker_new)
    JSCFunctionType workerCtorFt = { .generic = js_worker_new };
    JSValue workerCtor = JS_NewCFunction2(ctx, workerCtorFt.generic, "Worker", 1,
                                          JS_CFUNC_constructor, 0);
    JSValue workerProto = JS_NewObject(ctx);
    JS_SetClassProto(ctx, g_workerClassId, JS_DupValue(ctx, workerProto));
    JS_SetConstructor(ctx, workerCtor, workerProto);
    JS_FreeValue(ctx, workerProto);
    JS_SetPropertyStr(ctx, global, "Worker", workerCtor);

    // Native whole-track vorbis decode for the stbvorbis-stream protocol
    // (see js_native_vorbis_decode). The polyfill layer swaps it in.
    JS_SetPropertyStr(ctx, global, "__nativeVorbisDecode",
        JS_NewCFunction(ctx, js_native_vorbis_decode, "__nativeVorbisDecode", 1));
    JS_SetPropertyStr(ctx, global, "__nativeStreamOpenBytes",
        JS_NewCFunction(ctx, js_native_stream_open_bytes, "__nativeStreamOpenBytes", 2));
    JS_SetPropertyStr(ctx, global, "__nativeStreamCtl",
        JS_NewCFunction(ctx, js_native_stream_ctl, "__nativeStreamCtl", 5));
    JS_SetPropertyStr(ctx, global, "__nativeVorbisOpen",
        JS_NewCFunction(ctx, js_native_vorbis_open, "__nativeVorbisOpen", 1));
    JS_SetPropertyStr(ctx, global, "__nativeVorbisRead",
        JS_NewCFunction(ctx, js_native_vorbis_read, "__nativeVorbisRead", 2));
    JS_SetPropertyStr(ctx, global, "__nativeVorbisClose",
        JS_NewCFunction(ctx, js_native_vorbis_close, "__nativeVorbisClose", 1));

    // Audio element (constructible)
    JSCFunctionType audioCtorFt = { .generic = js_audio_element_new };
    JSValue audioCtor = JS_NewCFunction2(ctx, audioCtorFt.generic, "Audio", 0,
                                         JS_CFUNC_constructor, 0);
    JS_SetPropertyStr(ctx, global, "Audio", audioCtor);
    // AudioContext + webkitAudioContext (constructible)
    JSCFunctionType acCtorFt = { .generic = js_audioContext_new };
    JSValue acCtor = JS_NewCFunction2(ctx, acCtorFt.generic, "AudioContext", 0,
                                      JS_CFUNC_constructor, 0);
    JS_SetPropertyStr(ctx, global, "AudioContext", acCtor);
    JS_SetPropertyStr(ctx, global, "webkitAudioContext", JS_DupValue(ctx, acCtor));

    // URL / Blob
    JSValue urlObj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, urlObj, "createObjectURL",
        JS_NewCFunction(ctx, js_url_createObjectURL, "createObjectURL", 1));
    JS_SetPropertyStr(ctx, urlObj, "revokeObjectURL",
        JS_NewCFunction(ctx, js_url_revokeObjectURL, "revokeObjectURL", 1));
    JS_SetPropertyStr(ctx, global, "URL", urlObj);
    JSCFunctionType blobFt = { .generic = js_blob_new };
    JSValue blobCtor = JS_NewCFunction2(ctx, blobFt.generic, "Blob", 1,
                                         JS_CFUNC_constructor, 0);
    JS_SetPropertyStr(ctx, global, "Blob", blobCtor);

    // NOTE: QuickJS (JS_NewContext) already registers the real typed-array
    // and DataView intrinsics. An earlier spike clobbered them with a single
    // clamped-Uint8 constructor aliased under every name (no prototypes, so
    // `x instanceof Uint8Array` threw) plus a get/setUint8-only DataView.
    // That broke the audio streaming decoder and silently quantized every
    // Float32/Int32 allocation. Do NOT reinstall shims here; the natives
    // are correct and complete.

    // require / process / nw
    JS_SetPropertyStr(ctx, global, "require",
        JS_NewCFunction(ctx, js_require, "require", 1));
    std::string projectRoot = win->gameRoot;
    while (projectRoot.size() > 1 && projectRoot.back() == '/') projectRoot.pop_back();
    if (projectRoot.size() > 4 &&
        projectRoot.compare(projectRoot.size() - 4, 4, "/www") == 0) {
        projectRoot = projectRoot.substr(0, projectRoot.size() - 4);
    }
    // Load optional per-game launch args (OMORI --<32-char-key> etc.) from
    // sidecar args.txt / steam_argv.txt, Launch_OMORI.bat, or streamed Steam appinfo.vdf.
    std::vector<std::string> launchArgs;
    {
        auto isHexChar = [](unsigned char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        };
        auto isHex32 = [&](const char *p, size_t n) {
            if (n != 32) return false;
            for (size_t k = 0; k < 32; ++k)
                if (!isHexChar((unsigned char)p[k])) return false;
            return true;
        };
        auto parseArgsText = [&](const std::string &txt) {
            size_t i = 0, n = txt.size();
            while (i < n) {
                while (i < n && (txt[i] == ' ' || txt[i] == '\t' || txt[i] == '\r' || txt[i] == '\n')) ++i;
                if (i >= n) break;
                size_t j = i;
                while (j < n && txt[j] != ' ' && txt[j] != '\t' && txt[j] != '\r' && txt[j] != '\n') ++j;
                if (j > i) {
                    std::string tok = txt.substr(i, j - i);
                    // Allow bare 32-char hex key in args.txt as well as --<32-char hex>.
                    if (isHex32(tok.c_str(), tok.size()))
                        tok = "--" + tok;
                    launchArgs.push_back(std::move(tok));
                }
                i = j;
            }
        };
        const std::string candidates[] = {
            projectRoot + "/args.txt",
            win->gameRoot + "/args.txt",
            projectRoot + "/steam_argv.txt",
            win->gameRoot + "/steam_argv.txt",
        };
        for (const auto &cand : candidates) {
            if (host::FileData *af = host::readFile(cand)) {
                std::string txt(reinterpret_cast<const char *>(af->data), af->size);
                host::freeFile(af);
                parseArgsText(txt);
                if (!launchArgs.empty()) break;
            }
        }
        if (launchArgs.empty()) {
            // Stream-scan Launch_OMORI.bat or Steam appinfo.vdf in 64 KB chunks
            // so a large multi-game appinfo.vdf never blows RAM, and prefer a
            // key found right after "OMORI.exe" when present.
            auto scanFileForHexArg = [&](const std::string &path, bool preferAnchor) -> std::string {
                FILE *fp = fopen(path.c_str(), "rb");
                if (!fp) return "";
                static constexpr size_t kChunk = 65536;
                static constexpr size_t kOverlap = 64;
                std::vector<char> buf(kChunk + kOverlap);
                size_t carry = 0;
                std::string firstKey;
                int anchorWindow = 0;
                auto isDelim = [](unsigned char c) {
                    return c == '\0' || c == ' ' || c == '"' || c == '\'' ||
                           c == '\r' || c == '\n' || c == '\t';
                };
                while (true) {
                    const size_t got = fread(buf.data() + carry, 1, kChunk, fp);
                    const size_t total = carry + got;
                    if (total < 34) break;
                    const size_t limit = (got == kChunk) ? (total - kOverlap) : total;
                    for (size_t i = 0; i < limit; ++i) {
                        if (anchorWindow > 0) --anchorWindow;
                        if (preferAnchor && i + 9 <= total &&
                            (buf[i] == 'O' || buf[i] == 'o') &&
                            (buf[i + 1] == 'M' || buf[i + 1] == 'm') &&
                            (buf[i + 2] == 'O' || buf[i + 2] == 'o') &&
                            (buf[i + 3] == 'R' || buf[i + 3] == 'r') &&
                            (buf[i + 4] == 'I' || buf[i + 4] == 'i') &&
                            buf[i + 5] == '.' &&
                            (buf[i + 6] == 'e' || buf[i + 6] == 'E') &&
                            (buf[i + 7] == 'x' || buf[i + 7] == 'X') &&
                            (buf[i + 8] == 'e' || buf[i + 8] == 'E')) {
                            anchorWindow = 4096;
                        }
                        if (i + 34 <= total && buf[i] == '-' && buf[i + 1] == '-' &&
                            isHex32(buf.data() + i + 2, 32) &&
                            (i + 34 == total || isDelim((unsigned char)buf[i + 34]))) {
                            std::string found(buf.data() + i, 34);
                            if (anchorWindow > 0 || !preferAnchor) {
                                fclose(fp);
                                return found;
                            }
                            if (firstKey.empty()) firstKey = std::move(found);
                        }
                    }
                    if (got < kChunk) break;
                    memmove(buf.data(), buf.data() + total - kOverlap, kOverlap);
                    carry = kOverlap;
                }
                fclose(fp);
                return firstKey;
            };
            const struct { std::string path; bool anchor; } hexFiles[] = {
                { projectRoot + "/Launch_OMORI.bat", false },
                { win->gameRoot + "/Launch_OMORI.bat", false },
                { projectRoot + "/appinfo.vdf", true },
                { win->gameRoot + "/appinfo.vdf", true },
            };
            for (const auto &hf : hexFiles) {
                std::string tok = scanFileForHexArg(hf.path, hf.anchor);
                if (!tok.empty()) {
                    launchArgs.push_back(std::move(tok));
                    break;
                }
            }
        }
    }

    JSValue processObj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, processObj, "platform", JS_NewString(ctx, "vita"));
    JS_SetPropertyStr(ctx, processObj, "arch", JS_NewString(ctx, "arm"));
    JS_SetPropertyStr(ctx, processObj, "execPath",
        JS_NewString(ctx, (projectRoot + "/eboot.bin").c_str()));
    JSValue envObj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, envObj, "APPDATA", JS_NewString(ctx, projectRoot.c_str()));
    JS_SetPropertyStr(ctx, envObj, "TEMP", JS_NewString(ctx, projectRoot.c_str()));
    JS_SetPropertyStr(ctx, processObj, "env", envObj);
    JS_SetPropertyStr(ctx, processObj, "cwd", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            dom::Window *w2 = (dom::Window *)JS_GetContextOpaque(c2);
            return JS_NewString(c2, (w2 && !w2->gameRoot.empty()) ? w2->gameRoot.c_str() : ".");
        }, "cwd", 0));
    JSValue procArgv = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, procArgv, 0, JS_NewString(ctx, "nw"));
    JS_SetPropertyUint32(ctx, procArgv, 1, JS_NewString(ctx, "index.html"));
    for (size_t i = 0; i < launchArgs.size(); ++i)
        JS_SetPropertyUint32(ctx, procArgv, (uint32_t)(i + 2), JS_NewString(ctx, launchArgs[i].c_str()));
    JS_SetPropertyStr(ctx, processObj, "argv", procArgv);
    JSValue mainModule = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, mainModule, "filename",
        JS_NewString(ctx, (win->gameRoot + "/Game.exe").c_str()));
    JS_SetPropertyStr(ctx, processObj, "mainModule", mainModule);
    JS_SetPropertyStr(ctx, global, "process", processObj);
    JSValue nwObj = JS_NewObject(ctx);
    JSValue appObj = JS_NewObject(ctx);
    JSValue nwArgv = JS_NewArray(ctx);
    for (size_t i = 0; i < launchArgs.size(); ++i)
        JS_SetPropertyUint32(ctx, nwArgv, (uint32_t)i, JS_NewString(ctx, launchArgs[i].c_str()));
    JS_SetPropertyStr(ctx, appObj, "argv", nwArgv);
    JS_SetPropertyStr(ctx, nwObj, "App", appObj);
    JS_SetPropertyStr(ctx, global, "nw", nwObj);

    // console
    JSValue console = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console, "log", JS_NewCFunction(ctx, js_console_log, "log", 1));
    JS_SetPropertyStr(ctx, console, "warn", JS_NewCFunction(ctx, js_console_warn, "warn", 1));
    JS_SetPropertyStr(ctx, console, "error", JS_NewCFunction(ctx, js_console_error, "error", 1));
    JS_SetPropertyStr(ctx, global, "console", console);

    // Unhandled promise rejections die silently by default in QuickJS. Log
    // them with stacks: async chains (fetch bodies, the audio reader loop,
    // decoder callbacks) fail inside promises, and without this the log
    // shows bytes fetched but no continuation and no error.
    JS_SetHostPromiseRejectionTracker(JS_GetRuntime(ctx),
        [](JSContext *c2, JSValueConst, JSValueConst reason, int is_handled, void *) {
            if (is_handled) return;
            JSValue stack = JS_GetPropertyStr(c2, reason, "stack");
            const char *s = JS_ToCString(c2, stack);
            vlogf("[promise] unhandled rejection: %s\n%s\n",
                  toStr(c2, reason).c_str(), s ? s : "");
            if (s) JS_FreeCString(c2, s);
            JS_FreeValue(c2, stack);
        }, nullptr);

    // navigator (userAgent must not match the mobile regex)
    JSValue navigator = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, navigator, "userAgent", JS_NewString(ctx, "VitaRuntime"));
    JS_SetPropertyStr(ctx, navigator, "platform", JS_NewString(ctx, "Vita"));
    JS_SetPropertyStr(ctx, global, "navigator", navigator);

    // matchMedia (used by iphone-inline-video shim at eval time)
    JS_SetPropertyStr(ctx, global, "matchMedia",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            JSValue res = JS_NewObject(c2);
            JS_SetPropertyStr(c2, res, "matches", JS_FALSE);
            return res;
        }, "matchMedia", 1));

    // location
    JSValue location = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, location, "href", JS_NewString(ctx, "file:///index.html"));
    JS_SetPropertyStr(ctx, location, "protocol", JS_NewString(ctx, "file:"));
    JS_SetPropertyStr(ctx, location, "host", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, location, "hostname", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, location, "pathname", JS_NewString(ctx, "/index.html"));
    JS_SetPropertyStr(ctx, location, "search", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, location, "hash", JS_NewString(ctx, ""));
    JS_SetPropertyStr(ctx, location, "origin", JS_NewString(ctx, "null"));
    JS_SetPropertyStr(ctx, global, "location", location);

    // performance.now(): the fluid timestep plugin and SceneManager both
    // call this for frame timing. Use a host-side steady clock.
    JSValue performance = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, performance, "now",
        JS_NewCFunction(ctx, [](JSContext *c2, JSValueConst, int, JSValueConst *) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return JS_NewFloat64(c2, ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6);
        }, "now", 0));
#ifdef QUICKJS_ON_V8
    {
        JSValue cp = JS_GetClassProto(ctx, g_canvasClassId);
        JSValue xp = JS_GetClassProto(ctx, g_contextClassId);
        v8_fast_runtime::install(ctx, g_canvasClassId, g_contextClassId, g_imageClassId,
                                 cp, xp, performance);
        JS_FreeValue(ctx, cp);
        JS_FreeValue(ctx, xp);
    }
#endif
    JS_SetPropertyStr(ctx, global, "performance", performance);

#ifdef VITA
    // Native vitaGL Effekseer bridge (used by mz_adapter_late.js).
    {
        JSValue efk = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, efk, "init", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewBool(c2, vita_effekseer::init() ? 1 : 0);
            }, "init", 0));
        JS_SetPropertyStr(ctx, efk, "isAvailable", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewBool(c2, vita_effekseer::isAvailable() ? 1 : 0);
            }, "isAvailable", 0));
        JS_SetPropertyStr(ctx, efk, "load", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                if (argc < 1) return JS_NewInt32(c2, 0);
                const char *url = JS_ToCString(c2, argv[0]);
                double mag = 1.0;
                if (argc >= 2 && JS_IsNumber(argv[1])) JS_ToFloat64(c2, &mag, argv[1]);
                const int id = url ? vita_effekseer::loadEffect(url, (float)mag) : 0;
                if (url) JS_FreeCString(c2, url);
                return JS_NewInt32(c2, id);
            }, "load", 2));
        JS_SetPropertyStr(ctx, efk, "release", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t id = 0;
                if (argc >= 1) JS_ToInt32(c2, &id, argv[0]);
                if (id > 0) vita_effekseer::releaseEffect(id);
                return JS_UNDEFINED;
            }, "release", 1));
        JS_SetPropertyStr(ctx, efk, "play", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t id = 0;
                if (argc >= 1) JS_ToInt32(c2, &id, argv[0]);
                return JS_NewInt32(c2, id > 0 ? vita_effekseer::play(id) : -1);
            }, "play", 1));
        JS_SetPropertyStr(ctx, efk, "stop", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1;
                if (argc >= 1) JS_ToInt32(c2, &hid, argv[0]);
                vita_effekseer::stop(hid);
                return JS_UNDEFINED;
            }, "stop", 1));
        JS_SetPropertyStr(ctx, efk, "stopAll", JS_NewCFunction(ctx,
            [](JSContext *, JSValueConst, int, JSValueConst *) {
                vita_effekseer::stopAll();
                return JS_UNDEFINED;
            }, "stopAll", 0));
        JS_SetPropertyStr(ctx, efk, "exists", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1;
                if (argc >= 1) JS_ToInt32(c2, &hid, argv[0]);
                return JS_NewBool(c2, vita_effekseer::exists(hid) ? 1 : 0);
            }, "exists", 1));
        JS_SetPropertyStr(ctx, efk, "setLocation", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1; double x = 0, y = 0, z = 0;
                if (argc >= 4) {
                    JS_ToInt32(c2, &hid, argv[0]);
                    JS_ToFloat64(c2, &x, argv[1]);
                    JS_ToFloat64(c2, &y, argv[2]);
                    JS_ToFloat64(c2, &z, argv[3]);
                    vita_effekseer::setLocation(hid, (float)x, (float)y, (float)z);
                }
                return JS_UNDEFINED;
            }, "setLocation", 4));
        JS_SetPropertyStr(ctx, efk, "setRotation", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1; double x = 0, y = 0, z = 0;
                if (argc >= 4) {
                    JS_ToInt32(c2, &hid, argv[0]);
                    JS_ToFloat64(c2, &x, argv[1]);
                    JS_ToFloat64(c2, &y, argv[2]);
                    JS_ToFloat64(c2, &z, argv[3]);
                    vita_effekseer::setRotation(hid, (float)x, (float)y, (float)z);
                }
                return JS_UNDEFINED;
            }, "setRotation", 4));
        JS_SetPropertyStr(ctx, efk, "setScale", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1; double x = 1, y = 1, z = 1;
                if (argc >= 4) {
                    JS_ToInt32(c2, &hid, argv[0]);
                    JS_ToFloat64(c2, &x, argv[1]);
                    JS_ToFloat64(c2, &y, argv[2]);
                    JS_ToFloat64(c2, &z, argv[3]);
                    vita_effekseer::setScale(hid, (float)x, (float)y, (float)z);
                }
                return JS_UNDEFINED;
            }, "setScale", 4));
        JS_SetPropertyStr(ctx, efk, "setSpeed", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t hid = -1; double s = 1.0;
                if (argc >= 2) {
                    JS_ToInt32(c2, &hid, argv[0]);
                    JS_ToFloat64(c2, &s, argv[1]);
                    vita_effekseer::setSpeed(hid, (float)s);
                }
                return JS_UNDEFINED;
            }, "setSpeed", 2));
        JS_SetPropertyStr(ctx, efk, "update", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                double df = 1.0;
                if (argc >= 1 && JS_IsNumber(argv[0])) JS_ToFloat64(c2, &df, argv[0]);
                vita_effekseer::update((float)df);
                return JS_UNDEFINED;
            }, "update", 1));
        JS_SetPropertyStr(ctx, efk, "setProjection", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                if (argc < 1 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
                float m[16];
                for (uint32_t i = 0; i < 16; ++i) {
                    JSValue el = JS_GetPropertyUint32(c2, argv[0], i);
                    double v = 0.0;
                    JS_ToFloat64(c2, &v, el);
                    JS_FreeValue(c2, el);
                    m[i] = (float)v;
                }
                vita_effekseer::setProjectionMatrix(m);
                return JS_UNDEFINED;
            }, "setProjection", 1));
        JS_SetPropertyStr(ctx, efk, "setCamera", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                if (argc < 1 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
                float m[16];
                for (uint32_t i = 0; i < 16; ++i) {
                    JSValue el = JS_GetPropertyUint32(c2, argv[0], i);
                    double v = 0.0;
                    JS_ToFloat64(c2, &v, el);
                    JS_FreeValue(c2, el);
                    m[i] = (float)v;
                }
                vita_effekseer::setCameraMatrix(m);
                return JS_UNDEFINED;
            }, "setCamera", 1));
        JS_SetPropertyStr(ctx, efk, "drawHandle", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                if (argc < 6) return JS_UNDEFINED;
                dom::Canvas *target = nullptr;
                if (!resolveSource(c2, argv[0], target) || !target) return JS_UNDEFINED;
                int32_t hid = -1, vx = 0, vy = 0, vw = 0, vh = 0;
                JS_ToInt32(c2, &hid, argv[1]);
                JS_ToInt32(c2, &vx, argv[2]);
                JS_ToInt32(c2, &vy, argv[3]);
                JS_ToInt32(c2, &vw, argv[4]);
                JS_ToInt32(c2, &vh, argv[5]);
                vita_effekseer::drawHandle(target, hid, vx, vy, vw, vh);
                return JS_UNDEFINED;
            }, "drawHandle", 6));
        JS_SetPropertyStr(ctx, global, "__hrpgEfk", efk);
    }
#endif

    // Vita OSK bridge: window.__hrpgOpenOsk(title, initial, maxLen, numeric) -> string | null
    // __hrpgFileExists(url): does a game-relative file exist (same lookup as a
    // real load)? Lets mv_window_release.js preload battle animation sheets
    // without a missing file turning into MV's "Loading Error" screen.
    JS_SetPropertyStr(ctx, global, "__hrpgFileExists", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_FALSE;
            return JS_NewBool(c2, host::fileExists(toStr(c2, argv[0])));
        }, "__hrpgFileExists", 1));

    JS_SetPropertyStr(ctx, global, "__hrpgOpenOsk", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (!g_oskCallback) return JS_NULL;
            std::string title = argc >= 1 ? toStr(c2, argv[0]) : "Input";
            std::string initial = argc >= 2 ? toStr(c2, argv[1]) : "";
            int32_t maxLen = 128;
            if (argc >= 3 && JS_IsNumber(argv[2])) JS_ToInt32(c2, &maxLen, argv[2]);
            bool numeric = argc >= 4 && JS_ToBool(c2, argv[3]) == 1;
            std::string out;
            if (!g_oskCallback(title, initial, maxLen, numeric, out))
                return JS_NULL;
            return JS_NewString(c2, out.c_str());
        }, "__hrpgOpenOsk", 4));

    JS_SetPropertyStr(ctx, global, "__hrpgDispatchText", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_UNDEFINED;
            std::string s = toStr(c2, argv[0]);
            size_t i = 0, n = s.size();
            while (i < n) {
                uint32_t cp = 0;
                unsigned char c = static_cast<unsigned char>(s[i]);
                if (c < 0x80) { cp = c; ++i; }
                else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
                    cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
                    i += 2;
                } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
                    cp = ((c & 0x0F) << 12) |
                         ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                         (static_cast<unsigned char>(s[i + 2]) & 0x3F);
                    i += 3;
                } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
                    cp = ((c & 0x07) << 18) |
                         ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                         ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                         (static_cast<unsigned char>(s[i + 3]) & 0x3F);
                    i += 4;
                } else { ++i; continue; }
                dispatchCharEvent(c2, cp);
            }
            return JS_UNDEFINED;
        }, "__hrpgDispatchText", 1));

#ifdef VITA
    // HardRPG Crash Rescue native bindings.
    {
        JSValue rescue = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, rescue, "enabled", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewBool(c2, vita_rescue::enabled() ? 1 : 0);
            }, "enabled", 0));
        JS_SetPropertyStr(ctx, rescue, "setPausedNote", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                vita_rescue::setPausedNote(argc >= 1 ? toStr(c2, argv[0]) : "");
                return JS_UNDEFINED;
            }, "setPausedNote", 1));
        JS_SetPropertyStr(ctx, rescue, "hasResumeRequest", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int, JSValueConst *) {
                return JS_NewBool(c2, vita_rescue::hasResumeRequest() ? 1 : 0);
            }, "hasResumeRequest", 0));
        JS_SetPropertyStr(ctx, rescue, "readRescue", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int, JSValueConst *) -> JSValue {
                std::string meta, save;
                if (!vita_rescue::readRescue(meta, save)) return JS_NULL;
                JSValue res = JS_NewObject(c2);
                JS_SetPropertyStr(c2, res, "metaJson", JS_NewString(c2, meta.c_str()));
                JS_SetPropertyStr(c2, res, "saveJson", JS_NewString(c2, save.c_str()));
                return res;
            }, "readRescue", 0));
        JS_SetPropertyStr(ctx, rescue, "flush", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                if (argc >= 3) {
                    vita_rescue::enqueueFlush(toStr(c2, argv[0]), toStr(c2, argv[1]), toStr(c2, argv[2]));
                }
                return JS_UNDEFINED;
            }, "flush", 3));
        JS_SetPropertyStr(ctx, rescue, "flushSync", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                std::string save = argc >= 1 ? toStr(c2, argv[0]) : "";
                std::string meta = argc >= 2 ? toStr(c2, argv[1]) : "";
                std::string launcher = argc >= 3 ? toStr(c2, argv[2]) : "";
                bool markLeft = argc >= 4 && JS_ToBool(c2, argv[3]) == 1;
                std::string err = argc >= 5 ? toStr(c2, argv[4]) : "";
                bool ok = vita_rescue::flushSync(save, meta, launcher, markLeft, err);
                return JS_NewBool(c2, ok ? 1 : 0);
            }, "flushSync", 5));
        JS_SetPropertyStr(ctx, rescue, "clear", JS_NewCFunction(ctx,
            [](JSContext *, JSValueConst, int, JSValueConst *) {
                vita_rescue::clear();
                return JS_UNDEFINED;
            }, "clear", 0));
        JS_SetPropertyStr(ctx, rescue, "writeFailed", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                vita_rescue::writeFailed(argc >= 1 ? toStr(c2, argv[0]) : "Resume failed");
                return JS_UNDEFINED;
            }, "writeFailed", 1));
        JS_SetPropertyStr(ctx, rescue, "writeState", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) {
                int32_t slot = 0;
                if (argc < 3 || JS_ToInt32(c2, &slot, argv[0]) < 0) return JS_FALSE;
                bool ok = vita_rescue::writeState(slot, toStr(c2, argv[1]), toStr(c2, argv[2]));
                return JS_NewBool(c2, ok ? 1 : 0);
            }, "writeState", 3));
        JS_SetPropertyStr(ctx, rescue, "readState", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
                int32_t slot = 0;
                if (argc < 1 || JS_ToInt32(c2, &slot, argv[0]) < 0) return JS_NULL;
                std::string meta, save;
                if (!vita_rescue::readState(slot, meta, save)) return JS_NULL;
                JSValue res = JS_NewObject(c2);
                JS_SetPropertyStr(c2, res, "metaJson", JS_NewString(c2, meta.c_str()));
                JS_SetPropertyStr(c2, res, "saveJson", JS_NewStringLen(c2, save.data(), save.size()));
                return res;
            }, "readState", 1));
        JS_SetPropertyStr(ctx, rescue, "stateMeta", JS_NewCFunction(ctx,
            [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
                int32_t slot = 0;
                if (argc < 1 || JS_ToInt32(c2, &slot, argv[0]) < 0) return JS_NULL;
                std::string meta = vita_rescue::stateMeta(slot);
                return meta.empty() ? JS_NULL : JS_NewString(c2, meta.c_str());
            }, "stateMeta", 1));
        JS_SetPropertyStr(ctx, global, "HardRPGRescueNative", rescue);
    }
#endif

    // Native UTF-8 decode from ArrayBuffer / TypedArray (zero JS loop / zero GC).
    JS_SetPropertyStr(ctx, global, "__hrpgUtf8Decode", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_NewString(c2, "");
            const uint8_t *ptr = nullptr;
            size_t len = 0;
            size_t abLen = 0;
            uint8_t *ab = JS_GetArrayBuffer(c2, &abLen, argv[0]);
            if (ab) {
                ptr = ab;
                len = abLen;
            } else {
                size_t byteOff = 0, byteLen = 0, bpe = 0;
                JSValue backing = JS_GetTypedArrayBuffer(c2, argv[0], &byteOff, &byteLen, &bpe);
                if (!JS_IsException(backing)) {
                    size_t bLen = 0;
                    uint8_t *base = JS_GetArrayBuffer(c2, &bLen, backing);
                    if (base && byteOff + byteLen <= bLen) {
                        ptr = base + byteOff;
                        len = byteLen;
                    }
                    JS_FreeValue(c2, backing);
                } else {
                    JSValue exc = JS_GetException(c2);
                    JS_FreeValue(c2, exc);
                }
            }
            if (!ptr || len == 0) return JS_NewString(c2, "");
            // Strip UTF-8 BOM (EF BB BF) to match Web TextDecoder('utf-8').
            if (len >= 3 && ptr[0] == 0xEF && ptr[1] == 0xBB && ptr[2] == 0xBF) {
                ptr += 3;
                len -= 3;
            }
            return JS_NewStringLen(c2, reinterpret_cast<const char *>(ptr), len);
        }, "__hrpgUtf8Decode", 1));

    // Native SHA-256 returning 64-char lowercase hex (string or ArrayBuffer/TypedArray).
    JS_SetPropertyStr(ctx, global, "__hrpgSha256Hex", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_UNDEFINED;
            const uint8_t *data = nullptr;
            size_t len = 0;
            const char *cstr = nullptr;
            JSValue backing = JS_UNDEFINED;

            if (JS_IsString(argv[0])) {
                cstr = JS_ToCStringLen(c2, &len, argv[0]);
                data = reinterpret_cast<const uint8_t *>(cstr);
            } else {
                size_t abLen = 0;
                uint8_t *ab = JS_GetArrayBuffer(c2, &abLen, argv[0]);
                if (ab) {
                    data = ab;
                    len = abLen;
                } else {
                    size_t byteOff = 0, byteLen = 0, bpe = 0;
                    backing = JS_GetTypedArrayBuffer(c2, argv[0], &byteOff, &byteLen, &bpe);
                    if (!JS_IsException(backing)) {
                        size_t bLen = 0;
                        uint8_t *base = JS_GetArrayBuffer(c2, &bLen, backing);
                        if (base && byteOff + byteLen <= bLen) {
                            data = base + byteOff;
                            len = byteLen;
                        }
                    } else {
                        JSValue exc = JS_GetException(c2);
                        JS_FreeValue(c2, exc);
                        backing = JS_UNDEFINED;
                    }
                }
            }

            static const uint32_t K[64] = {
                0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
                0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
                0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
                0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
                0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
                0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
                0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
                0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
            };
            uint32_t H[8] = {
                0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
            };
            auto rotr = [](uint32_t x, unsigned n) -> uint32_t {
                return (x >> n) | (x << (32u - n));
            };
            auto processBlock = [&](const uint8_t *blk) {
                uint32_t w[64];
                for (int i = 0; i < 16; ++i) {
                    w[i] = ((uint32_t)blk[i * 4] << 24) |
                           ((uint32_t)blk[i * 4 + 1] << 16) |
                           ((uint32_t)blk[i * 4 + 2] << 8) |
                           (uint32_t)blk[i * 4 + 3];
                }
                for (int i = 16; i < 64; ++i) {
                    const uint32_t x = w[i - 15], y = w[i - 2];
                    const uint32_t s0 = rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
                    const uint32_t s1 = rotr(y, 17) ^ rotr(y, 19) ^ (y >> 10);
                    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
                }
                uint32_t a = H[0], b = H[1], c = H[2], d = H[3];
                uint32_t e = H[4], f = H[5], g = H[6], h = H[7];
                for (int i = 0; i < 64; ++i) {
                    const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                    const uint32_t ch = (e & f) ^ ((~e) & g);
                    const uint32_t t1 = h + S1 + ch + K[i] + w[i];
                    const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                    const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                    const uint32_t t2 = S0 + maj;
                    h = g; g = f; f = e; e = d + t1;
                    d = c; c = b; b = a; a = t1 + t2;
                }
                H[0] += a; H[1] += b; H[2] += c; H[3] += d;
                H[4] += e; H[5] += f; H[6] += g; H[7] += h;
            };

            size_t off = 0;
            while (data && off + 64 <= len) {
                processBlock(data + off);
                off += 64;
            }
            uint8_t tail[128] = {};
            const size_t rem = data ? (len - off) : 0;
            if (rem > 0) std::memcpy(tail, data + off, rem);
            tail[rem] = 0x80u;
            const size_t padLen = (rem < 56) ? 64 : 128;
            const uint64_t bitLen = (uint64_t)len * 8ull;
            for (int i = 0; i < 8; ++i)
                tail[padLen - 1 - i] = (uint8_t)((bitLen >> (i * 8)) & 0xFFu);
            processBlock(tail);
            if (padLen == 128) processBlock(tail + 64);

            if (cstr) JS_FreeCString(c2, cstr);
            if (!JS_IsUndefined(backing)) JS_FreeValue(c2, backing);

            static const char kHex[] = "0123456789abcdef";
            char hex[64];
            for (int i = 0; i < 8; ++i) {
                for (int j = 0; j < 8; ++j)
                    hex[i * 8 + j] = kHex[(H[i] >> ((7 - j) * 4)) & 0xFu];
            }
            return JS_NewStringLen(c2, hex, 64);
        }, "__hrpgSha256Hex", 1));

    // Native zlib sync codec: mode 0=inflate (zlib/gzip auto), 1=deflate (zlib),
    // 2=gunzip, 3=gzip, 4=inflateRaw, 5=deflateRaw. Returns ArrayBuffer.
    JS_SetPropertyStr(ctx, global, "__hrpgZlibOp", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 2) return JS_ThrowTypeError(c2, "__hrpgZlibOp requires (bytes, mode)");
            int32_t mode = 0;
            JS_ToInt32(c2, &mode, argv[1]);

            const uint8_t *inPtr = nullptr;
            size_t inLen = 0;
            JSValue backing = JS_UNDEFINED;
            uint8_t *ab = JS_GetArrayBuffer(c2, &inLen, argv[0]);
            if (ab) {
                inPtr = ab;
            } else {
                size_t bo = 0, bl = 0, bpe = 0;
                backing = JS_GetTypedArrayBuffer(c2, argv[0], &bo, &bl, &bpe);
                if (!JS_IsException(backing)) {
                    size_t backingLen = 0;
                    uint8_t *base = JS_GetArrayBuffer(c2, &backingLen, backing);
                    if (base && bo + bl <= backingLen) {
                        inPtr = base + bo;
                        inLen = bl;
                    }
                } else {
                    JSValue exc = JS_GetException(c2);
                    JS_FreeValue(c2, exc);
                    backing = JS_UNDEFINED;
                }
            }
            if (!inPtr && inLen > 0) {
                if (!JS_IsUndefined(backing)) JS_FreeValue(c2, backing);
                return JS_ThrowTypeError(c2, "__hrpgZlibOp input must be ArrayBuffer or TypedArray");
            }

            std::vector<uint8_t> out;
            static constexpr size_t kMaxOut = 32u * 1024u * 1024u;
            int zrc = Z_OK;
            if (mode == 0 || mode == 2 || mode == 4) {
                z_stream strm{};
                strm.next_in = const_cast<Bytef *>(inPtr);
                strm.avail_in = static_cast<uInt>(inLen);
                const int wbits = (mode == 4) ? -15 : (15 + 32);
                zrc = inflateInit2(&strm, wbits);
                if (zrc == Z_OK) {
                    size_t cap = std::max<size_t>(inLen * 4u, 4096u);
                    if (cap > kMaxOut) cap = kMaxOut;
                    out.resize(cap);
                    for (;;) {
                        if (strm.total_out >= out.size()) {
                            if (out.size() >= kMaxOut) { zrc = Z_BUF_ERROR; break; }
                            size_t nextCap = std::min<size_t>(out.size() * 2u, kMaxOut);
                            out.resize(nextCap);
                        }
                        strm.next_out = out.data() + strm.total_out;
                        strm.avail_out = static_cast<uInt>(out.size() - strm.total_out);
                        zrc = inflate(&strm, Z_NO_FLUSH);
                        if (zrc == Z_STREAM_END) {
                            out.resize(strm.total_out);
                            zrc = Z_OK;
                            break;
                        }
                        if (zrc != Z_OK && zrc != Z_BUF_ERROR) break;
                        if (zrc == Z_BUF_ERROR && strm.avail_in == 0 && strm.avail_out > 0) break;
                    }
                    inflateEnd(&strm);
                }
            } else if (mode == 1 || mode == 3 || mode == 5) {
                z_stream strm{};
                strm.next_in = const_cast<Bytef *>(inPtr);
                strm.avail_in = static_cast<uInt>(inLen);
                const int wbits = (mode == 3) ? (15 + 16) : (mode == 5 ? -15 : 15);
                zrc = deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, wbits, 8, Z_DEFAULT_STRATEGY);
                if (zrc == Z_OK) {
                    size_t cap = static_cast<size_t>(deflateBound(&strm, static_cast<uLong>(inLen))) + 64u;
                    out.resize(cap);
                    strm.next_out = out.data();
                    strm.avail_out = static_cast<uInt>(out.size());
                    zrc = deflate(&strm, Z_FINISH);
                    if (zrc == Z_STREAM_END) {
                        out.resize(strm.total_out);
                        zrc = Z_OK;
                    }
                    deflateEnd(&strm);
                }
            } else {
                zrc = Z_STREAM_ERROR;
            }
            if (!JS_IsUndefined(backing)) JS_FreeValue(c2, backing);
            if (zrc != Z_OK) {
                return JS_ThrowInternalError(c2, "zlib op %d failed (rc=%d)", (int)mode, zrc);
            }
            return JS_NewArrayBufferCopy(c2, out.data(), out.size());
        }, "__hrpgZlibOp", 2));

    // Native AES-128/192/256-CTR streaming helper: (keyU8, state33U8, dataU8) -> ArrayBuffer.
    // Mutates state33U8 in-place (counter[16] + ks[16] + ksUsed[1]) across update() calls.
    JS_SetPropertyStr(ctx, global, "__hrpgAesCtrCrypt", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 3) return JS_ThrowTypeError(c2, "__hrpgAesCtrCrypt requires (key, state33, data)");
            auto getBytes = [&](JSValueConst v, uint8_t **ptrOut, size_t *lenOut, JSValue *backOut) -> bool {
                *ptrOut = nullptr; *lenOut = 0; *backOut = JS_UNDEFINED;
                uint8_t *ab = JS_GetArrayBuffer(c2, lenOut, v);
                if (ab) { *ptrOut = ab; return true; }
                size_t bo = 0, bl = 0, bpe = 0;
                *backOut = JS_GetTypedArrayBuffer(c2, v, &bo, &bl, &bpe);
                if (!JS_IsException(*backOut)) {
                    size_t bLen = 0;
                    uint8_t *base = JS_GetArrayBuffer(c2, &bLen, *backOut);
                    if (base && bo + bl <= bLen) {
                        *ptrOut = base + bo;
                        *lenOut = bl;
                        return true;
                    }
                } else {
                    JSValue exc = JS_GetException(c2);
                    JS_FreeValue(c2, exc);
                    *backOut = JS_UNDEFINED;
                }
                return false;
            };
            uint8_t *kPtr = nullptr, *sPtr = nullptr, *dPtr = nullptr;
            size_t kLen = 0, sLen = 0, dLen = 0;
            JSValue kBack = JS_UNDEFINED, sBack = JS_UNDEFINED, dBack = JS_UNDEFINED;
            const bool ok = getBytes(argv[0], &kPtr, &kLen, &kBack) &&
                            getBytes(argv[1], &sPtr, &sLen, &sBack) &&
                            getBytes(argv[2], &dPtr, &dLen, &dBack);
            auto cleanup = [&]() {
                if (!JS_IsUndefined(kBack)) JS_FreeValue(c2, kBack);
                if (!JS_IsUndefined(sBack)) JS_FreeValue(c2, sBack);
                if (!JS_IsUndefined(dBack)) JS_FreeValue(c2, dBack);
            };
            if (!ok || sLen < 33 || (kLen != 16 && kLen != 24 && kLen != 32)) {
                cleanup();
                return JS_ThrowTypeError(c2, "invalid AES-CTR key/state/data arguments");
            }
            hrpg_crypto::AesCtr ctr;
            if (!ctr.loadState(kPtr, kLen, sPtr)) {
                cleanup();
                return JS_ThrowInternalError(c2, "AES-CTR init failed");
            }
            std::vector<uint8_t> out(dLen);
            if (dLen > 0) ctr.crypt(dPtr, out.data(), dLen);
            ctr.saveState(sPtr);
            cleanup();
            return JS_NewArrayBufferCopy(c2, out.data(), out.size());
        }, "__hrpgAesCtrCrypt", 3));

    // Native C++ LZString Base64 codec (matches MV lz-string.js 1.3.3/1.4.4).
    JS_SetPropertyStr(ctx, global, "__hrpgLzCompressToBase64", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_NewString(c2, "");
            size_t len = 0;
            const char *ptr = JS_ToCStringLen(c2, &len, argv[0]);
            if (!ptr) return JS_UNDEFINED;
            std::string b64 = lz_native::compressToBase64(ptr, len);
            JS_FreeCString(c2, ptr);
            return JS_NewStringLen(c2, b64.data(), b64.size());
        }, "__hrpgLzCompressToBase64", 1));

    JS_SetPropertyStr(ctx, global, "__hrpgLzDecompressFromBase64", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_NewString(c2, "");
            size_t len = 0;
            const char *ptr = JS_ToCStringLen(c2, &len, argv[0]);
            if (!ptr) return JS_UNDEFINED;
            std::string out;
            const bool ok = lz_native::decompressFromBase64(ptr, len, out);
            JS_FreeCString(c2, ptr);
            if (!ok) return JS_UNDEFINED;
            return JS_NewStringLen(c2, out.data(), out.size());
        }, "__hrpgLzDecompressFromBase64", 1));

    // Native zlib deflate/inflate for RPG Maker MZ saves (Latin-1 binary string
    // format identical to pako.deflate(..., {to:'string', level:1}) / pako.inflate).
    JS_SetPropertyStr(ctx, global, "__hrpgZlibDeflate", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_UNDEFINED;
            size_t inLen = 0;
            const char *inPtr = JS_ToCStringLen(c2, &inLen, argv[0]);
            if (!inPtr) return JS_UNDEFINED;
            int32_t level = 1;
            if (argc >= 2) JS_ToInt32(c2, &level, argv[1]);
            if (level < 0) level = 0;
            if (level > 9) level = 9;
            uLongf outCap = compressBound((uLong)inLen) + 64u;
            std::vector<uint8_t> out(outCap);
            uLongf outLen = outCap;
            const int rc = compress2(out.data(), &outLen,
                                     reinterpret_cast<const Bytef *>(inPtr),
                                     (uLong)inLen, level);
            JS_FreeCString(c2, inPtr);
            if (rc != Z_OK) return JS_UNDEFINED;
            // Encode each compressed byte 0..255 as a Latin-1 codepoint U+0000..U+00FF in UTF-8.
            std::string utf8;
            utf8.reserve((size_t)outLen * 2u);
            for (uLongf i = 0; i < outLen; ++i) {
                const uint8_t b = out[i];
                if (b < 0x80u) {
                    utf8.push_back((char)b);
                } else {
                    utf8.push_back((char)(0xC0u | (b >> 6)));
                    utf8.push_back((char)(0x80u | (b & 0x3Fu)));
                }
            }
            return JS_NewStringLen(c2, utf8.data(), utf8.size());
        }, "__hrpgZlibDeflate", 2));

    JS_SetPropertyStr(ctx, global, "__hrpgZlibInflate", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_UNDEFINED;
            size_t utf8Len = 0;
            const char *utf8Ptr = JS_ToCStringLen(c2, &utf8Len, argv[0]);
            if (!utf8Ptr) return JS_UNDEFINED;
            // Decode UTF-8 representation of Latin-1 codepoints U+0000..U+00FF back to raw bytes.
            std::vector<uint8_t> raw;
            raw.reserve(utf8Len);
            bool valid = true;
            for (size_t i = 0; i < utf8Len; ) {
                const uint8_t c0 = (uint8_t)utf8Ptr[i];
                if (c0 < 0x80u) {
                    raw.push_back(c0);
                    i += 1;
                } else if ((c0 & 0xFCu) == 0xC0u && i + 1 < utf8Len) {
                    const uint8_t c1 = (uint8_t)utf8Ptr[i + 1];
                    if ((c1 & 0xC0u) != 0x80u) { valid = false; break; }
                    raw.push_back((uint8_t)(((c0 & 0x03u) << 6) | (c1 & 0x3Fu)));
                    i += 2;
                } else {
                    valid = false;
                    break;
                }
            }
            JS_FreeCString(c2, utf8Ptr);
            if (!valid || raw.empty()) return JS_UNDEFINED;
            z_stream zs = {};
            if (inflateInit(&zs) != Z_OK) return JS_UNDEFINED;
            zs.next_in = raw.data();
            zs.avail_in = (uInt)raw.size();
            std::string out;
            out.reserve(raw.size() * 4u);
            char chunk[16384];
            int zrc = Z_OK;
            do {
                zs.next_out = reinterpret_cast<Bytef *>(chunk);
                zs.avail_out = sizeof(chunk);
                zrc = inflate(&zs, Z_NO_FLUSH);
                if (zrc != Z_OK && zrc != Z_STREAM_END) {
                    inflateEnd(&zs);
                    return JS_UNDEFINED;
                }
                const size_t got = sizeof(chunk) - zs.avail_out;
                if (got > 0) out.append(chunk, got);
            } while (zrc != Z_STREAM_END);
            inflateEnd(&zs);
            return JS_NewStringLen(c2, out.data(), out.size());
        }, "__hrpgZlibInflate", 1));

    JS_SetPropertyStr(ctx, global, "__hrpgSetEncryptionKey", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_UNDEFINED;
            std::string hex;
            if (JS_IsString(argv[0])) {
                hex = toStr(c2, argv[0]);
            } else if (JS_IsArray(c2, argv[0])) {
                for (uint32_t i = 0; i < 16; ++i) {
                    JSValue v = JS_GetPropertyUint32(c2, argv[0], i);
                    std::string part = toStr(c2, v);
                    JS_FreeValue(c2, v);
                    if (part.size() == 1) hex.push_back('0');
                    hex += part;
                }
            }
            if (hex.size() >= 32) {
                host::setEncryptionKeyHex(hex.c_str());
            }
            return JS_UNDEFINED;
        }, "__hrpgSetEncryptionKey", 1));

    // Diagnostic checkpoint capture: dumps the current Graphics game canvas
    // as an uncompressed 24-bit BMP to ux0:/data/cap_<tag>.bmp so PC reference
    // runs and Vita runs can be compared pixel-for-pixel at exact checkpoints.
    JS_SetPropertyStr(ctx, global, "__hrpgCaptureFrame", JS_NewCFunction(ctx,
        [](JSContext *c2, JSValueConst, int argc, JSValueConst *argv) -> JSValue {
            if (argc < 1) return JS_FALSE;
            const char *rawTag = JS_ToCString(c2, argv[0]);
            if (!rawTag) return JS_FALSE;
            std::string tag;
            for (const char *p = rawTag; *p && tag.size() < 48; ++p) {
                const char ch = *p;
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.')
                    tag.push_back(ch);
                else
                    tag.push_back('_');
            }
            JS_FreeCString(c2, rawTag);
            if (tag.empty()) tag = "shot";

            JSValue gObj = JS_GetGlobalObject(c2);
            JSValue gfx = JS_GetPropertyStr(c2, gObj, "Graphics");
            JSValue cv = JS_UNDEFINED;
            if (JS_IsObject(gfx)) {
                cv = JS_GetPropertyStr(c2, gfx, "_canvas");
                if (JS_IsUndefined(cv) || JS_IsNull(cv)) {
                    JS_FreeValue(c2, cv);
                    JSValue app = JS_GetPropertyStr(c2, gfx, "app");
                    if (JS_IsObject(app)) cv = JS_GetPropertyStr(c2, app, "view");
                    else cv = JS_UNDEFINED;
                    JS_FreeValue(c2, app);
                }
            }
            JS_FreeValue(c2, gfx);
            JS_FreeValue(c2, gObj);

            dom::Canvas *can = JS_IsObject(cv) ? (dom::Canvas *)JS_GetOpaque(cv, g_canvasClassId) : nullptr;
            JS_FreeValue(c2, cv);
            if (!can || can->width <= 0 || can->height <= 0) return JS_FALSE;

            const int w = can->width, h = can->height;
            std::vector<uint8_t> rgba((size_t)w * (size_t)h * 4u);
            canvas2d::getImageData(can, 0, 0, w, h, rgba.data());

            const uint32_t rowStride = ((uint32_t)w * 3u + 3u) & ~3u;
            const uint32_t pixelBytes = rowStride * (uint32_t)h;
            const uint32_t fileSize = 54u + pixelBytes;
            uint8_t hdr[54] = {};
            hdr[0] = 'B'; hdr[1] = 'M';
            hdr[2] = fileSize & 0xFF; hdr[3] = (fileSize >> 8) & 0xFF;
            hdr[4] = (fileSize >> 16) & 0xFF; hdr[5] = (fileSize >> 24) & 0xFF;
            hdr[10] = 54;
            hdr[14] = 40;
            hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
            hdr[20] = (w >> 16) & 0xFF; hdr[21] = (w >> 24) & 0xFF;
            hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
            hdr[24] = (h >> 16) & 0xFF; hdr[25] = (h >> 24) & 0xFF;
            hdr[26] = 1;
            hdr[28] = 24;
            hdr[34] = pixelBytes & 0xFF; hdr[35] = (pixelBytes >> 8) & 0xFF;
            hdr[36] = (pixelBytes >> 16) & 0xFF; hdr[37] = (pixelBytes >> 24) & 0xFF;

            std::string outPath = "ux0:/data/cap_" + tag + ".bmp";
            FILE *fp = fopen(outPath.c_str(), "wb");
            if (!fp) return JS_FALSE;
            fwrite(hdr, 1, sizeof(hdr), fp);
            std::vector<uint8_t> row(rowStride, 0);
            for (int y = h - 1; y >= 0; --y) {
                const uint8_t *src = rgba.data() + (size_t)y * (size_t)w * 4u;
                for (int x = 0; x < w; ++x) {
                    row[(size_t)x * 3u + 0] = src[(size_t)x * 4u + 2];
                    row[(size_t)x * 3u + 1] = src[(size_t)x * 4u + 1];
                    row[(size_t)x * 3u + 2] = src[(size_t)x * 4u + 0];
                }
                fwrite(row.data(), 1, rowStride, fp);
            }
            fclose(fp);
            vlogf("[capture] wrote %s (%dx%d)\n", outPath.c_str(), w, h);
            return JS_TRUE;
        }, "__hrpgCaptureFrame", 1));

    JS_FreeValue(ctx, global);
}

// ---- Boot-time background script prefetcher --------------------------------
static std::mutex g_prefetchMu;
static std::condition_variable g_prefetchCv;
static std::deque<std::string> g_prefetchQueue;
static std::unordered_map<std::string, std::vector<char>> g_prefetchReady;
static size_t g_prefetchBytes = 0;
static constexpr size_t kPrefetchMaxBytes = 6u * 1024u * 1024u;
static bool g_prefetchStop = false;
static bool g_prefetchRunning = false;
static pthread_t g_prefetchThread{};

static void *scriptPrefetchWorker(void *) {
#ifdef VITA
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 178);
#endif
    for (;;) {
        std::string path;
        {
            std::unique_lock<std::mutex> lk(g_prefetchMu);
            g_prefetchCv.wait(lk, [] {
                return g_prefetchStop ||
                       (!g_prefetchQueue.empty() && g_prefetchBytes < kPrefetchMaxBytes);
            });
            if (g_prefetchStop) break;
            if (g_prefetchQueue.empty()) continue;
            path = std::move(g_prefetchQueue.front());
            g_prefetchQueue.pop_front();
        }
        host::FileData *f = host::readFile(path);
        if (f) {
            std::vector<char> buf(f->size + 1);
            if (f->size > 0) memcpy(buf.data(), f->data, f->size);
            buf[f->size] = '\0';
            host::freeFile(f);
            std::lock_guard<std::mutex> lk(g_prefetchMu);
            if (!g_prefetchStop) {
                g_prefetchBytes += buf.size();
                g_prefetchReady.emplace(std::move(path), std::move(buf));
            }
        }
    }
    return nullptr;
}

void startScriptPrefetch(const std::vector<std::string> &paths) {
    if (paths.empty()) return;
    stopScriptPrefetch();
    {
        std::lock_guard<std::mutex> lk(g_prefetchMu);
        g_prefetchStop = false;
        g_prefetchBytes = 0;
        g_prefetchReady.clear();
        g_prefetchQueue.assign(paths.begin(), paths.end());
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&g_prefetchThread, &attr, scriptPrefetchWorker, nullptr) == 0) {
        g_prefetchRunning = true;
        vlogf("[boot-prefetch] queued %u scripts\n", (unsigned)paths.size());
    } else {
        std::lock_guard<std::mutex> lk(g_prefetchMu);
        g_prefetchQueue.clear();
    }
    pthread_attr_destroy(&attr);
}

void appendScriptPrefetch(const std::vector<std::string> &paths) {
    if (paths.empty()) return;
    if (!g_prefetchRunning) {
        startScriptPrefetch(paths);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_prefetchMu);
        for (const std::string &p : paths) g_prefetchQueue.push_back(p);
    }
    g_prefetchCv.notify_all();
    vlogf("[boot-prefetch] appended %u scripts\n", (unsigned)paths.size());
}

void stopScriptPrefetch() {
    bool join = false;
    {
        std::lock_guard<std::mutex> lk(g_prefetchMu);
        if (g_prefetchRunning) {
            g_prefetchStop = true;
            g_prefetchCv.notify_all();
            join = true;
            g_prefetchRunning = false;
        }
    }
    if (join) pthread_join(g_prefetchThread, nullptr);
    std::lock_guard<std::mutex> lk(g_prefetchMu);
    g_prefetchQueue.clear();
    std::unordered_map<std::string, std::vector<char>>().swap(g_prefetchReady);
    g_prefetchBytes = 0;
}

static bool takePrefetchedScript(const std::string &path, std::vector<char> &out) {
    if (!g_prefetchRunning && g_prefetchReady.empty()) return false;
    std::lock_guard<std::mutex> lk(g_prefetchMu);
    auto it = g_prefetchReady.find(path);
    if (it == g_prefetchReady.end()) return false;
    g_prefetchBytes = g_prefetchBytes >= it->second.size() ? g_prefetchBytes - it->second.size() : 0;
    out = std::move(it->second);
    g_prefetchReady.erase(it);
    g_prefetchCv.notify_one();
    return true;
}

static double bootNowMs() {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

BootResult evalFile(JSContext *ctx, const std::string &path) {
    BootResult res;
#ifdef VITA
    // Fast native-backed short-circuit for stbvorbis_stream.js and stbvorbis.js
    // (AudioStreaming.js / OggOnly.js): skips XHR-fetching 210 KB asm.js blobs
    // and allocating 2 x 16 MB = 32 MB of unused asm.js Worker ArrayBuffers
    // because native C++ audio.cpp / __nativeVorbisDecode handles OGG directly.
    {
        const size_t sl = path.find_last_of("/\\");
        const char *base = (sl == std::string::npos) ? path.c_str() : (path.c_str() + sl + 1);
        auto ieq = [](const char *a, const char *b) {
            while (*a && *b) {
                char ca = *a++, cb = *b++;
                if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
                if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
                if (ca != cb) return false;
            }
            return *a == 0 && *b == 0;
        };
        const bool isStream = ieq(base, "stbvorbis_stream.js");
        const bool isWhole = !isStream && ieq(base, "stbvorbis.js");
        if ((isStream || isWhole) &&
            !(vita_mem::ux0DataMayExist("ux0:/data/runtime_scripted_vorbis.flag") &&
              host::fileExists("ux0:/data/runtime_scripted_vorbis.flag"))) {
            static const char kStreamStub[] =
                "(function(G){"
                "G.stbvorbis=G.stbvorbis||{};"
                "if(typeof G.stbvorbis.decodeStream!=='function'){"
                "  G.stbvorbis.decodeStream=function(cb){"
                "    return function(inp){ if(!inp||inp.eof) cb({data:null,sampleRate:0,eof:true,error:'native vorbis missing'}); };"
                "  };"
                "}"
                "if(typeof G.__tryAudioSwap==='function') G.__tryAudioSwap();"
                "})(typeof globalThis!=='undefined'?globalThis:this);";
            static const char kWholeStub[] =
                "(function(G){"
                "G.stbvorbis=G.stbvorbis||{};"
                "G.stbvorbis.decode=function(buf){"
                "  return new Promise(function(resolve,reject){"
                "    try{"
                "      var u8=buf instanceof Uint8Array?buf:new Uint8Array(buf);"
                "      var r=G.__nativeVorbisDecode([u8]);"
                "      if(!r||r.error||!r.data) reject(new Error((r&&r.error)||'native vorbis decode failed'));"
                "      else resolve({data:r.data,sampleRate:r.sampleRate});"
                "    }catch(e){ reject(e); }"
                "  });"
                "};"
                "})(typeof globalThis!=='undefined'?globalThis:this);";
            const char *code = isStream ? kStreamStub : kWholeStub;
            JSValue v = JS_Eval(ctx, code, std::strlen(code), path.c_str(), JS_EVAL_TYPE_GLOBAL);
            if (!JS_IsException(v)) {
                JS_FreeValue(ctx, v);
                vlogf("[audio] native stbvorbis fast-stub for %s (skipped asm.js worker)\n", path.c_str());
                res.ok = true;
                g_scriptSrcs.push_back(path);
                return res;
            }
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
#endif
    const double tRead0 = bootNowMs();
    std::vector<char> buf;
    size_t evalSize = 0;
    if (takePrefetchedScript(path, buf) && !buf.empty()) {
        evalSize = buf.size() - 1;
    } else {
        host::FileData *f = host::readFile(path);
        if (!f) {
            res.ok = false;
            res.error = "read failed: " + path;
            return res;
        }
        // QuickJS requires the eval buffer to be NUL-terminated.
        buf.resize(f->size + 1);
        if (f->size > 0) memcpy(buf.data(), f->data, f->size);
        buf[f->size] = '\0';
        evalSize = f->size;
        host::freeFile(f);
    }
    const double tRead1 = bootNowMs();
    // Game plugins pass through __hrpgRewritePluginSource (mv_plugin_rewrites.js)
    // when it exists: exact-text speedups for known plugins. Check the path-only
    // predicate first so non-matching plugins skip copying full source strings into JS.
    if (path.find("plugins/") != std::string::npos) {
        JSValue global = JS_GetGlobalObject(ctx);
        bool needRewrite = true;
        JSValue pred = JS_GetPropertyStr(ctx, global, "__hrpgHasPluginRewrite");
        if (JS_IsFunction(ctx, pred)) {
            JSValue pArg = JS_NewString(ctx, path.c_str());
            JSValue pOut = JS_Call(ctx, pred, global, 1, &pArg);
            if (JS_IsException(pOut)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else {
                needRewrite = JS_ToBool(ctx, pOut) != 0;
            }
            JS_FreeValue(ctx, pOut);
            JS_FreeValue(ctx, pArg);
        }
        JS_FreeValue(ctx, pred);
        JSValue fn = needRewrite ? JS_GetPropertyStr(ctx, global, "__hrpgRewritePluginSource") : JS_UNDEFINED;
        if (needRewrite && JS_IsFunction(ctx, fn)) {
            const size_t origSize = evalSize;
            JSValue args[2] = {JS_NewString(ctx, path.c_str()),
                               JS_NewStringLen(ctx, buf.data(), origSize)};
            JSValue out = JS_Call(ctx, fn, global, 2, args);
            if (JS_IsException(out)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
                vlogf("[rewrite] %s: rewrite threw, loading unchanged\n", path.c_str());
            } else if (JS_IsString(out)) {
                size_t len = 0;
                const char *txt = JS_ToCStringLen(ctx, &len, out);
                if (txt) {
                    if (len != origSize || memcmp(txt, buf.data(), len) != 0) {
                        buf.assign(txt, txt + len);
                        buf.push_back('\0');
                        evalSize = len;
                        vlogf("[rewrite] %s rewritten (%u -> %u bytes)\n", path.c_str(),
                              (unsigned)origSize, (unsigned)len);
                    }
                    JS_FreeCString(ctx, txt);
                }
            }
            JS_FreeValue(ctx, out);
            JS_FreeValue(ctx, args[0]);
            JS_FreeValue(ctx, args[1]);
        }
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, global);
    }
    const double tEval0 = bootNowMs();
    JSValue val = JS_Eval(ctx, buf.data(), evalSize, path.c_str(),
                           JS_EVAL_TYPE_GLOBAL);
    const double tEval1 = bootNowMs();
    if (tEval1 - tRead0 >= 40.0)
        vlogf("[script-time] %s %uKB read=%.0fms rewrite=%.0fms eval=%.0fms\n",
              path.c_str(), (unsigned)(evalSize >> 10), tRead1 - tRead0,
              tEval0 - tRead1, tEval1 - tEval0);
    if (JS_IsException(val)) {
        JSValue exc = JS_GetException(ctx);
        const char *msg = JS_ToCString(ctx, exc);
        res.error = msg ? msg : "unknown exception";
        if (msg) JS_FreeCString(ctx, msg);
        JS_FreeValue(ctx, exc);
        res.ok = false;
    } else {
        res.ok = true;
        JS_FreeValue(ctx, val);
    }
    if (res.ok) g_scriptSrcs.push_back(path);
    return res;
}

static void printException(JSContext *ctx, const char *prefix) {
    JSValue exc = JS_GetException(ctx);
    const char *msg = JS_ToCString(ctx, exc);
    vlogf("%s: %s\n", prefix, msg ? msg : "?");
    if (msg) JS_FreeCString(ctx, msg);
    // stack trace if available
    JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
    if (!JS_IsUndefined(stack) && !JS_IsNull(stack)) {
        const char *st = JS_ToCString(ctx, stack);
        if (st) {
            vlogf("%s\n", st);
            JS_FreeCString(ctx, st);
        }
    }
    JS_FreeValue(ctx, stack);
    JS_FreeValue(ctx, exc);
}

void fireOnload(JSContext *ctx) {
    vlogf("[boot] fireOnload begin\n");
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue onload = JS_GetPropertyStr(ctx, global, "onload");
    if (JS_IsFunction(ctx, onload)) {
        const double t0 = bootNowMs();
        JSValue ret = JS_Call(ctx, onload, global, 0, nullptr);
        vlogf("[script-time] window.onload %.0fms\n", bootNowMs() - t0);
        if (JS_IsException(ret)) {
            printException(ctx, "[boot] onload error");
        }
        JS_FreeValue(ctx, ret);
    }
    vlogf("[boot] fireOnload end\n");
    JS_FreeValue(ctx, onload);
    JS_FreeValue(ctx, global);
}

// Drain the QuickJS promise-job queue. Nothing in the runtime pumped it, so
// every await/then continuation (fetch bodies, the AudioStreaming reader
// loop, decoder callbacks) queued forever and died silently after its
// resolver ran. Called once per frame after the rAF + XHR callbacks that
// resolve promises. A throwing job is logged and skipped so one bad
// continuation cannot stall the queue; a hot chain is capped per frame and
// resumes on the next.
void pumpJobs(JSContext *ctx) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    int ran = 0;
    for (;;) {
        int rc = JS_ExecutePendingJob(rt, nullptr);
        if (rc == 0) break;
        if (rc < 0) {
            vlogf("[promise] job threw (rejection detail, if any, is logged above)\n");
            continue;
        }
        if (++ran >= 64) {
            vlogf("[promise] job budget hit (64), remainder runs next frame\n");
            break;
        }
    }
}

static bool callMediaHandler(JSContext *ctx, JSValueConst elem,
                             const char *prop, const char *label) {
    JSValue fn = JS_GetPropertyStr(ctx, elem, prop);
    if (!JS_IsFunction(ctx, fn)) {
        if (JS_IsException(fn)) {
            JSValue exc = JS_GetException(ctx);
            vlogf("[media] %s lookup exception: %s\n",
                  label, toStr(ctx, exc).c_str());
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, fn);
        return false;
    }

    JSValue ret = JS_Call(ctx, fn, elem, 0, nullptr);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        vlogf("[media] %s handler exception: %s\n%s\n",
              label, toStr(ctx, exc).c_str(), toStr(ctx, stack).c_str());
        JS_FreeValue(ctx, stack);
        JS_FreeValue(ctx, exc);
        JS_FreeValue(ctx, ret);
        return false;
    }
    JS_FreeValue(ctx, ret);
    return true;
}

void pumpNativeMedia(JSContext *ctx) {
#ifdef VITA
    vita_video::pump();
    if (!ctx || JS_IsUndefined(g_activeVideoElement)) return;

    const vita_video::Status st = vita_video::status();
    JS_SetPropertyStr(ctx, g_activeVideoElement, "currentTime",
                      JS_NewFloat64(ctx, st.currentTimeMs / 1000.0));
    if (st.durationMs > 0)
        JS_SetPropertyStr(ctx, g_activeVideoElement, "duration",
                          JS_NewFloat64(ctx, st.durationMs / 1000.0));

    // AddSource succeeded, so the browser element can report loadeddata even
    // before AVPlayer has exposed stream metadata. RPG Maker immediately calls
    // element.play() from this callback; with autoStart disabled this is what
    // starts the decoder without letting the movie advance during the slow
    // game frame that issued load().
    if (!g_activeVideoLoadedEvent &&
        (st.state == vita_video::State::Loading ||
         st.state == vita_video::State::Ready ||
         st.state == vita_video::State::Playing ||
         st.state == vita_video::State::Paused)) {
        g_activeVideoLoadedEvent = true;
        JS_SetPropertyStr(ctx, g_activeVideoElement, "readyState",
                          JS_NewInt32(ctx, st.width > 0 ? 4 : 2));
        JS_SetPropertyStr(ctx, g_activeVideoElement, "networkState",
                          JS_NewInt32(ctx, 1));
        vlogf("[media] native video loaded %dx%d duration=%llums audio=%dch@%d\n",
              st.width, st.height, (unsigned long long)st.durationMs,
              st.audioChannels, st.audioSampleRate);
        callMediaHandler(ctx, g_activeVideoElement, "onloadeddata",
                         "video loadeddata");
        // RPG Maker's Graphics._onVideoLoad callback calls element.play().
    }

    // Mirror HTMLMediaElement volume/muted into the PCM path. RPG Maker sets
    // this from AudioManager.masterVolume through Graphics.setVideoVolume().
    double mediaVolume = 1.0;
    JSValue volumeV = JS_GetPropertyStr(ctx, g_activeVideoElement, "volume");
    if (JS_IsNumber(volumeV))
        JS_ToFloat64(ctx, &mediaVolume, volumeV);
    JS_FreeValue(ctx, volumeV);
    JSValue mutedV = JS_GetPropertyStr(ctx, g_activeVideoElement, "muted");
    const bool muted = JS_ToBool(ctx, mutedV) == 1;
    JS_FreeValue(ctx, mutedV);
    if (mediaVolume < 0.0) mediaVolume = 0.0;
    if (mediaVolume > 1.0) mediaVolume = 1.0;
    vita_video::setVolume(muted ? 0.0f : (float)mediaVolume);
    JSValue loopV = JS_GetPropertyStr(ctx, g_activeVideoElement, "loop");
    const bool mediaLoop = JS_ToBool(ctx, loopV) == 1;
    JS_FreeValue(ctx, loopV);
    vita_video::setLooping(mediaLoop);

    if (st.state == vita_video::State::Playing) {
        JS_SetPropertyStr(ctx, g_activeVideoElement, "paused", JS_FALSE);
        JS_SetPropertyStr(ctx, g_activeVideoElement, "ended", JS_FALSE);
    } else if (st.state == vita_video::State::Paused ||
               st.state == vita_video::State::Ready) {
        JS_SetPropertyStr(ctx, g_activeVideoElement, "paused", JS_TRUE);
    }

    if (!g_activeVideoTerminalEvent &&
        st.state == vita_video::State::Ended) {
        g_activeVideoTerminalEvent = true;
        JS_SetPropertyStr(ctx, g_activeVideoElement, "ended", JS_TRUE);
        JS_SetPropertyStr(ctx, g_activeVideoElement, "paused", JS_TRUE);
        JS_SetPropertyStr(ctx, g_activeVideoElement, "readyState",
                          JS_NewInt32(ctx, 4));
        vlogf("[media] native video ended frames=%llu time=%llums\n",
              (unsigned long long)st.decodedFrames,
              (unsigned long long)st.currentTimeMs);
        callMediaHandler(ctx, g_activeVideoElement, "onended", "video ended");
        JS_FreeValue(ctx, g_activeVideoElement);
        g_activeVideoElement = JS_UNDEFINED;
        vita_video::stop();
    } else if (!g_activeVideoTerminalEvent &&
               st.state == vita_video::State::Error) {
        g_activeVideoTerminalEvent = true;
        JS_SetPropertyStr(ctx, g_activeVideoElement, "paused", JS_TRUE);
        JS_SetPropertyStr(ctx, g_activeVideoElement, "networkState",
                          JS_NewInt32(ctx, 3));
        vlogf("[media] native video ERROR rc=0x%08x\n",
              (unsigned)st.lastError);
        callMediaHandler(ctx, g_activeVideoElement, "onerror", "video error");
        JS_FreeValue(ctx, g_activeVideoElement);
        g_activeVideoElement = JS_UNDEFINED;
        vita_video::stop();
    }
#else
    (void)ctx;
#endif
}

void shutdownNativeMedia(JSContext *ctx) {
    if (!ctx) return;
#ifdef VITA
    if (!JS_IsUndefined(g_activeVideoElement)) {
        JS_FreeValue(ctx, g_activeVideoElement);
        g_activeVideoElement = JS_UNDEFINED;
    }
    g_activeVideoLoadedEvent = false;
    g_activeVideoTerminalEvent = false;
#endif
    for (JSValue &media : g_deferredMediaLoads)
        JS_FreeValue(ctx, media);
    g_deferredMediaLoads.clear();
#ifdef VITA
    for (JSValue &audio : g_activeAudioElements)
        JS_FreeValue(ctx, audio);
    g_activeAudioElements.clear();
#endif
}

#if defined(VITA) && defined(QUICKJS_ON_V8)
// Major GC count when the last scene change started an incremental GC
// instead of a full one; ~0u when none is outstanding.
static uint32_t g_incrementalGcMajorMark = ~0u;
// Frame of the last full GC from this function (scene change or low memory).
static int g_lastFullGcFrame = -100000;
static size_t g_lastFullGcPostRoom = 0;
static long long g_lastFullGcFreedBytes = 0;

static uint32_t v8MajorGcCount() {
    uint64_t minorUs, majorUs;
    uint32_t minorCount, majorCount;
    JS_HrpgGcStats(&minorUs, &minorCount, &majorUs, &majorCount);
    return majorCount;
}

static size_t newlibHeapRoom() {
    const struct mallinfo mi = mallinfo();
    const size_t nlRoom = _newlib_heap_size_user > (unsigned)mi.uordblks
        ? _newlib_heap_size_user - (unsigned)mi.uordblks : 0;
    return nlRoom + vita_mem::kernelUserHeadroomBytes();
}
#endif

// lowMemory: called outside a scene change because the heap is nearly full;
// runs the same collection with a full GC.
static void runPendingSceneTransitionGc(JSContext *ctx, bool lowMemory = false) {
#ifdef VITA
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue pendingV = JS_GetPropertyStr(ctx, global, "__vitaSceneGcPending");
    const bool pending = JS_ToBool(ctx, pendingV) == 1;
    JS_FreeValue(ctx, pendingV);
    if (!pending && !lowMemory) {
        JS_FreeValue(ctx, global);
        return;
    }

    // Clear the global flag before collection so any exception or unusual
    // control flow cannot make the same transition GC repeat forever.
    JS_SetPropertyStr(ctx, global, "__vitaSceneGcPending", JS_FALSE);

    struct mallinfo beforeHeap = mallinfo();
    JSMemoryUsage beforeJs = {};
    if (g_diagnosticsEnabled)
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &beforeJs);
    const vita_canvas_backend::MemoryStats beforeCanvas =
        vita_canvas_backend::memoryStats();

    const auto started = std::chrono::steady_clock::now();
    // A full V8 GC walks every live object: about 2.7 s on the Vita with an
    // MV game's data loaded, on every scene change (menu, battle, transfer).
    // It is only needed when the heap is short of room for the next scene's
    // canvases; otherwise start an incremental GC, which V8 spreads over the
    // next frames and which frees the old scene's canvases a little later.
    // ux0:/data/runtime_scene_gc_always.flag restores the full GC every time.
    bool fullGc = true;
#ifdef QUICKJS_ON_V8
    if (g_sceneGcAlwaysFlag < 0) preloadJsRuntimeFlags();
    const int alwaysFull = g_sceneGcAlwaysFlag;
    // Room left in the whole newlib heap (it grows up to its fixed size), with
    // a margin over the ~39 MB free at which Map010->Map073 once failed.
    // V8 does not see most canvas memory, so an incremental GC can stay
    // unfinished across several scenes while dead canvases pile up (fast31
    // ran out of memory that way): if the previous scene's incremental GC
    // has not completed a major GC yet, this one is full.
    const size_t beforeLarge = vita_mem::largeBytesLive();
    const size_t nlRoom = _newlib_heap_size_user > (unsigned)beforeHeap.uordblks
        ? _newlib_heap_size_user - (unsigned)beforeHeap.uordblks : 0;
    const size_t room = nlRoom + vita_mem::kernelUserHeadroomBytes();
    const bool previousUnfinished = g_incrementalGcMajorMark != ~0u &&
        v8MajorGcCount() == g_incrementalGcMajorMark;
    // Flush retired scene canvases FIRST (e.g. canvases released by
    // mv_window_release.js on Scene_Base.detachReservation) before measuring
    // VRAM headroom, so we never run a 1.4 s flags=0x4 full V8 GC just to
    // reclaim textures that are already retired.
    vita_canvas_backend::flushRetiredForSceneTransition();
    // Do not call MemoryPressureNotification(kModerate) on ordinary map/menu
    // transitions: in V8 12.4 that triggers a flags=0x4 GC that clears all
    // inline caches and TurboFan/Maglev code, resetting FPS to single digits.
    // RequestGarbageCollectionForTesting also runs flags=0x4, so only run it
    // when memory headroom is genuinely tight, textures spilled to game heap,
    // or VRAM stays below 4 MB even after flushing retired scene canvases.
    const unsigned vramFreeKb = vita_canvas_backend::vramFreeKB();
    const unsigned heapTex = vita_canvas_backend::texturesInGameHeap();
    const bool lowVram = heapTex > 0 || vramFreeKb < 4u * 1024u;
    const bool needGc = lowMemory || lowVram || alwaysFull == 1 || previousUnfinished ||
        nlRoom < 20u * 1024 * 1024 || room < 44u * 1024 * 1024 ||
        (beforeCanvas.activeCanvases >= 500 && vramFreeKb < 10u * 1024u) ||
        (beforeCanvas.activeCanvases >= 650 && room < 56u * 1024 * 1024) ||
        beforeCanvas.activeCanvases >= 900;
    fullGc = needGc;
    if (fullGc) {
        g_incrementalGcMajorMark = ~0u;
        g_lastFullGcFrame = g_frameCount;
    }
    vlogf("[scene-gc] reason=%s room=%uMB vram=%uMB heapTex=%u canvases=%u gc=%s\n",
          lowMemory ? "low-memory" : (lowVram ? "low-vram" : "scene"),
          (unsigned)(room >> 20), vramFreeKb >> 10, heapTex,
          (unsigned)beforeCanvas.activeCanvases, fullGc ? "full" : "skip");
#endif
    if (fullGc) {
        JS_RunGC(JS_GetRuntime(ctx));
        // Canvases finalized by the GC above are now retired; release them
        // before the next scene allocates its own surfaces.
        vita_canvas_backend::flushRetiredForSceneTransition();
    }
    const struct mallinfo postGcHeap = mallinfo();
    uint64_t mirrorTrimBytes = 0;
    if (postGcHeap.fordblks < 64 * 1024 * 1024) {
        mirrorTrimBytes =
            vita_canvas_backend::trimRedundantMirrorsForSceneTransition();
    }

    const auto elapsedUs =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();

    // Release the per-SceneManager latch only after finalizers and the
    // low-headroom canvas mirror trim have completed.
    JSValue sm = JS_GetPropertyStr(ctx, global, "SceneManager");
    if (JS_IsObject(sm))
        JS_SetPropertyStr(ctx, sm, "__vitaSceneGcWaiting", JS_FALSE);
    JS_FreeValue(ctx, sm);

    struct mallinfo afterHeap = mallinfo();
    JSMemoryUsage afterJs = {};
    if (g_diagnosticsEnabled)
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &afterJs);
    const vita_canvas_backend::MemoryStats afterCanvas =
        vita_canvas_backend::memoryStats();

    const long long heapDelta =
        (long long)beforeHeap.uordblks - (long long)afterHeap.uordblks;
#if defined(VITA) && defined(QUICKJS_ON_V8)
    if (fullGc) {
        g_lastFullGcPostRoom = newlibHeapRoom();
        const long long largeDelta =
            (long long)beforeLarge - (long long)vita_mem::largeBytesLive();
        g_lastFullGcFreedBytes = heapDelta + largeDelta;
    }
#endif
    const long long jsDelta =
        (long long)beforeJs.memory_used_size -
        (long long)afterJs.memory_used_size;
    const long long canvasCpuDelta =
        (long long)beforeCanvas.cpuBackingBytes -
        (long long)afterCanvas.cpuBackingBytes;
    const long long canvasZipDelta =
        (long long)beforeCanvas.compressedBackingBytes -
        (long long)afterCanvas.compressedBackingBytes;

    if (g_diagnosticsEnabled) {
        vlogf("[scene-gc] complete gc=%s elapsed_ms=%.2f heap=%d->%dMB freed=%.1fMB "
              "js=%.1f->%.1fMB freed=%.1fMB canvases=%u->%u "
              "canvas_cpu_freed=%.1fMB canvas_zip_freed=%.1fMB mirror_trim=%.1fMB\n",
              fullGc ? "full" : "incremental",
              elapsedUs / 1000.0,
              beforeHeap.uordblks / (1024 * 1024),
              afterHeap.uordblks / (1024 * 1024),
              heapDelta / (1024.0 * 1024.0),
              beforeJs.memory_used_size / (1024.0 * 1024.0),
              afterJs.memory_used_size / (1024.0 * 1024.0),
              jsDelta / (1024.0 * 1024.0),
              (unsigned)beforeCanvas.activeCanvases,
              (unsigned)afterCanvas.activeCanvases,
              canvasCpuDelta / (1024.0 * 1024.0),
              canvasZipDelta / (1024.0 * 1024.0),
              mirrorTrimBytes / (1024.0 * 1024.0));
    }

    JS_FreeValue(ctx, global);
#else
    (void)ctx;
#endif
}

// Per-frame split of the JS work, logged every 120 frames: the game's rAF
// callback (SceneManager.update), promise jobs, V8 GC, and the rest (image /
// XHR / media events, scene GC).
static uint64_t splitNowUs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
static uint64_t g_splitTotalUs = 0, g_splitRafUs = 0, g_splitJobsUs = 0;
static uint32_t g_splitFrames = 0;

static void logFrameSplit() {
#ifdef JS_HRPG_HAS_GC_STATS
    static uint64_t lastMinor = 0, lastMajor = 0;
    static uint32_t lastMinorN = 0, lastMajorN = 0;
    uint64_t minorUs = 0, majorUs = 0;
    uint32_t minorN = 0, majorN = 0;
    JS_HrpgGcStats(&minorUs, &minorN, &majorUs, &majorN);
    const double f = g_splitFrames;
    vlogf("[frame-split] frames=%u js_ms=%.1f raf_ms=%.1f jobs_ms=%.1f other_ms=%.1f "
          "gc_minor_ms=%.1f (n=%u) gc_major_ms=%.1f (n=%u) per frame\n",
          g_splitFrames, g_splitTotalUs / f / 1000.0, g_splitRafUs / f / 1000.0,
          g_splitJobsUs / f / 1000.0,
          (g_splitTotalUs - g_splitRafUs - g_splitJobsUs) / f / 1000.0,
          (minorUs - lastMinor) / f / 1000.0, minorN - lastMinorN,
          (majorUs - lastMajor) / f / 1000.0, majorN - lastMajorN);
    lastMinor = minorUs; lastMajor = majorUs; lastMinorN = minorN; lastMajorN = majorN;
#endif
#ifdef QUICKJS_ON_V8
    // Frames whose V8 tasks ran out of budget: a GC marking pass is running.
    static uint32_t lastSaturated = 0;
    const uint32_t saturated = JS_V8_PumpSaturatedCount();
    vlogf("[frame-split] v8_tasks_over_budget=%u/%u frames\n",
          saturated - lastSaturated, g_splitFrames);
    lastSaturated = saturated;
#endif
    g_splitTotalUs = g_splitRafUs = g_splitJobsUs = 0;
    g_splitFrames = 0;
}

static void frameBody(JSContext *ctx, uint64_t frameStartUs);

static uint64_t g_lastFrameTotalUs = 0, g_lastFrameRafUs = 0, g_lastFrameJobsUs = 0;
static FrameDetailSplit g_lastDetailSplit{};

void lastFrameSplit(uint64_t *totalUs, uint64_t *rafUs, uint64_t *jobsUs) {
    *totalUs = g_lastFrameTotalUs;
    *rafUs = g_lastFrameRafUs;
    *jobsUs = g_lastFrameJobsUs;
}

FrameDetailSplit lastFrameDetailSplit() {
    return g_lastDetailSplit;
}

void frame(JSContext *ctx) {
    const uint64_t start = splitNowUs();
    const uint64_t raf0 = g_splitRafUs, jobs0 = g_splitJobsUs;
    g_lastDetailSplit = {};
    frameBody(ctx, start);
    g_lastFrameTotalUs = splitNowUs() - start;
    g_lastFrameRafUs = g_splitRafUs - raf0;
    g_lastFrameJobsUs = g_splitJobsUs - jobs0;
    g_lastDetailSplit.totalUs = g_lastFrameTotalUs;
    g_lastDetailSplit.rafUs = g_lastFrameRafUs;
    g_lastDetailSplit.jobsUs = g_lastFrameJobsUs;
    g_splitTotalUs += g_lastFrameTotalUs;
    if (++g_splitFrames >= 120) logFrameSplit();
}

static void frameBody(JSContext *ctx, uint64_t frameStartUs) {
    int &frameCount = g_frameCount;
    frameCount++;
    bool trace = g_diagnosticsEnabled && (frameCount <= 30 || frameCount % 300 == 0);
    if (g_diagnosticsEnabled && frameCount % 300 == 0) {
#ifdef VITA
        struct mallinfo mi = mallinfo();
        vlogf("[hb] frame %d native=%uMB\n", frameCount,
              (unsigned)(mi.uordblks / (1024 * 1024)));
#endif
    }
    static char *g_stackBase = nullptr;
    char stackProbe;
    if (!g_stackBase) g_stackBase = &stackProbe;
    if (trace) {
#ifdef VITA
        JSMemoryUsage mu = {0};
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mu);
        uint32_t rafQueued = 0;
        JSValue traceGlobal = JS_GetGlobalObject(ctx);
        JSValue traceRafQueue = JS_GetPropertyStr(ctx, traceGlobal, "__rafQueue");
        if (JS_IsArray(ctx, traceRafQueue)) {
            JSValue traceRafLen = JS_GetPropertyStr(ctx, traceRafQueue, "length");
            JS_ToUint32(ctx, &rafQueued, traceRafLen);
            JS_FreeValue(ctx, traceRafLen);
        }
        JS_FreeValue(ctx, traceRafQueue);
        JS_FreeValue(ctx, traceGlobal);
        vlogf("[frame] %d begin js=%uMB stack=%uKB (imgq=%u rafq=%u xhrq=%u)\n", frameCount,
              (unsigned)(mu.memory_used_size / (1024*1024)),
              (unsigned)((g_stackBase - &stackProbe) / 1024),
              (unsigned)g_deferredImageLoads.size(), (unsigned)rafQueued,
              (unsigned)g_deferredXhr.size());
#else
        vlogf("[frame] %d begin\n", frameCount);
#endif
    }
    // Full heap walks and scene probes are opt-in. Normal frame dispatch,
    // collection and lightweight presentation timing do not require them.

    if (g_diagnosticsEnabled && frameCount % 300 == 0) {
        // probe scene state
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue sm = JS_GetPropertyStr(ctx, global, "SceneManager");
        if (!JS_IsUndefined(sm) && JS_IsObject(sm)) {
            JSValue scene = JS_GetPropertyStr(ctx, sm, "_scene");
            if (!JS_IsUndefined(scene) && !JS_IsNull(scene) && JS_IsObject(scene)) {
                JSValue ctor = JS_GetPropertyStr(ctx, scene, "constructor");
                JSValue name = JS_GetPropertyStr(ctx, ctor, "name");
                // probe boot readiness
                JSValue dm = JS_GetPropertyStr(ctx, global, "DataManager");
                JSValue dbLoaded = JS_IsObject(dm) ? JS_GetPropertyStr(ctx, dm, "isDatabaseLoaded") : JS_UNDEFINED;
                JSValue dbRes = JS_IsFunction(ctx, dbLoaded) ? JS_Call(ctx, dbLoaded, dm, 0, nullptr) : JS_UNDEFINED;
                if (JS_IsException(dbRes)) {
                    JSValue exc = JS_GetException(ctx);
                    JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
                    const char *s = JS_ToCString(ctx, stack);
                    vlogf("[frame] isDatabaseLoaded threw: %s\n%s\n",
                           toStr(ctx, exc).c_str(), s ? s : "");
                    if (s) JS_FreeCString(ctx, s);
                    JS_FreeValue(ctx, stack);
                    JS_FreeValue(ctx, exc);
                    JS_FreeValue(ctx, dbRes);
                    dbRes = JS_NewString(ctx, "EXCEPTION");
                }
                vlogf("[frame %d] scene=%s dbRes=%s\n",
                       frameCount, toStr(ctx, name).c_str(),
                       toStr(ctx, dbRes).c_str());
                // check which $data* globals are null + image manager state
                {
                    static int hasProbe = -1;
                    if (hasProbe != 0) {
                        FILE *pf = fopen("probe.js", "rb");
                        if (!pf) {
                            hasProbe = 0;
                        } else {
                            hasProbe = 1;
                            fseek(pf, 0, SEEK_END);
                            long sz = ftell(pf);
                            fseek(pf, 0, SEEK_SET);
                            std::vector<char> buf(sz + 1);
                            if (sz > 0 && fread(buf.data(), 1, sz, pf) == (size_t)sz) {
                                buf[sz] = '\0';
                                JSValue probe = JS_Eval(ctx, buf.data(), sz, "<probe>", JS_EVAL_TYPE_GLOBAL);
                                if (JS_IsException(probe)) {
                                    JSValue exc = JS_GetException(ctx);
                                    vlogf("[frame %d] probe-exc: %s\n", frameCount, toStr(ctx, exc).c_str());
                                    JS_FreeValue(ctx, exc);
                                } else {
                                    vlogf("[frame %d] %s\n", frameCount, toStr(ctx, probe).c_str());
                                }
                                JS_FreeValue(ctx, probe);
                            }
                            fclose(pf);
                        }
                    }
                }
                JS_FreeValue(ctx, dbRes);
                JS_FreeValue(ctx, dbLoaded);
                JS_FreeValue(ctx, dm);
                JS_FreeValue(ctx, name);
                JS_FreeValue(ctx, ctor);
            } else {
                vlogf("[frame %d] scene=null\n", frameCount);
            }
            JS_FreeValue(ctx, scene);
        }
        JS_FreeValue(ctx, sm);
        JS_FreeValue(ctx, global);
    }

    const uint64_t tBgAud0 = splitNowUs();
#ifdef VITA
    pumpBgAudioXhrJobs(ctx);
    pumpBgAudioJobs(ctx);
#endif
    pumpNativeAudioElements(ctx);
    pumpTimers(ctx);
    g_lastDetailSplit.bgAudioUs = splitNowUs() - tBgAud0;

    // 0) deliver deferred HTML-media errors asynchronously. Successful Vita
    // video loads are owned by pumpNativeMedia()/SceAvPlayer and never enter
    // this queue. RPG Maker's error handler clears its command-261 video wait.
    {
        std::vector<JSValue> pending;
        pending.swap(g_deferredMediaLoads);
        for (JSValue &media : pending) {
            JSValue tagV = JS_GetPropertyStr(ctx, media, "__tagName");
            JSValue srcV = JS_GetPropertyStr(ctx, media, "src");
            const std::string tag = toStr(ctx, tagV);
            const std::string src = toStr(ctx, srcV);
            JS_FreeValue(ctx, tagV);
            JS_FreeValue(ctx, srcV);

            JS_SetPropertyStr(ctx, media, "paused", JS_TRUE);
            JS_SetPropertyStr(ctx, media, "ended", JS_TRUE);
            JSValue onerror = JS_GetPropertyStr(ctx, media, "onerror");
            if (JS_IsFunction(ctx, onerror)) {
                vlogf("[media] async media error %s -> onerror src=%s\n",
                      tag.c_str(), src.c_str());
                JSValue ev = JS_NewObject(ctx);
                JSValue rv = JS_Call(ctx, onerror, media, 1, &ev);
                if (JS_IsException(rv)) {
                    JSValue exc = JS_GetException(ctx);
                    JS_FreeValue(ctx, exc);
                } else {
                    JS_FreeValue(ctx, rv);
                }
                JS_FreeValue(ctx, ev);
            } else {
                // If a plugin waits strictly on onended (without onerror), fire
                // onended so event interpreters never softlock on unsupported .webm.
                JSValue onended = JS_GetPropertyStr(ctx, media, "onended");
                if (JS_IsFunction(ctx, onended)) {
                    vlogf("[media] async media error %s -> fallback onended src=%s\n",
                          tag.c_str(), src.c_str());
                    JSValue ev = JS_NewObject(ctx);
                    JSValue rv = JS_Call(ctx, onended, media, 1, &ev);
                    if (JS_IsException(rv)) {
                        JSValue exc = JS_GetException(ctx);
                        JS_FreeValue(ctx, exc);
                    } else {
                        JS_FreeValue(ctx, rv);
                    }
                    JS_FreeValue(ctx, ev);
                }
                JS_FreeValue(ctx, onended);
            }
            JS_FreeValue(ctx, onerror);
            // Guarantee Graphics.isVideoPlaying() clears cleanly on unsupported video.
            if (tag == "video") {
                static const char kClearVideo[] =
                    "if(typeof Graphics!=='undefined'&&Graphics){Graphics._videoLoading=false;}";
                JS_FreeValue(ctx, JS_Eval(ctx, kClearVideo, sizeof(kClearVideo) - 1,
                                          "<video-err-clear>", JS_EVAL_TYPE_GLOBAL));
            }
            JS_FreeValue(ctx, media);
        }
    }

    // 1) drain background PNG decode/prepack workers & fire deferred Image load events
    const uint64_t tBgImg0 = splitNowUs();
#ifdef VITA
    pumpBgImageJobs(ctx, frameCount);
#endif
    for (JSValue &img : g_deferredImageLoads) {
        JSValue onload = JS_GetPropertyStr(ctx, img, "onload");
        if (JS_IsFunction(ctx, onload)) {
            JSValue ret = JS_Call(ctx, onload, img, 0, nullptr);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                const char *msg = JS_ToCString(ctx, exc);
                printf("[image] load handler error: %s\n", msg ? msg : "?");
                if (msg) JS_FreeCString(ctx, msg);
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, onload);
        JS_FreeValue(ctx, img);
    }
    g_deferredImageLoads.clear();
    for (JSValue &img : g_deferredImageErrors) {
        JSValue onerror = JS_GetPropertyStr(ctx, img, "onerror");
        if (JS_IsFunction(ctx, onerror)) {
            JSValue evt = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, evt, "type", JS_NewString(ctx, "error"));
            JSValue ret = JS_Call(ctx, onerror, img, 1, &evt);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            }
            JS_FreeValue(ctx, ret);
            JS_FreeValue(ctx, evt);
        }
        JS_FreeValue(ctx, onerror);
        JS_FreeValue(ctx, img);
    }
    g_deferredImageErrors.clear();
    g_lastDetailSplit.bgImgUs = splitNowUs() - tBgImg0;
    if (trace) vlogf("[frame] %d images-drained\n", frameCount);

    // 2) drain the rAF queue (reuse existing array by truncating length to 0
    // instead of allocating a fresh JS Array every single frame).
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue queue = JS_GetPropertyStr(ctx, global, "__rafQueue");
    if (!JS_IsUndefined(queue) && JS_IsArray(ctx, queue)) {
        JSValue lenV = JS_GetPropertyStr(ctx, queue, "length");
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, lenV);
        JS_FreeValue(ctx, lenV);
        std::vector<JSValue> callbacks;
        callbacks.reserve(n);
        for (uint32_t i = 0; i < n; i++) {
            callbacks.push_back(JS_GetPropertyUint32(ctx, queue, i));
        }
        if (trace) vlogf("[raf] draining %u cbs\n", n);
        if (frameCount <= 5) {
            printf("[raf] drain %u callbacks\n", n);
            fflush(stdout);
        }
        if (n > 0) JS_SetPropertyStr(ctx, queue, "length", JS_NewInt32(ctx, 0));
        uint32_t cbIdx = 0;
        for (auto &cb : callbacks) {
            cbIdx++;
            if (trace) {
                JSValue nm = JS_GetPropertyStr(ctx, cb, "name");
                vlogf("[raf] cb %u/%u '%s' begin\n", cbIdx, n, toStr(ctx, nm).c_str());
                JS_FreeValue(ctx, nm);
            }
            if (JS_IsFunction(ctx, cb)) {
                // Browsers pass a DOMHighResTimeStamp to rAF callbacks. MZ's
                // SceneManager.determineRepeatNumber derives its update count
                // from the ticker deltaTime, so a missing timestamp starves
                // the engine after the first frames. Same monotonic clock as
                // performance.now(). MV ignores the argument (verified: its
                // SceneManager.update takes no parameters).
                struct timespec rafTs;
                clock_gettime(CLOCK_MONOTONIC, &rafTs);
                JSValue rafArg = JS_NewFloat64(
                    ctx, rafTs.tv_sec * 1000.0 + rafTs.tv_nsec / 1e6);
                JSValue rafArgv[1] = {rafArg};
                const uint64_t rafStart = splitNowUs();
                JSValue ret = JS_Call(ctx, cb, JS_UNDEFINED, 1, rafArgv);
                g_splitRafUs += splitNowUs() - rafStart;
                JS_FreeValue(ctx, rafArg);
                if (JS_IsException(ret)) {
                    JSValue exc = JS_GetException(ctx);
                    const char *msg = JS_ToCString(ctx, exc);
                    JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
                    const char *st = JS_ToCString(ctx, stack);
                    vlogf("[frame] error: %s\n%s\n", msg ? msg : "?",
                          st ? st : "");
                    std::string errText = msg ? msg : "JavaScript error";
                    if (st && st[0]) {
                        errText += "\n";
                        errText += st;
                        if (errText.size() > 700) errText.resize(700);
                    }
                    if (msg) JS_FreeCString(ctx, msg);
                    if (st) JS_FreeCString(ctx, st);
                    JS_FreeValue(ctx, stack);
                    JS_FreeValue(ctx, exc);
                    callRescueReport(ctx, errText);
                }
                JS_FreeValue(ctx, ret);
            }
            JS_FreeValue(ctx, cb);
            if (trace) vlogf("[raf] cb %u/%u done\n", cbIdx, n);
        }
    }
    JS_FreeValue(ctx, queue);
    JS_FreeValue(ctx, global);
    if (trace) vlogf("[frame] %d raf-drained\n", frameCount);
    // Forcing a full GC every few frames is a memory-experiment instrument: on
    // a real game it costs tens of milliseconds per call and starves the frame
    // loop. The interval is data now (ux0:/data/runtime_gc_frames.txt);
    // default is 0/off, and the cost is logged when an experiment enables it.
    if (g_gcIntervalFrames > 0 && (g_frameCount % g_gcIntervalFrames) == 0) {
        const auto gcStart = std::chrono::steady_clock::now();
        JS_RunGC(JS_GetRuntime(ctx));
        const auto gcUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - gcStart).count();
        vlogf("[gc-perf] frame=%d elapsed_ms=%.2f\n", g_frameCount, gcUs / 1000.0);
    }
#ifdef VITA
    // Canvas pressure GC: some games make a new big canvas every few frames
    // and drop the old one (Look Outside: ~64 1200x480 layers on one map).
    // V8 frees a dropped canvas only in a full GC, so they pile up until the
    // Vita runs out of memory. A full GC costs 1-3 s here, so this is a rare
    // safety net: run one when canvas memory grew past the threshold since
    // the lowest point after the last one, at most every 300 frames; a GC
    // that freed under 8 MB doubles the threshold (24 MB up to 96 MB).
    // Only while VRAM is short (< 20 MB free): with more free, the GCs seen
    // freed nothing (the growth was live canvases).
    // ux0:/data/runtime_no_pressure_gc.flag turns it off.
    {
        static uint64_t base = 0;
        static int lastGcFrame = -1000;
        static uint64_t threshold = 24ull << 20;
        if (g_pressureGcEnabledFlag < 0) preloadJsRuntimeFlags();
        const int enabled = g_pressureGcEnabledFlag;
        if (enabled && canvas2d::backend() && (g_frameCount % 10) == 0) {
            const vita_canvas_backend::MemoryStats st = vita_canvas_backend::memoryStats();
            const uint64_t now = st.activeTextureBytes + st.cpuBackingBytes;
            if (base == 0 || now < base) {
                base = now;
            } else if (now - base > threshold && g_frameCount - lastGcFrame >= 300 &&
                       vita_canvas_backend::vramFreeKB() < 6u * 1024u) {
                // First flush already-retired canvases without stalling on
                // uncached VRAM readbacks or wiping V8 JIT caches.
                vita_canvas_backend::flushRetiredForPressure();
                const size_t pRoom = newlibHeapRoom();
                if (vita_canvas_backend::vramFreeKB() < 6u * 1024u &&
                    (pRoom < 32u * 1024u * 1024u ||
                     (pRoom < 48u * 1024u * 1024u && st.activeCanvases >= 250))) {
                    const auto t0 = std::chrono::steady_clock::now();
                    JS_RunGC(JS_GetRuntime(ctx));
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - t0).count();
                    const vita_canvas_backend::MemoryStats after = vita_canvas_backend::memoryStats();
                    const uint64_t later = after.activeTextureBytes + after.cpuBackingBytes;
                    static unsigned n = 0;
                    ++n;
                    const bool useful = now > later && now - later >= (8ull << 20);
                    threshold = useful ? (24ull << 20) : std::min<uint64_t>(threshold * 2, 96ull << 20);
                    vlogf("[pressure-gc] n=%u frame=%d ms=%.1f canvas=%lluMB->%lluMB canvases=%u->%u next=%lluMB\n",
                          n, g_frameCount, us / 1000.0, (unsigned long long)(now >> 20),
                          (unsigned long long)(later >> 20), st.activeCanvases, after.activeCanvases,
                          (unsigned long long)(threshold >> 20));
                    base = later;
                }
                lastGcFrame = g_frameCount;
            }
        }
    }
#endif


    // 3) fire deferred XHR onload events NOW: the engine calls send() during
    // rAF callbacks above and attaches .onload right after send() returns,
    // so by this point the handlers exist.
    // NOTE: swap to a local vector first — JS handlers may push new entries
    // while we iterate (decryptImg chains another XHR).
    const uint64_t tXhr0 = splitNowUs();
#ifdef VITA
    // 3a) deliver completed off-thread async .json XHRs (pipelined up to 4 in
    // flight while buffered < 4 MB so small Scene_Boot DB files stream quickly
    // while huge files like Look Outside's 58 MB DB keep peak RAM flat).
    if (g_bgAudXhrStarted) {
        size_t asyncJsonFired = 0;
        while (asyncJsonFired < 8u) {
            if (asyncJsonFired >= 1u && (splitNowUs() - tXhr0) >= 12000u) break;
            BgAudioXhrJob *jjob = nullptr;
            sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
            if (!g_bgJsonDone.empty()) {
                jjob = g_bgJsonDone.front();
                g_bgJsonDone.pop_front();
                if (jjob->result && jjob->result->data) {
                    const size_t b = jjob->result->size;
                    g_bgJsonDoneBytes = g_bgJsonDoneBytes >= b ? (g_bgJsonDoneBytes - b) : 0;
                }
            }
            sceKernelUnlockMutex(g_bgAudXhrMu, 1);
            if (!jjob) break;
            ++asyncJsonFired;
            host::XhrResult *r = jjob->result;
            const int status = r ? r->status : 404;
            const size_t sz = (r && r->data) ? r->size : 0;
            vlogf("[xhr] GET %s -> %d (%d bytes, async read_ms=%.1f)\n",
                  jjob->url.c_str(), status, (int)sz, jjob->readUs / 1000.0);
            JS_SetPropertyStr(ctx, jjob->xhr, "status", JS_NewInt32(ctx, status));
            if (r && r->status < 400 && r->data) {
                const uint64_t textStart = splitNowUs();
                const char *tp = (const char *)r->data;
                size_t tn = r->size;
                if (tn >= 3 && (uint8_t)tp[0] == 0xEF && (uint8_t)tp[1] == 0xBB && (uint8_t)tp[2] == 0xBF) {
                    tp += 3; tn -= 3;
                }
#ifdef QUICKJS_ON_V8
                JSValue text = tn >= 256 * 1024
                    ? JS_V8_NewExternalStringUtf8(ctx, tp, tn)
                    : JS_NewStringLen(ctx, tp, tn);
#else
                JSValue text = JS_NewStringLen(ctx, tp, tn);
#endif
                const uint64_t textUs = splitNowUs() - textStart;
                if (jjob->lazyPrep) {
                    lazy_json::commitPreparedXhr(ctx, jjob->lazyPrep, text);
                    jjob->lazyPrep = nullptr;
                } else {
                    lazy_json::registerXhrText(ctx, host::resolvePath(jjob->url), (const uint8_t *)tp, tn, text);
                }
                if (jjob->readUs + textUs >= 50000)
                    vlogf("[xhr-time] %s async_read_ms=%.1f text_ms=%.1f bytes=%d\n",
                          jjob->url.c_str(), jjob->readUs / 1000.0, textUs / 1000.0, (int)r->size);
                JS_SetPropertyStr(ctx, jjob->xhr, "responseText", JS_DupValue(ctx, text));
                JS_SetPropertyStr(ctx, jjob->xhr, "response", text);
            }
            if (jjob->lazyPrep) {
                lazy_json::freePreparedXhr(jjob->lazyPrep);
                jjob->lazyPrep = nullptr;
            }
            if (r) host::freeXhr(r);
            if (!js_xhr_isAborted(ctx, jjob->xhr)) {
                js_xhr_markDone(ctx, jjob->xhr, jjob->url);
                vlogf("[xhr] fire %s\n", jjob->url.c_str());
                JSValue onload = JS_GetPropertyStr(ctx, jjob->xhr, "onload");
                if (JS_IsFunction(ctx, onload)) {
                    const uint64_t onloadStart = splitNowUs();
                    JSValue ret = JS_Call(ctx, onload, jjob->xhr, 0, nullptr);
                    const uint64_t onloadUs = splitNowUs() - onloadStart;
                    if (onloadUs >= 50000)
                        vlogf("[xhr-time] %s onload_ms=%.1f\n", jjob->url.c_str(), onloadUs / 1000.0);
                    if (JS_IsException(ret)) {
                        JSValue exc = JS_GetException(ctx);
                        vlogf("[xhr] deferred onload error for %s: %s\n", jjob->url.c_str(), toStr(ctx, exc).c_str());
                        JS_FreeValue(ctx, exc);
                    }
                    JS_FreeValue(ctx, ret);
                }
                js_xhr_fireListeners(ctx, jjob->xhr, "load");
                JS_FreeValue(ctx, onload);
            }
            JS_SetPropertyStr(ctx, jjob->xhr, "onload", JS_NULL);
            JS_SetPropertyStr(ctx, jjob->xhr, "onerror", JS_NULL);
            JS_SetPropertyStr(ctx, jjob->xhr, "onreadystatechange", JS_NULL);
            vlogf("[xhr] fire-done %s\n", jjob->url.c_str());
            JS_FreeValue(ctx, jjob->xhr);
            delete jjob;
#ifdef QUICKJS_ON_V8
            JS_V8_FlushReleases();
#endif
            if (g_bgJsonInFlight > 0) --g_bgJsonInFlight;
            kickBgFileXhrQueues();
        }

        // 3b) deliver completed off-thread encrypted image XHRs under a 6 ms
        // per-frame budget (at least 1, up to kEncryptedImageXhrPerFrame).
        size_t asyncEncFired = 0;
        while (asyncEncFired < kEncryptedImageXhrPerFrame) {
            if (asyncEncFired >= 1 && (splitNowUs() - tXhr0) >= 6000u) break;
            BgAudioXhrJob *ijob = nullptr;
            sceKernelLockMutex(g_bgAudXhrMu, 1, nullptr);
            if (!g_bgEncImgDone.empty()) {
                ijob = g_bgEncImgDone.front();
                g_bgEncImgDone.pop_front();
                if (ijob->result && ijob->result->data) {
                    const size_t b = ijob->result->size;
                    g_bgEncImgDoneBytes = g_bgEncImgDoneBytes >= b ? (g_bgEncImgDoneBytes - b) : 0;
                }
            }
            sceKernelUnlockMutex(g_bgAudXhrMu, 1);
            if (!ijob) break;
            if (g_bgEncImgInFlight > 0) --g_bgEncImgInFlight;
            host::XhrResult *r = ijob->result;
            const int status = r ? r->status : 404;
            const size_t sz = (r && r->data) ? r->size : 0;
            vlogf("[xhr-mem] async image %s -> %d (%d bytes, read_ms=%.1f)\n",
                  ijob->url.c_str(), status, (int)sz, ijob->readUs / 1000.0);
            const bool ok = js_xhr_finish_deferred_image(ctx, ijob->xhr, ijob->url, r);
            if (!js_xhr_isAborted(ctx, ijob->xhr)) {
                js_xhr_markDone(ctx, ijob->xhr, ijob->url);
                if (ok) {
                    vlogf("[xhr] fire %s\n", ijob->url.c_str());
                    JSValue onload = JS_GetPropertyStr(ctx, ijob->xhr, "onload");
                    if (JS_IsFunction(ctx, onload)) {
                        JSValue ret = JS_Call(ctx, onload, ijob->xhr, 0, nullptr);
                        if (JS_IsException(ret)) {
                            JSValue exc = JS_GetException(ctx);
                            vlogf("[xhr] async onload error for %s: %s\n", ijob->url.c_str(), toStr(ctx, exc).c_str());
                            JS_FreeValue(ctx, exc);
                        }
                        JS_FreeValue(ctx, ret);
                    }
                    js_xhr_fireListeners(ctx, ijob->xhr, "load");
                    JS_FreeValue(ctx, onload);
                    vlogf("[xhr] fire-done %s\n", ijob->url.c_str());
                } else {
                    js_xhr_fireError(ctx, ijob->xhr, ijob->url);
                }
            }
            JS_SetPropertyStr(ctx, ijob->xhr, "onload", JS_NULL);
            JS_SetPropertyStr(ctx, ijob->xhr, "onerror", JS_NULL);
            JS_SetPropertyStr(ctx, ijob->xhr, "onreadystatechange", JS_NULL);
            vlogf("[xhr-life] image-completion-clear %s\n", ijob->url.c_str());
            JS_FreeValue(ctx, ijob->xhr);
            delete ijob;
            ++asyncEncFired;
        }
        kickBgFileXhrQueues();
    }
#endif
    {
        std::vector<DeferredXhrOnload> pending;
        pending.swap(g_deferredXhr);

        size_t encryptedImagesFired = 0;
        size_t deferredAt = pending.size();
        for (size_t i = 0; i < pending.size(); ++i) {
            DeferredXhrOnload &d = pending[i];
            JSValue urlV = JS_GetPropertyStr(ctx, d.xhr, "__url");
            std::string url = toStr(ctx, urlV);
            JS_FreeValue(ctx, urlV);
            const bool encryptedImage = isEncryptedImageUrl(url);

            if (encryptedImage &&
                encryptedImagesFired >= kEncryptedImageXhrPerFrame) {
                deferredAt = i;
                break;
            }

#ifdef VITA
            if (encryptedImage) {
                JSValue deferredV = JS_GetPropertyStr(ctx, d.xhr,
                                                      "__deferredImageFetch");
                const bool needsFetch = JS_ToBool(ctx, deferredV) == 1;
                JS_FreeValue(ctx, deferredV);
                if (needsFetch &&
                    !js_xhr_finish_deferred_image(ctx, d.xhr, url)) {
                    vlogf("[xhr-mem] image deferred fetch failure: %s\n",
                          url.c_str());
                    if (!js_xhr_isAborted(ctx, d.xhr)) {
                        js_xhr_markDone(ctx, d.xhr, url);
                        js_xhr_fireError(ctx, d.xhr, url);
                    }
                    // Break callback cycle on deferred fetch failure too. This
                    // branch bypasses the ordinary completion tail below.
                    JS_SetPropertyStr(ctx, d.xhr, "onload", JS_NULL);
                    JS_SetPropertyStr(ctx, d.xhr, "onerror", JS_NULL);
                    JS_SetPropertyStr(ctx, d.xhr, "onreadystatechange", JS_NULL);
                    vlogf("[xhr-life] image-failure-clear %s\n", url.c_str());
                    JS_FreeValue(ctx, d.xhr);
                    ++encryptedImagesFired;
                    continue;
                }
            }
#endif
            bool deferredText = false;
            {
                JSValue tv = JS_GetPropertyStr(ctx, d.xhr, "__deferredTextFetch");
                deferredText = JS_ToBool(ctx, tv) == 1;
                JS_FreeValue(ctx, tv);
                if (deferredText) js_xhr_finish_deferred_text(ctx, d.xhr, url);
            }
            if (!js_xhr_isAborted(ctx, d.xhr)) {
                js_xhr_markDone(ctx, d.xhr, url);
                vlogf("[xhr] fire %s\n", url.c_str());
                JSValue onload = JS_GetPropertyStr(ctx, d.xhr, "onload");
                if (JS_IsFunction(ctx, onload)) {
                    const uint64_t onloadStart = splitNowUs();
                    JSValue ret = JS_Call(ctx, onload, d.xhr, 0, nullptr);
                    const uint64_t onloadUs = splitNowUs() - onloadStart;
                    if (onloadUs >= 50000)
                        vlogf("[xhr-time] %s onload_ms=%.1f\n", url.c_str(), onloadUs / 1000.0);
                    if (JS_IsException(ret)) {
                        JSValue exc = JS_GetException(ctx);
                        vlogf("[xhr] deferred onload error for %s: %s\n", url.c_str(), toStr(ctx, exc).c_str());
                        JS_FreeValue(ctx, exc);
                    }
                    JS_FreeValue(ctx, ret);
                } else if (url.find(".rpgmv") != std::string::npos) {
                    printf("[xhr] NO onload for %s\n", url.c_str());
                    fflush(stdout);
                }
                js_xhr_fireListeners(ctx, d.xhr, "load");
                JS_FreeValue(ctx, onload);
            }
            // XMLHttpRequest is one-shot in this shim. The shipped MV
            // Decrypter's onload closure captures requestFile (this same XHR)
            // plus its Bitmap. Leaving the handler installed creates a strong
            // XHR -> closure -> XHR/Bitmap cycle under QuickJS ref counting.
            // Break the cycle after dispatch, while the local `onload` value
            // still keeps the callback alive until this iteration is finished.
            JS_SetPropertyStr(ctx, d.xhr, "onload", JS_NULL);
            JS_SetPropertyStr(ctx, d.xhr, "onerror", JS_NULL);
            JS_SetPropertyStr(ctx, d.xhr, "onreadystatechange", JS_NULL);
            if (encryptedImage)
                vlogf("[xhr-life] image-completion-clear %s\n", url.c_str());
            vlogf("[xhr] fire-done %s\n", url.c_str());
            JS_FreeValue(ctx, d.xhr);
            if (encryptedImage) ++encryptedImagesFired;
            // The V8 shim frees released values once per frame. MV/MZ fire all
            // database onloads in one frame, so without this every file's text
            // and XHR stayed alive until the frame ended (Look Outside: 67 MB
            // still held after a full GC). Nothing freed here is used again.
#ifdef QUICKJS_ON_V8
            if (deferredText) JS_V8_FlushReleases();
#endif
        }

        if (deferredAt < pending.size()) {
            // Callbacks fired above may have queued follow-up XHRs. Older
            // pending requests must stay ahead of those newly created requests.
            std::vector<DeferredXhrOnload> newlyQueued;
            newlyQueued.swap(g_deferredXhr);
            g_deferredXhr.reserve((pending.size() - deferredAt) +
                                  newlyQueued.size());
            for (size_t i = deferredAt; i < pending.size(); ++i)
                g_deferredXhr.push_back(pending[i]);
            for (auto &d : newlyQueued)
                g_deferredXhr.push_back(d);
            vlogf("[xhr-mem] stream encrypted-images=%u deferred=%u new=%u\n",
                  (unsigned)encryptedImagesFired,
                  (unsigned)(pending.size() - deferredAt),
                  (unsigned)newlyQueued.size());
        }
    }
    g_lastDetailSplit.xhrUs = splitNowUs() - tXhr0;
    // Scene replacement is intentionally split across native frames. The
    // JS wrapper dropped SceneManager._scene and latched creation earlier in
    // this frame; collect unreachable scene/canvas cycles now, outside the JS
    // callback stack, then release the latch for the next engine frame.
    const uint64_t tSceneGc0 = splitNowUs();
    runPendingSceneTransitionGc(ctx);
#if defined(VITA) && defined(QUICKJS_ON_V8)
    // Safety net: with under 40 MB left in the heap, collect now (full GC, at
    // most every 300 frames) instead of failing the next canvas allocation.
    // Poll mallinfo() every 300 frames (~5s) instead of every 30 frames:
    // walking the 256 MB newlib heap costs 1.5-4 ms and created periodic
    // >17 ms frame hitches every 0.5 s even on light 4.7 ms frames.
    if (g_frameCount - g_lastFullGcFrame >= 300 &&
        (g_frameCount % 300) == 0) {
        size_t room = newlibHeapRoom();
        const struct mallinfo nlMi = mallinfo();
        size_t nlRoom = _newlib_heap_size_user > (unsigned)nlMi.uordblks
            ? _newlib_heap_size_user - (unsigned)nlMi.uordblks : 0;
        if (room < 32u * 1024 * 1024 || nlRoom < 16u * 1024 * 1024) {
            // Try non-destructive cache trim (<1 ms, preserves V8 Maglev JIT)
            // before resorting to a 2 s flags=0x4 full V8 GC.
            if (vita_mem::reclaimCaches(16u * 1024 * 1024) > 0) {
                room = newlibHeapRoom();
                const struct mallinfo nlMi2 = mallinfo();
                nlRoom = _newlib_heap_size_user > (unsigned)nlMi2.uordblks
                    ? _newlib_heap_size_user - (unsigned)nlMi2.uordblks : 0;
            }
        }
        if (room < 24u * 1024 * 1024 || nlRoom < 14u * 1024 * 1024) {
            const bool ineffectiveLast =
                g_lastFullGcPostRoom > 0 &&
                g_lastFullGcFreedBytes < 2LL * 1024 * 1024 &&
                room >= 16u * 1024 * 1024 &&
                nlRoom >= 12u * 1024 * 1024 &&
                room + 4u * 1024 * 1024 >= g_lastFullGcPostRoom &&
                (g_frameCount - g_lastFullGcFrame) < 3600;
            if (!ineffectiveLast)
                runPendingSceneTransitionGc(ctx, true);
        }
    }
    // Reap completed encrypted-image XHR ArrayBuffers before they build up
    // during large asset bursts (e.g. multi-MB atlases).
    if ((g_deferredImageResponseLiveCount >= 24u ||
         g_deferredImageResponseLiveBytes >= (6u << 20)) &&
        g_frameCount - g_lastFullGcFrame >= 20 &&
        (g_frameCount % 30) == 0 &&   // mallinfo() walks the heap: 1.5-4 ms
        newlibHeapRoom() < 28u * 1024 * 1024) {
        runPendingSceneTransitionGc(ctx, true);
    }
    // A C++ allocation failed this frame and used the emergency reserve:
    // free images and garbage now, then take the reserve back.
    static bool reserveMissing = false;
    if (vita_mem_take_emergency()) {
        const uint64_t images = vita_canvas_backend::releaseImagesForMemory(32ull << 20);
        runPendingSceneTransitionGc(ctx, true);
        // A worker thread waiting for memory gets the first try at what this
        // freed; the reserve is taken back on a later frame.
        const bool waiters = vita_mem_has_waiters();
        vita_mem_cleanup_done();
        reserveMissing = waiters || !vita_mem_rearm();
        vlogf("[mem-emergency] images_released=%lluKB room=%uMB reserve=%s waiters=%d\n",
              (unsigned long long)(images >> 10), (unsigned)(newlibHeapRoom() >> 20),
              reserveMissing ? "missing" : "back", waiters ? 1 : 0);
    } else if (reserveMissing && !vita_mem_has_waiters() && vita_mem_rearm()) {
        reserveMissing = false;
        vlogf("[mem-emergency] reserve back\n");
    }
#endif
    g_lastDetailSplit.sceneGcUs = splitNowUs() - tSceneGc0;

    if (trace) vlogf("[frame] %d end\n", frameCount);
    // Promise continuations last: rAF + XHR callbacks above resolve promises
    // (fetch, audio reader loop); their awaiters run here, same frame.
#ifdef QUICKJS_ON_V8
    // Current-frame deadline-aware V8 task budget: measure THIS frame's actual
    // elapsed time before pumping V8's incremental marking queue. A single V8
    // marking step on 444 MHz ARM takes ~4-5 ms, so only pump on gameplay
    // frames under 8.0 ms (leaving >=8.6 ms runway before the 16.67 ms 60 Hz
    // VSync deadline), while still allowing 1 small step every 12 heavy frames
    // and up to 200 ms on >250 ms loading frames to prevent full-GC spikes.
    {
        static uint32_t s_skippedPumpFrames = 0;
        const uint64_t elapsedUs = splitNowUs() - frameStartUs;
        if (elapsedUs > 250000) {
            s_skippedPumpFrames = 0;
            const uint64_t capUs = g_lastDetailSplit.sceneGcUs > 0 ? 60000u : 12000u;
            JS_V8_SetPumpBudgetUs(std::min<uint64_t>(elapsedUs / 4, capUs));
        } else if (elapsedUs >= 8000) {
            if (++s_skippedPumpFrames >= 12) {
                s_skippedPumpFrames = 0;
                JS_V8_SetPumpBudgetUs(400);
            } else {
                JS_V8_SetPumpBudgetUs(0);
            }
        } else {
            s_skippedPumpFrames = 0;
            const int64_t slack = 8000 - (int64_t)elapsedUs;
            JS_V8_SetPumpBudgetUs((uint64_t)std::min<int64_t>(1500, slack));
        }
    }
#endif
    const uint64_t jobsStart = splitNowUs();
    pumpJobs(ctx);
    g_splitJobsUs += splitNowUs() - jobsStart;
}

} // namespace jsbridge
