// V8 build: stand-ins for the QuickJS-only speed and memory work.
//
// lazy_json kept event command lists deflated until first use because the
// QuickJS heap could not hold them; V8 holds the same data in about half the
// memory, so plain JSON.parse stays. The mv_natives replaced hot stock MV
// methods with C because QuickJS ran them slowly; V8's JIT runs the JS, and
// mv_natives.js skips itself when __mvNatives is absent.
#include "lazy_json.h"
#include "event_list_cache.h"
#include "event_command_json.h"

#if defined(VITA) || defined(__vita__)
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#endif
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>
#include "mv_natives.h"

namespace lazy_json {
// V8 build: lazy event command lists without keeping their text.
//
// Big data files (F&H Troops.json 12.5 MB, CommonEvents.json 5.7 MB) are
// 94-99 % event command lists, and parsing them took ~9 s plus ~3.7 s of GC
// at boot on the Vita. When the XHR layer reads a big .json file it scans the
// bytes here and records where each command list sits in the file. If
// JSON.parse is then handed that same response text, it parses a copy with
// the lists cut out, and each "list" becomes a getter that reads its slice
// back from the file and parses it on first use. responseText itself stays
// the full, untouched text, so other readers see the real file.
namespace {
LogFn g_log = nullptr;
bool g_enabled = true;
Stats g_stats;
constexpr size_t kMinText = 256 * 1024;
constexpr size_t kMinList = 1024;
EventListCache troops, common;
EventListCache *database(const std::string &path) {
    const size_t slash = path.find_last_of("/\\");
    const char *file = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
    if (!std::strcmp(file, "Troops.json")) return &troops;
    if (!std::strcmp(file, "CommonEvents.json")) return &common;
    return nullptr;
}

inline size_t skipWs(const char *s, size_t i, size_t n) {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    return i;
}
using command_json::skipString;
using command_json::skipValue;

// __hrpgLazyJsonRead(path, offset, length): parse one list from the file.
JSValue jsRead(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "lazy list: bad arguments");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    double off = 0, len = 0;
    JS_ToFloat64(ctx, &off, argv[1]);
    JS_ToFloat64(ctx, &len, argv[2]);
    // Plugins can read many lists in a row (YEP_KeyboardConfig scans every
    // common event at boot), so the last file stays open and each list is
    // one positioned read.
    std::string buf;
    if (!(off >= 0 && off <= 0x7fffffff && len > 0 && len <= 0x7fffffff - off)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "lazy list: invalid range");
    }
    bool ok = troops.read(path, (size_t)off, (size_t)len, buf) ||
              common.read(path, (size_t)off, (size_t)len, buf);
    if (!ok) {
#if defined(VITA) || defined(__vita__)
        static SceUID fd = -1;
        static std::string openPath;
        buf.resize((size_t)len);
        // A transient failed or short read must not poison this handle or install
        // an incomplete event. Retry once with a new descriptor, from the start.
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            if (fd < 0 || openPath != path) {
                if (fd >= 0) sceIoClose(fd);
                fd = sceIoOpen(path, SCE_O_RDONLY, 0);
                openPath = fd >= 0 ? path : "";
            }
            int rc = fd;
            size_t done = 0;
            while (fd >= 0 && done < buf.size()) {
                rc = sceIoPread(fd, &buf[done], (SceSize)(buf.size()-done), (SceOff)off+done);
                if (rc <= 0) break;
                done += (size_t)rc;
            }
            ok = done == buf.size();
            if (!ok) {
                if (fd >= 0) sceIoClose(fd);
                fd = -1;
                if (g_log) {
                    char line[320];
                    std::snprintf(line, sizeof(line), "[lazy-json] read attempt=%d rc=%08x bytes=%u/%u %s @%.0f\n",
                                  attempt+1, (unsigned)rc, (unsigned)done, (unsigned)buf.size(), path, off);
                    g_log(line);
                }
            }
        }
#else
        ok = true;
        static FILE *f = nullptr;
        static std::string openPath;
        if (ok && (!f || openPath != path)) {
            if (f) std::fclose(f);
            f = std::fopen(path, "rb");
            openPath = f ? path : "";
        }
        ok = ok && f && std::fseek(f, (long)off, SEEK_SET) == 0;
        if (ok) {
            buf.resize((size_t)len);
            ok = std::fread(&buf[0], 1, buf.size(), f) == buf.size();
        }
#endif
    }
    if (!ok) {
        JSValue e = JS_ThrowTypeError(ctx, "lazy list: read failed %s @%.0f", path, off);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    ++g_stats.materialized;
    // The internal getter opts into triples. Direct three-argument calls
    // still return command objects, as do nonstandard or small lists.
    if (argc >= 4 && JS_IsBool(argv[3]) && JS_ToBool(ctx, argv[3])) {
        std::string compact;
        try {
            if (command_json::compactCommands(buf.data(), buf.size(), compact))
                buf.swap(compact);
        } catch (const std::bad_alloc &) {
            // The original JSON is intact. No temporary copy is required.
        }
    }
    return JS_ParseJSON(ctx, buf.data(), buf.size(), "<lazy list>");
}

const char kJs[] = R"JS(
(function (g) {
  var parse = JSON.parse, readRaw = g.__hrpgLazyJsonRead, pending = [];
  function read(path, off, len) {
    var rows = readRaw(path, off, len, true);
    // Deferred lists always start with a command object. Only a compact
    // list starts with a numeric opcode. Rebuild in place, in key order.
    if (rows && typeof rows[0] === 'number') {
      var size = rows.length / 3;
      for (var i = 0, j = 0; i < size; i++, j += 3) {
        rows[i] = { code: rows[j], indent: rows[j + 1], parameters: rows[j + 2] };
      }
      rows.length = size;
    }
    return rows;
  }
  g.__hrpgLazyJsonRegister = function (full, cut, path, offs) {
    pending.push({ full: full, cut: cut, path: path, offs: offs });
    if (pending.length > 4) pending.shift();
  };
  function plain(o, v) {
    Object.defineProperty(o, 'list', { value: v, writable: true, enumerable: true, configurable: true });
  }
  function setList(v) { plain(this, v); }
  function lazy(o, path, off, len) {
    Object.defineProperty(o, 'list', { enumerable: true, configurable: true, set: setList,
      get: function () { var v = read(path, off, len); plain(this, v); return v; } });
  }
  function attach(o, e, depth) {
    var n = 0;
    if (Array.isArray(o)) {
      for (var i = 0; i < o.length; i++) {
        var a = o[i];
        if (a !== null && typeof a === 'object' && depth < 64) n += attach(a, e, depth + 1);
      }
      return n;
    }
    for (var k in o) {
      var v = o[k];
      if (k === 'list' && typeof v === 'string' && v.charCodeAt(0) === 1 && v.charCodeAt(1) === 76) {
        var x = +v.slice(3);
        lazy(o, e.path, e.offs[2 * x], e.offs[2 * x + 1]);
        n++;
      } else if (v !== null && typeof v === 'object' && depth < 64) {
        n += attach(v, e, depth + 1);
      }
    }
    return n;
  }
  JSON.parse = function (t, reviver) {
    if (typeof t === 'string' && t.length >= 262144 && reviver === undefined) {
      for (var i = 0; i < pending.length; i++) {
        var e = pending[i];
        if (e.full === t) {
          pending.splice(i, 1);
          var o = parse(e.cut), n = attach(o, e, 0);
          if (n * 2 !== e.offs.length) return parse(t);  // never a half-converted tree
          console.log('[lazy-json] ' + e.path + ' lists=' + n + ' text=' + (t.length >> 10) + 'KB kept=' + (e.cut.length >> 10) + 'KB');
          return o;
        }
      }
    }
    return parse.apply(this, arguments);
  };
})(globalThis);
)JS";
} // namespace

void install(JSContext *ctx, LogFn log) {
    g_log = log;
    troops.clear();
    common.clear();
    if (!g_enabled) {
        if (log) log("[lazy-json] off (runtime_eager_json.flag)\n");
        return;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "__hrpgLazyJsonRead",
                      JS_NewCFunction(ctx, jsRead, "__hrpgLazyJsonRead", 3));
    JS_FreeValue(ctx, global);
    JSValue r = JS_Eval(ctx, kJs, sizeof(kJs) - 1, "<lazy-json>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        if (log) log("[lazy-json] install failed\n");
    } else if (log) {
        log("[lazy-json] V8 file-backed lists on\n");
    }
    JS_FreeValue(ctx, r);
}

struct PreparedXhr {
    std::string path;
    std::string cut;
    std::vector<double> offs;
    EventListCache cache;
    bool hasCache = false;
    bool isTroops = false;
    bool isCommon = false;
    uint64_t cacheUs = 0;
};

PreparedXhr *prepareXhrText(const std::string &path, const uint8_t *data, size_t n) {
    if (!g_enabled || !data || n < kMinText) return nullptr;
    const char *s = (const char *)data;
    std::vector<double> offs;
    std::string cut;
    size_t last = 0, i = 0;
    while (i < n) {
        if (s[i] != '"') { ++i; continue; }
        const size_t keyEnd = skipString(s, i, n);
        if (!(keyEnd - i == 6 && std::memcmp(s + i, "\"list\"", 6) == 0)) { i = keyEnd; continue; }
        size_t k = skipWs(s, keyEnd, n);
        if (k >= n || s[k] != ':') { i = keyEnd; continue; }
        const size_t v = skipWs(s, k + 1, n);
        if (v >= n || s[v] != '[') { i = keyEnd; continue; }
        size_t w = skipWs(s, v + 1, n);
        if (w >= n || s[w] != '{') { i = keyEnd; continue; }
        w = skipWs(s, w + 1, n);
        if (w + 6 > n || std::memcmp(s + w, "\"code\"", 6) != 0) { i = keyEnd; continue; }
        const size_t e = skipValue(s, v, n);
        if (e - v < kMinList || s[e - 1] != ']') { i = keyEnd; continue; }
        if (cut.empty()) cut.reserve(n / 8);
        cut.append(s + last, v - last);
        char marker[32];
        std::snprintf(marker, sizeof(marker), "\"\\u0001LZ%u\"", (unsigned)(offs.size() / 2));
        cut.append(marker);
        offs.push_back((double)v);
        offs.push_back((double)(e - v));
        last = i = e;
    }
    if (offs.empty()) return nullptr;
    cut.append(s + last, n - last);

    PreparedXhr *prep = new (std::nothrow) PreparedXhr();
    if (!prep) return nullptr;
    prep->path = path;
    prep->cut = std::move(cut);
    prep->offs = std::move(offs);
    const size_t slash = path.find_last_of("/\\");
    const char *file = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
    prep->isTroops = (std::strcmp(file, "Troops.json") == 0);
    prep->isCommon = (std::strcmp(file, "CommonEvents.json") == 0);
    if (prep->isTroops || prep->isCommon) {
#if defined(VITA) || defined(__vita__)
        const uint64_t start = sceKernelGetProcessTimeWide();
#endif
        prep->hasCache = prep->cache.populate(
            path, data, n, prep->offs, prep->isTroops ? (1536u << 10) : (1024u << 10));
#if defined(VITA) || defined(__vita__)
        prep->cacheUs = sceKernelGetProcessTimeWide() - start;
#endif
    }
    return prep;
}

void freePreparedXhr(PreparedXhr *prep) {
    delete prep;
}

void commitPreparedXhr(JSContext *ctx, PreparedXhr *prep, JSValueConst fullText) {
    if (!prep) return;
    if (prep->isTroops) {
        troops = std::move(prep->cache);
    } else if (prep->isCommon) {
        common = std::move(prep->cache);
    }
    if (prep->hasCache && g_log) {
        const EventListCache &c = prep->isTroops ? troops : common;
        char line[320];
        std::snprintf(line, sizeof(line), "[lazy-json] stored %u/%u lists %uKB in %.1fms %s\n",
                      (unsigned)c.count(), (unsigned)(prep->offs.size() / 2),
                      (unsigned)(c.size() >> 10), prep->cacheUs / 1000.0, prep->path.c_str());
        g_log(line);
    }

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue reg = JS_GetPropertyStr(ctx, global, "__hrpgLazyJsonRegister");
    if (JS_IsFunction(ctx, reg)) {
        JSValue arr = JS_NewArray(ctx);
        for (size_t j = 0; j < prep->offs.size(); ++j)
            JS_SetPropertyUint32(ctx, arr, (uint32_t)j, JS_NewFloat64(ctx, prep->offs[j]));
        JSValue args[4] = {JS_DupValue(ctx, fullText),
                           prep->cut.size() >= 256 * 1024
                               ? JS_V8_NewExternalStringUtf8(ctx, prep->cut.data(), prep->cut.size())
                               : JS_NewStringLen(ctx, prep->cut.data(), prep->cut.size()),
                           JS_NewString(ctx, prep->path.c_str()), arr};
        JSValue r = JS_Call(ctx, reg, global, 4, args);
        if (JS_IsException(r)) JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, r);
        for (JSValue &a : args) JS_FreeValue(ctx, a);
        ++g_stats.parses;
        g_stats.deferred += (uint32_t)(prep->offs.size() / 2);
    }
    JS_FreeValue(ctx, reg);
    JS_FreeValue(ctx, global);
    delete prep;
}

void registerXhrText(JSContext *ctx, const std::string &path, const uint8_t *data,
                     size_t n, JSValueConst fullText) {
    if (!g_enabled || !data) return;
    auto *cache = database(path);
    if (cache) cache->clear();
    if (n < kMinText) return;
    PreparedXhr *prep = prepareXhrText(path, data, n);
    if (prep) commitPreparedXhr(ctx, prep, fullText);
}

void setEnabled(bool enabled) { g_enabled = enabled; }
Stats stats() { return g_stats; }
} // namespace lazy_json

namespace mv_natives {
void install(JSContext *, LogFn) {}
JSValue installSpriteNatives(JSContext *, JSValueConst) { return JS_UNDEFINED; }
JSValue installInterpNatives(JSContext *, JSValueConst) { return JS_UNDEFINED; }
int nativeSwitchValue(JSContext *, JSValueConst, JSValueConst) { return -1; }
int nativeVariableValue(JSContext *, JSValueConst, JSValueConst, JSValue &) { return -1; }
} // namespace mv_natives
