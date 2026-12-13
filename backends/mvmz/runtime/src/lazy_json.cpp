#include "lazy_json.h"

#include <zlib.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace lazy_json {
namespace {

bool g_enabled = true;
LogFn g_log = nullptr;
Stats g_stats;

constexpr size_t kMinText = 256 * 1024;  // only large data files
constexpr size_t kMinList = 1024;        // tiny lists are cheaper parsed
// Placeholder written into the rewritten text: "\u0001LZ<index>".
constexpr char kMarker[] = "\x01LZ";

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...) {
    if (!g_log) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log(buf);
}

inline size_t skipWs(const char *s, size_t i, size_t n) {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
        ++i;
    return i;
}

// s[i] == '"'. Returns the index just past the closing quote (n if unclosed).
inline size_t skipString(const char *s, size_t i, size_t n) {
    for (++i; i < n; ++i) {
        if (s[i] == '\\') { ++i; continue; }
        if (s[i] == '"') return i + 1;
    }
    return n;
}

// s[i] == '['. Returns the index just past the matching ']' (n if unbalanced).
size_t skipValue(const char *s, size_t i, size_t n) {
    int depth = 0;
    while (i < n) {
        const char c = s[i];
        if (c == '"') { i = skipString(s, i, n); continue; }
        if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            if (--depth == 0) return i + 1;
        }
        ++i;
    }
    return n;
}

struct Packed {
    std::vector<uint8_t> data;
    uint32_t rawLen = 0;
};

bool deflateSlice(const char *p, size_t len, Packed &out) {
    uLongf bound = compressBound((uLong)len);
    out.data.resize(bound);
    if (compress2(out.data.data(), &bound, (const Bytef *)p, (uLong)len, 1) != Z_OK)
        return false;
    out.data.resize(bound);
    out.data.shrink_to_fit();
    out.rawLen = (uint32_t)len;
    return true;
}

// Cuts every large command list out of text. Returns false when nothing was
// deferred (the caller then uses the original JSON.parse unchanged).
bool rewrite(const char *s, size_t n, std::string &out, std::vector<Packed> &lists) {
    size_t last = 0;
    size_t i = 0;
    while (i < n) {
        if (s[i] != '"') { ++i; continue; }
        const size_t keyEnd = skipString(s, i, n);
        const bool isList = keyEnd - i == 6 && std::memcmp(s + i, "\"list\"", 6) == 0;
        if (!isList) { i = keyEnd; continue; }
        size_t k = skipWs(s, keyEnd, n);
        if (k >= n || s[k] != ':') { i = keyEnd; continue; }
        const size_t v = skipWs(s, k + 1, n);
        if (v >= n || s[v] != '[') { i = keyEnd; continue; }
        // Only RPG Maker command lists: [{"code": ...
        size_t w = skipWs(s, v + 1, n);
        if (w >= n || s[w] != '{') { i = keyEnd; continue; }
        w = skipWs(s, w + 1, n);
        if (w + 6 > n || std::memcmp(s + w, "\"code\"", 6) != 0) { i = keyEnd; continue; }
        const size_t e = skipValue(s, v, n);
        if (e - v < kMinList || s[e - 1] != ']') { i = keyEnd; continue; }

        Packed packed;
        if (!deflateSlice(s + v, e - v, packed)) { i = keyEnd; continue; }
        if (out.empty()) out.reserve(n / 8);
        out.append(s + last, v - last);
        char marker[32];
        std::snprintf(marker, sizeof(marker), "\"\\u0001LZ%u\"", (unsigned)lists.size());
        out.append(marker);
        lists.push_back(std::move(packed));
        last = e;
        i = e;
    }
    if (lists.empty()) return false;
    out.append(s + last, n - last);
    return true;
}

// Getter: inflate + parse the slice, then become a plain data property.
JSValue lazyGet(JSContext *ctx, JSValueConst thisVal, int, JSValueConst *,
                int, JSValue *data) {
    size_t packedLen = 0;
    uint8_t *packed = JS_GetArrayBuffer(ctx, &packedLen, data[0]);
    if (!packed) return JS_EXCEPTION;
    // data[1] holds the raw length (QuickJS keeps 'magic' in 16 bits only).
    uint32_t rawLen32 = 0;
    if (JS_ToUint32(ctx, &rawLen32, data[1]) < 0) return JS_EXCEPTION;
    const uLongf rawLen = (uLongf)rawLen32;
    char *raw = (char *)std::malloc(rawLen + 1);
    if (!raw) return JS_ThrowOutOfMemory(ctx);
    uLongf outLen = rawLen;
    if (uncompress((Bytef *)raw, &outLen, packed, (uLong)packedLen) != Z_OK ||
        outLen != rawLen) {
        std::free(raw);
        return JS_ThrowInternalError(ctx, "lazy list: inflate failed");
    }
    raw[rawLen] = '\0';
    JSValue value = JS_ParseJSON(ctx, raw, rawLen, "<lazy list>");
    std::free(raw);
    if (JS_IsException(value)) return value;
    if (JS_IsObject(thisVal)) {
        JSAtom atom = JS_NewAtom(ctx, "list");
        JS_DefinePropertyValue(ctx, thisVal, atom, JS_DupValue(ctx, value), JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
    }
    ++g_stats.materialized;
    return value;
}

// Setter: a write before any read simply replaces the lazy list.
JSValue lazySet(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv) {
    if (JS_IsObject(thisVal)) {
        JSAtom atom = JS_NewAtom(ctx, "list");
        JS_DefinePropertyValue(ctx, thisVal, atom,
                               JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED),
                               JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
    }
    return JS_UNDEFINED;
}

bool isMarker(JSContext *ctx, JSValueConst v, uint32_t &index) {
    if (!JS_IsString(v)) return false;
    size_t len = 0;
    const char *str = JS_ToCStringLen(ctx, &len, v);
    if (!str) return false;
    bool ok = len > 3 && std::memcmp(str, kMarker, 3) == 0;
    if (ok) {
        char *end = nullptr;
        unsigned long idx = std::strtoul(str + 3, &end, 10);
        ok = end && *end == '\0';
        index = (uint32_t)idx;
    }
    JS_FreeCString(ctx, str);
    return ok;
}

struct Walk {
    JSContext *ctx;
    JSAtom listAtom;
    JSValueConst setter;
    std::vector<Packed> *lists;
    uint32_t replaced = 0;
    bool failed = false;
};

void walk(Walk &w, JSValueConst obj, int depth) {
    if (depth > 64 || w.failed) return;
    JSContext *ctx = w.ctx;
    JSPropertyEnum *tab = nullptr;
    uint32_t len = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, obj,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        w.failed = true;
        return;
    }
    for (uint32_t i = 0; i < len; ++i) {
        const JSAtom atom = tab[i].atom;
        JSValue v = JS_GetProperty(ctx, obj, atom);
        uint32_t index = 0;
        if (atom == w.listAtom && isMarker(ctx, v, index) && index < w.lists->size()) {
            Packed &p = (*w.lists)[index];
            JSValue buf = JS_NewArrayBufferCopy(ctx, p.data.data(), p.data.size());
            JSValue fdata[2] = {buf, JS_NewUint32(ctx, p.rawLen)};
            JSValue getter = JS_IsException(buf) ? JS_EXCEPTION
                : JS_NewCFunctionData(ctx, lazyGet, 0, 0, 2, fdata);
            JS_FreeValue(ctx, buf);
            if (JS_IsException(getter) ||
                JS_DefineProperty(ctx, obj, atom, JS_UNDEFINED, getter, w.setter,
                                  JS_PROP_HAS_GET | JS_PROP_HAS_SET |
                                  JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE |
                                  JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE) < 0) {
                w.failed = true;
            } else {
                ++w.replaced;
            }
            JS_FreeValue(ctx, getter);
            std::vector<uint8_t>().swap(p.data);
        } else if (JS_IsObject(v)) {
            walk(w, v, depth + 1);
        }
        JS_FreeValue(ctx, v);
        if (w.failed) break;
    }
    JS_FreePropertyEnum(ctx, tab, len);
}

// func_data: [0] original JSON.parse, [1] shared setter
JSValue lazyParse(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv,
                  int, JSValue *data) {
    JSValueConst orig = data[0];
    if (!g_enabled || argc < 1 || !JS_IsString(argv[0]) ||
        (argc > 1 && JS_IsFunction(ctx, argv[1])))
        return JS_Call(ctx, orig, thisVal, argc, argv);

    size_t len = 0;
    const char *text = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!text) return JS_EXCEPTION;
    if (len < kMinText) {
        JS_FreeCString(ctx, text);
        return JS_Call(ctx, orig, thisVal, argc, argv);
    }

    std::string rewritten;
    std::vector<Packed> lists;
    const bool deferred = rewrite(text, len, rewritten, lists);
    JS_FreeCString(ctx, text);
    if (!deferred) {
        logf("[lazy-json] text=%uKB: no lists to defer\n", (unsigned)(len >> 10));
        return JS_Call(ctx, orig, thisVal, argc, argv);
    }

    JSValue result = JS_ParseJSON(ctx, rewritten.c_str(), rewritten.size(), "<input>");
    std::string().swap(rewritten);
    if (JS_IsException(result)) {
        // Let the original parser report the error for the original text.
        JS_FreeValue(ctx, JS_GetException(ctx));
        return JS_Call(ctx, orig, thisVal, argc, argv);
    }

    uint64_t raw = 0, packed = 0;
    for (const Packed &p : lists) { raw += p.rawLen; packed += p.data.size(); }

    Walk w{ctx, JS_NewAtom(ctx, "list"), data[1], &lists};
    if (JS_IsObject(result)) walk(w, result, 0);
    JS_FreeAtom(ctx, w.listAtom);
    if (w.failed || w.replaced != lists.size()) {
        // Never hand the game a half-converted tree.
        JS_FreeValue(ctx, result);
        logf("[lazy-json] fallback replaced=%u lists=%u\n",
             (unsigned)w.replaced, (unsigned)lists.size());
        return JS_Call(ctx, orig, thisVal, argc, argv);
    }

    ++g_stats.parses;
    g_stats.deferred += w.replaced;
    g_stats.rawBytes += raw;
    g_stats.packedBytes += packed;
    logf("[lazy-json] text=%uKB lists=%u raw=%uKB packed=%uKB\n",
         (unsigned)(len / 1024), (unsigned)w.replaced,
         (unsigned)(raw / 1024), (unsigned)(packed / 1024));
    return result;
}

} // namespace

void install(JSContext *ctx, LogFn log) {
    g_log = log;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue json = JS_GetPropertyStr(ctx, global, "JSON");
    JSValue orig = JS_GetPropertyStr(ctx, json, "parse");
    if (JS_IsFunction(ctx, orig)) {
        JSValue setter = JS_NewCFunction(ctx, lazySet, "set list", 1);
        JSValue fdata[2] = {orig, setter};
        JSValue parse = JS_NewCFunctionData(ctx, lazyParse, 2, 0, 2, fdata);
        JS_DefinePropertyValueStr(ctx, json, "parse", parse,
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_FreeValue(ctx, setter);
        logf("[lazy-json] JSON.parse wrapped (enabled=%d)\n", g_enabled ? 1 : 0);
    } else {
        logf("[lazy-json] JSON.parse not found; not installed\n");
    }
    JS_FreeValue(ctx, orig);
    JS_FreeValue(ctx, json);
    JS_FreeValue(ctx, global);
}

void setEnabled(bool enabled) { g_enabled = enabled; }
void registerXhrText(JSContext *, const std::string &, const uint8_t *, size_t, JSValueConst) {}
PreparedXhr *prepareXhrText(const std::string &, const uint8_t *, size_t) { return nullptr; }
void commitPreparedXhr(JSContext *, PreparedXhr *, JSValueConst) {}
void freePreparedXhr(PreparedXhr *) {}
Stats stats() { return g_stats; }

} // namespace lazy_json
