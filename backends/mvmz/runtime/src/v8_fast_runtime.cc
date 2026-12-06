// Direct-V8 fast runtime for RPG Maker MV (Pixi 4) & RPG Maker MZ (Pixi 5).
//
// Bypasses the QuickJS compatibility shim (v8shim) on hot paths:
//   1. Canvas / CanvasRenderingContext2D bindings (cached getContext('2d'),
//      width/height, fillRect, clearRect, setTransform, drawImage, save/restore,
//      globalAlpha, globalCompositeOperation, fillStyle, __hrpgDrawBatch,
//      __hrpgClearAndDrawBatch, __hrpgDrawRadialLights, performance.now).
//   2. Native Pixi 4 & Pixi 5 display-tree transform propagation and canvas
//      rendering (__hrpgPixiUpdateTransform, __hrpgPixiRender, __hrpgPixiFlush).
//   3. Native MV Tilemap._paintAllTiles (__hrpgMvPaintAllTiles) with zero-alloc
//      C++ _lastTiles cache and direct GPU clear+draw batching, plus native MZ
//      Tilemap.Layer painter (__hrpgMzPaintTileLayer).

#include "v8_fast_runtime.h"
#include "v8shim/v8_fast_bridge.h"
#include "canvas2d.h"
#include "dom_shim.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <time.h>
#include <unordered_map>
#include <vector>

#if defined(__vita__) || defined(VITA)
#include <psp2/kernel/processmgr.h>
#endif

namespace v8_fast_runtime {
namespace {

using v8::Array;
using v8::Context;
using v8::Function;
using v8::FunctionCallbackInfo;
using v8::Global;
using v8::Isolate;
using v8::Local;
using v8::Object;
using v8::Private;
using v8::String;
using v8::Value;

JSContext *g_jsCtx = nullptr;
JSClassID g_canvasClassId = 0;
JSClassID g_contextClassId = 0;
JSClassID g_imageClassId = 0;

Global<Private> g_ctx2dPriv;

// Interned V8 string keys cached once at install().
struct Keys {
    Global<String> s_canvas, s_canvasOwner, s_patternOwnerStack, s_fillPatternOwner;
    Global<String> s_patternSource, s_patternRepeat, s_dblCanvas;
    Global<String> s_visible, s_worldAlpha, s_renderable, s_alpha, s_children;
    Global<String> s_mask, s_maskManager, s_pushMask, s_popMask;
    Global<String> s_renderCanvas, s_uRenderCanvas, s_uRenderCanvasPIXI;
    Global<String> s_updateTransform, s_transform, s_worldTransform, s_localTransform;
    Global<String> s_localID, s_currentLocalID, s_parentID, s_worldID, s_boundsID;
    Global<String> s_position, s_scale, s_pivot, s_cx, s_sx, s_cy, s_sy, s_ux, s_uy;
    Global<String> s_a, s_b, s_c, s_d, s_tx, s_ty;
    Global<String> s_sortableChildren, s_sortDirty, s_sortChildren;
    Global<String> s_bitmap, s_uBitmap, s_texture, s_uTexture, s_frame, s_uFrame;
    Global<String> s_orig, s_trim, s_baseTexture, s_source, s_resource, s_valid;
    Global<String> s_rotate, s_resolution, s_tint, s_blendMode, s_blendModes;
    Global<String> s_activeBlendMode, s_projTransform, s_roundPixels, s_outerBlend;
    Global<String> s_uAnchor, s_anchor, s_x, s_y, s_width, s_height;
    Global<String> s_pluginName, s_sprite, s_context, s_plugins;
    Global<String> s_loadingState, s_loaded, s_none, s_isReady, s_touch, s_hrpgTouchFrame;
    Global<String> s_hrpgBatchSafe, s_parent;
    Global<String> s_uWidth, s_uHeight, s_uTileWidth, s_uTileHeight;
    Global<String> s_uLayerWidth, s_uLayerHeight, s_uMapWidth, s_uMapHeight;
    Global<String> s_horizontalWrap, s_verticalWrap, s_animationFrame, s_uFrameUpdated;
    Global<String> s_uMapData, s_flags, s_bitmaps, s_uImage, s_uCanvas;
    Global<String> s_sourceOver, s_lighter, s_multiply, s_screen;
    Global<String> s_tileScale, s_tilePosition, s_uvRespectAnchor, s_hasLoaded, s_hrpgStockTiling;
} K;

inline Local<String> intern(Isolate *iso, const char *s) {
    return String::NewFromUtf8(iso, s, v8::NewStringType::kInternalized).ToLocalChecked();
}

void initKeys(Isolate *iso) {
    auto set = [&](Global<String> &g, const char *s) { g.Reset(iso, intern(iso, s)); };
    set(K.s_canvas, "canvas");
    set(K.s_canvasOwner, "__canvasOwner");
    set(K.s_patternOwnerStack, "__patternOwnerStack");
    set(K.s_fillPatternOwner, "__fillPatternOwner");
    set(K.s_patternSource, "__patternSource");
    set(K.s_patternRepeat, "__patternRepeat");
    set(K.s_dblCanvas, "__canvas");
    set(K.s_visible, "visible");
    set(K.s_worldAlpha, "worldAlpha");
    set(K.s_renderable, "renderable");
    set(K.s_alpha, "alpha");
    set(K.s_children, "children");
    set(K.s_mask, "_mask");
    set(K.s_maskManager, "maskManager");
    set(K.s_pushMask, "pushMask");
    set(K.s_popMask, "popMask");
    set(K.s_renderCanvas, "renderCanvas");
    set(K.s_uRenderCanvas, "_renderCanvas");
    set(K.s_uRenderCanvasPIXI, "_renderCanvas_PIXI");
    set(K.s_updateTransform, "updateTransform");
    set(K.s_transform, "transform");
    set(K.s_worldTransform, "worldTransform");
    set(K.s_localTransform, "localTransform");
    set(K.s_localID, "_localID");
    set(K.s_currentLocalID, "_currentLocalID");
    set(K.s_parentID, "_parentID");
    set(K.s_worldID, "_worldID");
    set(K.s_boundsID, "_boundsID");
    set(K.s_position, "position");
    set(K.s_scale, "scale");
    set(K.s_pivot, "pivot");
    set(K.s_cx, "_cx");
    set(K.s_sx, "_sx");
    set(K.s_cy, "_cy");
    set(K.s_sy, "_sy");
    set(K.s_ux, "_x");
    set(K.s_uy, "_y");
    set(K.s_a, "a");
    set(K.s_b, "b");
    set(K.s_c, "c");
    set(K.s_d, "d");
    set(K.s_tx, "tx");
    set(K.s_ty, "ty");
    set(K.s_sortableChildren, "sortableChildren");
    set(K.s_sortDirty, "sortDirty");
    set(K.s_sortChildren, "sortChildren");
    set(K.s_bitmap, "bitmap");
    set(K.s_uBitmap, "_bitmap");
    set(K.s_texture, "texture");
    set(K.s_uTexture, "_texture");
    set(K.s_frame, "frame");
    set(K.s_uFrame, "_frame");
    set(K.s_orig, "orig");
    set(K.s_trim, "trim");
    set(K.s_baseTexture, "baseTexture");
    set(K.s_source, "source");
    set(K.s_resource, "resource");
    set(K.s_valid, "valid");
    set(K.s_rotate, "rotate");
    set(K.s_resolution, "resolution");
    set(K.s_tint, "tint");
    set(K.s_blendMode, "blendMode");
    set(K.s_blendModes, "blendModes");
    set(K.s_activeBlendMode, "_activeBlendMode");
    set(K.s_projTransform, "_projTransform");
    set(K.s_roundPixels, "roundPixels");
    set(K.s_outerBlend, "_outerBlend");
    set(K.s_uAnchor, "_anchor");
    set(K.s_anchor, "anchor");
    set(K.s_x, "x");
    set(K.s_y, "y");
    set(K.s_width, "width");
    set(K.s_height, "height");
    set(K.s_pluginName, "pluginName");
    set(K.s_sprite, "sprite");
    set(K.s_context, "context");
    set(K.s_plugins, "plugins");
    set(K.s_loadingState, "_loadingState");
    set(K.s_loaded, "loaded");
    set(K.s_none, "none");
    set(K.s_isReady, "isReady");
    set(K.s_touch, "touch");
    set(K.s_hrpgTouchFrame, "_hrpgTouchFrame");
    set(K.s_hrpgBatchSafe, "__hrpgBatchSafe");
    set(K.s_parent, "parent");
    set(K.s_uWidth, "_width");
    set(K.s_uHeight, "_height");
    set(K.s_uTileWidth, "_tileWidth");
    set(K.s_uTileHeight, "_tileHeight");
    set(K.s_uLayerWidth, "_layerWidth");
    set(K.s_uLayerHeight, "_layerHeight");
    set(K.s_uMapWidth, "_mapWidth");
    set(K.s_uMapHeight, "_mapHeight");
    set(K.s_horizontalWrap, "horizontalWrap");
    set(K.s_verticalWrap, "verticalWrap");
    set(K.s_animationFrame, "animationFrame");
    set(K.s_uFrameUpdated, "_frameUpdated");
    set(K.s_uMapData, "_mapData");
    set(K.s_flags, "flags");
    set(K.s_bitmaps, "bitmaps");
    set(K.s_uImage, "_image");
    set(K.s_uCanvas, "_canvas");
    set(K.s_sourceOver, "source-over");
    set(K.s_lighter, "lighter");
    set(K.s_multiply, "multiply");
    set(K.s_screen, "screen");
    set(K.s_tileScale, "tileScale");
    set(K.s_tilePosition, "tilePosition");
    set(K.s_uvRespectAnchor, "uvRespectAnchor");
    set(K.s_hasLoaded, "hasLoaded");
    set(K.s_hrpgStockTiling, "__hrpgStockTiling");
}

inline Local<String> key(Isolate *iso, const Global<String> &g) {
    return Local<String>::New(iso, g);
}

inline dom::Canvas *unwrapCanvasOrCtx(Local<Object> obj) {
    void *p = v8bridge::getOpaque(obj, g_contextClassId);
    if (p) return (dom::Canvas *)p;
    return (dom::Canvas *)v8bridge::getOpaque(obj, g_canvasClassId);
}

inline dom::Canvas *resolveSourceV8(Isolate *iso, Local<Context> ctx, Local<Value> v) {
    if (!v->IsObject()) return nullptr;
    Local<Object> o = v.As<Object>();
    void *p = v8bridge::getOpaque(o, g_canvasClassId);
    if (p) return (dom::Canvas *)p;
    Local<Value> cv;
    if (o->Get(ctx, key(iso, K.s_dblCanvas)).ToLocal(&cv) && cv->IsObject()) {
        return (dom::Canvas *)v8bridge::getOpaque(cv.As<Object>(), g_canvasClassId);
    }
    return nullptr;
}

inline int32_t ecmaToInt32(double d) {
    if (!std::isfinite(d)) return 0;
    d = std::trunc(d);
    double m = std::fmod(d, 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}

inline bool toInt32Fast(Local<Context> ctx, Local<Value> v, int32_t &out) {
    if (v->IsInt32()) { out = v.As<v8::Int32>()->Value(); return true; }
    if (v->IsNumber()) { out = ecmaToInt32(v.As<v8::Number>()->Value()); return true; }
    return v->Int32Value(ctx).To(&out);
}

inline bool toDoubleFast(Local<Context> ctx, Local<Value> v, double &out) {
    if (v->IsNumber()) { out = v.As<v8::Number>()->Value(); return true; }
    return v->NumberValue(ctx).To(&out);
}

static const dom::Gco kGcoTable[] = {
    dom::Gco::SOURCE_OVER, dom::Gco::LIGHTER, dom::Gco::MULTIPLY, dom::Gco::SCREEN,
    dom::Gco::DIFFERENCE, dom::Gco::DARKEN, dom::Gco::COPY, dom::Gco::SOURCE_ATOP,
    dom::Gco::DESTINATION_IN, dom::Gco::OTHER
};

// ============================================================================
// PART 1: Direct-V8 Canvas, Context2D, and performance.now bindings
// ============================================================================

void v8_canvas_getContext(const FunctionCallbackInfo<Value> &info) {
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> self = info.This();
    dom::Canvas *c = (dom::Canvas *)v8bridge::getOpaque(self, g_canvasClassId);
    if (!c) {
        iso->ThrowException(v8::Exception::TypeError(intern(iso, "invalid canvas")));
        return;
    }
    if (info.Length() < 1 || !info[0]->IsString()) {
        info.GetReturnValue().SetNull();
        return;
    }
    char kindBuf[16];
    int n = info[0].As<String>()->WriteUtf8(
        iso, kindBuf, (int)sizeof(kindBuf) - 1, nullptr,
        v8::String::NO_NULL_TERMINATION | v8::String::REPLACE_INVALID_UTF8);
    if (n != 2 || kindBuf[0] != '2' || kindBuf[1] != 'd') {
        info.GetReturnValue().SetNull();
        return;
    }
    Local<Private> priv = Local<Private>::New(iso, g_ctx2dPriv);
    Local<Value> cached;
    if (self->GetPrivate(ctx, priv).ToLocal(&cached) && cached->IsObject()) {
        info.GetReturnValue().Set(cached);
        return;
    }
    Local<Object> obj = v8bridge::newClassObject(g_jsCtx, g_contextClassId, c);
    if (obj.IsEmpty()) return;
    (void)obj->Set(ctx, key(iso, K.s_canvasOwner), self);
    (void)obj->Set(ctx, key(iso, K.s_canvas), self);
    (void)obj->Set(ctx, key(iso, K.s_patternOwnerStack), Array::New(iso));
    (void)obj->Set(ctx, key(iso, K.s_fillPatternOwner), v8::Undefined(iso));
    (void)self->SetPrivate(ctx, priv, obj);
    info.GetReturnValue().Set(obj);
}

void v8_canvas_get_width(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = (dom::Canvas *)v8bridge::getOpaque(info.This(), g_canvasClassId);
    if (c) info.GetReturnValue().Set(c->width);
}

void v8_canvas_set_width(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = (dom::Canvas *)v8bridge::getOpaque(info.This(), g_canvasClassId);
    int32_t w = 0;
    if (c && info.Length() >= 1 && toInt32Fast(info.GetIsolate()->GetCurrentContext(), info[0], w)) {
        canvas2d::resizeCanvas(c, w, c->height);
    }
}

void v8_canvas_get_height(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = (dom::Canvas *)v8bridge::getOpaque(info.This(), g_canvasClassId);
    if (c) info.GetReturnValue().Set(c->height);
}

void v8_canvas_set_height(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = (dom::Canvas *)v8bridge::getOpaque(info.This(), g_canvasClassId);
    int32_t h = 0;
    if (c && info.Length() >= 1 && toInt32Fast(info.GetIsolate()->GetCurrentContext(), info[0], h)) {
        canvas2d::resizeCanvas(c, c->width, h);
    }
}

void v8_ctx_fillRect(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 4) return;
    Local<Context> ctx = info.GetIsolate()->GetCurrentContext();
    int32_t x, y, w, h;
    if (!toInt32Fast(ctx, info[0], x) || !toInt32Fast(ctx, info[1], y) ||
        !toInt32Fast(ctx, info[2], w) || !toInt32Fast(ctx, info[3], h)) return;
    canvas2d::fillRect(c, x, y, w, h);
}

void v8_ctx_clearRect(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 4) return;
    Local<Context> ctx = info.GetIsolate()->GetCurrentContext();
    int32_t x, y, w, h;
    if (!toInt32Fast(ctx, info[0], x) || !toInt32Fast(ctx, info[1], y) ||
        !toInt32Fast(ctx, info[2], w) || !toInt32Fast(ctx, info[3], h)) return;
    canvas2d::clearRect(c, x, y, w, h);
}

void v8_ctx_setTransform(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 6) return;
    Local<Context> ctx = info.GetIsolate()->GetCurrentContext();
    double a, b, cc, d, e, f;
    if (!toDoubleFast(ctx, info[0], a) || !toDoubleFast(ctx, info[1], b) ||
        !toDoubleFast(ctx, info[2], cc) || !toDoubleFast(ctx, info[3], d) ||
        !toDoubleFast(ctx, info[4], e) || !toDoubleFast(ctx, info[5], f)) return;
    canvas2d::setTransform(c, (float)a, (float)b, (float)cc, (float)d, (float)e, (float)f);
}

void v8_ctx_drawImage(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *dst = unwrapCanvasOrCtx(info.This());
    const int argc = info.Length();
    if (!dst || argc < 3) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    dom::Canvas *src = resolveSourceV8(iso, ctx, info[0]);
    if (!src) return;
    int32_t sx = 0, sy = 0, sw = src->width, sh = src->height, dx = 0, dy = 0, dw = 0, dh = 0;
    if (argc == 3) {
        if (!toInt32Fast(ctx, info[1], dx) || !toInt32Fast(ctx, info[2], dy)) return;
        dw = sw; dh = sh;
    } else if (argc == 5) {
        if (!toInt32Fast(ctx, info[1], dx) || !toInt32Fast(ctx, info[2], dy) ||
            !toInt32Fast(ctx, info[3], dw) || !toInt32Fast(ctx, info[4], dh)) return;
    } else if (argc >= 9) {
        if (!toInt32Fast(ctx, info[1], sx) || !toInt32Fast(ctx, info[2], sy) ||
            !toInt32Fast(ctx, info[3], sw) || !toInt32Fast(ctx, info[4], sh) ||
            !toInt32Fast(ctx, info[5], dx) || !toInt32Fast(ctx, info[6], dy) ||
            !toInt32Fast(ctx, info[7], dw) || !toInt32Fast(ctx, info[8], dh)) return;
    } else {
        return;
    }
    canvas2d::drawImage(dst, src, sx, sy, sw, sh, dx, dy, dw, dh);
}

static bool stackHasPattern(const dom::Canvas *c) {
    if (c->state.hasPatternFill) return true;
    for (const auto &s : c->stack) if (s.hasPatternFill) return true;
    return false;
}

void v8_ctx_save(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c) return;
    const bool trackPat = stackHasPattern(c);
    c->stack.push_back(c->state);
    if (!trackPat) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> self = info.This();
    Local<Value> owners, cur;
    if (self->Get(ctx, key(iso, K.s_patternOwnerStack)).ToLocal(&owners) && owners->IsArray() &&
        self->Get(ctx, key(iso, K.s_fillPatternOwner)).ToLocal(&cur)) {
        Local<Array> arr = owners.As<Array>();
        (void)arr->Set(ctx, arr->Length(), cur);
    }
}

void v8_ctx_restore(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c) return;
    const bool hadPat = stackHasPattern(c);
    if (!c->stack.empty()) {
        c->state = c->stack.back();
        c->stack.pop_back();
    }
    if (!hadPat) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> self = info.This();
    Local<Value> owners;
    if (self->Get(ctx, key(iso, K.s_patternOwnerStack)).ToLocal(&owners) && owners->IsArray()) {
        Local<Array> arr = owners.As<Array>();
        uint32_t len = arr->Length();
        if (len > 0) {
            Local<Value> prior;
            if (arr->Get(ctx, len - 1).ToLocal(&prior)) {
                (void)self->Set(ctx, key(iso, K.s_fillPatternOwner), prior);
            }
            (void)arr->Set(ctx, intern(iso, "length"), v8::Integer::NewFromUnsigned(iso, len - 1));
        } else {
            (void)self->Set(ctx, key(iso, K.s_fillPatternOwner), v8::Undefined(iso));
        }
    }
}

void v8_ctx_get_globalAlpha(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (c) info.GetReturnValue().Set((double)c->state.globalAlpha);
}

void v8_ctx_set_globalAlpha(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    double d = 1.0;
    if (c && info.Length() >= 1 && toDoubleFast(info.GetIsolate()->GetCurrentContext(), info[0], d)) {
        c->state.globalAlpha = (float)d;
    }
}

void v8_ctx_get_gco(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c) return;
    Isolate *iso = info.GetIsolate();
    switch (c->state.gco) {
    case dom::Gco::SOURCE_OVER: info.GetReturnValue().Set(key(iso, K.s_sourceOver)); return;
    case dom::Gco::LIGHTER:     info.GetReturnValue().Set(key(iso, K.s_lighter)); return;
    case dom::Gco::MULTIPLY:    info.GetReturnValue().Set(key(iso, K.s_multiply)); return;
    case dom::Gco::SCREEN:      info.GetReturnValue().Set(key(iso, K.s_screen)); return;
    default: break;
    }
    info.GetReturnValue().Set(
        String::NewFromUtf8(iso, c->state.globalCompositeOperation.c_str(),
                            v8::NewStringType::kNormal,
                            (int)c->state.globalCompositeOperation.size()).ToLocalChecked());
}

void v8_ctx_set_gco(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 1) return;
    Isolate *iso = info.GetIsolate();
    Local<String> s;
    if (info[0]->IsString()) s = info[0].As<String>();
    else if (!info[0]->ToString(iso->GetCurrentContext()).ToLocal(&s)) return;
    char buf[32];
    int len = s->WriteUtf8(
        iso, buf, (int)sizeof(buf) - 1, nullptr,
        v8::String::NO_NULL_TERMINATION | v8::String::REPLACE_INVALID_UTF8);
    if (len < 0) len = 0;
    buf[len] = 0;
    dom::Gco gco = dom::Gco::OTHER;
    if (len == 11 && std::memcmp(buf, "source-over", 11) == 0) gco = dom::Gco::SOURCE_OVER;
    else if (len == 7 && std::memcmp(buf, "lighter", 7) == 0) gco = dom::Gco::LIGHTER;
    else if (len == 8 && std::memcmp(buf, "multiply", 8) == 0) gco = dom::Gco::MULTIPLY;
    else if (len == 6 && std::memcmp(buf, "screen", 6) == 0) gco = dom::Gco::SCREEN;
    else if (len == 10 && std::memcmp(buf, "difference", 10) == 0) gco = dom::Gco::DIFFERENCE;
    else if (len == 6 && (std::memcmp(buf, "darken", 6) == 0 || std::memcmp(buf, "darker", 6) == 0)) gco = dom::Gco::DARKEN;
    else if (len == 4 && std::memcmp(buf, "copy", 4) == 0) gco = dom::Gco::COPY;
    else if (len == 11 && std::memcmp(buf, "source-atop", 11) == 0) gco = dom::Gco::SOURCE_ATOP;
    else if (len == 14 && std::memcmp(buf, "destination-in", 14) == 0) gco = dom::Gco::DESTINATION_IN;
    else if (len == 15 && std::memcmp(buf, "__hrpg-subtract", 15) == 0) gco = dom::Gco::SUBTRACT;
    else if (len == 10 && std::memcmp(buf, "saturation", 10) == 0) gco = dom::Gco::SATURATION;
    c->state.gco = gco;
    if (c->state.globalCompositeOperation.size() != (size_t)len ||
        std::memcmp(c->state.globalCompositeOperation.data(), buf, (size_t)len) != 0) {
        c->state.globalCompositeOperation.assign(buf, (size_t)len);
    }
}

void v8_ctx_get_fillStyle(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c) return;
    Isolate *iso = info.GetIsolate();
    info.GetReturnValue().Set(
        String::NewFromUtf8(iso, c->state.fillStyle.c_str(),
                            v8::NewStringType::kNormal,
                            (int)c->state.fillStyle.size()).ToLocalChecked());
}

void v8_ctx_set_fillStyle(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 1) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Value> val = info[0];
    if (val->IsString()) {
        char buf[64];
        Local<String> s = val.As<String>();
        int len = s->WriteUtf8(
            iso, buf, (int)sizeof(buf) - 1, nullptr,
            v8::String::NO_NULL_TERMINATION | v8::String::REPLACE_INVALID_UTF8);
        if (len < 0) len = 0;
        buf[len] = 0;
        const bool wasPattern = c->state.hasPatternFill;
        if (!wasPattern && !c->state.hasGradientFill &&
            c->state.fillStyle.size() == (size_t)len &&
            std::memcmp(c->state.fillStyle.data(), buf, (size_t)len) == 0) {
            return;
        }
        c->state.fillStyle.assign(buf, (size_t)len);
        c->state.hasGradientFill = false;
        c->state.hasPatternFill = false;
        c->state.patternCanvas = nullptr;
        if (wasPattern) {
            (void)info.This()->Set(ctx, key(iso, K.s_fillPatternOwner), v8::Undefined(iso));
        }
        canvas2d::parseColor(c->state.fillStyle, c->state.fillR,
                             c->state.fillG, c->state.fillB, c->state.fillA);
    } else if (val->IsObject()) {
        Local<Object> o = val.As<Object>();
        Local<Value> srcVal;
        dom::Canvas *pattern = nullptr;
        if (o->Get(ctx, key(iso, K.s_patternSource)).ToLocal(&srcVal) &&
            !srcVal->IsUndefined() && !srcVal->IsNull() &&
            (pattern = resolveSourceV8(iso, ctx, srcVal)) != nullptr) {
            c->state.hasPatternFill = true;
            c->state.hasGradientFill = false;
            c->state.patternCanvas = pattern;
            (void)info.This()->Set(ctx, key(iso, K.s_fillPatternOwner), val);
            Local<Value> repVal;
            char repBuf[16] = {0};
            int rlen = 0;
            if (o->Get(ctx, key(iso, K.s_patternRepeat)).ToLocal(&repVal) && repVal->IsString()) {
                rlen = repVal.As<String>()->WriteUtf8(
                    iso, repBuf, (int)sizeof(repBuf) - 1, nullptr,
                    v8::String::NO_NULL_TERMINATION | v8::String::REPLACE_INVALID_UTF8);
                if (rlen < 0) rlen = 0;
                repBuf[rlen] = 0;
            }
            c->state.patternRepeatX = (rlen == 0 || std::strcmp(repBuf, "repeat") == 0 || std::strcmp(repBuf, "repeat-x") == 0);
            c->state.patternRepeatY = (rlen == 0 || std::strcmp(repBuf, "repeat") == 0 || std::strcmp(repBuf, "repeat-y") == 0);
        } else {
            const bool wasPattern = c->state.hasPatternFill;
            c->state.hasGradientFill = true;
            c->state.hasPatternFill = false;
            c->state.patternCanvas = nullptr;
            if (wasPattern) {
                (void)info.This()->Set(ctx, key(iso, K.s_fillPatternOwner), v8::Undefined(iso));
            }
        }
    }
}

void v8_ctx_drawBatch(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *dst = unwrapCanvasOrCtx(info.This());
    if (!dst || info.Length() < 3) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    int32_t count = 0;
    if (!toInt32Fast(ctx, info[2], count) || count <= 0) return;
    if (!info[0]->IsObject() || !info[1]->IsFloat64Array()) {
        iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgDrawBatch: invalid args")));
        return;
    }
    Local<Object> srcs = info[0].As<Object>();
    Local<v8::Float64Array> f64 = info[1].As<v8::Float64Array>();
    if (f64->Length() < (size_t)count * 16) {
        iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgDrawBatch: records too short")));
        return;
    }
    const double *rec = (const double *)((const uint8_t *)f64->Buffer()->Data() + f64->ByteOffset());
    static std::vector<canvas2d::DrawItem> items;
    items.resize((size_t)count);
    for (int32_t base = 0; base < count; base += 64) {
        v8::HandleScope chunkHs(iso);
        const int32_t end = std::min(base + 64, count);
        Local<Value> lastSv;
        dom::Canvas *lastSrc = nullptr;
        for (int32_t i = base; i < end; ++i) {
            canvas2d::DrawItem &it = items[(size_t)i];
            const double *r = rec + (size_t)i * 16;
            Local<Value> sv;
            dom::Canvas *src = nullptr;
            if (srcs->Get(ctx, (uint32_t)i).ToLocal(&sv)) {
                if (!lastSv.IsEmpty() && sv->StrictEquals(lastSv)) {
                    src = lastSrc;
                } else {
                    src = resolveSourceV8(iso, ctx, sv);
                    lastSv = sv;
                    lastSrc = src;
                }
            }
            it.src = src;
            it.sx = ecmaToInt32(r[0]); it.sy = ecmaToInt32(r[1]);
            it.sw = ecmaToInt32(r[2]); it.sh = ecmaToInt32(r[3]);
            it.dx = ecmaToInt32(r[4]); it.dy = ecmaToInt32(r[5]);
            it.dw = ecmaToInt32(r[6]); it.dh = ecmaToInt32(r[7]);
            for (int k = 0; k < 6; ++k) it.m[k] = (float)r[8 + k];
            it.alpha = (float)r[14];
            const int g = (int)r[15];
            it.gco = kGcoTable[g >= 0 && g <= 9 ? g : 9];
        }
    }
    canvas2d::drawImageBatch(dst, items.data(), items.size());
}

void v8_ctx_clearAndDrawBatch(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *dst = unwrapCanvasOrCtx(info.This());
    if (!dst || info.Length() < 5) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    int32_t clearCount = 0, drawCount = 0;
    if (!toInt32Fast(ctx, info[1], clearCount) || !toInt32Fast(ctx, info[4], drawCount)) return;
    if (clearCount < 0) clearCount = 0;
    if (drawCount < 0) drawCount = 0;
    if (clearCount == 0 && drawCount == 0) return;

    static std::vector<canvas2d::ClearRect> clears;
    clears.clear();
    if (clearCount > 0) {
        if (!info[0]->IsInt32Array()) {
            iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgClearAndDrawBatch: clearRects not Int32Array")));
            return;
        }
        Local<v8::Int32Array> i32 = info[0].As<v8::Int32Array>();
        if (i32->Length() < (size_t)clearCount * 4) {
            iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgClearAndDrawBatch: clearRects too short")));
            return;
        }
        const int32_t *cr = (const int32_t *)((const uint8_t *)i32->Buffer()->Data() + i32->ByteOffset());
        clears.resize((size_t)clearCount);
        for (int32_t i = 0; i < clearCount; ++i) {
            clears[(size_t)i] = {cr[i * 4], cr[i * 4 + 1], cr[i * 4 + 2], cr[i * 4 + 3]};
        }
    }

    static std::vector<canvas2d::DrawItem> items;
    items.clear();
    if (drawCount > 0) {
        if (!info[2]->IsObject() || !info[3]->IsFloat64Array()) {
            iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgClearAndDrawBatch: invalid draw args")));
            return;
        }
        Local<Object> srcs = info[2].As<Object>();
        Local<v8::Float64Array> f64 = info[3].As<v8::Float64Array>();
        if (f64->Length() < (size_t)drawCount * 16) {
            iso->ThrowException(v8::Exception::TypeError(intern(iso, "__hrpgClearAndDrawBatch: records too short")));
            return;
        }
        const double *rec = (const double *)((const uint8_t *)f64->Buffer()->Data() + f64->ByteOffset());
        items.resize((size_t)drawCount);
        for (int32_t i = 0; i < drawCount; ++i) {
            canvas2d::DrawItem &it = items[(size_t)i];
            const double *r = rec + (size_t)i * 16;
            v8::HandleScope itemHs(iso);
            Local<Value> sv;
            dom::Canvas *src = nullptr;
            if (srcs->Get(ctx, (uint32_t)i).ToLocal(&sv)) src = resolveSourceV8(iso, ctx, sv);
            it.src = src;
            it.sx = ecmaToInt32(r[0]); it.sy = ecmaToInt32(r[1]);
            it.sw = ecmaToInt32(r[2]); it.sh = ecmaToInt32(r[3]);
            it.dx = ecmaToInt32(r[4]); it.dy = ecmaToInt32(r[5]);
            it.dw = ecmaToInt32(r[6]); it.dh = ecmaToInt32(r[7]);
            for (int k = 0; k < 6; ++k) it.m[k] = (float)r[8 + k];
            it.alpha = (float)r[14];
            const int g = (int)r[15];
            it.gco = kGcoTable[g >= 0 && g <= 9 ? g : 9];
        }
    }
    canvas2d::clearAndDrawImageBatch(dst, clears.data(), clears.size(), items.data(), items.size());
}

void v8_ctx_drawRadialLights(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *dst = unwrapCanvasOrCtx(info.This());
    if (!dst || info.Length() < 5) { info.GetReturnValue().Set(false); return; }
    Local<Context> ctx = info.GetIsolate()->GetCurrentContext();
    double bgR = 0, bgG = 0, bgB = 0;
    int32_t count = 0;
    if (!toDoubleFast(ctx, info[0], bgR) || !toDoubleFast(ctx, info[1], bgG) ||
        !toDoubleFast(ctx, info[2], bgB) || !toInt32Fast(ctx, info[4], count) || count < 0) {
        info.GetReturnValue().Set(false);
        return;
    }
    static std::vector<canvas2d::RadialLightItem> items;
    items.resize((size_t)count);
    if (count > 0) {
        if (!info[3]->IsFloat32Array()) { info.GetReturnValue().Set(false); return; }
        Local<v8::Float32Array> f32 = info[3].As<v8::Float32Array>();
        if (f32->Length() < (size_t)count * 12) { info.GetReturnValue().Set(false); return; }
        const float *rec = (const float *)((const uint8_t *)f32->Buffer()->Data() + f32->ByteOffset());
        for (int32_t i = 0; i < count; ++i) {
            const float *f = rec + (size_t)i * 12;
            canvas2d::RadialLightItem &it = items[(size_t)i];
            it.cx = f[0]; it.cy = f[1]; it.r0 = f[2]; it.r1 = f[3];
            it.r  = f[4]; it.g  = f[5]; it.b  = f[6]; it.brightness = f[7];
            it.x0 = f[8]; it.y0 = f[9]; it.x1 = f[10]; it.y1 = f[11];
        }
    }
    bool ok = canvas2d::drawRadialLightBatch(dst, (float)bgR, (float)bgG, (float)bgB,
                                             items.data(), items.size());
    info.GetReturnValue().Set(ok);
}

void v8_ctx_hrpgPixel(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *c = unwrapCanvasOrCtx(info.This());
    if (!c || info.Length() < 2) { info.GetReturnValue().Set(-1); return; }
    Local<Context> ctx = info.GetIsolate()->GetCurrentContext();
    int32_t x = info[0]->Int32Value(ctx).FromMaybe(0);
    int32_t y = info[1]->Int32Value(ctx).FromMaybe(0);
    uint32_t v = 0;
    if (!canvas2d::exactPixel(c, x, y, &v)) {
        info.GetReturnValue().Set(-1);
        return;
    }
    info.GetReturnValue().Set((double)v);
}

void v8_perf_now(const FunctionCallbackInfo<Value> &info) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    info.GetReturnValue().Set(ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6);
}

static uint64_t g_lastHwFrameUs = 0;

void v8_hrpg_lastFrameUs(const FunctionCallbackInfo<Value> &info) {
    info.GetReturnValue().Set((double)g_lastHwFrameUs);
}

void v8_hrpg_newSpaceUsed(const FunctionCallbackInfo<Value> &info) {
    Isolate *iso = info.GetIsolate();
    const size_t n = iso->NumberOfHeapSpaces();
    for (size_t i = 0; i < n; ++i) {
        v8::HeapSpaceStatistics hs;
        if (iso->GetHeapSpaceStatistics(&hs, i) && hs.space_name() &&
            std::strcmp(hs.space_name(), "new_space") == 0) {
            info.GetReturnValue().Set((double)hs.space_used_size());
            return;
        }
    }
    v8::HeapStatistics st;
    iso->GetHeapStatistics(&st);
    info.GetReturnValue().Set((double)st.used_heap_size());
}

void v8_ctx_tintBlit(const FunctionCallbackInfo<Value> &info) {
    dom::Canvas *dst = unwrapCanvasOrCtx(info.This());
    if (!dst || info.Length() < 13) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    dom::Canvas *src = resolveSourceV8(iso, ctx, info[0]);
    if (!src) return;
    int32_t sx, sy, sw, sh, br, bg, bb, ba, tr, tg, tb, tgray;
    if (!toInt32Fast(ctx, info[1], sx) || !toInt32Fast(ctx, info[2], sy) ||
        !toInt32Fast(ctx, info[3], sw) || !toInt32Fast(ctx, info[4], sh) ||
        !toInt32Fast(ctx, info[5], br) || !toInt32Fast(ctx, info[6], bg) ||
        !toInt32Fast(ctx, info[7], bb) || !toInt32Fast(ctx, info[8], ba) ||
        !toInt32Fast(ctx, info[9], tr) || !toInt32Fast(ctx, info[10], tg) ||
        !toInt32Fast(ctx, info[11], tb) || !toInt32Fast(ctx, info[12], tgray))
        return;
    canvas2d::tintBlit(dst, src, sx, sy, sw, sh, br, bg, bb, ba, tr, tg, tb, tgray);
}

// ============================================================================
// PART 2: Direct-V8 Native Pixi 4 (MV) & Pixi 5 (MZ) Scene-Graph Renderer
// ============================================================================

struct PixiRenderState {
    std::vector<canvas2d::DrawItem> batch;
    dom::Canvas *dst = nullptr;
    int activeDepth = 0;
    int paused = 0;
    int vw = 0, vh = 0;
    float rRes = 1.f;
    bool roundPixels = false;
    bool projTransform = false;
    bool bmStd = false;
    bool byPluginName = false;
    bool outerBlend = false;
    int32_t frameCount = -1;
    int lastBlendMode = -1;
};

static PixiRenderState g_prs;

void flushPixiBatch(Isolate *iso, Local<Context> ctx, Local<Object> renderer) {
    if (g_prs.batch.empty() || !g_prs.dst) {
        g_prs.batch.clear();
        return;
    }
    canvas2d::drawImageBatch(g_prs.dst, g_prs.batch.data(), g_prs.batch.size());
    if (!renderer.IsEmpty() && g_prs.lastBlendMode >= 0) {
        Local<Value> abm;
        if (renderer->Get(ctx, key(iso, K.s_activeBlendMode)).ToLocal(&abm) && abm->IsNumber()) {
            (void)renderer->Set(ctx, key(iso, K.s_activeBlendMode),
                                v8::Integer::New(iso, g_prs.lastBlendMode));
        }
    }
    g_prs.batch.clear();
    g_prs.lastBlendMode = -1;
}

void v8_pixi_flush(const FunctionCallbackInfo<Value> &info) {
    if (g_prs.batch.empty()) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> renderer;
    if (info.Length() >= 1 && info[0]->IsObject()) renderer = info[0].As<Object>();
    flushPixiBatch(iso, ctx, renderer);
}

static bool refreshRendererTarget(Isolate *iso, Local<Context> ctx, Local<Object> renderer) {
    Local<Value> ctxVal;
    if (!renderer->Get(ctx, key(iso, K.s_context)).ToLocal(&ctxVal) || !ctxVal->IsObject()) {
        g_prs.dst = nullptr;
        return false;
    }
    dom::Canvas *nextDst = unwrapCanvasOrCtx(ctxVal.As<Object>());
    if (nextDst != g_prs.dst) {
        flushPixiBatch(iso, ctx, renderer);
        g_prs.dst = nextDst;
        g_prs.vw = nextDst ? nextDst->width : 0;
        g_prs.vh = nextDst ? nextDst->height : 0;
    }
    return nextDst != nullptr;
}

static inline bool readNum(Local<Context> ctx, Local<Object> o, Local<String> k, double &out) {
    Local<Value> v;
    if (!o->Get(ctx, k).ToLocal(&v)) return false;
    if (v->IsNumber()) { out = v.As<v8::Number>()->Value(); return true; }
    out = 0.0;
    return true;
}

static inline bool readWorldTransform(Isolate *iso, Local<Context> ctx, Local<Object> node,
                                      double &a, double &b, double &c, double &d, double &tx, double &ty) {
    Local<Value> trVal, wtVal;
    if (node->Get(ctx, key(iso, K.s_transform)).ToLocal(&trVal) && trVal->IsObject()) {
        if (!trVal.As<Object>()->Get(ctx, key(iso, K.s_worldTransform)).ToLocal(&wtVal)) return false;
    } else {
        if (!node->Get(ctx, key(iso, K.s_worldTransform)).ToLocal(&wtVal)) return false;
    }
    if (!wtVal->IsObject()) return false;
    Local<Object> wt = wtVal.As<Object>();
    return readNum(ctx, wt, key(iso, K.s_a), a) &&
           readNum(ctx, wt, key(iso, K.s_b), b) &&
           readNum(ctx, wt, key(iso, K.s_c), c) &&
           readNum(ctx, wt, key(iso, K.s_d), d) &&
           readNum(ctx, wt, key(iso, K.s_tx), tx) &&
           readNum(ctx, wt, key(iso, K.s_ty), ty);
}

struct WalkCtx {
    Isolate *iso;
    Local<Context> ctx;
    Local<Object> renderer;
    Local<Value> stockRC;
    Local<Value> emptyRC;
    Local<Value> pixiSpriteRC;
    Local<Value> mvSpriteRC;
    Local<Value> emptyBm;
    Local<Value> tsMvRC;
    Local<Value> tsPixiRC;
    Local<Value> tsPixiStockRef;
};

static bool tryBatchSprite(WalkCtx &W, Local<Object> node, double worldAlpha,
                           double wa, double wb, double wc, double wd, double wtx, double wty,
                           bool &handled) {
    handled = false;
    if (g_prs.paused != 0 || !g_prs.dst || g_prs.projTransform || !g_prs.bmStd || g_prs.outerBlend)
        return true;

    if (g_prs.byPluginName) {
        Local<Value> pn;
        if (!node->Get(W.ctx, key(W.iso, K.s_pluginName)).ToLocal(&pn)) return false;
        if (!pn->StrictEquals(key(W.iso, K.s_sprite))) return true;
    }

    Local<Value> bmVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_blendMode)).ToLocal(&bmVal)) return false;
    int32_t bm = 0;
    if (!bmVal->IsNumber() || !toInt32Fast(W.ctx, bmVal, bm)) return true;
    if (bm < 0 || bm > 3) return true;

    Local<Value> tintVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_tint)).ToLocal(&tintVal)) return false;
    if (!tintVal->IsNumber() || tintVal.As<v8::Number>()->Value() != 16777215.0) return true;

    Local<Value> texVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_uTexture)).ToLocal(&texVal)) return false;
    if (!texVal->IsObject()) { handled = true; return true; }
    Local<Object> tex = texVal.As<Object>();

    Local<Value> validVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_valid)).ToLocal(&validVal)) return false;
    if (!validVal->BooleanValue(W.iso)) { handled = true; return true; }

    Local<Value> rotVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_rotate)).ToLocal(&rotVal)) return false;
    if (rotVal->BooleanValue(W.iso)) return true;

    Local<Value> origVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_orig)).ToLocal(&origVal)) return false;
    if (!origVal->IsObject()) { handled = true; return true; }
    Local<Object> orig = origVal.As<Object>();
    double origW = 0, origH = 0;
    if (!readNum(W.ctx, orig, key(W.iso, K.s_width), origW) ||
        !readNum(W.ctx, orig, key(W.iso, K.s_height), origH)) return false;
    if (origW <= 0.0 || origH <= 0.0) { handled = true; return true; }

    Local<Value> btVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_baseTexture)).ToLocal(&btVal)) return false;
    if (!btVal->IsObject()) { handled = true; return true; }
    Local<Object> bt = btVal.As<Object>();

    // Pixi 4 uses bt.source; Pixi 5 uses bt.resource.source (or bt.source if aliased).
    Local<Value> srcVal;
    if (!bt->Get(W.ctx, key(W.iso, K.s_source)).ToLocal(&srcVal)) return false;
    if (!srcVal->IsObject()) {
        Local<Value> resVal;
        if (!bt->Get(W.ctx, key(W.iso, K.s_resource)).ToLocal(&resVal)) return false;
        if (resVal->IsObject()) {
            if (!resVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_source)).ToLocal(&srcVal)) return false;
        }
    }
    dom::Canvas *src = resolveSourceV8(W.iso, W.ctx, srcVal);
    if (!src) { handled = true; return true; }

    double ax = 0.0, ay = 0.0;
    Local<Value> ancVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_uAnchor)).ToLocal(&ancVal)) return false;
    if (!ancVal->IsObject()) {
        if (!node->Get(W.ctx, key(W.iso, K.s_anchor)).ToLocal(&ancVal)) return false;
    }
    if (ancVal->IsObject()) {
        Local<Object> anc = ancVal.As<Object>();
        Local<Value> vx, vy;
        if (anc->Get(W.ctx, key(W.iso, K.s_ux)).ToLocal(&vx) && vx->IsNumber()) ax = vx.As<v8::Number>()->Value();
        else if (anc->Get(W.ctx, key(W.iso, K.s_x)).ToLocal(&vx) && vx->IsNumber()) ax = vx.As<v8::Number>()->Value();
        if (anc->Get(W.ctx, key(W.iso, K.s_uy)).ToLocal(&vy) && vy->IsNumber()) ay = vy.As<v8::Number>()->Value();
        else if (anc->Get(W.ctx, key(W.iso, K.s_y)).ToLocal(&vy) && vy->IsNumber()) ay = vy.As<v8::Number>()->Value();
    }

    Local<Value> trimVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_trim)).ToLocal(&trimVal)) return false;
    bool hasTrim = trimVal->IsObject();
    double trimX = 0, trimY = 0, trimW = 0, trimH = 0;
    if (hasTrim) {
        Local<Object> tr = trimVal.As<Object>();
        if (!readNum(W.ctx, tr, key(W.iso, K.s_x), trimX) ||
            !readNum(W.ctx, tr, key(W.iso, K.s_y), trimY) ||
            !readNum(W.ctx, tr, key(W.iso, K.s_width), trimW) ||
            !readNum(W.ctx, tr, key(W.iso, K.s_height), trimH)) return false;
    }

    const double rRes = (double)g_prs.rRes;
    if (g_prs.vw > 0 && g_prs.vh > 0 && wb == 0.0 && wc == 0.0) {
        const double x0 = hasTrim ? (trimX - ax * origW) : (-ax * origW);
        const double y0 = hasTrim ? (trimY - ay * origH) : (-ay * origH);
        const double cw = hasTrim ? trimW : origW;
        const double ch = hasTrim ? trimH : origH;
        const double dx0 = (wa * x0 + wtx) * rRes, dx1 = (wa * (x0 + cw) + wtx) * rRes;
        if ((dx0 < -2.0 && dx1 < -2.0) || (dx0 > g_prs.vw + 2.0 && dx1 > g_prs.vw + 2.0)) {
            handled = true;
            return true;
        }
        const double dy0 = (wd * y0 + wty) * rRes, dy1 = (wd * (y0 + ch) + wty) * rRes;
        if ((dy0 < -2.0 && dy1 < -2.0) || (dy0 > g_prs.vh + 2.0 && dy1 > g_prs.vh + 2.0)) {
            handled = true;
            return true;
        }
    }

    Local<Value> frVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_uFrame)).ToLocal(&frVal)) return false;
    if (!frVal->IsObject()) { handled = true; return true; }
    Local<Object> fr = frVal.As<Object>();
    double fx = 0, fy = 0, fw = 0, fh = 0;
    if (!readNum(W.ctx, fr, key(W.iso, K.s_x), fx) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_y), fy) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_width), fw) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_height), fh)) return false;
    if (fw <= 0.0 || fh <= 0.0) { handled = true; return true; }

    double dx = hasTrim ? (trimW * 0.5 + trimX - ax * origW) : ((0.5 - ax) * origW);
    double dy = hasTrim ? (trimH * 0.5 + trimY - ay * origH) : ((0.5 - ay) * origH);
    dx -= fw * 0.5;
    dy -= fh * 0.5;
    double tx = wtx * rRes, ty = wty * rRes;
    if (g_prs.roundPixels) {
        tx = (double)(int32_t)tx;
        ty = (double)(int32_t)ty;
        dx = (double)(int32_t)dx;
        dy = (double)(int32_t)dy;
    }
    double bRes = 1.0;
    Local<Value> brVal;
    if (bt->Get(W.ctx, key(W.iso, K.s_resolution)).ToLocal(&brVal) && brVal->IsNumber()) {
        double br = brVal.As<v8::Number>()->Value();
        if (br > 0.0) bRes = br;
    }

    canvas2d::DrawItem it;
    it.src = src;
    it.sx = ecmaToInt32(fx * bRes);
    it.sy = ecmaToInt32(fy * bRes);
    it.sw = ecmaToInt32(fw * bRes);
    it.sh = ecmaToInt32(fh * bRes);
    it.dx = ecmaToInt32(dx * rRes);
    it.dy = ecmaToInt32(dy * rRes);
    it.dw = ecmaToInt32(fw * rRes);
    it.dh = ecmaToInt32(fh * rRes);
    it.m[0] = (float)wa; it.m[1] = (float)wb;
    it.m[2] = (float)wc; it.m[3] = (float)wd;
    it.m[4] = (float)tx; it.m[5] = (float)ty;
    it.alpha = (float)worldAlpha;
    it.gco = kGcoTable[bm];
    g_prs.batch.push_back(it);
    g_prs.lastBlendMode = bm;
    handled = true;
    return true;
}

static bool tryBatchTilingSprite(WalkCtx &W, Local<Object> node, bool isMvWrap,
                                 double worldAlpha,
                                 double wa, double wb, double wc, double wd, double wtx, double wty,
                                 bool &handled) {
    handled = false;
    if (g_prs.paused != 0 || !g_prs.dst || g_prs.projTransform || !g_prs.bmStd || g_prs.outerBlend)
        return true;

    if (isMvWrap) {
        Local<Value> bmVal;
        if (!node->Get(W.ctx, key(W.iso, K.s_uBitmap)).ToLocal(&bmVal)) return false;
        if (bmVal->IsObject()) {
            Local<Object> bm = bmVal.As<Object>();
            if (g_prs.frameCount >= 0) {
                Local<Value> tfVal;
                if (!bm->Get(W.ctx, key(W.iso, K.s_hrpgTouchFrame)).ToLocal(&tfVal)) return false;
                if (!tfVal->IsInt32() || tfVal.As<v8::Int32>()->Value() != g_prs.frameCount) {
                    (void)bm->Set(W.ctx, key(W.iso, K.s_hrpgTouchFrame),
                                  v8::Integer::New(W.iso, g_prs.frameCount)).FromMaybe(false);
                    Local<Value> touchFn;
                    if (bm->Get(W.ctx, key(W.iso, K.s_touch)).ToLocal(&touchFn) && touchFn->IsFunction()) {
                        if (touchFn.As<Function>()->Call(W.ctx, bm, 0, nullptr).IsEmpty()) return false;
                    }
                }
            }
        }
        Local<Value> texCheck, frCheck;
        if (node->Get(W.ctx, key(W.iso, K.s_texture)).ToLocal(&texCheck) && texCheck->IsObject() &&
            texCheck.As<Object>()->Get(W.ctx, key(W.iso, K.s_frame)).ToLocal(&frCheck) && frCheck->IsObject()) {
            double fcw = 0, fch = 0;
            readNum(W.ctx, frCheck.As<Object>(), key(W.iso, K.s_width), fcw);
            readNum(W.ctx, frCheck.As<Object>(), key(W.iso, K.s_height), fch);
            if (!(fcw > 0.0 && fch > 0.0)) { handled = true; return true; }
        } else {
            handled = true;
            return true;
        }
        Local<Value> pRcVal;
        if (!node->Get(W.ctx, key(W.iso, K.s_uRenderCanvasPIXI)).ToLocal(&pRcVal)) return false;
        bool stockOk = !W.tsPixiStockRef.IsEmpty() && pRcVal->StrictEquals(W.tsPixiStockRef);
        if (!stockOk && pRcVal->IsObject()) {
            Local<Value> stVal;
            if (pRcVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_hrpgStockTiling)).ToLocal(&stVal) &&
                stVal->BooleanValue(W.iso)) {
                stockOk = true;
            }
        }
        if (!stockOk) return true;
    }

    Local<Value> texVal, btVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_uTexture)).ToLocal(&texVal) || !texVal->IsObject()) return true;
    Local<Object> tex = texVal.As<Object>();
    if (!tex->Get(W.ctx, key(W.iso, K.s_baseTexture)).ToLocal(&btVal) || !btVal->IsObject()) return true;
    Local<Object> bt = btVal.As<Object>();

    Local<Value> validVal;
    if (!bt->Get(W.ctx, key(W.iso, K.s_valid)).ToLocal(&validVal)) return false;
    bool btReady = false;
    if (!validVal->IsUndefined()) {
        btReady = validVal->BooleanValue(W.iso);
    } else {
        Local<Value> hlVal;
        if (!bt->Get(W.ctx, key(W.iso, K.s_hasLoaded)).ToLocal(&hlVal)) return false;
        btReady = hlVal->BooleanValue(W.iso);
    }
    if (!btReady) { handled = true; return true; }

    double sw = 0, sh = 0;
    if (!readNum(W.ctx, node, key(W.iso, K.s_uWidth), sw) ||
        !readNum(W.ctx, node, key(W.iso, K.s_uHeight), sh)) return false;
    if (!(sw > 0.0 && sh > 0.0)) { handled = true; return true; }

    Local<Value> tintVal, bmModeVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_tint)).ToLocal(&tintVal)) return false;
    if (!tintVal->IsNumber() || tintVal.As<v8::Number>()->Value() != (double)0xFFFFFF) return true;
    if (!node->Get(W.ctx, key(W.iso, K.s_blendMode)).ToLocal(&bmModeVal)) return false;
    int32_t bm = bmModeVal->IsInt32() ? bmModeVal.As<v8::Int32>()->Value() : -1;
    if (bm < 0 || bm > 3) return true;

    Local<Value> frVal;
    if (!tex->Get(W.ctx, key(W.iso, K.s_uFrame)).ToLocal(&frVal) || !frVal->IsObject()) return true;
    Local<Object> fr = frVal.As<Object>();
    double fx = 0, fy = 0, fw = 0, fh = 0;
    if (!readNum(W.ctx, fr, key(W.iso, K.s_x), fx) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_y), fy) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_width), fw) ||
        !readNum(W.ctx, fr, key(W.iso, K.s_height), fh)) return false;
    if (!(fw > 0.0 && fh > 0.0) || fx < 0.0 || fy < 0.0) return true;

    Local<Value> brVal;
    if (bt->Get(W.ctx, key(W.iso, K.s_resolution)).ToLocal(&brVal) && brVal->IsNumber()) {
        double br = brVal.As<v8::Number>()->Value();
        if (br != 0.0 && br != 1.0) return true;
    }

    Local<Value> srcVal;
    if (!bt->Get(W.ctx, key(W.iso, K.s_resource)).ToLocal(&srcVal)) return false;
    if (srcVal->IsObject()) {
        if (!srcVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_source)).ToLocal(&srcVal)) return false;
    } else {
        if (!bt->Get(W.ctx, key(W.iso, K.s_source)).ToLocal(&srcVal)) return false;
    }
    dom::Canvas *src = resolveSourceV8(W.iso, W.ctx, srcVal);
    if (!src || fx + fw > (double)src->width || fy + fh > (double)src->height) return true;

    Local<Value> tsVal, tpVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_tileScale)).ToLocal(&tsVal) || !tsVal->IsObject() ||
        !node->Get(W.ctx, key(W.iso, K.s_tilePosition)).ToLocal(&tpVal) || !tpVal->IsObject()) return true;

    auto readPt = [&](Local<Object> pt, double &ox, double &oy) -> bool {
        Local<Value> vx, vy;
        if (pt->Get(W.ctx, key(W.iso, K.s_ux)).ToLocal(&vx) && vx->IsNumber()) ox = vx.As<v8::Number>()->Value();
        else if (pt->Get(W.ctx, key(W.iso, K.s_x)).ToLocal(&vx) && vx->IsNumber()) ox = vx.As<v8::Number>()->Value();
        else return false;
        if (pt->Get(W.ctx, key(W.iso, K.s_uy)).ToLocal(&vy) && vy->IsNumber()) oy = vy.As<v8::Number>()->Value();
        else if (pt->Get(W.ctx, key(W.iso, K.s_y)).ToLocal(&vy) && vy->IsNumber()) oy = vy.As<v8::Number>()->Value();
        else return false;
        return true;
    };
    double sx = 1.0, sy = 1.0, px = 0.0, py = 0.0;
    if (!readPt(tsVal.As<Object>(), sx, sy) || !readPt(tpVal.As<Object>(), px, py)) return true;
    if (!(sx > 0.0 && sy > 0.0)) return true;

    double ax0 = 0.0, ay0 = 0.0;
    Local<Value> ancVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_uAnchor)).ToLocal(&ancVal)) return false;
    if (!ancVal->IsObject()) {
        if (!node->Get(W.ctx, key(W.iso, K.s_anchor)).ToLocal(&ancVal)) return false;
    }
    if (ancVal->IsObject()) readPt(ancVal.As<Object>(), ax0, ay0);
    const double ax = ax0 * -sw;
    const double ay = ay0 * -sh;

    const double modX = std::fmod(px / sx, fw);
    const double modY = std::fmod(py / sy, fh);
    const double Wd = sw / sx, Hd = sh / sy;

    Local<Value> uvVal;
    bool uvAnc = node->Get(W.ctx, key(W.iso, K.s_uvRespectAnchor)).ToLocal(&uvVal) && uvVal->BooleanValue(W.iso);
    double u0, v0, txOff, tyOff;
    if (uvAnc) {
        txOff = modX; tyOff = modY;
        u0 = -modX + ax; v0 = -modY + ay;
    } else {
        txOff = modX + ax; tyOff = modY + ay;
        u0 = -modX; v0 = -modY;
    }
    const double x0 = std::floor(u0), y0 = std::floor(v0);
    const double x1 = std::ceil(u0 + Wd), y1 = std::ceil(v0 + Hd);
    const double txStart = std::floor(x0 / fw) * fw;
    const double tyStart = std::floor(y0 / fh) * fh;
    const double cols = std::ceil((x1 - txStart) / fw);
    const double rows = std::ceil((y1 - tyStart) / fh);
    if (!(cols > 0.0 && rows > 0.0) || cols * rows > 64.0) return true;

    const double rRes = (double)g_prs.rRes;
    const double a0 = wa * rRes, b0 = wb * rRes, c0 = wc * rRes, d0 = wd * rRes;
    const double e0 = wtx * rRes, f0 = wty * rRes;
    const double a1 = a0 * sx, b1 = b0 * sx, c1 = c0 * sy, d1 = d0 * sy;
    const double e1 = e0 + a1 * txOff + c1 * tyOff;
    const double f1 = f0 + b1 * txOff + d1 * tyOff;

    for (double ty = tyStart; ty < y1; ty += fh) {
        const double iy0 = ty > y0 ? ty : y0;
        const double iy1 = (ty + fh) < y1 ? (ty + fh) : y1;
        if (iy1 <= iy0) continue;
        for (double tx = txStart; tx < x1; tx += fw) {
            const double ix0 = tx > x0 ? tx : x0;
            const double ix1 = (tx + fw) < x1 ? (tx + fw) : x1;
            if (ix1 <= ix0) continue;
            const double qw = ix1 - ix0, qh = iy1 - iy0;
            canvas2d::DrawItem it;
            it.src = src;
            it.sx = ecmaToInt32(fx + (ix0 - tx));
            it.sy = ecmaToInt32(fy + (iy0 - ty));
            it.sw = ecmaToInt32(qw);
            it.sh = ecmaToInt32(qh);
            it.dx = ecmaToInt32(ix0);
            it.dy = ecmaToInt32(iy0);
            it.dw = ecmaToInt32(qw);
            it.dh = ecmaToInt32(qh);
            it.m[0] = (float)a1; it.m[1] = (float)b1;
            it.m[2] = (float)c1; it.m[3] = (float)d1;
            it.m[4] = (float)e1; it.m[5] = (float)f1;
            it.alpha = (float)worldAlpha;
            it.gco = kGcoTable[bm];
            g_prs.batch.push_back(it);
        }
    }
    g_prs.lastBlendMode = bm;
    handled = true;
    return true;
}

static bool drawNodeOwn(WalkCtx &W, Local<Object> node, double worldAlpha,
                        double wa, double wb, double wc, double wd, double wtx, double wty) {
    Local<Value> rcVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_uRenderCanvas)).ToLocal(&rcVal)) return false;
    if (rcVal->StrictEquals(W.emptyRC)) return true;

    if (rcVal->StrictEquals(W.pixiSpriteRC)) {
        bool handled = false;
        if (!tryBatchSprite(W, node, worldAlpha, wa, wb, wc, wd, wtx, wty, handled)) return false;
        if (handled) return true;
        flushPixiBatch(W.iso, W.ctx, W.renderer);
        Local<Value> argv[1] = { W.renderer };
        if (rcVal.As<Function>()->Call(W.ctx, node, 1, argv).IsEmpty()) return false;
        refreshRendererTarget(W.iso, W.ctx, W.renderer);
        return true;
    }

    if (!W.mvSpriteRC.IsEmpty() && rcVal->StrictEquals(W.mvSpriteRC)) {
        Local<Value> bmVal;
        if (!node->Get(W.ctx, key(W.iso, K.s_uBitmap)).ToLocal(&bmVal)) return false;
        if (bmVal->IsUndefined()) {
            if (!node->Get(W.ctx, key(W.iso, K.s_bitmap)).ToLocal(&bmVal)) return false;
        }
        if (bmVal->IsObject()) {
            Local<Object> bm = bmVal.As<Object>();
            if (!W.emptyBm.IsEmpty() && bm->StrictEquals(W.emptyBm)) {
                Local<Value> nf;
                if (node->Get(W.ctx, key(W.iso, K.s_uFrame)).ToLocal(&nf) && nf->IsObject()) {
                    double nfw = 0, nfh = 0;
                    readNum(W.ctx, nf.As<Object>(), key(W.iso, K.s_width), nfw);
                    readNum(W.ctx, nf.As<Object>(), key(W.iso, K.s_height), nfh);
                    if (!(nfw > 0.0 && nfh > 0.0)) return true;
                }
            }
            if (g_prs.frameCount >= 0) {
                Local<Value> tfVal;
                if (!bm->Get(W.ctx, key(W.iso, K.s_hrpgTouchFrame)).ToLocal(&tfVal)) return false;
                if (!tfVal->IsInt32() || tfVal.As<v8::Int32>()->Value() != g_prs.frameCount) {
                    (void)bm->Set(W.ctx, key(W.iso, K.s_hrpgTouchFrame),
                                  v8::Integer::New(W.iso, g_prs.frameCount));
                    Local<Value> touchFn;
                    if (bm->Get(W.ctx, key(W.iso, K.s_touch)).ToLocal(&touchFn) && touchFn->IsFunction()) {
                        if (touchFn.As<Function>()->Call(W.ctx, bm, 0, nullptr).IsEmpty()) return false;
                    }
                }
            }
            Local<Value> lsVal;
            bool ready = false;
            if (bm->Get(W.ctx, key(W.iso, K.s_loadingState)).ToLocal(&lsVal) && lsVal->IsString()) {
                if (lsVal->StrictEquals(key(W.iso, K.s_loaded)) ||
                    lsVal->StrictEquals(key(W.iso, K.s_none))) {
                    ready = true;
                }
            }
            if (!ready) {
                Local<Value> irFn, irRes;
                if (!bm->Get(W.ctx, key(W.iso, K.s_isReady)).ToLocal(&irFn)) return false;
                if (irFn->IsFunction()) {
                    if (!irFn.As<Function>()->Call(W.ctx, bm, 0, nullptr).ToLocal(&irRes)) return false;
                    ready = irRes->BooleanValue(W.iso);
                }
            }
            if (!ready) return true;
        }
        Local<Value> texVal, frVal;
        if (node->Get(W.ctx, key(W.iso, K.s_uTexture)).ToLocal(&texVal) && texVal->IsObject()) {
            if (texVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_uFrame)).ToLocal(&frVal) && frVal->IsObject()) {
                double fw = 0, fh = 0;
                readNum(W.ctx, frVal.As<Object>(), key(W.iso, K.s_width), fw);
                readNum(W.ctx, frVal.As<Object>(), key(W.iso, K.s_height), fh);
                if (!(fw > 0.0 && fh > 0.0)) return true;
            }
        }
        Local<Value> pRcVal;
        if (!node->Get(W.ctx, key(W.iso, K.s_uRenderCanvasPIXI)).ToLocal(&pRcVal)) return false;
        if (pRcVal->StrictEquals(W.pixiSpriteRC)) {
            bool handled = false;
            if (!tryBatchSprite(W, node, worldAlpha, wa, wb, wc, wd, wtx, wty, handled)) return false;
            if (handled) return true;
        }
        flushPixiBatch(W.iso, W.ctx, W.renderer);
        if (pRcVal->IsFunction()) {
            Local<Value> argv[1] = { W.renderer };
            if (pRcVal.As<Function>()->Call(W.ctx, node, 1, argv).IsEmpty()) return false;
            refreshRendererTarget(W.iso, W.ctx, W.renderer);
        }
        return true;
    }

    if (!W.tsMvRC.IsEmpty() && rcVal->StrictEquals(W.tsMvRC)) {
        bool handled = false;
        if (!tryBatchTilingSprite(W, node, true, worldAlpha, wa, wb, wc, wd, wtx, wty, handled)) return false;
        if (handled) return true;
    } else if (!W.tsPixiRC.IsEmpty() && rcVal->StrictEquals(W.tsPixiRC)) {
        bool handled = false;
        if (!tryBatchTilingSprite(W, node, false, worldAlpha, wa, wb, wc, wd, wtx, wty, handled)) return false;
        if (handled) return true;
    }

    flushPixiBatch(W.iso, W.ctx, W.renderer);
    if (rcVal->IsFunction()) {
        Local<Value> argv[1] = { W.renderer };
        if (rcVal.As<Function>()->Call(W.ctx, node, 1, argv).IsEmpty()) return false;
        refreshRendererTarget(W.iso, W.ctx, W.renderer);
    }
    return true;
}

static bool walkRenderNode(WalkCtx &W, Local<Object> node) {
    v8::HandleScope hs(W.iso);

    Local<Value> visVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_visible)).ToLocal(&visVal)) return false;
    if (!visVal->BooleanValue(W.iso)) return true;

    Local<Value> waVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_worldAlpha)).ToLocal(&waVal)) return false;
    double worldAlpha = waVal->IsNumber() ? waVal.As<v8::Number>()->Value() : 0.0;
    if (!(worldAlpha > 0.0)) return true;

    Local<Value> rendVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_renderable)).ToLocal(&rendVal)) return false;
    if (!rendVal->BooleanValue(W.iso)) return true;

    double wa = 1, wb = 0, wc = 0, wd = 1, wtx = 0, wty = 0;
    if (readWorldTransform(W.iso, W.ctx, node, wa, wb, wc, wd, wtx, wty)) {
        if ((wa == 0.0 && wb == 0.0) || (wc == 0.0 && wd == 0.0)) return true;
    }

    Local<Value> maskVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_mask)).ToLocal(&maskVal)) return false;
    const bool hasMask = maskVal->BooleanValue(W.iso);
    if (hasMask) {
        flushPixiBatch(W.iso, W.ctx, W.renderer);
        Local<Value> mmVal, pushFn;
        if (W.renderer->Get(W.ctx, key(W.iso, K.s_maskManager)).ToLocal(&mmVal) && mmVal->IsObject() &&
            mmVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_pushMask)).ToLocal(&pushFn) && pushFn->IsFunction()) {
            Local<Value> argv[1] = { maskVal };
            if (pushFn.As<Function>()->Call(W.ctx, mmVal, 1, argv).IsEmpty()) return false;
            refreshRendererTarget(W.iso, W.ctx, W.renderer);
        }
    }

    if (!drawNodeOwn(W, node, worldAlpha, wa, wb, wc, wd, wtx, wty)) return false;

    Local<Value> chVal;
    if (!node->Get(W.ctx, key(W.iso, K.s_children)).ToLocal(&chVal)) return false;
    if (chVal->IsArray()) {
        Local<Array> chs = chVal.As<Array>();
        const uint32_t len = chs->Length();
        for (uint32_t i = 0; i < len; ++i) {
            Local<Value> cVal;
            if (!chs->Get(W.ctx, i).ToLocal(&cVal)) return false;
            if (!cVal->IsObject()) continue;
            Local<Object> child = cVal.As<Object>();
            Local<Value> childRC;
            if (!child->Get(W.ctx, key(W.iso, K.s_renderCanvas)).ToLocal(&childRC)) return false;
            if (childRC->StrictEquals(W.stockRC)) {
                Local<Value> cVis;
                if (!child->Get(W.ctx, key(W.iso, K.s_visible)).ToLocal(&cVis)) return false;
                if (!cVis->BooleanValue(W.iso)) continue;
                if (!walkRenderNode(W, child)) return false;
            } else if (childRC->IsFunction()) {
                bool batchSafe = false;
                Local<Value> bsVal;
                if (childRC.As<Object>()->Get(W.ctx, key(W.iso, K.s_hrpgBatchSafe)).ToLocal(&bsVal)) {
                    batchSafe = bsVal->BooleanValue(W.iso);
                }
                if (!batchSafe) {
                    flushPixiBatch(W.iso, W.ctx, W.renderer);
                    g_prs.paused++;
                }
                Local<Value> argv[1] = { W.renderer };
                bool ok = !childRC.As<Function>()->Call(W.ctx, child, 1, argv).IsEmpty();
                if (!batchSafe) g_prs.paused--;
                if (!ok) return false;
                refreshRendererTarget(W.iso, W.ctx, W.renderer);
            }
        }
    }

    if (hasMask) {
        flushPixiBatch(W.iso, W.ctx, W.renderer);
        Local<Value> mmVal, popFn;
        if (W.renderer->Get(W.ctx, key(W.iso, K.s_maskManager)).ToLocal(&mmVal) && mmVal->IsObject() &&
            mmVal.As<Object>()->Get(W.ctx, key(W.iso, K.s_popMask)).ToLocal(&popFn) && popFn->IsFunction()) {
            Local<Value> argv[1] = { maskVal };
            if (popFn.As<Function>()->Call(W.ctx, mmVal, 1, argv).IsEmpty()) return false;
            refreshRendererTarget(W.iso, W.ctx, W.renderer);
        }
    }
    return true;
}

// __hrpgPixiRender(node, renderer, stockRC, emptyRC, pixiSpriteRC, mvSpriteRC, emptyBm, frameCount, byPluginName)
void v8_pixi_render(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 9 || !info[0]->IsObject() || !info[1]->IsObject()) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> root = info[0].As<Object>();
    Local<Object> renderer = info[1].As<Object>();

    WalkCtx W;
    W.iso = iso;
    W.ctx = ctx;
    W.renderer = renderer;
    W.stockRC = info[2];
    W.emptyRC = info[3];
    W.pixiSpriteRC = info[4];
    W.mvSpriteRC = info[5]->IsFunction() ? info[5] : Local<Value>();
    W.emptyBm = info[6]->IsObject() ? info[6] : Local<Value>();
    W.tsMvRC = (info.Length() > 9 && info[9]->IsFunction()) ? info[9] : Local<Value>();
    W.tsPixiRC = (info.Length() > 10 && info[10]->IsFunction()) ? info[10] : Local<Value>();
    W.tsPixiStockRef = (info.Length() > 11 && info[11]->IsFunction()) ? info[11] : Local<Value>();

    const bool topLevel = (g_prs.activeDepth == 0);
    g_prs.activeDepth++;
    if (topLevel) {
        g_prs.batch.clear();
        g_prs.dst = nullptr;
        g_prs.paused = 0;
        g_prs.lastBlendMode = -1;
        g_prs.frameCount = info[7]->IsInt32() ? info[7].As<v8::Int32>()->Value() : -1;
        g_prs.byPluginName = info[8]->BooleanValue(iso);

        Local<Value> v;
        g_prs.rRes = (renderer->Get(ctx, key(iso, K.s_resolution)).ToLocal(&v) && v->IsNumber() && v.As<v8::Number>()->Value() > 0)
            ? (float)v.As<v8::Number>()->Value() : 1.0f;
        g_prs.roundPixels = renderer->Get(ctx, key(iso, K.s_roundPixels)).ToLocal(&v) && v->BooleanValue(iso);
        g_prs.projTransform = renderer->Get(ctx, key(iso, K.s_projTransform)).ToLocal(&v) && v->BooleanValue(iso);
        g_prs.outerBlend = renderer->Get(ctx, key(iso, K.s_outerBlend)).ToLocal(&v) && v->BooleanValue(iso);

        g_prs.bmStd = false;
        if (renderer->Get(ctx, key(iso, K.s_blendModes)).ToLocal(&v) && v->IsArray()) {
            Local<Array> bms = v.As<Array>();
            Local<Value> b0, b1, b2, b3;
            if (bms->Length() >= 4 &&
                bms->Get(ctx, 0).ToLocal(&b0) && b0->StrictEquals(key(iso, K.s_sourceOver)) &&
                bms->Get(ctx, 1).ToLocal(&b1) && b1->StrictEquals(key(iso, K.s_lighter)) &&
                bms->Get(ctx, 2).ToLocal(&b2) && b2->StrictEquals(key(iso, K.s_multiply)) &&
                bms->Get(ctx, 3).ToLocal(&b3) && b3->StrictEquals(key(iso, K.s_screen))) {
                g_prs.bmStd = true;
            }
        }
    }
    refreshRendererTarget(iso, ctx, renderer);

    bool ok = walkRenderNode(W, root);
    if (topLevel) {
        if (ok) flushPixiBatch(iso, ctx, renderer);
        g_prs.batch.clear();
        g_prs.dst = nullptr;
        g_prs.paused = 0;
        g_prs.lastBlendMode = -1;
    }
    g_prs.activeDepth--;
}

// ---- Direct-V8 Pixi 4/5 updateTransform walker ------------------------------

struct UtCtx {
    Isolate *iso;
    Local<Context> ctx;
    Local<Value> stockUT;
    Local<Value> tsStockUT;
    Local<Value> mvSpriteRC;
    Local<Value> pixiSpriteRC;
    Local<Value> emptyBm;
    bool isV5 = false;
};

static bool updateTransformStaticC(UtCtx &U, Local<Object> ct,
                                   int32_t pWid, double pta, double ptb, double ptc, double ptd,
                                   double pttx, double ptty, bool needOutMat,
                                   int32_t &outWid, double &oa, double &ob, double &oc, double &od,
                                   double &otx, double &oty) {
    Local<Value> ltVal, wtVal, lidVal, clidVal, pidVal, widVal;
    if (!ct->Get(U.ctx, key(U.iso, K.s_localTransform)).ToLocal(&ltVal) || !ltVal->IsObject() ||
        !ct->Get(U.ctx, key(U.iso, K.s_worldTransform)).ToLocal(&wtVal) || !wtVal->IsObject() ||
        !ct->Get(U.ctx, key(U.iso, K.s_localID)).ToLocal(&lidVal) ||
        !ct->Get(U.ctx, key(U.iso, K.s_currentLocalID)).ToLocal(&clidVal) ||
        !ct->Get(U.ctx, key(U.iso, K.s_parentID)).ToLocal(&pidVal) ||
        !ct->Get(U.ctx, key(U.iso, K.s_worldID)).ToLocal(&widVal))
        return false;
    Local<Object> lt = ltVal.As<Object>();
    Local<Object> wt = wtVal.As<Object>();
    int32_t lid = 0, clid = 0, pid = -1, wid = 0;
    toInt32Fast(U.ctx, lidVal, lid);
    toInt32Fast(U.ctx, clidVal, clid);
    toInt32Fast(U.ctx, pidVal, pid);
    toInt32Fast(U.ctx, widVal, wid);

    double lta = 1, ltb = 0, ltc = 0, ltd = 1, lttx = 0, ltty = 0;
    if (lid != clid) {
        Local<Value> scVal, posVal, pivVal;
        if (!ct->Get(U.ctx, key(U.iso, K.s_scale)).ToLocal(&scVal) || !scVal->IsObject() ||
            !ct->Get(U.ctx, key(U.iso, K.s_position)).ToLocal(&posVal) || !posVal->IsObject() ||
            !ct->Get(U.ctx, key(U.iso, K.s_pivot)).ToLocal(&pivVal) || !pivVal->IsObject())
            return false;
        double sx = 1, sy = 1, px = 0, py = 0, pvx = 0, pvy = 0;
        double cx = 1, ssx = 0, cy = 0, ssy = 1;
        readNum(U.ctx, scVal.As<Object>(), key(U.iso, K.s_ux), sx);
        readNum(U.ctx, scVal.As<Object>(), key(U.iso, K.s_uy), sy);
        readNum(U.ctx, posVal.As<Object>(), key(U.iso, K.s_ux), px);
        readNum(U.ctx, posVal.As<Object>(), key(U.iso, K.s_uy), py);
        readNum(U.ctx, pivVal.As<Object>(), key(U.iso, K.s_ux), pvx);
        readNum(U.ctx, pivVal.As<Object>(), key(U.iso, K.s_uy), pvy);
        readNum(U.ctx, ct, key(U.iso, K.s_cx), cx);
        readNum(U.ctx, ct, key(U.iso, K.s_sx), ssx);
        readNum(U.ctx, ct, key(U.iso, K.s_cy), cy);
        readNum(U.ctx, ct, key(U.iso, K.s_sy), ssy);
        lta = cx * sx;
        ltb = ssx * sx;
        ltc = cy * sy;
        ltd = ssy * sy;
        lttx = px - (pvx * lta + pvy * ltc);
        ltty = py - (pvx * ltb + pvy * ltd);
        (void)lt->Set(U.ctx, key(U.iso, K.s_a), v8::Number::New(U.iso, lta)).FromMaybe(false);
        (void)lt->Set(U.ctx, key(U.iso, K.s_b), v8::Number::New(U.iso, ltb)).FromMaybe(false);
        (void)lt->Set(U.ctx, key(U.iso, K.s_c), v8::Number::New(U.iso, ltc)).FromMaybe(false);
        (void)lt->Set(U.ctx, key(U.iso, K.s_d), v8::Number::New(U.iso, ltd)).FromMaybe(false);
        (void)lt->Set(U.ctx, key(U.iso, K.s_tx), v8::Number::New(U.iso, lttx)).FromMaybe(false);
        (void)lt->Set(U.ctx, key(U.iso, K.s_ty), v8::Number::New(U.iso, ltty)).FromMaybe(false);
        (void)ct->Set(U.ctx, key(U.iso, K.s_currentLocalID), v8::Integer::New(U.iso, lid)).FromMaybe(false);
        pid = -1;
    } else if (pid != pWid) {
        readNum(U.ctx, lt, key(U.iso, K.s_a), lta);
        readNum(U.ctx, lt, key(U.iso, K.s_b), ltb);
        readNum(U.ctx, lt, key(U.iso, K.s_c), ltc);
        readNum(U.ctx, lt, key(U.iso, K.s_d), ltd);
        readNum(U.ctx, lt, key(U.iso, K.s_tx), lttx);
        readNum(U.ctx, lt, key(U.iso, K.s_ty), ltty);
    }

    if (pid != pWid) {
        oa = lta * pta + ltb * ptc;
        ob = lta * ptb + ltb * ptd;
        oc = ltc * pta + ltd * ptc;
        od = ltc * ptb + ltd * ptd;
        otx = lttx * pta + ltty * ptc + pttx;
        oty = lttx * ptb + ltty * ptd + ptty;
        (void)wt->Set(U.ctx, key(U.iso, K.s_a), v8::Number::New(U.iso, oa)).FromMaybe(false);
        (void)wt->Set(U.ctx, key(U.iso, K.s_b), v8::Number::New(U.iso, ob)).FromMaybe(false);
        (void)wt->Set(U.ctx, key(U.iso, K.s_c), v8::Number::New(U.iso, oc)).FromMaybe(false);
        (void)wt->Set(U.ctx, key(U.iso, K.s_d), v8::Number::New(U.iso, od)).FromMaybe(false);
        (void)wt->Set(U.ctx, key(U.iso, K.s_tx), v8::Number::New(U.iso, otx)).FromMaybe(false);
        (void)wt->Set(U.ctx, key(U.iso, K.s_ty), v8::Number::New(U.iso, oty)).FromMaybe(false);
        (void)ct->Set(U.ctx, key(U.iso, K.s_parentID), v8::Integer::New(U.iso, pWid)).FromMaybe(false);
        wid++;
        (void)ct->Set(U.ctx, key(U.iso, K.s_worldID), v8::Integer::New(U.iso, wid)).FromMaybe(false);
    } else if (needOutMat) {
        readNum(U.ctx, wt, key(U.iso, K.s_a), oa);
        readNum(U.ctx, wt, key(U.iso, K.s_b), ob);
        readNum(U.ctx, wt, key(U.iso, K.s_c), oc);
        readNum(U.ctx, wt, key(U.iso, K.s_d), od);
        readNum(U.ctx, wt, key(U.iso, K.s_tx), otx);
        readNum(U.ctx, wt, key(U.iso, K.s_ty), oty);
    }
    outWid = wid;
    return true;
}

static bool walkUpdateTransform(UtCtx &U, Local<Object> node,
                                Local<Object> parentTr, double parentWorldAlpha,
                                int32_t pWid, double pta, double ptb, double ptc, double ptd,
                                double pttx, double ptty, bool hasParentMat) {
    v8::HandleScope hs(U.iso);
    if (U.isV5) {
        Local<Value> sc, sd;
        if (node->Get(U.ctx, key(U.iso, K.s_sortableChildren)).ToLocal(&sc) && sc->BooleanValue(U.iso) &&
            node->Get(U.ctx, key(U.iso, K.s_sortDirty)).ToLocal(&sd) && sd->BooleanValue(U.iso)) {
            Local<Value> sf;
            if (node->Get(U.ctx, key(U.iso, K.s_sortChildren)).ToLocal(&sf) && sf->IsFunction()) {
                if (sf.As<Function>()->Call(U.ctx, node, 0, nullptr).IsEmpty()) return false;
            }
        }
    }
    double bid = 0;
    readNum(U.ctx, node, key(U.iso, K.s_boundsID), bid);
    (void)node->Set(U.ctx, key(U.iso, K.s_boundsID), v8::Number::New(U.iso, bid + 1.0)).FromMaybe(false);

    double alpha = 1.0;
    readNum(U.ctx, node, key(U.iso, K.s_alpha), alpha);
    const double myWorldAlpha = alpha * parentWorldAlpha;
    (void)node->Set(U.ctx, key(U.iso, K.s_worldAlpha), v8::Number::New(U.iso, myWorldAlpha)).FromMaybe(false);

    Local<Value> chVal;
    if (!node->Get(U.ctx, key(U.iso, K.s_children)).ToLocal(&chVal)) return false;
    const uint32_t nCh = chVal->IsArray() ? chVal.As<Array>()->Length() : 0u;

    // Empty MV sprite leaf skip (exact match to pixi_walk_fast.js).
    if (nCh == 0 && !U.emptyBm.IsEmpty()) {
        Local<Value> rcVal;
        if (node->Get(U.ctx, key(U.iso, K.s_uRenderCanvas)).ToLocal(&rcVal) &&
            ((!U.mvSpriteRC.IsEmpty() && rcVal->StrictEquals(U.mvSpriteRC)) ||
             (!U.pixiSpriteRC.IsEmpty() && rcVal->StrictEquals(U.pixiSpriteRC)))) {
            Local<Value> bmVal;
            if (node->Get(U.ctx, key(U.iso, K.s_uBitmap)).ToLocal(&bmVal) &&
                bmVal->StrictEquals(U.emptyBm)) {
                Local<Value> frVal;
                if (node->Get(U.ctx, key(U.iso, K.s_uFrame)).ToLocal(&frVal)) {
                    bool nonEmpty = false;
                    if (frVal->IsObject()) {
                        double fw = 0, fh = 0;
                        readNum(U.ctx, frVal.As<Object>(), key(U.iso, K.s_width), fw);
                        readNum(U.ctx, frVal.As<Object>(), key(U.iso, K.s_height), fh);
                        nonEmpty = (fw > 1.0 && fh > 1.0);
                    }
                    if (!nonEmpty) return true;
                }
            }
        }
    }

    Local<Value> trVal;
    if (!node->Get(U.ctx, key(U.iso, K.s_transform)).ToLocal(&trVal) || !trVal->IsObject()) return true;
    Local<Object> tr = trVal.As<Object>();

    int32_t myWid = 0;
    double ma = 1, mb = 0, mc = 0, md = 1, mtx = 0, mty = 0;
    bool usedInline = false;
    if (hasParentMat && !U.tsStockUT.IsEmpty()) {
        Local<Value> tut;
        if (tr->Get(U.ctx, key(U.iso, K.s_updateTransform)).ToLocal(&tut) && tut->StrictEquals(U.tsStockUT)) {
            if (!updateTransformStaticC(U, tr, pWid, pta, ptb, ptc, ptd, pttx, ptty, nCh > 0,
                                        myWid, ma, mb, mc, md, mtx, mty))
                return false;
            usedInline = true;
        }
    }
    if (!usedInline) {
        Local<Value> tut;
        if (tr->Get(U.ctx, key(U.iso, K.s_updateTransform)).ToLocal(&tut) && tut->IsFunction()) {
            Local<Value> argv[1] = { parentTr };
            if (tut.As<Function>()->Call(U.ctx, tr, 1, argv).IsEmpty()) return false;
        }
        if (nCh > 0) {
            Local<Value> widVal, wtVal;
            if (tr->Get(U.ctx, key(U.iso, K.s_worldID)).ToLocal(&widVal)) toInt32Fast(U.ctx, widVal, myWid);
            if (tr->Get(U.ctx, key(U.iso, K.s_worldTransform)).ToLocal(&wtVal) && wtVal->IsObject()) {
                Local<Object> wt = wtVal.As<Object>();
                readNum(U.ctx, wt, key(U.iso, K.s_a), ma);
                readNum(U.ctx, wt, key(U.iso, K.s_b), mb);
                readNum(U.ctx, wt, key(U.iso, K.s_c), mc);
                readNum(U.ctx, wt, key(U.iso, K.s_d), md);
                readNum(U.ctx, wt, key(U.iso, K.s_tx), mtx);
                readNum(U.ctx, wt, key(U.iso, K.s_ty), mty);
            }
        }
    }

    if (nCh == 0) return true;
    Local<Array> chs = chVal.As<Array>();
    for (uint32_t i = 0; i < nCh; ++i) {
        Local<Value> cVal;
        if (!chs->Get(U.ctx, i).ToLocal(&cVal)) return false;
        if (!cVal->IsObject()) continue;
        Local<Object> child = cVal.As<Object>();
        Local<Value> visVal;
        if (!child->Get(U.ctx, key(U.iso, K.s_visible)).ToLocal(&visVal)) return false;
        if (!visVal->BooleanValue(U.iso)) continue;
        Local<Value> cutVal;
        if (!child->Get(U.ctx, key(U.iso, K.s_updateTransform)).ToLocal(&cutVal)) return false;
        if (cutVal->StrictEquals(U.stockUT)) {
            if (!walkUpdateTransform(U, child, tr, myWorldAlpha, myWid, ma, mb, mc, md, mtx, mty, true))
                return false;
        } else if (cutVal->IsFunction()) {
            if (cutVal.As<Function>()->Call(U.ctx, child, 0, nullptr).IsEmpty()) return false;
        }
    }
    return true;
}

// __hrpgPixiUpdateTransform(node, stockUT, tsStockUT, mvSpriteRC, pixiSpriteRC, emptyBm, isV5)
void v8_pixi_updateTransform(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 7 || !info[0]->IsObject()) return;
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> node = info[0].As<Object>();

    Local<Value> parVal, parTrVal;
    if (!node->Get(ctx, key(iso, K.s_parent)).ToLocal(&parVal) || !parVal->IsObject()) return;
    Local<Object> parent = parVal.As<Object>();
    if (!parent->Get(ctx, key(iso, K.s_transform)).ToLocal(&parTrVal) || !parTrVal->IsObject()) return;
    double pwa = 1.0;
    readNum(ctx, parent, key(iso, K.s_worldAlpha), pwa);

    UtCtx U;
    U.iso = iso;
    U.ctx = ctx;
    U.stockUT = info[1];
    U.tsStockUT = info[2]->IsFunction() ? info[2] : Local<Value>();
    U.mvSpriteRC = info[3]->IsFunction() ? info[3] : Local<Value>();
    U.pixiSpriteRC = info[4]->IsFunction() ? info[4] : Local<Value>();
    U.emptyBm = info[5]->IsObject() ? info[5] : Local<Value>();
    U.isV5 = info[6]->BooleanValue(iso);

    walkUpdateTransform(U, node, parTrVal.As<Object>(), pwa, -1, 1, 0, 0, 1, 0, 0, false);
}

// ============================================================================
// PART 3: Direct-V8 Native MV Tilemap._paintAllTiles & MZ Tilemap.Layer
// ============================================================================

static constexpr int kTileIdA5 = 1536;
static constexpr int kTileIdA1 = 2048;
static constexpr int kTileIdA2 = 2816;
static constexpr int kTileIdA3 = 4352;
static constexpr int kTileIdA4 = 5888;
static constexpr int kTileIdMax = 8192;
static constexpr int kTableEdgeVirtual = 10000;

static const uint8_t kFloorAutotile[48][4][2] = {
    {{2,4},{1,4},{2,3},{1,3}},{{2,0},{1,4},{2,3},{1,3}},
    {{2,4},{3,0},{2,3},{1,3}},{{2,0},{3,0},{2,3},{1,3}},
    {{2,4},{1,4},{2,3},{3,1}},{{2,0},{1,4},{2,3},{3,1}},
    {{2,4},{3,0},{2,3},{3,1}},{{2,0},{3,0},{2,3},{3,1}},
    {{2,4},{1,4},{2,1},{1,3}},{{2,0},{1,4},{2,1},{1,3}},
    {{2,4},{3,0},{2,1},{1,3}},{{2,0},{3,0},{2,1},{1,3}},
    {{2,4},{1,4},{2,1},{3,1}},{{2,0},{1,4},{2,1},{3,1}},
    {{2,4},{3,0},{2,1},{3,1}},{{2,0},{3,0},{2,1},{3,1}},
    {{0,4},{1,4},{0,3},{1,3}},{{0,4},{3,0},{0,3},{1,3}},
    {{0,4},{1,4},{0,3},{3,1}},{{0,4},{3,0},{0,3},{3,1}},
    {{2,2},{1,2},{2,3},{1,3}},{{2,2},{1,2},{2,3},{3,1}},
    {{2,2},{1,2},{2,1},{1,3}},{{2,2},{1,2},{2,1},{3,1}},
    {{2,4},{3,4},{2,3},{3,3}},{{2,4},{3,4},{2,1},{3,3}},
    {{2,0},{3,4},{2,3},{3,3}},{{2,0},{3,4},{2,1},{3,3}},
    {{2,4},{1,4},{2,5},{1,5}},{{2,0},{1,4},{2,5},{1,5}},
    {{2,4},{3,0},{2,5},{1,5}},{{2,0},{3,0},{2,5},{1,5}},
    {{0,4},{3,4},{0,3},{3,3}},{{2,2},{1,2},{2,5},{1,5}},
    {{0,2},{1,2},{0,3},{1,3}},{{0,2},{1,2},{0,3},{3,1}},
    {{2,2},{3,2},{2,3},{3,3}},{{2,2},{3,2},{2,1},{3,3}},
    {{2,4},{3,4},{2,5},{3,5}},{{2,0},{3,4},{2,5},{3,5}},
    {{0,4},{1,4},{0,5},{1,5}},{{0,4},{3,0},{0,5},{1,5}},
    {{0,2},{3,2},{0,3},{3,3}},{{0,2},{1,2},{0,5},{1,5}},
    {{0,4},{3,4},{0,5},{3,5}},{{2,2},{3,2},{2,5},{3,5}},
    {{0,2},{3,2},{0,5},{3,5}},{{0,0},{1,0},{0,1},{1,1}}
};

static const uint8_t kWallAutotile[16][4][2] = {
    {{2,2},{1,2},{2,1},{1,1}},{{0,2},{1,2},{0,1},{1,1}},
    {{2,0},{1,0},{2,1},{1,1}},{{0,0},{1,0},{0,1},{1,1}},
    {{2,2},{3,2},{2,1},{3,1}},{{0,2},{3,2},{0,1},{3,1}},
    {{2,0},{3,0},{2,1},{3,1}},{{0,0},{3,0},{0,1},{3,1}},
    {{2,2},{1,2},{2,3},{1,3}},{{0,2},{1,2},{0,3},{1,3}},
    {{2,0},{1,0},{2,3},{1,3}},{{0,0},{1,0},{0,3},{1,3}},
    {{2,2},{3,2},{2,3},{3,3}},{{0,2},{3,2},{0,3},{3,3}},
    {{2,0},{3,0},{2,3},{3,3}},{{0,0},{3,0},{0,3},{3,3}}
};

static const uint8_t kWaterfallAutotile[4][4][2] = {
    {{2,0},{1,0},{2,1},{1,1}},{{0,0},{1,0},{0,1},{1,1}},
    {{2,0},{3,0},{2,1},{3,1}},{{0,0},{3,0},{0,1},{3,1}}
};

struct TileStack {
    int32_t ids[6];
    uint8_t n = 0;
    bool operator==(const TileStack &o) const {
        if (n != o.n) return false;
        for (uint8_t i = 0; i < n; ++i) if (ids[i] != o.ids[i]) return false;
        return true;
    }
};

struct MvTileCache {
    int cols = 0, rows = 0;
    std::vector<TileStack> lower;
    std::vector<TileStack> upper;
};

static std::unordered_map<dom::Canvas *, MvTileCache> g_mvTileCaches;

static inline int mvMod(int a, int n) {
    int r = a % n;
    return r < 0 ? r + n : r;
}

static inline bool isTileA1(int t) { return t >= kTileIdA1 && t < kTileIdA2; }
static inline bool isTileA2(int t) { return t >= kTileIdA2 && t < kTileIdA3; }
static inline bool isTileA3(int t) { return t >= kTileIdA3 && t < kTileIdA4; }
static inline bool isTileA4(int t) { return t >= kTileIdA4 && t < kTileIdMax; }
static inline bool isTileA5(int t) { return t >= kTileIdA5 && t < kTileIdA1; }
static inline bool isShadowingTile(int t) { return isTileA3(t) || isTileA4(t); }

static inline void pushTileItem(std::vector<canvas2d::DrawItem> &out, const dom::Canvas *src,
                                int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh) {
    if (!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    canvas2d::DrawItem it;
    it.src = src;
    it.sx = sx; it.sy = sy; it.sw = sw; it.sh = sh;
    it.dx = dx; it.dy = dy; it.dw = dw; it.dh = dh;
    it.m[0] = 1.f; it.m[1] = 0.f; it.m[2] = 0.f; it.m[3] = 1.f; it.m[4] = 0.f; it.m[5] = 0.f;
    it.alpha = 1.f;
    it.gco = dom::Gco::SOURCE_OVER;
    out.push_back(it);
}

static void emitMvTile(std::vector<canvas2d::DrawItem> &out, dom::Canvas *const bmps[9],
                       const std::vector<int32_t> &flags, int tileId, int dx, int dy,
                       int tw, int th, int animFrame) {
    if (tileId <= 0 || tileId >= kTileIdMax) return;
    if (tileId < kTileIdA1) {
        int setNumber = isTileA5(tileId) ? 4 : (5 + (tileId / 256));
        if (setNumber < 0 || setNumber >= 9 || !bmps[setNumber]) return;
        int sx = (((tileId / 128) % 2) * 8 + (tileId % 8)) * tw;
        int sy = (((tileId % 256) / 8) % 16) * th;
        pushTileItem(out, bmps[setNumber], sx, sy, tw, th, dx, dy, tw, th);
        return;
    }
    const int kind = (tileId - kTileIdA1) / 48;
    const int shape = (tileId - kTileIdA1) % 48;
    const int tx = kind % 8;
    const int ty = kind / 8;
    int bx = 0, by = 0, setNumber = 0;
    bool isTable = false;
    const uint8_t (*table)[2] = nullptr;
    int tableLimit = 48;

    if (isTileA1(tileId)) {
        static const int kWaterIdx[4] = {0, 1, 2, 1};
        int waterIdx = kWaterIdx[mvMod(animFrame, 4)];
        setNumber = 0;
        if (kind == 0) { bx = waterIdx * 2; by = 0; }
        else if (kind == 1) { bx = waterIdx * 2; by = 3; }
        else if (kind == 2) { bx = 6; by = 0; }
        else if (kind == 3) { bx = 6; by = 3; }
        else {
            bx = (tx / 4) * 8;
            by = ty * 6 + ((tx / 2) % 2) * 3;
            if ((kind % 2) == 0) {
                bx += waterIdx * 2;
            } else {
                bx += 6;
                tableLimit = 4;
                if (shape < 4) table = kWaterfallAutotile[shape];
                by += mvMod(animFrame, 3);
            }
        }
        if (tableLimit == 48 && shape < 48) table = kFloorAutotile[shape];
    } else if (isTileA2(tileId)) {
        setNumber = 1;
        bx = tx * 2;
        by = (ty - 2) * 3;
        isTable = (tileId < (int)flags.size()) && ((flags[(size_t)tileId] & 0x80) != 0);
        if (shape < 48) table = kFloorAutotile[shape];
    } else if (isTileA3(tileId)) {
        setNumber = 2;
        bx = tx * 2;
        by = (ty - 6) * 2;
        if (shape < 16) table = kWallAutotile[shape];
    } else if (isTileA4(tileId)) {
        setNumber = 3;
        bx = tx * 2;
        int dt = ty - 10;
        by = (int)std::floor(dt * 2.5 + ((ty & 1) ? 0.5 : 0.0));
        if (ty & 1) {
            if (shape < 16) table = kWallAutotile[shape];
        } else {
            if (shape < 48) table = kFloorAutotile[shape];
        }
    }
    if (!table || !bmps[setNumber]) return;
    const dom::Canvas *src = bmps[setNumber];
    const int w1 = tw / 2, h1 = th / 2;
    static const int kTableFlip[4] = {0, 3, 2, 1};
    for (int i = 0; i < 4; ++i) {
        int qsx = table[i][0];
        int qsy = table[i][1];
        int sx1 = (bx * 2 + qsx) * w1;
        int sy1 = (by * 2 + qsy) * h1;
        int dx1 = dx + (i % 2) * w1;
        int dy1 = dy + (i / 2) * h1;
        if (isTable && (qsy == 1 || qsy == 5)) {
            int qsx2 = (qsy == 1 && qsx < 4) ? kTableFlip[qsx] : qsx;
            int sx2 = (bx * 2 + qsx2) * w1;
            int sy2 = (by * 2 + 3) * h1;
            pushTileItem(out, src, sx2, sy2, w1, h1, dx1, dy1, w1, h1);
            pushTileItem(out, src, sx1, sy1, w1, h1 / 2, dx1, dy1 + h1 / 2, w1, h1 / 2);
        } else {
            pushTileItem(out, src, sx1, sy1, w1, h1, dx1, dy1, w1, h1);
        }
    }
}

static void emitMvTableEdge(std::vector<canvas2d::DrawItem> &out, dom::Canvas *const bmps[9],
                            int tileId, int dx, int dy, int tw, int th) {
    if (!isTileA2(tileId) || !bmps[1]) return;
    const int kind = (tileId - kTileIdA1) / 48;
    const int shape = (tileId - kTileIdA1) % 48;
    if (shape < 0 || shape >= 48) return;
    const int bx = (kind % 8) * 2;
    const int by = (kind / 8 - 2) * 3;
    const int w1 = tw / 2, h1 = th / 2;
    for (int i = 0; i < 2; ++i) {
        int qsx = kFloorAutotile[shape][2 + i][0];
        int qsy = kFloorAutotile[shape][2 + i][1];
        int sx1 = (bx * 2 + qsx) * w1;
        int sy1 = (by * 2 + qsy) * h1 + h1 / 2;
        int dx1 = dx + (i % 2) * w1;
        int dy1 = dy + (i / 2) * h1;
        pushTileItem(out, bmps[1], sx1, sy1, w1, h1 / 2, dx1, dy1, w1, h1 / 2);
    }
}

static void emitMvShadow(std::vector<canvas2d::DrawItem> &out, const dom::Canvas *shadowCanvas,
                         int shadowBits, int dx, int dy, int tw, int th) {
    if (!(shadowBits & 0x0f) || !shadowCanvas) return;
    const int w1 = tw / 2, h1 = th / 2;
    for (int i = 0; i < 4; ++i) {
        if (shadowBits & (1 << i)) {
            pushTileItem(out, shadowCanvas, 0, 0, shadowCanvas->width, shadowCanvas->height,
                         dx + (i % 2) * w1, dy + (i / 2) * h1, w1, h1);
        }
    }
}

static void buildMergedClears(const std::vector<std::pair<int, int>> &cells, int totalCells,
                              int tw, int th, int lw, int lh,
                              std::vector<canvas2d::ClearRect> &out) {
    out.clear();
    const int n = (int)cells.size();
    if (n == 0) return;
    if (n >= totalCells) {
        out.push_back({0, 0, lw, lh});
        return;
    }
    bool sameX = true, sameY = true;
    int x0 = cells[0].first, y0 = cells[0].second;
    for (int i = 1; i < n; ++i) {
        if (cells[i].first != x0) sameX = false;
        if (cells[i].second != y0) sameY = false;
    }
    if (sameX && n * th >= lh) { out.push_back({x0, 0, tw, lh}); return; }
    if (sameY && n * tw >= lw) { out.push_back({0, y0, lw, th}); return; }

    static std::vector<std::pair<int, int>> sorted;
    sorted.assign(cells.begin(), cells.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second < b.second : a.first < b.first;
    });
    int ry = sorted[0].second, rx = sorted[0].first, rw = tw;
    for (int i = 1; i < n; ++i) {
        if (sorted[i].second == ry && sorted[i].first == rx + rw) {
            rw += tw;
        } else if (sorted[i].second == ry && sorted[i].first == rx) {
            continue;
        } else {
            out.push_back({rx, ry, rw, th});
            ry = sorted[i].second;
            rx = sorted[i].first;
            rw = tw;
        }
    }
    out.push_back({rx, ry, rw, th});
}

// __hrpgMvPaintAllTiles(tilemap, startX, startY, lowerCanvas, upperCanvas, shadowCanvas, resetLast)
// Returns bitmask: 1=lowerDirty, 2=upperDirty, -1=fallback to JS.
void v8_mv_paintAllTiles(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 7 || !info[0]->IsObject()) { info.GetReturnValue().Set(-1); return; }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> tm = info[0].As<Object>();

    int32_t startX = 0, startY = 0;
    if (!toInt32Fast(ctx, info[1], startX) || !toInt32Fast(ctx, info[2], startY)) {
        info.GetReturnValue().Set(-1);
        return;
    }
    dom::Canvas *lowerDst = resolveSourceV8(iso, ctx, info[3]);
    dom::Canvas *upperDst = resolveSourceV8(iso, ctx, info[4]);
    dom::Canvas *shadowCanvas = resolveSourceV8(iso, ctx, info[5]);
    const bool resetLast = info[6]->BooleanValue(iso);
    if (!lowerDst || !upperDst) { info.GetReturnValue().Set(-1); return; }

    double wD = 0, hD = 0, twD = 0, thD = 0, lwD = 0, lhD = 0, mwD = 0, mhD = 0, afD = 0;
    if (!readNum(ctx, tm, key(iso, K.s_uWidth), wD) ||
        !readNum(ctx, tm, key(iso, K.s_uHeight), hD) ||
        !readNum(ctx, tm, key(iso, K.s_uTileWidth), twD) ||
        !readNum(ctx, tm, key(iso, K.s_uTileHeight), thD) ||
        !readNum(ctx, tm, key(iso, K.s_uLayerWidth), lwD) ||
        !readNum(ctx, tm, key(iso, K.s_uLayerHeight), lhD) ||
        !readNum(ctx, tm, key(iso, K.s_uMapWidth), mwD) ||
        !readNum(ctx, tm, key(iso, K.s_uMapHeight), mhD) ||
        !readNum(ctx, tm, key(iso, K.s_animationFrame), afD)) {
        info.GetReturnValue().Set(-1);
        return;
    }
    const int tw = (int)twD, th = (int)thD;
    const int lw = (int)lwD, lh = (int)lhD;
    const int mw = (int)mwD, mh = (int)mhD;
    const int animFrame = (int)afD;
    if (tw <= 0 || th <= 0 || (tw & 1) || (th & 1) || lw <= 0 || lh <= 0 ||
        (lw % tw) != 0 || (lh % th) != 0 || mw <= 0 || mh <= 0) {
        info.GetReturnValue().Set(-1);
        return;
    }
    const int tileCols = (int)std::ceil(wD / tw) + 1;
    const int tileRows = (int)std::ceil(hD / th) + 1;
    const int layerCols = lw / tw;
    const int layerRows = lh / th;
    const int totalCells = tileCols * tileRows;

    Local<Value> hwVal, vwVal, fuVal, mdVal, flVal, bmVal;
    if (!tm->Get(ctx, key(iso, K.s_horizontalWrap)).ToLocal(&hwVal) ||
        !tm->Get(ctx, key(iso, K.s_verticalWrap)).ToLocal(&vwVal) ||
        !tm->Get(ctx, key(iso, K.s_uFrameUpdated)).ToLocal(&fuVal) ||
        !tm->Get(ctx, key(iso, K.s_flags)).ToLocal(&flVal) ||
        !tm->Get(ctx, key(iso, K.s_bitmaps)).ToLocal(&bmVal)) {
        info.GetReturnValue().Set(-1);
        return;
    }
    if (info.Length() >= 8 && (info[7]->IsInt32Array() || info[7]->IsArray())) {
        mdVal = info[7];
    } else if (!tm->Get(ctx, key(iso, K.s_uMapData)).ToLocal(&mdVal)) {
        info.GetReturnValue().Set(-1);
        return;
    }
    const bool hWrap = hwVal->BooleanValue(iso);
    const bool vWrap = vwVal->BooleanValue(iso);
    const bool frameUpd = fuVal->BooleanValue(iso);

    // Resolve the 9 tileset bitmaps once.
    dom::Canvas *bmps[9] = {nullptr};
    if (bmVal->IsArray()) {
        Local<Array> bArr = bmVal.As<Array>();
        uint32_t bn = std::min<uint32_t>(bArr->Length(), 9u);
        for (uint32_t i = 0; i < bn; ++i) {
            Local<Value> b;
            if (bArr->Get(ctx, i).ToLocal(&b) && b->IsObject()) {
                Local<Object> bo = b.As<Object>();
                Local<Value> src;
                if (bo->Get(ctx, key(iso, K.s_uCanvas)).ToLocal(&src) && src->IsObject()) {
                    bmps[i] = resolveSourceV8(iso, ctx, src);
                }
                if (!bmps[i] && bo->Get(ctx, key(iso, K.s_uImage)).ToLocal(&src) && src->IsObject()) {
                    bmps[i] = resolveSourceV8(iso, ctx, src);
                }
            }
        }
    }

    // Cache flags array by JS object identity (tileset flags have up to 8192 ints).
    static Global<Value> g_cachedFlagsObj;
    static std::vector<int32_t> flagsVec;
    if (flVal->IsArray()) {
        const bool sameFlags = !resetLast && !g_cachedFlagsObj.IsEmpty() &&
            flVal->StrictEquals(Local<Value>::New(iso, g_cachedFlagsObj));
        if (!sameFlags) {
            g_cachedFlagsObj.Reset(iso, flVal);
            Local<Array> fArr = flVal.As<Array>();
            const uint32_t flen = std::min<uint32_t>(fArr->Length(), (uint32_t)kTileIdMax);
            flagsVec.resize(flen);
            for (uint32_t i = 0; i < flen; ++i) {
                v8::HandleScope fhs(iso);
                Local<Value> fv;
                int32_t fvInt = 0;
                flagsVec[i] = (fArr->Get(ctx, i).ToLocal(&fv) && fv->IsNumber() && toInt32Fast(ctx, fv, fvInt))
                    ? fvInt : 0;
            }
        }
    } else {
        g_cachedFlagsObj.Reset();
        flagsVec.clear();
    }

    // Access _mapData (Int32Array or JS Array).
    const int32_t *mdRaw = nullptr;
    size_t mdRawLen = 0;
    Local<Array> mdArr;
    bool hasMdArr = false;
    if (mdVal->IsInt32Array()) {
        Local<v8::Int32Array> ia = mdVal.As<v8::Int32Array>();
        mdRaw = (const int32_t *)((const uint8_t *)ia->Buffer()->Data() + ia->ByteOffset());
        mdRawLen = ia->Length();
    } else if (mdVal->IsArray()) {
        mdArr = mdVal.As<Array>();
        hasMdArr = true;
    }

    auto readMap = [&](int x, int y, int z) -> int32_t {
        if (hWrap) x = mvMod(x, mw);
        if (vWrap) y = mvMod(y, mh);
        if (x < 0 || x >= mw || y < 0 || y >= mh) return 0;
        const size_t idx = (size_t)((z * mh + y) * mw + x);
        if (mdRaw) return idx < mdRawLen ? mdRaw[idx] : 0;
        if (hasMdArr) {
            Local<Value> v;
            int32_t iv = 0;
            if (mdArr->Get(ctx, (uint32_t)idx).ToLocal(&v) && v->IsNumber() && toInt32Fast(ctx, v, iv))
                return iv;
        }
        return 0;
    };

    auto isHigher = [&](int32_t tid) -> bool {
        return tid >= 0 && (size_t)tid < flagsVec.size() && (flagsVec[(size_t)tid] & 0x10) != 0;
    };
    auto isTable = [&](int32_t tid) -> bool {
        return isTileA2(tid) && (size_t)tid < flagsVec.size() && (flagsVec[(size_t)tid] & 0x80) != 0;
    };

    // Keep per-tilemap C++ _lastTiles cache (bounded to 8 entries).
    if (g_mvTileCaches.size() > 8 && g_mvTileCaches.find(lowerDst) == g_mvTileCaches.end()) {
        g_mvTileCaches.clear();
    }
    MvTileCache &cache = g_mvTileCaches[lowerDst];
    if (resetLast || cache.cols != layerCols || cache.rows != layerRows) {
        cache.cols = layerCols;
        cache.rows = layerRows;
        cache.lower.assign((size_t)(layerCols * layerRows), TileStack{});
        cache.upper.assign((size_t)(layerCols * layerRows), TileStack{});
    }

    static std::vector<std::pair<int, int>> lowerClearCells, upperClearCells;
    static std::vector<canvas2d::DrawItem> lowerDraws, upperDraws;
    static std::vector<canvas2d::ClearRect> clearRects;
    lowerClearCells.clear();
    upperClearCells.clear();
    lowerDraws.clear();
    upperDraws.clear();

    for (int y = 0; y < tileRows; ++y) {
        v8::HandleScope rowHs(iso);
        for (int x = 0; x < tileCols; ++x) {
            const int mx = startX + x;
            const int my = startY + y;
            const int dx = mvMod(mx * tw, lw);
            const int dy = mvMod(my * th, lh);
            const int lx = dx / tw;
            const int ly = dy / th;
            const size_t cellIdx = (size_t)(ly * layerCols + lx);

            const int32_t t0 = readMap(mx, my, 0);
            const int32_t t1 = readMap(mx, my, 1);
            const int32_t t2 = readMap(mx, my, 2);
            const int32_t t3 = readMap(mx, my, 3);
            const int32_t shadowBits = readMap(mx, my, 4);
            const int32_t upperT1 = readMap(mx, my - 1, 1);

            TileStack lt, ut;
            if (isHigher(t0)) ut.ids[ut.n++] = t0; else lt.ids[lt.n++] = t0;
            if (isHigher(t1)) ut.ids[ut.n++] = t1; else lt.ids[lt.n++] = t1;
            lt.ids[lt.n++] = -shadowBits;
            if (isTable(upperT1) && !isTable(t1) && !isShadowingTile(t0)) {
                lt.ids[lt.n++] = kTableEdgeVirtual + upperT1;
            }
            if (isHigher(t2)) ut.ids[ut.n++] = t2; else lt.ids[lt.n++] = t2;
            if (isHigher(t3)) ut.ids[ut.n++] = t3; else lt.ids[lt.n++] = t3;

            if (!(lt == cache.lower[cellIdx]) || (isTileA1(t0) && frameUpd)) {
                cache.lower[cellIdx] = lt;
                lowerClearCells.emplace_back(dx, dy);
                for (uint8_t i = 0; i < lt.n; ++i) {
                    const int32_t lid = lt.ids[i];
                    if (lid < 0) emitMvShadow(lowerDraws, shadowCanvas, shadowBits, dx, dy, tw, th);
                    else if (lid >= kTableEdgeVirtual) emitMvTableEdge(lowerDraws, bmps, upperT1, dx, dy, tw, th);
                    else emitMvTile(lowerDraws, bmps, flagsVec, lid, dx, dy, tw, th, animFrame);
                }
            }
            if (!(ut == cache.upper[cellIdx])) {
                cache.upper[cellIdx] = ut;
                upperClearCells.emplace_back(dx, dy);
                for (uint8_t i = 0; i < ut.n; ++i) {
                    emitMvTile(upperDraws, bmps, flagsVec, ut.ids[i], dx, dy, tw, th, animFrame);
                }
            }
        }
    }

    int dirtyMask = 0;
    if (!lowerClearCells.empty()) {
        buildMergedClears(lowerClearCells, totalCells, tw, th, lw, lh, clearRects);
        canvas2d::clearAndDrawImageBatch(lowerDst, clearRects.data(), clearRects.size(),
                                         lowerDraws.data(), lowerDraws.size());
        dirtyMask |= 1;
    }
    if (!upperClearCells.empty()) {
        buildMergedClears(upperClearCells, totalCells, tw, th, lw, lh, clearRects);
        canvas2d::clearAndDrawImageBatch(upperDst, clearRects.data(), clearRects.size(),
                                         upperDraws.data(), upperDraws.size());
        dirtyMask |= 2;
    }
    info.GetReturnValue().Set(dirtyMask);
}

static inline int mvTileBitmapIndex(int tileId) {
    if (tileId <= 0 || tileId >= kTileIdMax) return -1;
    if (tileId < kTileIdA1) return isTileA5(tileId) ? 4 : (5 + (tileId / 256));
    if (isTileA1(tileId)) return 0;
    if (isTileA2(tileId)) return 1;
    if (isTileA3(tileId)) return 2;
    return 3;
}

struct DirectMvTileCache {
    int startX = 0, startY = 0;
    int tileCols = 0, tileRows = 0;
    int tw = 0, th = 0, mw = 0, mh = 0;
    int animFrame = -1;
    bool hWrap = false, vWrap = false;
    bool hasA1 = false;
    bool valid = false;
    dom::Canvas *bmps[9] = {nullptr};
    int bmpW[9] = {0};
    int bmpH[9] = {0};
    dom::Canvas *shadow = nullptr;
    Global<Value> flagsObj;
    Global<Value> mdObj;
    std::vector<int32_t> flagsVec;
    std::vector<canvas2d::DrawItem> lowerItems;
    std::vector<canvas2d::DrawItem> upperItems;
    bool layerMValid[2] = {false, false};
    float layerM[2][7] = {{0}};
};

static std::unordered_map<int, DirectMvTileCache> g_mvDirectCaches;

// __hrpgMvDrawTileLayerDirect(tm, tmId, layerIdx, dstCanvas, shadowCanvas, mdVal,
//                             startX, startY, dirty, ma, mb, mc, md, mtx, mty, alpha)
void v8_mv_drawTileLayerDirect(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 16 || !info[0]->IsObject()) {
        info.GetReturnValue().Set(false);
        return;
    }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<Object> tm = info[0].As<Object>();

    int32_t tmId = 0, layerIdx = 0, startX = 0, startY = 0;
    if (!toInt32Fast(ctx, info[1], tmId) ||
        !toInt32Fast(ctx, info[2], layerIdx) ||
        !toInt32Fast(ctx, info[6], startX) ||
        !toInt32Fast(ctx, info[7], startY) ||
        (layerIdx != 0 && layerIdx != 1)) {
        info.GetReturnValue().Set(false);
        return;
    }
    dom::Canvas *dst = resolveSourceV8(iso, ctx, info[3]);
    dom::Canvas *shadowCanvas = resolveSourceV8(iso, ctx, info[4]);
    if (!dst) { info.GetReturnValue().Set(false); return; }

    double maD = 1, mbD = 0, mcD = 0, mdD = 1, mtxD = 0, mtyD = 0, alphaD = 1;
    if (!toDoubleFast(ctx, info[9], maD) || !toDoubleFast(ctx, info[10], mbD) ||
        !toDoubleFast(ctx, info[11], mcD) || !toDoubleFast(ctx, info[12], mdD) ||
        !toDoubleFast(ctx, info[13], mtxD) || !toDoubleFast(ctx, info[14], mtyD) ||
        !toDoubleFast(ctx, info[15], alphaD)) {
        info.GetReturnValue().Set(false);
        return;
    }
    if (alphaD <= 0.0) { info.GetReturnValue().Set(true); return; }
    const bool forceDirty = info[8]->BooleanValue(iso);

    double wD = 0, hD = 0, twD = 0, thD = 0, mwD = 0, mhD = 0, afD = 0;
    if (!readNum(ctx, tm, key(iso, K.s_uWidth), wD) ||
        !readNum(ctx, tm, key(iso, K.s_uHeight), hD) ||
        !readNum(ctx, tm, key(iso, K.s_uTileWidth), twD) ||
        !readNum(ctx, tm, key(iso, K.s_uTileHeight), thD) ||
        !readNum(ctx, tm, key(iso, K.s_uMapWidth), mwD) ||
        !readNum(ctx, tm, key(iso, K.s_uMapHeight), mhD) ||
        !readNum(ctx, tm, key(iso, K.s_animationFrame), afD)) {
        info.GetReturnValue().Set(false);
        return;
    }
    const int tw = (int)twD, th = (int)thD;
    const int mw = (int)mwD, mh = (int)mhD;
    const int animFrame = (int)afD;
    if (tw <= 0 || th <= 0 || (tw & 1) || (th & 1) || mw <= 0 || mh <= 0) {
        info.GetReturnValue().Set(false);
        return;
    }
    const int tileCols = (int)std::ceil(wD / tw) + 1;
    const int tileRows = (int)std::ceil(hD / th) + 1;

    Local<Value> hwVal, vwVal, flVal, bmVal;
    if (!tm->Get(ctx, key(iso, K.s_horizontalWrap)).ToLocal(&hwVal) ||
        !tm->Get(ctx, key(iso, K.s_verticalWrap)).ToLocal(&vwVal) ||
        !tm->Get(ctx, key(iso, K.s_flags)).ToLocal(&flVal) ||
        !tm->Get(ctx, key(iso, K.s_bitmaps)).ToLocal(&bmVal)) {
        info.GetReturnValue().Set(false);
        return;
    }
    Local<Value> mdVal = info[5];
    if (!mdVal->IsInt32Array() && !mdVal->IsArray()) {
        if (!tm->Get(ctx, key(iso, K.s_uMapData)).ToLocal(&mdVal)) {
            info.GetReturnValue().Set(false);
            return;
        }
    }
    const bool hWrap = hwVal->BooleanValue(iso);
    const bool vWrap = vwVal->BooleanValue(iso);

    dom::Canvas *bmps[9] = {nullptr};
    int bmpW[9] = {0}, bmpH[9] = {0};
    if (bmVal->IsArray()) {
        Local<Array> bArr = bmVal.As<Array>();
        uint32_t bn = std::min<uint32_t>(bArr->Length(), 9u);
        for (uint32_t i = 0; i < bn; ++i) {
            Local<Value> b;
            if (bArr->Get(ctx, i).ToLocal(&b) && b->IsObject()) {
                Local<Object> bo = b.As<Object>();
                Local<Value> src;
                if (bo->Get(ctx, key(iso, K.s_uCanvas)).ToLocal(&src) && src->IsObject()) {
                    bmps[i] = resolveSourceV8(iso, ctx, src);
                }
                if (!bmps[i] && bo->Get(ctx, key(iso, K.s_uImage)).ToLocal(&src) && src->IsObject()) {
                    bmps[i] = resolveSourceV8(iso, ctx, src);
                }
                if (bmps[i]) {
                    bmpW[i] = bmps[i]->width;
                    bmpH[i] = bmps[i]->height;
                }
            }
        }
    }

    if (g_mvDirectCaches.size() > 8 && g_mvDirectCaches.find(tmId) == g_mvDirectCaches.end()) {
        g_mvDirectCaches.clear();
    }
    DirectMvTileCache &cache = g_mvDirectCaches[tmId];

    const bool sameFlags = !cache.flagsObj.IsEmpty() && flVal->StrictEquals(Local<Value>::New(iso, cache.flagsObj));
    const bool sameMd = !cache.mdObj.IsEmpty() && mdVal->StrictEquals(Local<Value>::New(iso, cache.mdObj));
    bool sameBmps = (cache.shadow == shadowCanvas);
    if (sameBmps) {
        for (int i = 0; i < 9; ++i) {
            if (cache.bmps[i] != bmps[i] || cache.bmpW[i] != bmpW[i] || cache.bmpH[i] != bmpH[i]) {
                sameBmps = false;
                break;
            }
        }
    }
    const bool animChanged = (cache.animFrame != animFrame) && cache.hasA1;
    const bool needRebuild = forceDirty || !cache.valid || !sameFlags || !sameMd || !sameBmps ||
                             animChanged ||
                             cache.startX != startX || cache.startY != startY ||
                             cache.tileCols != tileCols || cache.tileRows != tileRows ||
                             cache.tw != tw || cache.th != th ||
                             cache.mw != mw || cache.mh != mh ||
                             cache.hWrap != hWrap || cache.vWrap != vWrap;

    if (needRebuild) {
        if (!sameFlags || forceDirty) {
            if (flVal->IsArray()) {
                cache.flagsObj.Reset(iso, flVal);
                Local<Array> fArr = flVal.As<Array>();
                const uint32_t flen = std::min<uint32_t>(fArr->Length(), (uint32_t)kTileIdMax);
                cache.flagsVec.resize(flen);
                for (uint32_t i = 0; i < flen; ++i) {
                    v8::HandleScope fhs(iso);
                    Local<Value> fv;
                    int32_t fvInt = 0;
                    cache.flagsVec[i] = (fArr->Get(ctx, i).ToLocal(&fv) && fv->IsNumber() && toInt32Fast(ctx, fv, fvInt))
                        ? fvInt : 0;
                }
            } else {
                cache.flagsObj.Reset();
                cache.flagsVec.clear();
            }
        }
        cache.mdObj.Reset(iso, mdVal);
        cache.startX = startX; cache.startY = startY;
        cache.tileCols = tileCols; cache.tileRows = tileRows;
        cache.tw = tw; cache.th = th;
        cache.mw = mw; cache.mh = mh;
        cache.hWrap = hWrap; cache.vWrap = vWrap;
        cache.animFrame = animFrame;
        cache.shadow = shadowCanvas;
        for (int i = 0; i < 9; ++i) {
            cache.bmps[i] = bmps[i];
            cache.bmpW[i] = bmpW[i];
            cache.bmpH[i] = bmpH[i];
        }

        const int32_t *mdRaw = nullptr;
        size_t mdRawLen = 0;
        Local<Array> mdArr;
        bool hasMdArr = false;
        if (mdVal->IsInt32Array()) {
            Local<v8::Int32Array> ia = mdVal.As<v8::Int32Array>();
            mdRaw = (const int32_t *)((const uint8_t *)ia->Buffer()->Data() + ia->ByteOffset());
            mdRawLen = ia->Length();
        } else if (mdVal->IsArray()) {
            mdArr = mdVal.As<Array>();
            hasMdArr = true;
        }

        auto readMap = [&](int x, int y, int z) -> int32_t {
            if (hWrap) x = mvMod(x, mw);
            if (vWrap) y = mvMod(y, mh);
            if (x < 0 || x >= mw || y < 0 || y >= mh) return 0;
            const size_t idx = (size_t)((z * mh + y) * mw + x);
            if (mdRaw) return idx < mdRawLen ? mdRaw[idx] : 0;
            if (hasMdArr) {
                Local<Value> v;
                int32_t iv = 0;
                if (mdArr->Get(ctx, (uint32_t)idx).ToLocal(&v) && v->IsNumber() && toInt32Fast(ctx, v, iv))
                    return iv;
            }
            return 0;
        };
        const auto &flagsVec = cache.flagsVec;
        auto isHigher = [&](int32_t tid) -> bool {
            return tid >= 0 && (size_t)tid < flagsVec.size() && (flagsVec[(size_t)tid] & 0x10) != 0;
        };
        auto isTable = [&](int32_t tid) -> bool {
            return isTileA2(tid) && (size_t)tid < flagsVec.size() && (flagsVec[(size_t)tid] & 0x80) != 0;
        };

        // Group emitted quads by (layer slot, bitmap index). Because cells are
        // spatially disjoint tw x th tiles, grouping across cells preserves exact
        // per-pixel z-order while collapsing ~300 draws into ~8 GPU draw calls.
        static std::vector<canvas2d::DrawItem> lowerBuckets[6][10];
        static std::vector<canvas2d::DrawItem> upperBuckets[4][9];
        for (int s = 0; s < 6; ++s)
            for (int b = 0; b < 10; ++b) lowerBuckets[s][b].clear();
        for (int s = 0; s < 4; ++s)
            for (int b = 0; b < 9; ++b) upperBuckets[s][b].clear();

        bool hasA1 = false;
        for (int y = 0; y < tileRows; ++y) {
            v8::HandleScope rowHs(iso);
            const int my = startY + y;
            const int dy = y * th;
            for (int x = 0; x < tileCols; ++x) {
                const int mx = startX + x;
                const int dx = x * tw;

                const int32_t t0 = readMap(mx, my, 0);
                const int32_t t1 = readMap(mx, my, 1);
                const int32_t t2 = readMap(mx, my, 2);
                const int32_t t3 = readMap(mx, my, 3);
                const int32_t shadowBits = readMap(mx, my, 4);
                const int32_t upperT1 = readMap(mx, my - 1, 1);

                if (isTileA1(t0) || isTileA1(t1) || isTileA1(t2) || isTileA1(t3)) hasA1 = true;

                auto pushSlot = [&](int32_t tid, int lowerSlot, int upperSlot) {
                    if (tid <= 0) return;
                    const int bidx = mvTileBitmapIndex(tid);
                    if (bidx < 0 || bidx >= 9 || !bmps[bidx]) return;
                    if (isHigher(tid)) {
                        emitMvTile(upperBuckets[upperSlot][bidx], bmps, flagsVec, tid, dx, dy, tw, th, animFrame);
                    } else {
                        emitMvTile(lowerBuckets[lowerSlot][bidx], bmps, flagsVec, tid, dx, dy, tw, th, animFrame);
                    }
                };

                pushSlot(t0, 0, 0);
                pushSlot(t1, 1, 1);
                if (shadowBits & 0x0f) {
                    emitMvShadow(lowerBuckets[2][9], shadowCanvas, shadowBits, dx, dy, tw, th);
                }
                if (isTable(upperT1) && !isTable(t1) && !isShadowingTile(t0)) {
                    emitMvTableEdge(lowerBuckets[3][1], bmps, upperT1, dx, dy, tw, th);
                }
                pushSlot(t2, 4, 2);
                pushSlot(t3, 5, 3);
            }
        }

        cache.hasA1 = hasA1;
        cache.lowerItems.clear();
        for (int s = 0; s < 6; ++s) {
            for (int b = 0; b < 10; ++b) {
                if (!lowerBuckets[s][b].empty()) {
                    cache.lowerItems.insert(cache.lowerItems.end(),
                                            lowerBuckets[s][b].begin(), lowerBuckets[s][b].end());
                }
            }
        }
        cache.upperItems.clear();
        for (int s = 0; s < 4; ++s) {
            for (int b = 0; b < 9; ++b) {
                if (!upperBuckets[s][b].empty()) {
                    cache.upperItems.insert(cache.upperItems.end(),
                                            upperBuckets[s][b].begin(), upperBuckets[s][b].end());
                }
            }
        }
        cache.valid = true;
        cache.layerMValid[0] = false;
        cache.layerMValid[1] = false;
    }

    auto &items = (layerIdx == 0) ? cache.lowerItems : cache.upperItems;
    if (!items.empty()) {
        const float ma = (float)maD, mb = (float)mbD, mc = (float)mcD, md = (float)mdD;
        const float mtx = (float)mtxD, mty = (float)mtyD, alpha = (float)alphaD;
        float *lm = cache.layerM[layerIdx];
        if (!cache.layerMValid[layerIdx] ||
            lm[0] != ma || lm[1] != mb || lm[2] != mc || lm[3] != md ||
            lm[4] != mtx || lm[5] != mty || lm[6] != alpha) {
            for (auto &it : items) {
                it.m[0] = ma; it.m[1] = mb;
                it.m[2] = mc; it.m[3] = md;
                it.m[4] = mtx; it.m[5] = mty;
                it.alpha = alpha;
                it.gco = dom::Gco::SOURCE_OVER;
            }
            lm[0] = ma; lm[1] = mb; lm[2] = mc; lm[3] = md;
            lm[4] = mtx; lm[5] = mty; lm[6] = alpha;
            cache.layerMValid[layerIdx] = true;
        }
        canvas2d::drawImageBatch(dst, items.data(), items.size());
    }
    info.GetReturnValue().Set(true);
}

static void appendJsonEscaped(std::string &out, const char *s, size_t len) {
    out.push_back('"');
    size_t runStart = 0;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char ch = (unsigned char)s[i];
        if (ch >= 0x20 && ch != '"' && ch != '\\') continue;
        if (i > runStart) out.append(s + runStart, i - runStart);
        switch (ch) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default: {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)ch);
                out.append(buf, 6);
                break;
            }
        }
        runStart = i + 1;
    }
    if (len > runStart) out.append(s + runStart, len - runStart);
    out.push_back('"');
}

struct JsonExWriter {
    Isolate *iso;
    Local<Context> ctx;
    bool mvMode;
    int maxDepth;
    int nextId = 1;
    std::string out;
    Local<v8::Map> seenMap;
    Local<String> s_toJSON;
    bool aborted = false;

    int findSeen(Local<Object> obj) {
        if (seenMap.IsEmpty()) return 0;
        Local<Value> v;
        if (!seenMap->Get(ctx, obj).ToLocal(&v)) { aborted = true; return 0; }
        if (v->IsInt32()) return v.As<v8::Int32>()->Value();
        return 0;
    }

    int registerSeen(Local<Object> obj) {
        const int id = nextId++;
        if (!seenMap.IsEmpty()) {
            if (seenMap->Set(ctx, obj, v8::Integer::New(iso, id)).IsEmpty()) {
                aborted = true;
            }
        }
        return id;
    }

    static bool isPlainJsonObject(Local<Value> v) {
        return v->IsObject() && !v->IsArray() && !v->IsFunction() &&
               !v->IsDate() && !v->IsRegExp() && !v->IsTypedArray() &&
               !v->IsArrayBuffer() && !v->IsArrayBufferView() &&
               !v->IsMap() && !v->IsSet() && !v->IsProxy() &&
               !v->IsNumberObject() && !v->IsStringObject() && !v->IsBooleanObject();
    }

    bool hasCustomToJSON(Local<Object> obj) {
        Local<Value> tj;
        if (!obj->Get(ctx, s_toJSON).ToLocal(&tj)) { aborted = true; return true; }
        return tj->IsFunction();
    }

    bool writeValue(Local<Value> val, int depth, bool wrapArrayInMv) {
        if (aborted) return false;
        if (val->IsNull()) { out.append("null", 4); return true; }
        if (val->IsBoolean()) {
            if (val->BooleanValue(iso)) out.append("true", 4);
            else out.append("false", 5);
            return true;
        }
        if (val->IsInt32()) {
            char buf[16];
            int n = snprintf(buf, sizeof(buf), "%d", val.As<v8::Int32>()->Value());
            out.append(buf, (size_t)n);
            return true;
        }
        if (val->IsNumber()) {
            double d = val.As<v8::Number>()->Value();
            if (!std::isfinite(d)) { out.append("null", 4); return true; }
            v8::HandleScope hs(iso);
            Local<String> ns;
            if (!val->ToString(ctx).ToLocal(&ns)) { aborted = true; return false; }
            String::Utf8Value utf(iso, ns);
            if (!*utf) { aborted = true; return false; }
            out.append(*utf, (size_t)utf.length());
            return true;
        }
        if (val->IsString()) {
            v8::HandleScope hs(iso);
            String::Utf8Value utf(iso, val);
            if (!*utf) { aborted = true; return false; }
            appendJsonEscaped(out, *utf, (size_t)utf.length());
            return true;
        }
        if (val->IsArray()) {
            if (depth + 1 >= maxDepth) { aborted = true; return false; }
            Local<Array> arr = val.As<Array>();
            if (hasCustomToJSON(arr)) { aborted = true; return false; }
            int arrId = 0;
            if (mvMode) {
                int existing = findSeen(arr);
                if (existing > 0) {
                    char buf[32];
                    int n = snprintf(buf, sizeof(buf), "{\"@r\":%d}", existing);
                    out.append(buf, (size_t)n);
                    return true;
                }
                arrId = registerSeen(arr);
                if (wrapArrayInMv) {
                    char buf[40];
                    int n = snprintf(buf, sizeof(buf), "{\"@c\":%d,\"@a\":[", arrId);
                    out.append(buf, (size_t)n);
                } else {
                    out.push_back('[');
                }
            } else {
                out.push_back('[');
            }
            const uint32_t len = arr->Length();
            for (uint32_t i = 0; i < len; ++i) {
                if (i > 0) out.push_back(',');
                v8::HandleScope hs(iso);
                Local<Value> elem;
                if (!arr->Get(ctx, i).ToLocal(&elem)) { aborted = true; return false; }
                if (elem->IsUndefined() || elem->IsFunction() || elem->IsSymbol()) {
                    out.append("null", 4);
                    continue;
                }
                if (!writeValue(elem, depth + 1, true)) return false;
            }
            if (mvMode && wrapArrayInMv) out.append("]}", 2);
            else out.push_back(']');
            return true;
        }
        if (isPlainJsonObject(val)) {
            if (depth + 1 >= maxDepth) { aborted = true; return false; }
            Local<Object> obj = val.As<Object>();
            if (hasCustomToJSON(obj)) { aborted = true; return false; }
            int myId = 0;
            if (mvMode) {
                int existing = findSeen(obj);
                if (existing > 0) {
                    char buf[32];
                    int n = snprintf(buf, sizeof(buf), "{\"@r\":%d}", existing);
                    out.append(buf, (size_t)n);
                    return true;
                }
                myId = registerSeen(obj);
            }

            out.push_back('{');
            bool firstProp = true;
            if (mvMode) {
                char buf[32];
                int n = snprintf(buf, sizeof(buf), "\"@c\":%d", myId);
                out.append(buf, (size_t)n);
                firstProp = false;
            }
            bool emittedClassTag = false;
            {
                v8::HandleScope chs(iso);
                Local<String> cn = obj->GetConstructorName();
                if (!cn.IsEmpty() && cn->Length() > 0) {
                    String::Utf8Value cnUtf(iso, cn);
                    if (*cnUtf && strcmp(*cnUtf, "Object") != 0 && strcmp(*cnUtf, "Array") != 0) {
                        if (!firstProp) out.push_back(',');
                        out.append("\"@\":", 4);
                        appendJsonEscaped(out, *cnUtf, (size_t)cnUtf.length());
                        firstProp = false;
                        emittedClassTag = true;
                    }
                }
            }

            Local<Array> keys;
            if (!obj->GetOwnPropertyNames(
                    ctx, static_cast<v8::PropertyFilter>(
                             v8::PropertyFilter::ONLY_ENUMERABLE | v8::PropertyFilter::SKIP_SYMBOLS))
                     .ToLocal(&keys)) {
                aborted = true;
                return false;
            }
            const uint32_t kn = keys->Length();
            for (uint32_t i = 0; i < kn; ++i) {
                v8::HandleScope hs(iso);
                Local<Value> kVal;
                if (!keys->Get(ctx, i).ToLocal(&kVal)) { aborted = true; return false; }
                Local<String> kStr;
                if (kVal->IsString()) kStr = kVal.As<String>();
                else if (!kVal->ToString(ctx).ToLocal(&kStr)) { aborted = true; return false; }
                String::Utf8Value kUtf(iso, kStr);
                if (!*kUtf) { aborted = true; return false; }
                const char *ks = *kUtf;
                const size_t klen = (size_t)kUtf.length();
                if (mvMode && klen >= 1 && ks[0] == '@') continue;
                if (emittedClassTag && klen == 1 && ks[0] == '@') continue;

                Local<Value> pv;
                if (!obj->Get(ctx, kVal).ToLocal(&pv)) { aborted = true; return false; }
                if (pv->IsUndefined() || pv->IsFunction() || pv->IsSymbol()) continue;

                if (!firstProp) out.push_back(',');
                firstProp = false;
                appendJsonEscaped(out, ks, klen);
                out.push_back(':');

                if (!writeValue(pv, depth + 1, true)) return false;
            }
            out.push_back('}');
            return true;
        }
        // Fallback for exotic JSON-serializable values (Date, RegExp, boxed primitives, etc.).
        if (val->IsObject()) {
            v8::HandleScope hs(iso);
            Local<String> jsOut;
            if (!v8::JSON::Stringify(ctx, val).ToLocal(&jsOut)) { aborted = true; return false; }
            String::Utf8Value utf(iso, jsOut);
            if (!*utf) { aborted = true; return false; }
            out.append(*utf, (size_t)utf.length());
            return true;
        }
        out.append("null", 4);
        return true;
    }
};

// __hrpgJsonExStringify(value, mvMode, maxDepth) -> string or null on fallback
void v8_hrpg_jsonExStringify(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 2) { info.GetReturnValue().SetNull(); return; }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    const bool mvMode = info[1]->BooleanValue(iso);
    int32_t maxDepth = 100;
    if (info.Length() >= 3 && info[2]->IsNumber()) {
        toInt32Fast(ctx, info[2], maxDepth);
    }
    if (maxDepth <= 0) maxDepth = 100;

    JsonExWriter w{iso, ctx, mvMode, maxDepth};
    w.out.reserve(262144);
    if (mvMode) w.seenMap = v8::Map::New(iso);
    w.s_toJSON = String::NewFromUtf8Literal(iso, "toJSON");

    if (!w.writeValue(info[0], 0, false) || w.aborted) {
        info.GetReturnValue().SetNull();
        return;
    }
    Local<String> res;
    if (!String::NewFromUtf8(iso, w.out.data(), v8::NewStringType::kNormal, (int)w.out.size()).ToLocal(&res)) {
        info.GetReturnValue().SetNull();
        return;
    }
    info.GetReturnValue().Set(res);
}

// __hrpgMzPaintTileLayer(dstCanvas, imgs, shadowCanvas, elements, offsetX, offsetY, width, height)
void v8_mz_paintTileLayer(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 8) { info.GetReturnValue().Set(false); return; }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    dom::Canvas *dst = resolveSourceV8(iso, ctx, info[0]);
    if (!dst || !info[1]->IsArray() || !info[3]->IsArray()) {
        info.GetReturnValue().Set(false);
        return;
    }
    dom::Canvas *shadowCanvas = resolveSourceV8(iso, ctx, info[2]);
    double oxD = 0, oyD = 0;
    int32_t w = 0, h = 0;
    if (!toDoubleFast(ctx, info[4], oxD) || !toDoubleFast(ctx, info[5], oyD) ||
        !toInt32Fast(ctx, info[6], w) || !toInt32Fast(ctx, info[7], h)) {
        info.GetReturnValue().Set(false);
        return;
    }
    Local<Array> imgsArr = info[1].As<Array>();
    const uint32_t imgLen = std::min<uint32_t>(imgsArr->Length(), 16u);
    dom::Canvas *imgs[16] = {nullptr};
    for (uint32_t i = 0; i < imgLen; ++i) {
        Local<Value> iv;
        if (imgsArr->Get(ctx, i).ToLocal(&iv)) imgs[i] = resolveSourceV8(iso, ctx, iv);
    }

    Local<Array> elems = info[3].As<Array>();
    const uint32_t n = elems->Length();
    static std::vector<canvas2d::DrawItem> items;
    items.clear();
    items.reserve(n);
    const float ox = (float)oxD, oy = (float)oyD;
    for (uint32_t i = 0; i < n; ++i) {
        v8::HandleScope ehs(iso);
        Local<Value> ev;
        if (!elems->Get(ctx, i).ToLocal(&ev) || !ev->IsArray()) continue;
        Local<Array> e = ev.As<Array>();
        Local<Value> v0, v1, v2, v3, v4, v5, v6;
        if (!e->Get(ctx, 0).ToLocal(&v0) || !e->Get(ctx, 1).ToLocal(&v1) ||
            !e->Get(ctx, 2).ToLocal(&v2) || !e->Get(ctx, 3).ToLocal(&v3) ||
            !e->Get(ctx, 4).ToLocal(&v4) || !e->Get(ctx, 5).ToLocal(&v5) ||
            !e->Get(ctx, 6).ToLocal(&v6)) continue;
        int32_t set = 0, sx = 0, sy = 0, dx = 0, dy = 0, sw = 0, sh = 0;
        if (!toInt32Fast(ctx, v0, set) || !toInt32Fast(ctx, v3, dx) ||
            !toInt32Fast(ctx, v4, dy) || !toInt32Fast(ctx, v5, sw) || !toInt32Fast(ctx, v6, sh))
            continue;
        canvas2d::DrawItem it;
        if (set < 0) {
            if (!shadowCanvas) continue;
            it.src = shadowCanvas;
            it.sx = 0; it.sy = 0; it.sw = shadowCanvas->width; it.sh = shadowCanvas->height;
        } else {
            if ((uint32_t)set >= imgLen || !imgs[set]) continue;
            if (!toInt32Fast(ctx, v1, sx) || !toInt32Fast(ctx, v2, sy)) continue;
            it.src = imgs[set];
            it.sx = sx; it.sy = sy; it.sw = sw; it.sh = sh;
        }
        it.dx = dx; it.dy = dy; it.dw = sw; it.dh = sh;
        it.m[0] = 1.f; it.m[1] = 0.f; it.m[2] = 0.f; it.m[3] = 1.f; it.m[4] = ox; it.m[5] = oy;
        it.alpha = 1.f;
        it.gco = dom::Gco::SOURCE_OVER;
        items.push_back(it);
    }
    canvas2d::ClearRect fullClear{0, 0, w, h};
    canvas2d::clearAndDrawImageBatch(dst, &fullClear, 1, items.data(), items.size());
    info.GetReturnValue().Set(true);
}

// ============================================================================
// PART 4: Direct-V8 Native MV/MZ Game_Interpreter Bytecode Stepper & Memo Check
// ============================================================================

// __hrpgCheckMemo(packedI32, swData, varData) -> bool
// packedI32 layout: [nSw, swId0, swVal0, ..., nVar, varId0, varVal0, ...]
void v8_hrpg_checkMemo(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 3 || !info[0]->IsInt32Array() ||
        !info[1]->IsArray() || !info[2]->IsArray()) {
        info.GetReturnValue().Set(false);
        return;
    }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();
    Local<v8::Int32Array> ta = info[0].As<v8::Int32Array>();
    auto bs = ta->Buffer()->GetBackingStore();
    if (!bs || !bs->Data()) { info.GetReturnValue().Set(false); return; }
    const int32_t *p = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(bs->Data()) + ta->ByteOffset());
    const uint32_t len = (uint32_t)ta->Length();
    if (len < 2) { info.GetReturnValue().Set(false); return; }

    Local<Array> swData = info[1].As<Array>();
    Local<Array> varData = info[2].As<Array>();

    uint32_t pos = 0;
    const int32_t nSw = p[pos++];
    if (nSw < 0 || pos + (uint32_t)nSw * 2 + 1 > len) {
        info.GetReturnValue().Set(false);
        return;
    }
    Local<Value> v;
    for (int32_t k = 0; k < nSw; ++k) {
        const uint32_t id = (uint32_t)p[pos++];
        const bool want = p[pos++] != 0;
        if (!swData->Get(ctx, id).ToLocal(&v)) { info.GetReturnValue().Set(false); return; }
        if (v->BooleanValue(iso) != want) { info.GetReturnValue().Set(false); return; }
    }
    const int32_t nVar = p[pos++];
    if (nVar < 0 || pos + (uint32_t)nVar * 2 > len) {
        info.GetReturnValue().Set(false);
        return;
    }
    for (int32_t k = 0; k < nVar; ++k) {
        const uint32_t id = (uint32_t)p[pos++];
        const int32_t want = p[pos++];
        if (!varData->Get(ctx, id).ToLocal(&v)) { info.GetReturnValue().Set(false); return; }
        if (v->IsUndefined() || v->IsNull()) {
            if (want != 0) { info.GetReturnValue().Set(false); return; }
        } else if (v->IsNumber()) {
            if (v.As<v8::Number>()->Value() != (double)want) {
                info.GetReturnValue().Set(false);
                return;
            }
        } else {
            info.GetReturnValue().Set(false);
            return;
        }
    }
    info.GetReturnValue().Set(true);
}

// __hrpgStepProg(opsU8, kindsU8, skipI32, argI32, startIdx, n, swData, varData, branchObj, outI32) -> fused
// Executes consecutive side-effect-free / read-only MV/MZ compiled interpreter opcodes
// directly over TypedArray backing pointers without JS dispatch overhead.
// Breaks cleanly BEFORE any real switch/variable mutation so JS executes setValue/operateVariable
// (preserving all plugin hooks and incremental map refresh dirty tracking).
void v8_hrpg_stepProg(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 10 || !info[0]->IsUint8Array() || !info[1]->IsUint8Array() ||
        !info[2]->IsInt32Array() || !info[3]->IsInt32Array() ||
        !info[6]->IsArray() || !info[7]->IsArray() || !info[8]->IsObject() ||
        !info[9]->IsInt32Array()) {
        info.GetReturnValue().Set(0);
        return;
    }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();

    auto opsTa = info[0].As<v8::Uint8Array>();
    auto kindsTa = info[1].As<v8::Uint8Array>();
    auto skipTa = info[2].As<v8::Int32Array>();
    auto argTa = info[3].As<v8::Int32Array>();
    auto outTa = info[9].As<v8::Int32Array>();

    auto opsBs = opsTa->Buffer()->GetBackingStore();
    auto kindsBs = kindsTa->Buffer()->GetBackingStore();
    auto skipBs = skipTa->Buffer()->GetBackingStore();
    auto argBs = argTa->Buffer()->GetBackingStore();
    auto outBs = outTa->Buffer()->GetBackingStore();
    if (!opsBs || !kindsBs || !skipBs || !argBs || !outBs ||
        outTa->Length() < 4) {
        info.GetReturnValue().Set(0);
        return;
    }

    const uint8_t *ops = static_cast<const uint8_t *>(opsBs->Data()) + opsTa->ByteOffset();
    const uint8_t *kinds = static_cast<const uint8_t *>(kindsBs->Data()) + kindsTa->ByteOffset();
    const int32_t *skip = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(skipBs->Data()) + skipTa->ByteOffset());
    const int32_t *args = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(argBs->Data()) + argTa->ByteOffset());
    int32_t *out = reinterpret_cast<int32_t *>(
        static_cast<uint8_t *>(outBs->Data()) + outTa->ByteOffset());

    int32_t pc = info[4]->Int32Value(ctx).FromMaybe(0);
    const int32_t n = info[5]->Int32Value(ctx).FromMaybe(0);
    if (pc < 0 || n <= 0 || (uint32_t)n > opsTa->Length() ||
        (uint32_t)n > kindsTa->Length() || (uint32_t)n > skipTa->Length() ||
        (uint32_t)n * 6 > argTa->Length()) {
        info.GetReturnValue().Set(0);
        return;
    }

    Local<Array> swData = info[6].As<Array>();
    Local<Array> varData = info[7].As<Array>();
    Local<Object> branch = info[8].As<Object>();

    int32_t fused = 0;
    int32_t waitCount = -1;
    int32_t lastIndent = -1;
    Local<Value> v;

    while (pc < n && fused < 4096) {
        const uint8_t op = ops[pc];
        const int32_t *a = args + pc * 6;
        if (op == 0) { // OP_NOP
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 2) { // OP_ELSE
            const int32_t ind = a[0];
            lastIndent = ind;
            if (!branch->Get(ctx, (uint32_t)ind).ToLocal(&v)) break;
            if (v->IsFalse()) ++pc;
            else pc = skip[pc] + 1;
            ++fused;
            continue;
        }
        if (op == 1) { // OP_IF
            const uint8_t k = kinds[pc];
            const int32_t ind = a[0];
            if (k == 1) { // C_SWITCH: a[1]=swId, a[2]=(0:ON, 1:OFF)
                if (!swData->Get(ctx, (uint32_t)a[1]).ToLocal(&v)) break;
                const bool res = (v->BooleanValue(iso) == (a[2] == 0));
                lastIndent = ind;
                (void)branch->Set(ctx, (uint32_t)ind, v8::Boolean::New(iso, res)).FromMaybe(false);
                pc = res ? (pc + 1) : (skip[pc] + 1);
                ++fused;
                continue;
            }
            if (k == 2) { // C_VAR: a[1]=vId, a[2]=rhsIsVar, a[3]=rhsArg, a[4]=cmpOp
                if (a[4] < 0 || a[4] > 5) break;
                if (!varData->Get(ctx, (uint32_t)a[1]).ToLocal(&v)) break;
                double lhs = 0.0;
                if (v->IsNumber()) lhs = v.As<v8::Number>()->Value();
                else if (!v->IsUndefined() && !v->IsNull()) break;

                double rhs = (double)a[3];
                if (a[2] != 0) {
                    Local<Value> rv;
                    if (!varData->Get(ctx, (uint32_t)a[3]).ToLocal(&rv)) break;
                    if (rv->IsNumber()) rhs = rv.As<v8::Number>()->Value();
                    else if (rv->IsUndefined() || rv->IsNull()) rhs = 0.0;
                    else break;
                }
                bool res = false;
                switch (a[4]) {
                    case 0: res = (lhs == rhs); break;
                    case 1: res = (lhs >= rhs); break;
                    case 2: res = (lhs <= rhs); break;
                    case 3: res = (lhs > rhs); break;
                    case 4: res = (lhs < rhs); break;
                    case 5: res = (lhs != rhs); break;
                    default: break;
                }
                lastIndent = ind;
                (void)branch->Set(ctx, (uint32_t)ind, v8::Boolean::New(iso, res)).FromMaybe(false);
                pc = res ? (pc + 1) : (skip[pc] + 1);
                ++fused;
                continue;
            }
            break;
        }
        if (op == 4) { // OP_SW: a[0]=indent, a[1]=startId, a[2]=endId, a[3]=want(0/1), a[4]=safe
            if (a[4] != 1) break;
            const bool want = (a[3] != 0);
            bool allSame = true;
            for (int32_t s = a[1]; s <= a[2]; ++s) {
                if (!swData->Get(ctx, (uint32_t)s).ToLocal(&v) || v->BooleanValue(iso) != want) {
                    allSame = false;
                    break;
                }
            }
            if (!allSame) break; // Let JS execute setValue for dirty tracking & plugins
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 5) { // OP_VAR: a[0]=indent, a[1]=startId, a[2]=endId, a[3]=arithOp, a[4]=rhsIsVar, a[5]=rhsVal (safe only if a[4]>=0)
            if (a[4] < 0) break;
            double vop = (double)a[5];
            if (a[4] == 1) {
                if (!varData->Get(ctx, (uint32_t)a[5]).ToLocal(&v)) break;
                if (v->IsNumber()) vop = v.As<v8::Number>()->Value();
                else if (v->IsUndefined() || v->IsNull()) vop = 0.0;
                else break;
            }
            bool allSame = true;
            for (int32_t vid = a[1]; vid <= a[2]; ++vid) {
                if (!varData->Get(ctx, (uint32_t)vid).ToLocal(&v) || !v->IsNumber()) {
                    allSame = false;
                    break;
                }
                const double cur = v.As<v8::Number>()->Value();
                double next = cur;
                switch (a[3]) {
                    case 0: next = vop; break;
                    case 1: next = cur + vop; break;
                    case 2: next = cur - vop; break;
                    case 3: next = cur * vop; break;
                    case 4: next = (vop == 0.0) ? cur : std::trunc(cur / vop); break;
                    case 5: next = (vop == 0.0) ? cur : std::fmod(cur, vop); break;
                    default: allSame = false; break;
                }
                if (!allSame || next != cur) {
                    allSame = false;
                    break;
                }
            }
            if (!allSame) break; // Let JS execute operateVariable for dirty tracking & plugins
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 6) { // OP_WAIT: a[0]=indent, a[1]=frames
            lastIndent = a[0];
            waitCount = a[1];
            ++pc;
            ++fused;
            break;
        }
        break;
    }

    out[0] = pc;
    out[1] = waitCount;
    out[2] = fused;
    out[3] = lastIndent;
    info.GetReturnValue().Set(fused);
}

// __hrpgCheckMemoShadow(packedI32, swU8, varF64, varTagU8) -> bool
// Zero V8 API calls: reads flat TypedArray shadows of $gameSwitches._data and
// $gameVariables._data directly via raw C pointers.
void v8_hrpg_checkMemoShadow(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 4 || !info[0]->IsInt32Array() ||
        !info[1]->IsUint8Array() || !info[2]->IsFloat64Array() ||
        !info[3]->IsUint8Array()) {
        info.GetReturnValue().Set(false);
        return;
    }
    auto ta = info[0].As<v8::Int32Array>();
    auto swTa = info[1].As<v8::Uint8Array>();
    auto varTa = info[2].As<v8::Float64Array>();
    auto tagTa = info[3].As<v8::Uint8Array>();
    auto bs = ta->Buffer()->GetBackingStore();
    auto swBs = swTa->Buffer()->GetBackingStore();
    auto varBs = varTa->Buffer()->GetBackingStore();
    auto tagBs = tagTa->Buffer()->GetBackingStore();
    if (!bs || !bs->Data() || !swBs || !swBs->Data() ||
        !varBs || !varBs->Data() || !tagBs || !tagBs->Data()) {
        info.GetReturnValue().Set(false);
        return;
    }
    const int32_t *p = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(bs->Data()) + ta->ByteOffset());
    const uint32_t len = (uint32_t)ta->Length();
    if (len < 2) { info.GetReturnValue().Set(false); return; }

    const uint8_t *sw = static_cast<const uint8_t *>(swBs->Data()) + swTa->ByteOffset();
    const uint32_t swLen = (uint32_t)swTa->Length();
    const double *vars = reinterpret_cast<const double *>(
        static_cast<const uint8_t *>(varBs->Data()) + varTa->ByteOffset());
    const uint32_t varLen = (uint32_t)varTa->Length();
    const uint8_t *tags = static_cast<const uint8_t *>(tagBs->Data()) + tagTa->ByteOffset();
    const uint32_t tagLen = (uint32_t)tagTa->Length();

    uint32_t pos = 0;
    const int32_t nSw = p[pos++];
    if (nSw < 0 || pos + (uint32_t)nSw * 2 + 1 > len) {
        info.GetReturnValue().Set(false);
        return;
    }
    for (int32_t k = 0; k < nSw; ++k) {
        const uint32_t id = (uint32_t)p[pos++];
        const bool want = p[pos++] != 0;
        const bool cur = (id < swLen) ? (sw[id] != 0) : false;
        if (cur != want) { info.GetReturnValue().Set(false); return; }
    }
    const int32_t nVar = p[pos++];
    if (nVar < 0 || pos + (uint32_t)nVar * 2 > len) {
        info.GetReturnValue().Set(false);
        return;
    }
    for (int32_t k = 0; k < nVar; ++k) {
        const uint32_t id = (uint32_t)p[pos++];
        const int32_t want = p[pos++];
        if (id >= varLen || id >= tagLen) {
            if (want != 0) { info.GetReturnValue().Set(false); return; }
            continue;
        }
        const uint8_t tag = tags[id];
        if (tag == 2) { info.GetReturnValue().Set(false); return; }
        const double cur = (tag == 1) ? vars[id] : 0.0;
        if (cur != (double)want) { info.GetReturnValue().Set(false); return; }
    }
    info.GetReturnValue().Set(true);
}

// __hrpgStepProgShadow(opsU8, kindsU8, skipI32, argI32, startIdx, n,
//                      swU8, varF64, varTagU8, branchObj, outI32) -> fused
// Pure C inner loop over flat shadow arrays with stack-allocated branch state;
// zero V8 API calls per opcode and zero branchObj writeback on finished lists.
void v8_hrpg_stepProgShadow(const FunctionCallbackInfo<Value> &info) {
    if (info.Length() < 11 || !info[0]->IsUint8Array() || !info[1]->IsUint8Array() ||
        !info[2]->IsInt32Array() || !info[3]->IsInt32Array() ||
        !info[6]->IsUint8Array() || !info[7]->IsFloat64Array() ||
        !info[8]->IsUint8Array() || !info[9]->IsObject() || !info[10]->IsInt32Array()) {
        info.GetReturnValue().Set(0);
        return;
    }
    Isolate *iso = info.GetIsolate();
    Local<Context> ctx = iso->GetCurrentContext();

    auto opsTa = info[0].As<v8::Uint8Array>();
    auto kindsTa = info[1].As<v8::Uint8Array>();
    auto skipTa = info[2].As<v8::Int32Array>();
    auto argTa = info[3].As<v8::Int32Array>();
    auto swTa = info[6].As<v8::Uint8Array>();
    auto varTa = info[7].As<v8::Float64Array>();
    auto tagTa = info[8].As<v8::Uint8Array>();
    auto outTa = info[10].As<v8::Int32Array>();

    auto opsBs = opsTa->Buffer()->GetBackingStore();
    auto kindsBs = kindsTa->Buffer()->GetBackingStore();
    auto skipBs = skipTa->Buffer()->GetBackingStore();
    auto argBs = argTa->Buffer()->GetBackingStore();
    auto swBs = swTa->Buffer()->GetBackingStore();
    auto varBs = varTa->Buffer()->GetBackingStore();
    auto tagBs = tagTa->Buffer()->GetBackingStore();
    auto outBs = outTa->Buffer()->GetBackingStore();
    if (!opsBs || !kindsBs || !skipBs || !argBs || !swBs || !varBs || !tagBs || !outBs ||
        outTa->Length() < 4) {
        info.GetReturnValue().Set(0);
        return;
    }

    const uint8_t *ops = static_cast<const uint8_t *>(opsBs->Data()) + opsTa->ByteOffset();
    const uint8_t *kinds = static_cast<const uint8_t *>(kindsBs->Data()) + kindsTa->ByteOffset();
    const int32_t *skip = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(skipBs->Data()) + skipTa->ByteOffset());
    const int32_t *args = reinterpret_cast<const int32_t *>(
        static_cast<const uint8_t *>(argBs->Data()) + argTa->ByteOffset());
    const uint8_t *sw = static_cast<const uint8_t *>(swBs->Data()) + swTa->ByteOffset();
    const uint32_t swLen = (uint32_t)swTa->Length();
    const double *vars = reinterpret_cast<const double *>(
        static_cast<const uint8_t *>(varBs->Data()) + varTa->ByteOffset());
    const uint32_t varLen = (uint32_t)varTa->Length();
    const uint8_t *tags = static_cast<const uint8_t *>(tagBs->Data()) + tagTa->ByteOffset();
    const uint32_t tagLen = (uint32_t)tagTa->Length();
    int32_t *out = reinterpret_cast<int32_t *>(
        static_cast<uint8_t *>(outBs->Data()) + outTa->ByteOffset());

    int32_t pc = info[4]->Int32Value(ctx).FromMaybe(0);
    const int32_t n = info[5]->Int32Value(ctx).FromMaybe(0);
    if (pc < 0 || n <= 0 || (uint32_t)n > opsTa->Length() ||
        (uint32_t)n > kindsTa->Length() || (uint32_t)n > skipTa->Length() ||
        (uint32_t)n * 6 > argTa->Length()) {
        info.GetReturnValue().Set(0);
        return;
    }

    Local<Object> branch = info[9].As<Object>();
    int8_t localBranch[64];
    std::memset(localBranch, -1, sizeof(localBranch));
    uint64_t dirtyMask = 0;

    int32_t fused = 0;
    int32_t waitCount = -1;
    int32_t lastIndent = -1;
    Local<Value> v;

    while (pc < n && fused < 4096) {
        const uint8_t op = ops[pc];
        const int32_t *a = args + pc * 6;
        if (op == 0) { // OP_NOP
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 3) { // OP_COMMENT: a[1] = next index past 108/408 block
            const int32_t nextPc = a[1];
            if (nextPc <= pc || nextPc > n) break;
            lastIndent = a[0];
            pc = nextPc;
            ++fused;
            continue;
        }
        if (op == 2) { // OP_ELSE
            const int32_t ind = a[0];
            lastIndent = ind;
            bool isFalse = false;
            if ((uint32_t)ind < 64u && localBranch[ind] >= 0) {
                isFalse = (localBranch[ind] == 0);
            } else {
                if (!branch->Get(ctx, (uint32_t)ind).ToLocal(&v)) break;
                isFalse = v->IsFalse();
                if ((uint32_t)ind < 64u) localBranch[ind] = isFalse ? 0 : 1;
            }
            if (isFalse) ++pc;
            else pc = skip[pc] + 1;
            ++fused;
            continue;
        }
        if (op == 1) { // OP_IF
            const uint8_t k = kinds[pc];
            const int32_t ind = a[0];
            if (k == 1) { // C_SWITCH
                const uint32_t sid = (uint32_t)a[1];
                const bool cur = (sid < swLen) ? (sw[sid] != 0) : false;
                const bool res = (cur == (a[2] == 0));
                lastIndent = ind;
                if ((uint32_t)ind < 64u) {
                    localBranch[ind] = res ? 1 : 0;
                    dirtyMask |= (1ULL << (uint32_t)ind);
                } else {
                    (void)branch->Set(ctx, (uint32_t)ind, v8::Boolean::New(iso, res)).FromMaybe(false);
                }
                pc = res ? (pc + 1) : (skip[pc] + 1);
                ++fused;
                continue;
            }
            if (k == 2) { // C_VAR
                if (a[4] < 0 || a[4] > 5) break;
                const uint32_t vid = (uint32_t)a[1];
                double lhs = 0.0;
                if (vid < varLen && vid < tagLen) {
                    const uint8_t tg = tags[vid];
                    if (tg == 2) break;
                    if (tg == 1) lhs = vars[vid];
                }
                double rhs = (double)a[3];
                if (a[2] != 0) {
                    const uint32_t rvid = (uint32_t)a[3];
                    rhs = 0.0;
                    if (rvid < varLen && rvid < tagLen) {
                        const uint8_t rtg = tags[rvid];
                        if (rtg == 2) break;
                        if (rtg == 1) rhs = vars[rvid];
                    }
                }
                bool res = false;
                switch (a[4]) {
                    case 0: res = (lhs == rhs); break;
                    case 1: res = (lhs >= rhs); break;
                    case 2: res = (lhs <= rhs); break;
                    case 3: res = (lhs > rhs); break;
                    case 4: res = (lhs < rhs); break;
                    case 5: res = (lhs != rhs); break;
                    default: break;
                }
                lastIndent = ind;
                if ((uint32_t)ind < 64u) {
                    localBranch[ind] = res ? 1 : 0;
                    dirtyMask |= (1ULL << (uint32_t)ind);
                } else {
                    (void)branch->Set(ctx, (uint32_t)ind, v8::Boolean::New(iso, res)).FromMaybe(false);
                }
                pc = res ? (pc + 1) : (skip[pc] + 1);
                ++fused;
                continue;
            }
            break;
        }
        if (op == 4) { // OP_SW no-op check
            if (a[4] != 1) break;
            const bool want = (a[3] != 0);
            bool allSame = true;
            for (int32_t s = a[1]; s <= a[2]; ++s) {
                const uint32_t sid = (uint32_t)s;
                const bool cur = (sid < swLen) ? (sw[sid] != 0) : false;
                if (cur != want) { allSame = false; break; }
            }
            if (!allSame) break;
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 5) { // OP_VAR no-op check
            if (a[4] < 0) break;
            double vop = (double)a[5];
            if (a[4] == 1) {
                const uint32_t rvid = (uint32_t)a[5];
                vop = 0.0;
                if (rvid < varLen && rvid < tagLen) {
                    const uint8_t rtg = tags[rvid];
                    if (rtg == 2) break;
                    if (rtg == 1) vop = vars[rvid];
                }
            }
            bool allSame = true;
            for (int32_t vid = a[1]; vid <= a[2]; ++vid) {
                const uint32_t u = (uint32_t)vid;
                if (u >= varLen || u >= tagLen || tags[u] != 1) {
                    allSame = false;
                    break;
                }
                const double cur = vars[u];
                double next = cur;
                switch (a[3]) {
                    case 0: next = vop; break;
                    case 1: next = cur + vop; break;
                    case 2: next = cur - vop; break;
                    case 3: next = cur * vop; break;
                    case 4: next = (vop == 0.0) ? cur : std::trunc(cur / vop); break;
                    case 5: next = (vop == 0.0) ? cur : std::fmod(cur, vop); break;
                    default: allSame = false; break;
                }
                if (!allSame || next != cur) { allSame = false; break; }
            }
            if (!allSame) break;
            lastIndent = a[0];
            ++pc;
            ++fused;
            continue;
        }
        if (op == 6) { // OP_WAIT
            lastIndent = a[0];
            waitCount = a[1];
            ++pc;
            ++fused;
            break;
        }
        break;
    }

    // Flush modified branch slots back to JS only if execution did not finish the list.
    if (dirtyMask != 0 && pc < n) {
        uint64_t m = dirtyMask;
        while (m) {
            const uint32_t bit = (uint32_t)__builtin_ctzll(m);
            m &= m - 1;
            (void)branch->Set(ctx, bit, v8::Boolean::New(iso, localBranch[bit] != 0)).FromMaybe(false);
        }
    }

    out[0] = pc;
    out[1] = waitCount;
    out[2] = fused;
    out[3] = lastIndent;
    info.GetReturnValue().Set(fused);
}

static inline void ignoreMaybe(v8::Maybe<bool> m) { (void)m.FromMaybe(false); }

void defMethod(Isolate *iso, Local<Context> ctx, Local<Object> obj,
               const char *name, v8::FunctionCallback cb, int length) {
    Local<Function> fn;
    if (Function::New(ctx, cb, Local<Value>(), length, v8::ConstructorBehavior::kThrow).ToLocal(&fn)) {
        Local<String> k = intern(iso, name);
        fn->SetName(k);
        ignoreMaybe(obj->Set(ctx, k, fn));
    }
}

void defAccessor(Isolate *iso, Local<Context> ctx, Local<Object> obj,
                 const char *name, v8::FunctionCallback getter, v8::FunctionCallback setter) {
    Local<Function> g, s;
    if (getter && !Function::New(ctx, getter, Local<Value>(), 0, v8::ConstructorBehavior::kThrow).ToLocal(&g)) return;
    if (setter && !Function::New(ctx, setter, Local<Value>(), 1, v8::ConstructorBehavior::kThrow).ToLocal(&s)) return;
    obj->SetAccessorProperty(intern(iso, name), g, s, v8::PropertyAttribute::None);
}

} // namespace

void resetTilemapCaches() {
    g_mvTileCaches.clear();
}

void setLastHwFrameUs(uint64_t us) {
    g_lastHwFrameUs = us;
}

void install(JSContext *ctx,
             JSClassID canvasClassId,
             JSClassID contextClassId,
             JSClassID imageClassId,
             JSValueConst canvasProtoVal,
             JSValueConst contextProtoVal,
             JSValueConst performanceObjVal) {
    g_jsCtx = ctx;
    g_canvasClassId = canvasClassId;
    g_contextClassId = contextClassId;
    g_imageClassId = imageClassId;

    Isolate *iso = v8bridge::isolate();
    v8::HandleScope hs(iso);
    Local<Context> c = v8bridge::context(ctx);
    initKeys(iso);
    g_ctx2dPriv.Reset(iso, Private::New(iso, intern(iso, "hrpg_ctx2d")));

    Local<Value> cpVal = v8bridge::toLocal(canvasProtoVal);
    if (cpVal->IsObject()) {
        Local<Object> cp = cpVal.As<Object>();
        defMethod(iso, c, cp, "getContext", v8_canvas_getContext, 1);
        defAccessor(iso, c, cp, "width", v8_canvas_get_width, v8_canvas_set_width);
        defAccessor(iso, c, cp, "height", v8_canvas_get_height, v8_canvas_set_height);
    }

    Local<Value> xpVal = v8bridge::toLocal(contextProtoVal);
    if (xpVal->IsObject()) {
        Local<Object> xp = xpVal.As<Object>();
        defMethod(iso, c, xp, "fillRect", v8_ctx_fillRect, 4);
        defMethod(iso, c, xp, "clearRect", v8_ctx_clearRect, 4);
        defMethod(iso, c, xp, "setTransform", v8_ctx_setTransform, 6);
        defMethod(iso, c, xp, "drawImage", v8_ctx_drawImage, 9);
        defMethod(iso, c, xp, "save", v8_ctx_save, 0);
        defMethod(iso, c, xp, "restore", v8_ctx_restore, 0);
        defMethod(iso, c, xp, "__hrpgDrawBatch", v8_ctx_drawBatch, 3);
        defMethod(iso, c, xp, "__hrpgClearAndDrawBatch", v8_ctx_clearAndDrawBatch, 5);
        defMethod(iso, c, xp, "__hrpgDrawRadialLights", v8_ctx_drawRadialLights, 5);
        defMethod(iso, c, xp, "__hrpgTintBlit", v8_ctx_tintBlit, 13);
        defMethod(iso, c, xp, "__hrpgPixel", v8_ctx_hrpgPixel, 2);
        defAccessor(iso, c, xp, "globalAlpha", v8_ctx_get_globalAlpha, v8_ctx_set_globalAlpha);
        defAccessor(iso, c, xp, "globalCompositeOperation", v8_ctx_get_gco, v8_ctx_set_gco);
        defAccessor(iso, c, xp, "fillStyle", v8_ctx_get_fillStyle, v8_ctx_set_fillStyle);
    }

    Local<Value> perfVal = v8bridge::toLocal(performanceObjVal);
    if (perfVal->IsObject()) {
        defMethod(iso, c, perfVal.As<Object>(), "now", v8_perf_now, 0);
    }

    Local<Object> global = c->Global();
    defMethod(iso, c, global, "__hrpgLastFrameUs", v8_hrpg_lastFrameUs, 0);
    defMethod(iso, c, global, "__hrpgNewSpaceUsed", v8_hrpg_newSpaceUsed, 0);
    defMethod(iso, c, global, "__hrpgPixiRender", v8_pixi_render, 9);
    defMethod(iso, c, global, "__hrpgPixiFlush", v8_pixi_flush, 1);
    defMethod(iso, c, global, "__hrpgPixiUpdateTransform", v8_pixi_updateTransform, 7);
    defMethod(iso, c, global, "__hrpgMvPaintAllTiles", v8_mv_paintAllTiles, 7);
    defMethod(iso, c, global, "__hrpgMvDrawTileLayerDirect", v8_mv_drawTileLayerDirect, 16);
    defMethod(iso, c, global, "__hrpgJsonExStringify", v8_hrpg_jsonExStringify, 3);
    defMethod(iso, c, global, "__hrpgMzPaintTileLayer", v8_mz_paintTileLayer, 8);
    defMethod(iso, c, global, "__hrpgCheckMemo", v8_hrpg_checkMemo, 3);
    defMethod(iso, c, global, "__hrpgStepProg", v8_hrpg_stepProg, 10);
    defMethod(iso, c, global, "__hrpgCheckMemoShadow", v8_hrpg_checkMemoShadow, 4);
    defMethod(iso, c, global, "__hrpgStepProgShadow", v8_hrpg_stepProgShadow, 11);
}

} // namespace v8_fast_runtime
