#pragma once

// Small QuickJS helpers shared by the mv_natives sources.
#include "quickjs.h"
#include <cmath>
#include <cstdint>

namespace mv_natives {
namespace util {

// Owned JSValue that frees itself.
struct Val {
    JSContext *ctx;
    JSValue v;
    Val(JSContext *c, JSValue value) : ctx(c), v(value) {}
    ~Val() { JS_FreeValue(ctx, v); }
    Val(const Val &) = delete;
    Val &operator=(const Val &) = delete;
    bool exc() const { return JS_IsException(v); }
    JSValue take() { JSValue r = v; v = JS_UNDEFINED; return r; }
};

inline JSValue get(JSContext *ctx, JSValueConst obj, JSAtom a) {
    return JS_GetProperty(ctx, obj, a);
}

inline JSValue global(JSContext *ctx, JSAtom a) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue v = JS_GetProperty(ctx, g, a);
    JS_FreeValue(ctx, g);
    return v;
}

// obj[key] with JS property-key conversion (fast path for small ints).
inline JSValue getByKey(JSContext *ctx, JSValueConst obj, JSValueConst key) {
    if (JS_VALUE_GET_TAG(key) == JS_TAG_INT && JS_VALUE_GET_INT(key) >= 0)
        return JS_GetPropertyUint32(ctx, obj, (uint32_t)JS_VALUE_GET_INT(key));
    JSAtom a = JS_ValueToAtom(ctx, key);
    if (a == JS_ATOM_NULL) return JS_EXCEPTION;
    JSValue v = JS_GetProperty(ctx, obj, a);
    JS_FreeAtom(ctx, a);
    return v;
}

inline bool sameObject(JSValueConst a, JSValueConst b) {
    return JS_VALUE_GET_TAG(a) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(b) == JS_TAG_OBJECT &&
           JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b);
}

// 1 = obj[a] is the stock function, 0 = something else, -1 = exception.
inline int isStock(JSContext *ctx, JSValueConst obj, JSAtom a, JSValueConst stock) {
    Val f(ctx, get(ctx, obj, a));
    if (f.exc()) return -1;
    return sameObject(f.v, stock) ? 1 : 0;
}

// obj.method(args...) through normal JS lookup.
inline JSValue callMethod(JSContext *ctx, JSValueConst obj, JSAtom a, int argc, JSValueConst *argv) {
    Val f(ctx, get(ctx, obj, a));
    if (f.exc()) return JS_EXCEPTION;
    return JS_Call(ctx, f.v, obj, argc, argv);
}

// truthiness of obj[a]; -1 on exception
inline int boolProp(JSContext *ctx, JSValueConst obj, JSAtom a) {
    Val v(ctx, get(ctx, obj, a));
    if (v.exc()) return -1;
    return JS_ToBool(ctx, v.v);
}

inline bool asDouble(JSValueConst v, double &out) {
    const int tag = JS_VALUE_GET_TAG(v);
    if (tag == JS_TAG_INT) { out = JS_VALUE_GET_INT(v); return true; }
    if (JS_TAG_IS_FLOAT64(tag)) { out = JS_VALUE_GET_FLOAT64(v); return true; }
    return false;
}

inline bool asInteger(JSValueConst v, long long &out) {
    double d;
    if (!asDouble(v, d) || d != (double)(long long)d) return false;
    out = (long long)d;
    return true;
}


// A JS number from a double, kept as an int when it is one (not -0).
inline JSValue newNumber(JSContext *ctx, double d) {
    if (d >= -2147483648.0 && d <= 2147483647.0 && d == (double)(int32_t)d &&
        !(d == 0 && std::signbit(d)))
        return JS_NewInt32(ctx, (int32_t)d);
    return JS_NewFloat64(ctx, d);
}

// Math.round: rounds half up; keeps -0 for -0.5 <= x < 0 and x = -0.
inline double jsRound(double x) {
    if (!std::isfinite(x)) return x;
    double r = std::floor(x);
    if (x - r >= 0.5) r += 1;
    if (r == 0 && (x < 0 || std::signbit(x))) return -0.0;
    return r;
}

} // namespace util
} // namespace mv_natives
