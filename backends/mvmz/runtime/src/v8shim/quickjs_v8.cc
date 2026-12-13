// QuickJS API on V8: see quickjs.h in this directory for the value model.
//
// One isolate and one context per process, both entered for the life of the
// runtime: the MV runtime runs all JS on one thread. Every entry point opens a
// HandleScope; owned results outlive it as v8::Global slots.
#include "quickjs.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <time.h>
#include <deque>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__vita__) || defined(VITA)
#include "../vita_mem.h"
#include <pthread.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <time.h>
#endif

#include "libplatform/libplatform.h"
#include "v8.h"

using v8::Local;
using v8::Value;

static uint64_t shimNowUs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
static uint64_t g_gcStartUs = 0, g_gcMinorUs = 0, g_gcMajorUs = 0;
static uint32_t g_gcMinorCount = 0, g_gcMajorCount = 0;
static int g_gcStartType = 0;
static uint64_t g_finalUs = 0;
static uint32_t g_finalCount = 0;

struct JSRuntime {
    v8::Isolate *iso = nullptr;
    v8::ArrayBuffer::Allocator *allocator = nullptr;
    JSContext *ctx = nullptr;
    JSHostPromiseRejectionTracker *tracker = nullptr;
    void *trackerOpaque = nullptr;
};

struct JSContext {
    JSRuntime *rt = nullptr;
    v8::Global<v8::Context> context;
    v8::Global<v8::ObjectTemplate> classTemplate;
    v8::Global<v8::Function> promiseHelper;
    void *opaque = nullptr;
    JSValue pending = JS_UNINITIALIZED;
    bool hasPending = false;
};

namespace {

static_assert(sizeof(v8::Global<Value>) == sizeof(void *), "Global is one pointer");
static_assert(sizeof(Local<Value>) == sizeof(void *), "Local is one pointer");

std::unique_ptr<v8::Platform> g_platform;
v8::Isolate *g_iso = nullptr;
JSRuntime *g_rt = nullptr;
JSContext *g_ctx = nullptr;
std::string g_flags;
void (*g_log)(const char *msg) = nullptr;
uint8_t g_emptyBuffer[8];

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 2) n = (int)sizeof buf - 2;
    // The Vita logger writes the text as is; one line per message.
    if (n == 0 || buf[n - 1] != '\n') { buf[n] = '\n'; buf[n + 1] = 0; }
    if (g_log) g_log(buf);
    else fputs(buf, stderr);
}

// ---- native-call profile (diagnostic) ------------------------------------
// On when ux0:/data/v8runtime_native_prof.flag exists (host: env
// V8SHIM_NATIVE_PROF): times every JS->C call per function and counts C->V8
// traffic, logged every 10 s.
bool g_nativeProf = false;
uint64_t g_profSince = 0;
enum { kCntGet, kCntSet, kCntCall, kCntStr, kCntNew, kCntConv, kCntN };
uint64_t g_cnt[kCntN];
const char *const kCntName[kCntN] = {"get", "set", "call", "tostring", "new", "toNumber"};
#define PROF_COUNT(k) do { if (g_nativeProf) ++g_cnt[k]; } while (0)

uint64_t nowUs()
{
#if defined(__vita__) || defined(VITA)
    return sceKernelGetProcessTimeWide();
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
#endif
}

// ---- value slots ---------------------------------------------------------------

std::vector<JSV8Slot *> g_freeSlots;
std::vector<JSV8Slot *> g_releaseQueue;
size_t g_liveSlots = 0;
bool g_warnedStale = false;

// Between frames: slots still at zero go back to the free list; slots that
// JS_DupValue revived in the meantime stay.
void flushReleases()
{
    for (JSV8Slot *s : g_releaseQueue) {
        s->kind &= ~JSV8_SLOT_QUEUED;
        if (s->rc > 0) continue;
        reinterpret_cast<v8::Global<Value> *>(&s->global)->Reset();
        s->rc = 0;
        s->kind = 0;
        --g_liveSlots;
        g_freeSlots.push_back(s);
    }
    g_releaseQueue.clear();
}

inline v8::Global<Value> *G(JSV8Slot *s) { return reinterpret_cast<v8::Global<Value> *>(&s->global); }

// A Local naming the same handle as the slot or borrowed value, without a new
// handle. Only for checks that cannot run JS or free slots.
inline Local<Value> alias(JSValueConst v)
{
    Local<Value> l;
    if (v.tag == JS_TAG_V8_REF) {
        memcpy(&l, &((JSV8Slot *)v.u.ptr)->global, sizeof l);
    } else if (v.tag == JS_TAG_V8_LOCAL) {
        memcpy(&l, &v.u.ptr, sizeof l);
    }
    return l;
}

uint32_t kindOf(Local<Value> l)
{
    if (l->IsString()) return JSV8_KIND_STRING;
    if (!l->IsObject()) return 0;
    uint32_t k = JSV8_KIND_OBJECT;
    if (l->IsFunction()) k |= JSV8_KIND_FUNCTION;
    else if (l->IsArray()) k |= JSV8_KIND_ARRAY;
    return k;
}

JSValue newRef(Local<Value> l)
{
    if (g_freeSlots.empty()) {
        const size_t n = 4096;
        JSV8Slot *chunk = new JSV8Slot[n];
        for (size_t i = 0; i < n; ++i) {
            chunk[i].global = nullptr;
            chunk[i].rc = 0;
            chunk[i].kind = 0;
            g_freeSlots.push_back(&chunk[n - 1 - i]);
        }
    }
    JSV8Slot *s = g_freeSlots.back();
    g_freeSlots.pop_back();
    G(s)->Reset(g_iso, l);
    s->rc = 1;
    s->kind = kindOf(l);
    ++g_liveSlots;
    JSValue v;
    v.u.ptr = s;
    v.tag = JS_TAG_V8_REF;
    return v;
}

// Owned: numbers and other immediates inline, everything else a slot.
JSValue fromOwned(Local<Value> l)
{
    if (l.IsEmpty() || l->IsUndefined()) return JS_UNDEFINED;
    if (l->IsInt32()) return JS_MKVAL(JS_TAG_INT, l.As<v8::Int32>()->Value());
    if (l->IsNumber()) return JS_NewFloat64(nullptr, l.As<v8::Number>()->Value());
    if (l->IsNull()) return JS_NULL;
    if (l->IsTrue()) return JS_TRUE;
    if (l->IsFalse()) return JS_FALSE;
    return newRef(l);
}

// Borrowed: valid until the current V8 callback returns.
JSValue fromBorrowed(Local<Value> l)
{
    if (l.IsEmpty() || l->IsUndefined()) return JS_UNDEFINED;
    if (l->IsInt32()) return JS_MKVAL(JS_TAG_INT, l.As<v8::Int32>()->Value());
    if (l->IsNumber()) return JS_NewFloat64(nullptr, l.As<v8::Number>()->Value());
    if (l->IsNull()) return JS_NULL;
    if (l->IsTrue()) return JS_TRUE;
    if (l->IsFalse()) return JS_FALSE;
    JSValue v;
    memcpy(&v.u.ptr, &l, sizeof l);
    v.tag = JS_TAG_V8_LOCAL;
    return v;
}

// A fresh handle in the current HandleScope.
Local<Value> toLocal(JSValueConst v)
{
    switch (v.tag) {
    case JS_TAG_INT: return v8::Integer::New(g_iso, v.u.int32);
    case JS_TAG_FLOAT64: return v8::Number::New(g_iso, v.u.float64);
    case JS_TAG_BOOL: return v8::Boolean::New(g_iso, v.u.int32 != 0);
    case JS_TAG_NULL: return v8::Null(g_iso);
    case JS_TAG_V8_REF: {
        Local<Value> l = Local<Value>::New(g_iso, *G((JSV8Slot *)v.u.ptr));
        if (l.IsEmpty()) {
            // A value used after its release (kept past a frame without
            // JS_DupValue). Undefined instead of a crash, logged once.
            if (!g_warnedStale) {
                g_warnedStale = true;
                logf("[v8] value used after release (missing JS_DupValue)");
            }
            return v8::Undefined(g_iso);
        }
        return l;
    }
    case JS_TAG_V8_LOCAL: return alias(v);
    default: return v8::Undefined(g_iso);
    }
}

inline Local<v8::Context> ctxLocal(JSContext *ctx) { return Local<v8::Context>::New(g_iso, ctx->context); }

#define ENTER(ctx)                         \
    v8::Isolate *iso = g_iso;              \
    v8::HandleScope hs_(iso);              \
    Local<v8::Context> c = ctxLocal(ctx);  \
    (void)c

// ---- keys ---------------------------------------------------------------------

// Most property names are string literals: remember the key per address
// (checked by content, since some callers pass reused buffers).
struct KeyEntry {
    const char *ptr = nullptr;
    std::string text;
    v8::Global<v8::String> key;
};
KeyEntry g_keys[1024];

Local<v8::String> key(const char *s)
{
    KeyEntry &e = g_keys[((uintptr_t)s >> 2) & 1023];
    if (e.ptr == s && e.text == s) return Local<v8::String>::New(g_iso, e.key);
    Local<v8::String> k =
        v8::String::NewFromUtf8(g_iso, s, v8::NewStringType::kInternalized).ToLocalChecked();
    e.ptr = s;
    e.text = s;
    e.key.Reset(g_iso, k);
    return k;
}

std::deque<v8::Global<v8::String>> g_atoms;   // index = atom
std::unordered_map<std::string, JSAtom> g_atomIds;

Local<v8::String> atomKey(JSAtom a)
{
    if (a == 0 || a >= g_atoms.size()) return v8::String::Empty(g_iso);
    return Local<v8::String>::New(g_iso, g_atoms[a]);
}

v8::PropertyAttribute attrs(int flags, bool accessor)
{
    int a = v8::None;
    if (!accessor && !(flags & JS_PROP_WRITABLE)) a |= v8::ReadOnly;
    if (!(flags & JS_PROP_ENUMERABLE)) a |= v8::DontEnum;
    if (!(flags & JS_PROP_CONFIGURABLE)) a |= v8::DontDelete;
    return (v8::PropertyAttribute)a;
}

// ---- exceptions ------------------------------------------------------------------

void setPending(JSContext *ctx, JSValue v)
{
    if (ctx->hasPending) JS_FreeValue(ctx, ctx->pending);
    ctx->pending = v;
    ctx->hasPending = true;
}

JSValue caught(JSContext *ctx, v8::TryCatch &tc)
{
    if (tc.HasCaught() && !tc.Exception().IsEmpty()) {
        setPending(ctx, fromOwned(tc.Exception()));
    } else {
        setPending(ctx, fromOwned(v8::Exception::Error(
            v8::String::NewFromUtf8Literal(g_iso, "execution terminated"))));
    }
    return JS_EXCEPTION;
}

enum ErrKind { kError, kTypeError, kRangeError };

JSValue throwMsg(JSContext *ctx, ErrKind kind, const char *msg)
{
    v8::HandleScope hs(g_iso);
    Local<v8::String> m;
    if (!v8::String::NewFromUtf8(g_iso, msg).ToLocal(&m)) m = v8::String::Empty(g_iso);
    Local<Value> e = kind == kTypeError    ? v8::Exception::TypeError(m)
                     : kind == kRangeError ? v8::Exception::RangeError(m)
                                           : v8::Exception::Error(m);
    setPending(ctx, fromOwned(e));
    return JS_EXCEPTION;
}

JSValue throwV(JSContext *ctx, ErrKind kind, const char *fmt, va_list ap)
{
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    return throwMsg(ctx, kind, buf);
}

// Back into V8 when a C function returns JS_EXCEPTION.
void rethrow(JSContext *ctx)
{
    if (!ctx->hasPending) {
        g_iso->ThrowException(v8::Exception::Error(v8::String::NewFromUtf8Literal(
            g_iso, "native function failed without an exception")));
        return;
    }
    Local<Value> e = toLocal(ctx->pending);
    JS_FreeValue(ctx, ctx->pending);
    ctx->pending = JS_UNINITIALIZED;
    ctx->hasPending = false;
    g_iso->ThrowException(e);
}

// ---- C functions ---------------------------------------------------------------------

struct FnRec {
    JSCFunctionType fn;
    uint8_t cproto;
    int16_t magic;
    uint16_t length;
    v8::Global<v8::External> ext;
    std::string name;
    uint64_t us = 0;
    uint64_t calls = 0;
};

struct FnKey {
    void *fn;
    uint32_t bits;
    bool operator==(const FnKey &o) const { return fn == o.fn && bits == o.bits; }
};
struct FnKeyHash {
    size_t operator()(const FnKey &k) const { return std::hash<void *>()(k.fn) ^ (k.bits * 2654435761u); }
};
std::unordered_map<FnKey, FnRec *, FnKeyHash> g_fns;

FnRec *fnRec(JSCFunctionType fn, int cproto, int magic, int length)
{
    FnKey k{(void *)fn.generic, ((uint32_t)cproto << 24) ^ ((uint32_t)(uint16_t)magic << 8) ^ (uint32_t)length};
    auto it = g_fns.find(k);
    if (it != g_fns.end()) return it->second;
    FnRec *r = new FnRec;
    r->fn = fn;
    r->cproto = (uint8_t)cproto;
    r->magic = (int16_t)magic;
    r->length = (uint16_t)(length < 0 ? 0 : length);
    v8::HandleScope hs(g_iso);
    r->ext.Reset(g_iso, v8::External::New(g_iso, r));
    g_fns.emplace(k, r);
    return r;
}

void setReturn(const v8::FunctionCallbackInfo<Value> &info, JSContext *ctx, JSValue res)
{
    v8::ReturnValue<Value> rv = info.GetReturnValue();
    switch (res.tag) {
    case JS_TAG_INT: rv.Set(res.u.int32); break;
    case JS_TAG_FLOAT64: rv.Set(res.u.float64); break;
    case JS_TAG_BOOL: rv.Set(res.u.int32 != 0); break;
    case JS_TAG_NULL: rv.SetNull(); break;
    case JS_TAG_EXCEPTION: rethrow(ctx); break;
    case JS_TAG_V8_REF:
        rv.Set(toLocal(res));
        JS_FreeValue(ctx, res);
        break;
    case JS_TAG_V8_LOCAL: rv.Set(alias(res)); break;
    default: rv.SetUndefined(); break;
    }
}

void trampoline(const v8::FunctionCallbackInfo<Value> &info)
{
    FnRec *r = static_cast<FnRec *>(info.Data().As<v8::External>()->Value());
    JSContext *ctx = g_ctx;
    v8::HandleScope hs(g_iso);
    const int argc = info.Length();
    const int n = argc > r->length ? argc : r->length;
    JSValue stackArgs[12];
    std::unique_ptr<JSValue[]> heapArgs;
    JSValue *argv = stackArgs;
    if (n > 12) {
        heapArgs.reset(new JSValue[n]);
        argv = heapArgs.get();
    }
    for (int i = 0; i < argc; ++i) argv[i] = fromBorrowed(info[i]);
    for (int i = argc; i < n; ++i) argv[i] = JS_UNDEFINED;

    const uint64_t t0 = g_nativeProf ? nowUs() : 0;
    JSValue res;
    switch (r->cproto) {
    case JS_CFUNC_generic:
        res = r->fn.generic(ctx, fromBorrowed(info.This()), argc, argv);
        break;
    case JS_CFUNC_generic_magic:
        res = r->fn.generic_magic(ctx, fromBorrowed(info.This()), argc, argv, r->magic);
        break;
    case JS_CFUNC_constructor:
    case JS_CFUNC_constructor_magic:
        if (!info.IsConstructCall()) {
            g_iso->ThrowException(v8::Exception::TypeError(
                v8::String::NewFromUtf8Literal(g_iso, "constructor requires 'new'")));
            return;
        }
        res = r->cproto == JS_CFUNC_constructor
                  ? r->fn.constructor(ctx, fromBorrowed(info.NewTarget()), argc, argv)
                  : r->fn.constructor_magic(ctx, fromBorrowed(info.NewTarget()), argc, argv, r->magic);
        break;
    case JS_CFUNC_constructor_or_func: {
        JSValue t = info.IsConstructCall() ? fromBorrowed(info.NewTarget()) : fromBorrowed(info.This());
        res = r->fn.constructor_or_func(ctx, t, argc, argv);
        break;
    }
    case JS_CFUNC_getter:
        res = r->fn.getter(ctx, fromBorrowed(info.This()));
        break;
    case JS_CFUNC_setter:
        res = r->fn.setter(ctx, fromBorrowed(info.This()), argv[0]);
        break;
    case JS_CFUNC_getter_magic:
        res = r->fn.getter_magic(ctx, fromBorrowed(info.This()), r->magic);
        break;
    case JS_CFUNC_setter_magic:
        res = r->fn.setter_magic(ctx, fromBorrowed(info.This()), argv[0], r->magic);
        break;
    case JS_CFUNC_f_f: {
        double a = 0;
        if (JS_ToFloat64(ctx, &a, argv[0]) < 0) { rethrow(ctx); return; }
        res = JS_NewFloat64(ctx, r->fn.f_f(a));
        break;
    }
    case JS_CFUNC_f_f_f: {
        double a = 0, b = 0;
        if (JS_ToFloat64(ctx, &a, argv[0]) < 0 || JS_ToFloat64(ctx, &b, argv[1]) < 0) { rethrow(ctx); return; }
        res = JS_NewFloat64(ctx, r->fn.f_f_f(a, b));
        break;
    }
    default:
        res = JS_ThrowInternalError(ctx, "unsupported C function kind %d", r->cproto);
        break;
    }
    if (g_nativeProf) {
        r->us += nowUs() - t0;
        ++r->calls;
    }
    setReturn(info, ctx, res);
}

Local<v8::Function> newFunction(JSContext *ctx, Local<v8::Context> c, JSCFunctionType fn,
                                const char *name, int length, int cproto, int magic)
{
    FnRec *r = fnRec(fn, cproto, magic, length);
    if (r->name.empty() && name) {
        r->name = cproto == JS_CFUNC_getter || cproto == JS_CFUNC_getter_magic   ? std::string("get ") + name
                  : cproto == JS_CFUNC_setter || cproto == JS_CFUNC_setter_magic ? std::string("set ") + name
                                                                                 : std::string(name);
    }
    const bool ctor = cproto == JS_CFUNC_constructor || cproto == JS_CFUNC_constructor_magic ||
                      cproto == JS_CFUNC_constructor_or_func ||
                      cproto == JS_CFUNC_constructor_or_func_magic;
    Local<v8::Function> f;
    if (!v8::Function::New(c, trampoline, Local<v8::External>::New(g_iso, r->ext), r->length,
                           ctor ? v8::ConstructorBehavior::kAllow : v8::ConstructorBehavior::kThrow)
             .ToLocal(&f))
        return f;
    if (name && *name) f->SetName(key(name));
    (void)ctx;
    return f;
}

// ---- classes ------------------------------------------------------------------------------

struct ClassRec {
    bool registered = false;
    std::string name;
    JSClassFinalizer *finalizer = nullptr;
    JSValue proto = JS_NULL;
};
std::vector<ClassRec> g_classes;
JSClassID g_lastClassId = 63;

ClassRec &classRec(JSClassID id)
{
    if (id >= g_classes.size()) g_classes.resize(id + 16);
    return g_classes[id];
}

const uint32_t kObjMagic = 0x4a535638;   // "JSV8"
struct ObjRec {
    uint32_t magic = kObjMagic;
    JSClassID id = 0;
    void *opaque = nullptr;
    v8::Global<v8::Object> weak;
};

void finalizeSecondPass(const v8::WeakCallbackInfo<ObjRec> &d)
{
    ObjRec *rec = d.GetParameter();
    if (rec->id < g_classes.size() && g_classes[rec->id].finalizer) {
        JSValue v;
        v.u.ptr = rec;
        v.tag = JS_TAG_V8_FINAL;
        const uint64_t t0 = shimNowUs();
        g_classes[rec->id].finalizer(g_rt, v);
        const uint64_t us = shimNowUs() - t0;
        g_finalUs += us;
        ++g_finalCount;
        if (us >= 10000)
            logf("[v8-final] %s finalizer took %.1f ms", g_classes[rec->id].name.c_str(), us / 1000.0);
    }
    rec->magic = 0;
    delete rec;
}

void finalizeFirstPass(const v8::WeakCallbackInfo<ObjRec> &d)
{
    ObjRec *rec = d.GetParameter();
    rec->weak.Reset();
    if (rec->id < g_classes.size() && g_classes[rec->id].finalizer) {
        d.SetSecondPassCallback(finalizeSecondPass);
    } else {
        rec->magic = 0;
        delete rec;
    }
}

ObjRec *objRec(JSValueConst v)
{
    if (v.tag == JS_TAG_V8_FINAL) return (ObjRec *)v.u.ptr;
    if (v.tag != JS_TAG_V8_REF && v.tag != JS_TAG_V8_LOCAL) return nullptr;
    Local<Value> l = alias(v);
    if (!l->IsObject()) return nullptr;
    Local<v8::Object> o = l.As<v8::Object>();
    if (o->InternalFieldCount() < 1) return nullptr;
    ObjRec *rec = (ObjRec *)o->GetAlignedPointerFromInternalField(0);
    return rec && rec->magic == kObjMagic ? rec : nullptr;
}

JSValue newClassObject(JSContext *ctx, Local<v8::Context> c, JSClassID id, Local<Value> proto, bool setProto)
{
    Local<v8::ObjectTemplate> t = Local<v8::ObjectTemplate>::New(g_iso, ctx->classTemplate);
    Local<v8::Object> o;
    v8::TryCatch tc(g_iso);
    if (!t->NewInstance(c).ToLocal(&o)) return caught(ctx, tc);
    ObjRec *rec = new ObjRec;
    rec->id = id;
    o->SetAlignedPointerInInternalField(0, rec);
    rec->weak.Reset(g_iso, o);
    rec->weak.SetWeak(rec, finalizeFirstPass, v8::WeakCallbackType::kParameter);
    if (setProto && (proto->IsObject() || proto->IsNull())) {
        if (o->SetPrototype(c, proto).IsNothing()) return caught(ctx, tc);
    }
    return fromOwned(o);
}

// ---- misc helpers ---------------------------------------------------------------------------

bool objectOf(JSContext *ctx, Local<v8::Context> c, JSValueConst v, Local<v8::Object> *out, const char *what)
{
    Local<Value> l = toLocal(v);
    if (l->IsObject()) {
        *out = l.As<v8::Object>();
        return true;
    }
    if (l->IsNullOrUndefined()) {
        char buf[256];
        snprintf(buf, sizeof buf, "cannot read property '%s' of %s", what ? what : "?",
                 l->IsNull() ? "null" : "undefined");
        throwMsg(ctx, kTypeError, buf);
        return false;
    }
    v8::TryCatch tc(g_iso);
    if (!l->ToObject(c).ToLocal(out)) {
        caught(ctx, tc);
        return false;
    }
    return true;
}

struct LocalArgs {
    Local<Value> stack[12];
    std::unique_ptr<Local<Value>[]> heap;
    Local<Value> *p = stack;
    LocalArgs(int argc, JSValueConst *argv)
    {
        if (argc > 12) {
            heap.reset(new Local<Value>[argc]);
            p = heap.get();
        }
        for (int i = 0; i < argc; ++i) p[i] = toLocal(argv[i]);
    }
};

int32_t doubleToInt32(double d)
{
    if (!isfinite(d)) return 0;
    if (d >= -2147483648.0 && d <= 2147483647.0) return (int32_t)d;
    d = fmod(trunc(d), 4294967296.0);
    if (d < 0) d += 4294967296.0;
    return (int32_t)(uint32_t)d;
}

void onMessage(Local<v8::Message> msg, Local<Value> error)
{
    v8::String::Utf8Value e(g_iso, error);
    v8::String::Utf8Value file(g_iso, msg->GetScriptResourceName());
    logf("[v8] uncaught: %s (%s:%d)", *e ? *e : "?", *file ? *file : "?",
         msg->GetLineNumber(g_iso->GetCurrentContext()).FromMaybe(0));
}

void onPromiseReject(v8::PromiseRejectMessage m)
{
    if (!g_rt || !g_rt->tracker || !g_ctx) return;
    int handled;
    switch (m.GetEvent()) {
    case v8::kPromiseRejectWithNoHandler: handled = 0; break;
    case v8::kPromiseHandlerAddedAfterReject: handled = 1; break;
    default: return;
    }
    v8::HandleScope hs(g_iso);
    Local<Value> reason = m.GetValue();
    if (reason.IsEmpty()) reason = v8::Undefined(g_iso);
    g_rt->tracker(g_ctx, fromBorrowed(m.GetPromise()), fromBorrowed(reason), handled, g_rt->trackerOpaque);
}

#if defined(__vita__) || defined(VITA)
// vita_main.cpp: logs, reports to the HardRPG launcher, returns to it.
extern "C" [[noreturn]] void hrpg_fatal(const char *what);
#define V8SHIM_FATAL(msg) hrpg_fatal(msg)
#else
#define V8SHIM_FATAL(msg) abort()
#endif

void onFatal(const char *location, const char *message)
{
    logf("[v8] FATAL %s: %s", location ? location : "?", message ? message : "?");
    char what[200];
    snprintf(what, sizeof what, "JavaScript engine error at %s: %s",
             location ? location : "?", message ? message : "?");
    V8SHIM_FATAL(what);
}

void onOOM(const char *location, const v8::OOMDetails &details)
{
    logf("[v8] OUT OF MEMORY at %s (%s heap)%s%s", location ? location : "?",
         details.is_heap_oom ? "JS" : "C++", details.detail ? ": " : "",
         details.detail ? details.detail : "");
    char what[200];
    snprintf(what, sizeof what, "JavaScript engine out of memory (%s heap) at %s",
             details.is_heap_oom ? "JS" : "C++", location ? location : "?");
    V8SHIM_FATAL(what);
}

const char *typedArrayCtor(JSTypedArrayEnum t)
{
    switch (t) {
    case JS_TYPED_ARRAY_UINT8C: return "Uint8ClampedArray";
    case JS_TYPED_ARRAY_INT8: return "Int8Array";
    case JS_TYPED_ARRAY_UINT8: return "Uint8Array";
    case JS_TYPED_ARRAY_INT16: return "Int16Array";
    case JS_TYPED_ARRAY_UINT16: return "Uint16Array";
    case JS_TYPED_ARRAY_INT32: return "Int32Array";
    case JS_TYPED_ARRAY_UINT32: return "Uint32Array";
    case JS_TYPED_ARRAY_BIG_INT64: return "BigInt64Array";
    case JS_TYPED_ARRAY_BIG_UINT64: return "BigUint64Array";
    case JS_TYPED_ARRAY_FLOAT16: return "Float16Array";
    case JS_TYPED_ARRAY_FLOAT32: return "Float32Array";
    case JS_TYPED_ARRAY_FLOAT64: return "Float64Array";
    }
    return "Uint8Array";
}

// Route large JS ArrayBuffers (>= 256 KB) through global operator new(nothrow)
// so Vita routes them to the zero-fragmentation kernel MMU allocator (vita_mem)
// with automatic cache reclaim instead of exhausting the 200 MB newlib heap.
class HrpgArrayBufferAllocator final : public v8::ArrayBuffer::Allocator {
public:
    void *Allocate(size_t length) override {
        void *p = ::operator new(length ? length : 1, std::nothrow);
        if (p && length) memset(p, 0, length);
        return p;
    }
    void *AllocateUninitialized(size_t length) override {
        return ::operator new(length ? length : 1, std::nothrow);
    }
    void Free(void *data, size_t) override {
        ::operator delete(data);
    }
};

void freeMallocBacking(void *data, size_t, void *) { ::operator delete(data); }

struct ArrayBufferOwner {
    JSFreeArrayBufferDataFunc *fn;
    void *opaque;
};
void freeOwnedBacking(void *data, size_t, void *deleterData)
{
    ArrayBufferOwner *o = (ArrayBufferOwner *)deleterData;
    if (o->fn) o->fn(g_rt, o->opaque, data);
    delete o;
}

void dumpNativeProfile()
{
    const uint64_t now = nowUs();
    if (!g_profSince) {
        g_profSince = now;
        return;
    }
    const double sec = (now - g_profSince) / 1e6;
    if (sec < 10.0) return;
    std::vector<FnRec *> v;
    uint64_t totalUs = 0, totalCalls = 0;
    for (auto &kv : g_fns) {
        if (!kv.second->calls) continue;
        v.push_back(kv.second);
        totalUs += kv.second->us;
        totalCalls += kv.second->calls;
    }
    std::sort(v.begin(), v.end(), [](FnRec *a, FnRec *b) { return a->us > b->us; });
    logf("[native] %.1f s: JS->C %.0f calls/s, %.1f ms/s inside C; C->V8 per s: get %.0f set %.0f call %.0f "
         "tostring %.0f new %.0f toNumber %.0f",
         sec, totalCalls / sec, totalUs / 1000.0 / sec, g_cnt[kCntGet] / sec, g_cnt[kCntSet] / sec,
         g_cnt[kCntCall] / sec, g_cnt[kCntStr] / sec, g_cnt[kCntNew] / sec, g_cnt[kCntConv] / sec);
    for (size_t i = 0; i < v.size() && i < 25; ++i)
        logf("[native]   %-28s %8.0f calls/s %7.2f ms/s %6.2f us/call", v[i]->name.c_str(), v[i]->calls / sec,
             v[i]->us / 1000.0 / sec, (double)v[i]->us / v[i]->calls);
    for (FnRec *r : v) r->us = r->calls = 0;
    memset(g_cnt, 0, sizeof g_cnt);
    g_profSince = now;
}

}  // namespace

// ==== exported: value helpers =======================================================================

void jsv8_slot_release(JSV8Slot *s)
{
    if (s->kind & JSV8_SLOT_QUEUED) return;
    s->kind |= JSV8_SLOT_QUEUED;
    g_releaseQueue.push_back(s);
}

JSValue jsv8_dup_local(JSValueConst v) { return newRef(alias(v)); }

JS_BOOL jsv8_local_is(JSValueConst v, uint32_t kind)
{
    Local<Value> l = alias(v);
    switch (kind) {
    case JSV8_KIND_OBJECT: return l->IsObject();
    case JSV8_KIND_FUNCTION: return l->IsFunction();
    case JSV8_KIND_STRING: return l->IsString();
    case JSV8_KIND_ARRAY: return l->IsArray();
    }
    return 0;
}

JS_BOOL JS_IsFunction(JSContext *, JSValueConst val) { return jsv8_is(val, JSV8_KIND_FUNCTION); }
int JS_IsArray(JSContext *, JSValueConst val) { return jsv8_is(val, JSV8_KIND_ARRAY); }

// ==== runtime / context ================================================================================

void JS_V8_SetFlags(const char *flags)
{
    if (!flags) return;
    g_flags += ' ';
    g_flags += flags;
}

void JS_V8_SetLogger(void (*log)(const char *msg)) { g_log = log; }

void JS_V8_AdjustExternalMemory(JSContext *, int64_t delta)
{
    if (g_iso) g_iso->AdjustAmountOfExternalAllocatedMemory(delta);
}

JSRuntime *JS_NewRuntime(void)
{
    if (g_rt) return nullptr;   // one isolate per process
    if (!g_platform) {
#if defined(__vita__) || defined(VITA)
        // Pin the main V8 game thread exclusively to Core 0; all background
        // engine threads (audio, image decode, XHR, logging, input) are pinned
        // to Cores 1 and 2 so Core 0 is never preempted mid-frame.
        // Vita's sceKernelOpenVMDomain is exclusive to a single thread, so V8
        // stays --single-threaded with Maglev (--max-opt=2) and 2 MB young gen.
        int mainAffRc = sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_0);
        logf("[v8-main] pinned tid=0x%x core=0 aff_rc=%d",
             (unsigned)sceKernelGetThreadId(), mainAffRc);
        std::string flags = "--single-threaded --expose-gc --no-memory-reducer "
                            "--no-flush-bytecode --no-flush-baseline-code "
                            "--max-opt=2 --max-semi-space-size=2 "
                            "--always-sparkplug "
                            "--invocation-count-for-feedback-allocation=4 "
                            "--invocation-count-for-maglev=60 --invocation-count-for-maglev-osr=30 "
                            "--no-baseline-batch-compilation "
                            // V8's own CHECK failures call abort() (reported
                            // to the launcher) instead of trapping the CPU.
                            "--no-hard-abort" + g_flags;
        g_platform = v8::platform::NewDefaultPlatform(1);
#else
        std::string flags = "--expose-gc" + g_flags;
        g_platform = v8::platform::NewDefaultPlatform();
#endif
        v8::V8::SetFlagsFromString(flags.c_str());
        v8::V8::InitializePlatform(g_platform.get());
        v8::V8::Initialize();
        logf("[v8] V8 %s, flags:%s", v8::V8::GetVersion(), flags.c_str());
    }
    JSRuntime *rt = new JSRuntime;
    rt->allocator = new HrpgArrayBufferAllocator();
    v8::Isolate::CreateParams params;
    params.array_buffer_allocator = rt->allocator;
#if defined(__vita__) || defined(VITA)
    // Inside the V8 data region (v8_vita_data_bytes, 136 MB in vita_main.cpp).
    params.constraints.set_code_range_size_in_bytes(12u << 20);
    params.constraints.set_max_old_generation_size_in_bytes(112u << 20);
#endif
    rt->iso = v8::Isolate::New(params);
    // GC time, for the runtime's per-frame split (JS_HrpgGcStats).
    rt->iso->AddGCPrologueCallback([](v8::Isolate *, v8::GCType type, v8::GCCallbackFlags) {
        g_gcStartUs = shimNowUs();
        g_gcStartType = (int)type;
    });
    rt->iso->AddGCEpilogueCallback([](v8::Isolate *iso, v8::GCType type, v8::GCCallbackFlags flags) {
        if (!g_gcStartUs) return;
        const uint64_t us = shimNowUs() - g_gcStartUs;
        g_gcStartUs = 0;
        if (type == v8::kGCTypeScavenge) { g_gcMinorUs += us; ++g_gcMinorCount; }
        else { g_gcMajorUs += us; ++g_gcMajorCount; }
        // Long pauses only: what kind of GC it was and why (flags: 0x2 forced,
        // 0x8 synchronous weak callbacks, 0x10 all available garbage,
        // 0x20 all external memory, 0x40 idle). Types: 1 scavenge,
        // 2 minor mark-sweep, 4 mark-compact, 8 incremental marking, 16 weak callbacks.
        if (us >= 100000) {
            v8::HeapStatistics h;
            iso->GetHeapStatistics(&h);
            logf("[v8-gc] pause_ms=%.1f type=%d/%d flags=0x%x used=%.1fMB total=%.1fMB external=%.1fMB",
                 us / 1000.0, g_gcStartType, (int)type, (unsigned)flags,
                 h.used_heap_size() / 1048576.0, h.total_heap_size() / 1048576.0,
                 h.external_memory() / 1048576.0);
        }
    });
    g_iso = rt->iso;
    g_rt = rt;
    g_iso->Enter();
    g_iso->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    g_iso->SetFatalErrorHandler(onFatal);
    g_iso->SetOOMErrorHandler(onOOM);
    g_iso->AddMessageListener(onMessage);
    g_atoms.emplace_back();   // atom 0 = JS_ATOM_NULL
#if defined(__vita__) || defined(VITA)
    if (vita_mem::ux0DataMayExist("ux0:/data/v8runtime_native_prof.flag")) {
        if (FILE *pf = fopen("ux0:/data/v8runtime_native_prof.flag", "rb")) {
            fclose(pf);
            g_nativeProf = true;
        }
    }
#else
    g_nativeProf = getenv("V8SHIM_NATIVE_PROF") != nullptr;
#endif
    if (g_nativeProf) logf("[native] native-call profile on");
    return rt;
}

void JS_FreeRuntime(JSRuntime *rt)
{
    if (!rt) return;
    for (KeyEntry &e : g_keys) {
        e.key.Reset();
        e.ptr = nullptr;
    }
    g_atoms.clear();
    g_atomIds.clear();
    for (auto &kv : g_fns) kv.second->ext.Reset();
    for (ClassRec &cr : g_classes) {
        JS_FreeValue(nullptr, cr.proto);
        cr.proto = JS_NULL;
    }
    rt->iso->Exit();
    rt->iso->Dispose();
    delete rt->allocator;
    g_iso = nullptr;
    g_rt = nullptr;
    delete rt;
}

void JS_SetMemoryLimit(JSRuntime *, size_t) {}     // V8: set by the isolate constraints
void JS_SetMaxStackSize(JSRuntime *, size_t) {}    // V8: --stack-size

void JS_HrpgGcStats(uint64_t *minorUs, uint32_t *minorCount,
                    uint64_t *majorUs, uint32_t *majorCount) {
    *minorUs = g_gcMinorUs; *minorCount = g_gcMinorCount;
    *majorUs = g_gcMajorUs; *majorCount = g_gcMajorCount;
}

void JS_HrpgFinalizerStats(uint64_t *us, uint32_t *count)
{
    *us = g_finalUs;
    *count = g_finalCount;
}

int JS_V8_StackSummary(char *buf, int len)
{
    // Up to 5 innermost JS frames as "fn@file:line < ..." (empty outside JS).
    if (!g_iso || len <= 0) return 0;
    buf[0] = 0;
    v8::HandleScope hs(g_iso);
    Local<v8::StackTrace> st = v8::StackTrace::CurrentStackTrace(g_iso, 5);
    int n = 0;
    for (int i = 0; i < st->GetFrameCount() && n < len - 1; i++) {
        Local<v8::StackFrame> f = st->GetFrame(g_iso, i);
        v8::String::Utf8Value fn(g_iso, f->GetFunctionName());
        v8::String::Utf8Value file(g_iso, f->GetScriptName());
        const char *base = *file ? strrchr(*file, '/') : nullptr;
        n += snprintf(buf + n, len - n, "%s%s@%s:%d", i ? " < " : "",
                      *fn && **fn ? *fn : "?", base ? base + 1 : (*file ? *file : "?"),
                      f->GetLineNumber());
        if (n >= len) { n = len - 1; break; }
    }
    return n;
}

#if defined(__vita__) || defined(VITA)
static const char kCodeCacheDir[] = "ux0:/data/hardrpg/v8cache";
// ux0:/data/v8runtime_no_code_cache.flag turns the code cache off.
// Evaluated lazily after preloadUx0DataIndex() so process init avoids a FAT32 scan.
static bool codeCacheOff() {
    static int off = -1;
    if (off < 0) {
        if (!vita_mem::ux0DataMayExist("ux0:/data/v8runtime_no_code_cache.flag")) {
            off = 0;
        } else {
            FILE *f = fopen("ux0:/data/v8runtime_no_code_cache.flag", "rb");
            if (f) fclose(f);
            off = f != nullptr ? 1 : 0;
        }
    }
    return off == 1;
}

struct V8PackKey {
    uint64_t hash;
    uint32_t len;
    bool operator==(const V8PackKey &o) const { return hash == o.hash && len == o.len; }
};
struct V8PackKeyHash {
    size_t operator()(const V8PackKey &k) const {
        return (size_t)(k.hash ^ ((uint64_t)k.len * 0x9e3779b97f4a7c15ULL));
    }
};
struct V8PackSpan {
    uint32_t offset;
    uint32_t size;
};

static bool g_packActive = false;
static bool g_packDirty = false;
static std::string g_packPath;
static std::vector<uint8_t> g_packBuf;
static std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash> g_packIndex;
static std::unordered_map<V8PackKey, std::vector<uint8_t>, V8PackKeyHash> g_packNew;
static uint32_t g_packHits = 0;
static uint32_t g_packMisses = 0;
static uint32_t g_packRejected = 0;

// Async pack preload state (overlaps SD read with vglInit/shader setup on Core 2).
static pthread_t g_packPreloadThread{};
static bool g_packPreloadRunning = false;
static std::string g_packPreloadPath;
static std::vector<uint8_t> g_packPreloadBuf;
static std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash> g_packPreloadIndex;
static bool g_packPreloadFound = false;
static uint64_t g_packPreloadReadUs = 0;

// Deferred contiguous pack flush state (written on Core 2 after Scene_Boot).
static std::string g_packFlushPath;
static std::vector<uint8_t> g_packFlushBuf;
static pthread_t g_packFlushThread{};
static bool g_packFlushRunning = false;

static void writeAllSce(SceUID fd, const uint8_t *p, size_t n, bool &ok) {
    size_t sent = 0;
    while (sent < n) {
        const size_t chunk = std::min<size_t>(n - sent, 4u * 1024u * 1024u);
        const int w = sceIoWrite(fd, p + sent, (SceSize)chunk);
        if (w <= 0) { ok = false; return; }
        sent += (size_t)w;
    }
}

static bool loadPackFromDisk(const char *path, std::vector<uint8_t> &outBuf,
                             std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash> &outIdx) {
    outBuf.clear();
    outIdx.clear();
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    const SceOff sz = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (sz >= 16 && sz <= 32 * 1024 * 1024) {
        sceIoLseek(fd, 0, SCE_SEEK_SET);
        outBuf.resize((size_t)sz);
        size_t got = 0;
        while (got < (size_t)sz) {
            const size_t chunk = std::min<size_t>((size_t)sz - got, 4u * 1024u * 1024u);
            const int r = sceIoRead(fd, outBuf.data() + got, (SceSize)chunk);
            if (r <= 0) break;
            got += (size_t)r;
        }
        if (got == (size_t)sz && memcmp(outBuf.data(), "V8PK", 4) == 0) {
            uint32_t ver = 0, count = 0;
            memcpy(&ver, outBuf.data() + 4, 4);
            memcpy(&count, outBuf.data() + 8, 4);
            if (ver == 1 && count <= 4096) {
                size_t pos = 16;
                outIdx.reserve(count);
                for (uint32_t i = 0; i < count && pos + 16 <= outBuf.size(); ++i) {
                    uint64_t sh = 0;
                    uint32_t sl = 0, bl = 0;
                    memcpy(&sh, outBuf.data() + pos, 8);
                    memcpy(&sl, outBuf.data() + pos + 8, 4);
                    memcpy(&bl, outBuf.data() + pos + 12, 4);
                    pos += 16;
                    if (pos + bl > outBuf.size()) break;
                    outIdx[{sh, sl}] = {(uint32_t)pos, bl};
                    pos += bl;
                }
            } else {
                outBuf.clear();
            }
        } else {
            outBuf.clear();
        }
    }
    sceIoClose(fd);
    return true;
}

static void *packPreloadWorker(void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 176);
    const uint64_t t0 = shimNowUs();
    g_packPreloadFound = loadPackFromDisk(g_packPreloadPath.c_str(),
                                          g_packPreloadBuf, g_packPreloadIndex);
    g_packPreloadReadUs = shimNowUs() - t0;
    return nullptr;
}

void JS_V8_PreloadCodeCachePackAsync(const char *packKey) {
    if (g_packPreloadRunning || codeCacheOff() || !packKey || !packKey[0]) return;
    char path[180];
    snprintf(path, sizeof path, "%s/pack-%s.bin", kCodeCacheDir, packKey);
    g_packPreloadPath = path;
    g_packPreloadFound = false;
    g_packPreloadReadUs = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&g_packPreloadThread, &attr, packPreloadWorker, nullptr) == 0) {
        g_packPreloadRunning = true;
    } else {
        g_packPreloadPath.clear();
    }
    pthread_attr_destroy(&attr);
}

static void *packFlushWorker(void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 182);
    const uint64_t t0 = shimNowUs();
    bool ok = false;
    const size_t totalBytes = g_packFlushBuf.size();
    if (!g_packFlushPath.empty() && totalBytes > 0) {
        mkdir("ux0:/data/hardrpg", 0777);
        mkdir(kCodeCacheDir, 0777);
        std::string tmp = g_packFlushPath + ".tmp";
        SceUID fd = sceIoOpen(tmp.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (fd >= 0) {
            ok = true;
            writeAllSce(fd, g_packFlushBuf.data(), totalBytes, ok);
            sceIoClose(fd);
            if (ok) {
                remove(g_packFlushPath.c_str());
                if (rename(tmp.c_str(), g_packFlushPath.c_str()) != 0) {
                    remove(tmp.c_str());
                    ok = false;
                }
            } else {
                remove(tmp.c_str());
            }
        }
    }
    const uint64_t t1 = shimNowUs();
    logf("[v8-pack] bg-flush wrote=%uKB ms=%.1f ok=%d",
         (unsigned)(totalBytes >> 10), (t1 - t0) / 1000.0, ok ? 1 : 0);
    std::vector<uint8_t>().swap(g_packFlushBuf);
    g_packFlushPath.clear();
    return nullptr;
}

void JS_V8_TriggerPendingCodeCacheFlush(void) {
    if (g_packFlushRunning || g_packFlushBuf.empty() || g_packFlushPath.empty()) return;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&g_packFlushThread, &attr, packFlushWorker, nullptr) == 0) {
        g_packFlushRunning = true;
    } else {
        // Fallback: write inline if thread creation fails.
        packFlushWorker(nullptr);
    }
    pthread_attr_destroy(&attr);
}

void JS_V8_WaitPendingCodeCacheFlush(void) {
    if (!g_packFlushRunning && !g_packFlushBuf.empty()) {
        JS_V8_TriggerPendingCodeCacheFlush();
    }
    if (g_packFlushRunning) {
        pthread_join(g_packFlushThread, nullptr);
        g_packFlushRunning = false;
    }
}

void JS_V8_BeginCodeCachePack(const char *packKey) {
    JS_V8_WaitPendingCodeCacheFlush();
    g_packActive = false;
    g_packDirty = false;
    g_packHits = g_packMisses = g_packRejected = 0;
    g_packBuf.clear();
    g_packIndex.clear();
    g_packNew.clear();
    if (codeCacheOff() || !packKey || !packKey[0]) {
        if (g_packPreloadRunning) {
            pthread_join(g_packPreloadThread, nullptr);
            g_packPreloadRunning = false;
            std::vector<uint8_t>().swap(g_packPreloadBuf);
            std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash>().swap(g_packPreloadIndex);
            g_packPreloadPath.clear();
        }
        return;
    }

    char path[180];
    snprintf(path, sizeof path, "%s/pack-%s.bin", kCodeCacheDir, packKey);
    g_packPath = path;
    g_packActive = true;

    const uint64_t tWait0 = shimNowUs();
    if (g_packPreloadRunning) {
        pthread_join(g_packPreloadThread, nullptr);
        g_packPreloadRunning = false;
        if (g_packPreloadPath == g_packPath) {
            const uint64_t waitUs = shimNowUs() - tWait0;
            g_packBuf.swap(g_packPreloadBuf);
            g_packIndex.swap(g_packPreloadIndex);
            g_packPreloadPath.clear();
            if (!g_packPreloadFound) {
                logf("[v8-pack] miss (new pack, preloaded wait_ms=%.1f) %s",
                     waitUs / 1000.0, path);
            } else {
                logf("[v8-pack] loaded %s entries=%u size=%uKB read_ms=%.1f wait_ms=%.1f",
                     path, (unsigned)g_packIndex.size(), (unsigned)(g_packBuf.size() >> 10),
                     g_packPreloadReadUs / 1000.0, waitUs / 1000.0);
            }
            return;
        }
        std::vector<uint8_t>().swap(g_packPreloadBuf);
        std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash>().swap(g_packPreloadIndex);
        g_packPreloadPath.clear();
    }

    const uint64_t t0 = shimNowUs();
    if (!loadPackFromDisk(path, g_packBuf, g_packIndex)) {
        logf("[v8-pack] miss (new pack) %s", path);
        return;
    }
    const uint64_t t1 = shimNowUs();
    logf("[v8-pack] loaded %s entries=%u size=%uKB read_ms=%.1f",
         path, (unsigned)g_packIndex.size(), (unsigned)(g_packBuf.size() >> 10),
         (t1 - t0) / 1000.0);
}

void JS_V8_EndCodeCachePack(void) {
    if (!g_packActive) return;
    const uint64_t t0 = shimNowUs();
    size_t queuedBytes = 0;
    if (g_packDirty && !g_packPath.empty()) {
        // Count merged entries & exact serialized byte size so we assemble one
        // contiguous buffer in RAM (~5 ms) and defer the SD write to Core 2
        // after Scene_Boot completes (zero cold-boot stall + 1-3 big writes).
        uint32_t totalCount = 0;
        size_t totalBytes = 16;
        for (const auto &kv : g_packIndex) {
            if (g_packNew.find(kv.first) != g_packNew.end()) continue;
            if (kv.second.offset + kv.second.size <= g_packBuf.size()) {
                ++totalCount;
                totalBytes += 16u + kv.second.size;
            }
        }
        for (const auto &kv : g_packNew) {
            ++totalCount;
            totalBytes += 16u + kv.second.size();
        }
        if (totalBytes <= 24u * 1024u * 1024u) {
            try {
                std::vector<uint8_t> out;
                out.resize(totalBytes);
                uint8_t *dst = out.data();
                memcpy(dst, "V8PK", 4);
                const uint32_t ver = 1, res = 0;
                memcpy(dst + 4, &ver, 4);
                memcpy(dst + 8, &totalCount, 4);
                memcpy(dst + 12, &res, 4);
                size_t pos = 16;
                auto appendEntry = [&](const V8PackKey &k, const uint8_t *blob, uint32_t blen) {
                    memcpy(dst + pos, &k.hash, 8);
                    memcpy(dst + pos + 8, &k.len, 4);
                    memcpy(dst + pos + 12, &blen, 4);
                    pos += 16;
                    if (blen > 0) {
                        memcpy(dst + pos, blob, blen);
                        pos += blen;
                    }
                };
                for (const auto &kv : g_packIndex) {
                    if (g_packNew.find(kv.first) != g_packNew.end()) continue;
                    if (kv.second.offset + kv.second.size <= g_packBuf.size())
                        appendEntry(kv.first, g_packBuf.data() + kv.second.offset, kv.second.size);
                }
                for (const auto &kv : g_packNew) {
                    appendEntry(kv.first, kv.second.data(), (uint32_t)kv.second.size());
                }
                g_packFlushPath = g_packPath;
                g_packFlushBuf.swap(out);
                queuedBytes = pos;
            } catch (...) {
                g_packFlushPath.clear();
                std::vector<uint8_t>().swap(g_packFlushBuf);
            }
        }
    }
    const uint64_t t1 = shimNowUs();
    logf("[v8-pack] end hits=%u misses=%u rejected=%u queued=%uKB flush_ms=%.1f",
         g_packHits, g_packMisses, g_packRejected,
         (unsigned)(queuedBytes >> 10), (t1 - t0) / 1000.0);
    std::vector<uint8_t>().swap(g_packBuf);
    std::unordered_map<V8PackKey, V8PackSpan, V8PackKeyHash>().swap(g_packIndex);
    std::unordered_map<V8PackKey, std::vector<uint8_t>, V8PackKeyHash>().swap(g_packNew);
    g_packPath.clear();
    g_packActive = false;
    g_packDirty = false;
}
#else
void JS_V8_PreloadCodeCachePackAsync(const char *) {}
void JS_V8_BeginCodeCachePack(const char *) {}
void JS_V8_EndCodeCachePack(void) {}
void JS_V8_TriggerPendingCodeCacheFlush(void) {}
void JS_V8_WaitPendingCodeCacheFlush(void) {}
#endif
static uint64_t g_pumpBudgetUs = 4000;   // V8 task time per frame (JS_V8_SetPumpBudgetUs)
static uint32_t g_pumpSaturated = 0;     // frames whose V8 tasks used the whole budget

uint32_t JS_V8_PumpSaturatedCount()
{
    return g_pumpSaturated;
}

void JS_V8_SetPumpBudgetUs(uint64_t us)
{
    g_pumpBudgetUs = us;
}

void JS_V8_FlushReleases(void) { flushReleases(); }

void JS_V8_StartIncrementalGc(JSContext *)
{
    // Starts incremental marking if none is running; V8 then marks in small
    // steps (allocation and the pumped task queue) instead of one long pause.
    if (g_iso) g_iso->MemoryPressureNotification(v8::MemoryPressureLevel::kModerate);
}

void JS_RunGC(JSRuntime *rt)
{
    // A forced full GC runs the finalizers before it returns, as QuickJS does.
    rt->iso->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection);
}

void JS_ComputeMemoryUsage(JSRuntime *rt, JSMemoryUsage *s)
{
    memset(s, 0, sizeof *s);
    v8::HeapStatistics h;
    rt->iso->GetHeapStatistics(&h);
    s->malloc_size = (int64_t)(h.total_heap_size() + h.malloced_memory() + h.external_memory());
    s->malloc_limit = (int64_t)h.heap_size_limit();
    s->memory_used_size = (int64_t)(h.used_heap_size() + h.malloced_memory());
    s->obj_count = (int64_t)g_liveSlots;
}

JSContext *JS_NewContext(JSRuntime *rt)
{
    if (g_ctx) return nullptr;   // one context per isolate
    v8::HandleScope hs(rt->iso);
    JSContext *ctx = new JSContext;
    ctx->rt = rt;
    Local<v8::Context> c = v8::Context::New(rt->iso);
    ctx->context.Reset(rt->iso, c);
    c->Enter();
    Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(rt->iso);
    t->SetInternalFieldCount(1);
    ctx->classTemplate.Reset(rt->iso, t);
    rt->ctx = ctx;
    g_ctx = ctx;
    return ctx;
}

void JS_FreeContext(JSContext *ctx)
{
    if (!ctx) return;
    {
        v8::HandleScope hs(g_iso);
        ctxLocal(ctx)->Exit();
    }
    if (ctx->hasPending) JS_FreeValue(ctx, ctx->pending);
    ctx->promiseHelper.Reset();
    ctx->classTemplate.Reset();
    ctx->context.Reset();
    if (g_ctx == ctx) g_ctx = nullptr;
    if (ctx->rt->ctx == ctx) ctx->rt->ctx = nullptr;
    delete ctx;
}

JSRuntime *JS_GetRuntime(JSContext *ctx) { return ctx->rt; }
void JS_SetContextOpaque(JSContext *ctx, void *opaque) { ctx->opaque = opaque; }
void *JS_GetContextOpaque(JSContext *ctx) { return ctx->opaque; }

void JS_SetHostPromiseRejectionTracker(JSRuntime *rt, JSHostPromiseRejectionTracker *cb, void *opaque)
{
    rt->tracker = cb;
    rt->trackerOpaque = opaque;
    rt->iso->SetPromiseRejectCallback(cb ? onPromiseReject : nullptr);
}

int JS_ExecutePendingJob(JSRuntime *rt, JSContext **pctx)
{
    if (pctx) *pctx = rt->ctx;
    flushReleases();
    // V8's own tasks (incremental GC marking, memory reducer) get a few ms per
    // frame. Incremental marking posts its next step as soon as one finishes,
    // so draining the queue ran a whole marking pass (~2.8 s on the Vita) in
    // one frame; the rest now waits for the next frames.
    // The runtime raises the budget during long loading frames
    // (JS_V8_SetPumpBudgetUs) so a marking pass can finish while a scene loads.
    if (g_pumpBudgetUs > 0) {
        const uint64_t pumpStart = shimNowUs();
        while (v8::platform::PumpMessageLoop(g_platform.get(), rt->iso)) {
            if (shimNowUs() - pumpStart >= g_pumpBudgetUs) { ++g_pumpSaturated; break; }
        }
    }
    rt->iso->PerformMicrotaskCheckpoint();
    if (g_nativeProf) dumpNativeProfile();
    return 0;   // the checkpoint drains everything queued
}

// ==== classes ================================================================================================

JSClassID JS_NewClassID(JSClassID *pclass_id)
{
    if (*pclass_id == 0) *pclass_id = ++g_lastClassId;
    return *pclass_id;
}

JSClassID JS_GetClassID(JSValue v)
{
    ObjRec *rec = objRec(v);
    return rec ? rec->id : JS_INVALID_CLASS_ID;
}

int JS_NewClass(JSRuntime *, JSClassID class_id, const JSClassDef *def)
{
    ClassRec &cr = classRec(class_id);
    if (cr.registered) return -1;
    cr.registered = true;
    cr.name = def && def->class_name ? def->class_name : "";
    cr.finalizer = def ? def->finalizer : nullptr;
    return 0;
}

int JS_IsRegisteredClass(JSRuntime *, JSClassID class_id)
{
    return class_id < g_classes.size() && g_classes[class_id].registered;
}

void JS_SetClassProto(JSContext *ctx, JSClassID class_id, JSValue obj)
{
    ClassRec &cr = classRec(class_id);
    JS_FreeValue(ctx, cr.proto);
    cr.proto = obj;
}

JSValue JS_GetClassProto(JSContext *ctx, JSClassID class_id)
{
    if (class_id >= g_classes.size()) return JS_NULL;
    return JS_DupValue(ctx, g_classes[class_id].proto);
}

JSValue JS_NewObjectClass(JSContext *ctx, int class_id)
{
    ENTER(ctx);
    JSValue proto = (size_t)class_id < g_classes.size() ? g_classes[class_id].proto : JS_NULL;
    const bool hasProto = JS_IsObject(proto);
    return newClassObject(ctx, c, (JSClassID)class_id, hasProto ? toLocal(proto) : Local<Value>(), hasProto);
}

JSValue JS_NewObjectProtoClass(JSContext *ctx, JSValueConst proto, JSClassID class_id)
{
    ENTER(ctx);
    return newClassObject(ctx, c, class_id, toLocal(proto), true);
}

void JS_SetOpaque(JSValue obj, void *opaque)
{
    ObjRec *rec = objRec(obj);
    if (rec) rec->opaque = opaque;
}

void *JS_GetOpaque(JSValueConst obj, JSClassID class_id)
{
    ObjRec *rec = objRec(obj);
    return rec && rec->id == class_id ? rec->opaque : nullptr;
}

// ==== objects, properties =====================================================================================

JSValue JS_NewObject(JSContext *ctx)
{
    PROF_COUNT(kCntNew);
    ENTER(ctx);
    return fromOwned(v8::Object::New(iso));
}

JSValue JS_NewArray(JSContext *ctx)
{
    ENTER(ctx);
    return fromOwned(v8::Array::New(iso));
}

JSValue JS_NewError(JSContext *ctx)
{
    ENTER(ctx);
    return fromOwned(v8::Exception::Error(v8::String::Empty(iso)));
}

JSValue JS_GetGlobalObject(JSContext *ctx)
{
    ENTER(ctx);
    return fromOwned(c->Global());
}

JSAtom JS_NewAtom(JSContext *, const char *str)
{
    auto it = g_atomIds.find(str);
    if (it != g_atomIds.end()) return it->second;
    v8::HandleScope hs(g_iso);
    Local<v8::String> s =
        v8::String::NewFromUtf8(g_iso, str, v8::NewStringType::kInternalized).ToLocalChecked();
    JSAtom a = (JSAtom)g_atoms.size();
    g_atoms.emplace_back(g_iso, s);
    g_atomIds.emplace(str, a);
    return a;
}

void JS_FreeAtom(JSContext *, JSAtom) {}

static JSValue getKey(JSContext *ctx, Local<v8::Context> c, JSValueConst this_obj, Local<Value> k, const char *what)
{
    PROF_COUNT(kCntGet);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, what)) return JS_EXCEPTION;
    v8::TryCatch tc(g_iso);
    Local<Value> r;
    if (!o->Get(c, k).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

static int setKey(JSContext *ctx, Local<v8::Context> c, JSValueConst this_obj, Local<Value> k, JSValue val,
                  const char *what)
{
    PROF_COUNT(kCntSet);
    Local<Value> v = toLocal(val);
    JS_FreeValue(ctx, val);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, what)) return -1;
    v8::TryCatch tc(g_iso);
    if (o->Set(c, k, v).IsNothing()) {
        caught(ctx, tc);
        return -1;
    }
    return 1;
}

JSValue JS_GetProperty(JSContext *ctx, JSValueConst this_obj, JSAtom prop)
{
    ENTER(ctx);
    return getKey(ctx, c, this_obj, atomKey(prop), "?");
}

JSValue JS_GetPropertyStr(JSContext *ctx, JSValueConst this_obj, const char *prop)
{
    ENTER(ctx);
    return getKey(ctx, c, this_obj, key(prop), prop);
}

JSValue JS_GetPropertyUint32(JSContext *ctx, JSValueConst this_obj, uint32_t idx)
{
    ENTER(ctx);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, "<index>")) return JS_EXCEPTION;
    v8::TryCatch tc(iso);
    Local<Value> r;
    if (!o->Get(c, idx).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

int JS_SetPropertyStr(JSContext *ctx, JSValueConst this_obj, const char *prop, JSValue val)
{
    ENTER(ctx);
    return setKey(ctx, c, this_obj, key(prop), val, prop);
}

int JS_SetPropertyUint32(JSContext *ctx, JSValueConst this_obj, uint32_t idx, JSValue val)
{
    ENTER(ctx);
    Local<Value> v = toLocal(val);
    JS_FreeValue(ctx, val);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, "<index>")) return -1;
    v8::TryCatch tc(iso);
    if (o->Set(c, idx, v).IsNothing()) {
        caught(ctx, tc);
        return -1;
    }
    return 1;
}

static int defineValue(JSContext *ctx, Local<v8::Context> c, JSValueConst this_obj, Local<v8::Name> k,
                       JSValue val, int flags)
{
    Local<Value> v = toLocal(val);
    JS_FreeValue(ctx, val);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, "<define>")) return -1;
    v8::TryCatch tc(g_iso);
    v8::Maybe<bool> ok = o->DefineOwnProperty(c, k, v, attrs(flags, false));
    if (ok.IsNothing()) {
        caught(ctx, tc);
        return -1;
    }
    return ok.FromJust() ? 1 : 0;
}

int JS_DefinePropertyValue(JSContext *ctx, JSValueConst this_obj, JSAtom prop, JSValue val, int flags)
{
    ENTER(ctx);
    return defineValue(ctx, c, this_obj, atomKey(prop), val, flags);
}

int JS_DefinePropertyValueStr(JSContext *ctx, JSValueConst this_obj, const char *prop, JSValue val, int flags)
{
    ENTER(ctx);
    return defineValue(ctx, c, this_obj, key(prop), val, flags);
}

int JS_DefinePropertyGetSet(JSContext *ctx, JSValueConst this_obj, JSAtom prop, JSValue getter,
                            JSValue setter, int flags)
{
    ENTER(ctx);
    Local<Value> g = toLocal(getter), s = toLocal(setter);
    JS_FreeValue(ctx, getter);
    JS_FreeValue(ctx, setter);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, this_obj, &o, "<accessor>")) return -1;
    o->SetAccessorProperty(atomKey(prop), g->IsFunction() ? g.As<v8::Function>() : Local<v8::Function>(),
                           s->IsFunction() ? s.As<v8::Function>() : Local<v8::Function>(), attrs(flags, true));
    return 1;
}

static int defineList(JSContext *ctx, Local<v8::Context> c, Local<v8::Object> o, const JSCFunctionListEntry *tab,
                      int len)
{
    for (int i = 0; i < len; ++i) {
        const JSCFunctionListEntry &e = tab[i];
        Local<v8::String> k = key(e.name);
        Local<Value> v;
        switch (e.def_type) {
        case JS_DEF_CFUNC: {
            Local<v8::Function> f = newFunction(ctx, c, e.u.func.cfunc, e.name, e.u.func.length,
                                                e.u.func.cproto, e.magic);
            if (f.IsEmpty()) return -1;
            v = f;
            break;
        }
        case JS_DEF_CGETSET:
        case JS_DEF_CGETSET_MAGIC: {
            const bool magic = e.def_type == JS_DEF_CGETSET_MAGIC;
            Local<v8::Function> g, s;
            if (e.u.getset.get.generic)
                g = newFunction(ctx, c, e.u.getset.get, e.name, 0,
                                magic ? JS_CFUNC_getter_magic : JS_CFUNC_getter, e.magic);
            if (e.u.getset.set.generic)
                s = newFunction(ctx, c, e.u.getset.set, e.name, 1,
                                magic ? JS_CFUNC_setter_magic : JS_CFUNC_setter, e.magic);
            o->SetAccessorProperty(k, g, s, attrs(e.prop_flags, true));
            continue;
        }
        case JS_DEF_PROP_STRING:
            v = v8::String::NewFromUtf8(g_iso, e.u.str).ToLocalChecked();
            break;
        case JS_DEF_PROP_INT32: v = v8::Integer::New(g_iso, e.u.i32); break;
        case JS_DEF_PROP_INT64: v = v8::Number::New(g_iso, (double)e.u.i64); break;
        case JS_DEF_PROP_DOUBLE: v = v8::Number::New(g_iso, e.u.f64); break;
        case JS_DEF_PROP_UNDEFINED: v = v8::Undefined(g_iso); break;
        case JS_DEF_PROP_BOOL: v = v8::Boolean::New(g_iso, e.u.i32 != 0); break;
        case JS_DEF_OBJECT: {
            Local<v8::Object> sub = v8::Object::New(g_iso);
            if (defineList(ctx, c, sub, e.u.prop_list.tab, e.u.prop_list.len) < 0) return -1;
            v = sub;
            break;
        }
        default:
            logf("[v8] JS_SetPropertyFunctionList: unsupported entry %s (type %d)", e.name, e.def_type);
            abort();
        }
        v8::TryCatch tc(g_iso);
        if (o->DefineOwnProperty(c, k, v, attrs(e.prop_flags, false)).IsNothing()) {
            caught(ctx, tc);
            return -1;
        }
    }
    return 0;
}

int JS_SetPropertyFunctionList(JSContext *ctx, JSValueConst obj, const JSCFunctionListEntry *tab, int len)
{
    ENTER(ctx);
    Local<v8::Object> o;
    if (!objectOf(ctx, c, obj, &o, "<function list>")) return -1;
    return defineList(ctx, c, o, tab, len);
}

int JS_SetConstructor(JSContext *ctx, JSValueConst func_obj, JSValueConst proto)
{
    ENTER(ctx);
    Local<Value> f = toLocal(func_obj), p = toLocal(proto);
    if (!f->IsObject() || !p->IsObject()) return -1;
    v8::TryCatch tc(iso);
    if (f.As<v8::Object>()->Set(c, key("prototype"), p).IsNothing() ||
        p.As<v8::Object>()->DefineOwnProperty(c, key("constructor"), f, v8::DontEnum).IsNothing()) {
        caught(ctx, tc);
        return -1;
    }
    return 0;
}

JS_BOOL JS_StrictEq(JSContext *ctx, JSValueConst a, JSValueConst b)
{
    const bool an = JS_IsNumber(a), bn = JS_IsNumber(b);
    if (an || bn) {
        if (!(an && bn)) return 0;
        double x = a.tag == JS_TAG_INT ? a.u.int32 : a.u.float64;
        double y = b.tag == JS_TAG_INT ? b.u.int32 : b.u.float64;
        return x == y;
    }
    const bool ah = a.tag == JS_TAG_V8_REF || a.tag == JS_TAG_V8_LOCAL;
    const bool bh = b.tag == JS_TAG_V8_REF || b.tag == JS_TAG_V8_LOCAL;
    if (!ah || !bh) {
        if (ah != bh) return 0;
        if (a.tag != b.tag) return (a.tag == JS_TAG_UNDEFINED || a.tag == JS_TAG_UNINITIALIZED) &&
                                   (b.tag == JS_TAG_UNDEFINED || b.tag == JS_TAG_UNINITIALIZED);
        return a.tag != JS_TAG_BOOL || a.u.int32 == b.u.int32;
    }
    ENTER(ctx);
    return toLocal(a)->StrictEquals(toLocal(b));
}

// ==== functions, calls ============================================================================================

JSValue JS_NewCFunction2(JSContext *ctx, JSCFunction *func, const char *name, int length, JSCFunctionEnum cproto,
                         int magic)
{
    ENTER(ctx);
    JSCFunctionType ft;
    ft.generic = func;
    Local<v8::Function> f = newFunction(ctx, c, ft, name, length, cproto, magic);
    if (f.IsEmpty()) return JS_ThrowOutOfMemory(ctx);
    return fromOwned(f);
}

JSValue JS_Call(JSContext *ctx, JSValueConst func_obj, JSValueConst this_obj, int argc, JSValueConst *argv)
{
    PROF_COUNT(kCntCall);
    ENTER(ctx);
    Local<Value> f = toLocal(func_obj);
    if (!f->IsFunction()) return throwMsg(ctx, kTypeError, "not a function");
    LocalArgs args(argc, argv);
    v8::TryCatch tc(iso);
    Local<Value> r;
    if (!f.As<v8::Function>()->Call(c, toLocal(this_obj), argc, args.p).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

JSValue JS_CallConstructor(JSContext *ctx, JSValueConst func_obj, int argc, JSValueConst *argv)
{
    ENTER(ctx);
    Local<Value> f = toLocal(func_obj);
    if (!f->IsFunction()) return throwMsg(ctx, kTypeError, "not a constructor");
    LocalArgs args(argc, argv);
    v8::TryCatch tc(iso);
    Local<v8::Object> r;
    if (!f.As<v8::Function>()->NewInstance(c, argc, args.p).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

JSValue JS_Eval(JSContext *ctx, const char *input, size_t input_len, const char *filename, int)
{
    ENTER(ctx);
    v8::TryCatch tc(iso);
    Local<v8::String> src;
    if (!v8::String::NewFromUtf8(iso, input, v8::NewStringType::kNormal, (int)input_len).ToLocal(&src))
        return throwMsg(ctx, kRangeError, "script source too large");
    Local<v8::String> name;
    if (!v8::String::NewFromUtf8(iso, filename ? filename : "<eval>").ToLocal(&name))
        name = v8::String::Empty(iso);
    v8::ScriptOrigin origin(name);
    Local<v8::Script> script;
    Local<Value> r;
#if defined(__vita__) || defined(VITA)
    // Code cache for game scripts: when a per-game .v8pack is loaded, serve
    // every script >= 4 KB directly from RAM (zero SD opens) and flush new
    // bytecode entries once at end of bootGame. Outside bootGame, keep the
    // legacy per-file >= 16 KB cache fallback.
    const size_t minCacheBytes = g_packActive ? 4096u : 16384u;
    if (filename && input_len >= minCacheBytes && !codeCacheOff()) {
        const uint64_t t0 = shimNowUs();
        // Fast 32-bit-word dual-lane hash (avoids slow 64-bit byte-by-byte FNV on 32-bit ARM).
        uint32_t h1 = 0x811c9dc5u ^ (uint32_t)input_len;
        uint32_t h2 = 0x9e3779b9u ^ (uint32_t)(input_len >> 3);
        const uint8_t *hp = reinterpret_cast<const uint8_t *>(input);
        size_t hi = 0;
        while (hi + 8 <= input_len) {
            uint32_t w0, w1;
            memcpy(&w0, hp + hi, 4);
            memcpy(&w1, hp + hi + 4, 4);
            h1 ^= w0; h1 *= 0x01000193u; h1 ^= (h1 >> 13);
            h2 ^= w1; h2 *= 0x85ebca6bu; h2 ^= (h2 >> 15);
            hi += 8;
        }
        while (hi < input_len) {
            h1 ^= hp[hi++];
            h1 *= 0x01000193u;
        }
        h1 ^= h2 >> 7;
        h2 ^= h1 >> 11;
        const uint64_t h = ((uint64_t)h1 << 32) | (uint64_t)h2;
        const V8PackKey pk{h, (uint32_t)input_len};

        v8::ScriptCompiler::CachedData *cached = nullptr;
        char path[160] = {0};
        if (g_packActive) {
            auto itNew = g_packNew.find(pk);
            if (itNew != g_packNew.end() && !itNew->second.empty()) {
                uint8_t *buf = new (std::nothrow) uint8_t[itNew->second.size()];
                if (buf) {
                    memcpy(buf, itNew->second.data(), itNew->second.size());
                    cached = new v8::ScriptCompiler::CachedData(
                        buf, (int)itNew->second.size(), v8::ScriptCompiler::CachedData::BufferOwned);
                }
            } else {
                auto it = g_packIndex.find(pk);
                if (it != g_packIndex.end() &&
                    it->second.offset + it->second.size <= g_packBuf.size() &&
                    it->second.size > 0) {
                    uint8_t *buf = new (std::nothrow) uint8_t[it->second.size];
                    if (buf) {
                        memcpy(buf, g_packBuf.data() + it->second.offset, it->second.size);
                        cached = new v8::ScriptCompiler::CachedData(
                            buf, (int)it->second.size, v8::ScriptCompiler::CachedData::BufferOwned);
                    }
                }
            }
        } else {
            snprintf(path, sizeof path, "%s/%016llx-%u.bin", kCodeCacheDir,
                     (unsigned long long)h, (unsigned)input_len);
            SceUID cfd = sceIoOpen(path, SCE_O_RDONLY, 0);
            if (cfd >= 0) {
                const SceOff n = sceIoLseek(cfd, 0, SCE_SEEK_END);
                if (n > 0 && n < 64 * 1024 * 1024) {
                    sceIoLseek(cfd, 0, SCE_SEEK_SET);
                    uint8_t *buf = new (std::nothrow) uint8_t[(size_t)n];
                    if (buf) {
                        size_t got = 0;
                        while (got < (size_t)n) {
                            const size_t chunk = std::min<size_t>((size_t)n - got, 4u * 1024u * 1024u);
                            const int r = sceIoRead(cfd, buf + got, (SceSize)chunk);
                            if (r <= 0) break;
                            got += (size_t)r;
                        }
                        if (got == (size_t)n) {
                            cached = new v8::ScriptCompiler::CachedData(
                                buf, (int)n, v8::ScriptCompiler::CachedData::BufferOwned);
                        } else {
                            delete[] buf;
                        }
                    }
                }
                sceIoClose(cfd);
            }
        }
        const bool hadCache = cached != nullptr;
        v8::ScriptCompiler::Source source(src, origin, cached);   // takes ownership
        const uint64_t t1 = shimNowUs();
        if (!v8::ScriptCompiler::Compile(c, &source, hadCache
                ? v8::ScriptCompiler::kConsumeCodeCache
                : v8::ScriptCompiler::kNoCompileOptions).ToLocal(&script))
            return caught(ctx, tc);
        const bool rejected = hadCache && source.GetCachedData()->rejected;
        const uint64_t t2 = shimNowUs();
        if (!script->Run(c).ToLocal(&r)) return caught(ctx, tc);
        const uint64_t t3 = shimNowUs();
        const char *what = hadCache ? (rejected ? "rejected" : "hit") : "miss";
        if (g_packActive) {
            if (hadCache && !rejected) ++g_packHits;
            else if (rejected) ++g_packRejected;
            else ++g_packMisses;
        }
        if (!hadCache || rejected) {
            // After the run, so functions the script ran are in the cache too.
            v8::ScriptCompiler::CachedData *out =
                v8::ScriptCompiler::CreateCodeCache(script->GetUnboundScript());
            if (out && out->length > 0) {
                if (g_packActive) {
                    std::vector<uint8_t> blob(out->data, out->data + out->length);
                    g_packNew[pk] = std::move(blob);
                    g_packDirty = true;
                } else {
                    mkdir("ux0:/data/hardrpg", 0777);
                    mkdir(kCodeCacheDir, 0777);
                    char tmp[170];
                    snprintf(tmp, sizeof tmp, "%s.tmp", path);
                    SceUID wfd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
                    if (wfd >= 0) {
                        bool ok = true;
                        writeAllSce(wfd, out->data, (size_t)out->length, ok);
                        sceIoClose(wfd);
                        remove(path);
                        if (!ok || rename(tmp, path) != 0) remove(tmp);
                    }
                }
            }
            delete out;
        }
        if (t3 - t0 >= 20000)
            logf("[v8-cache] %s %s src=%uKB read_ms=%.1f compile_ms=%.1f run_ms=%.1f",
                 what, filename, (unsigned)(input_len >> 10), (t1 - t0) / 1000.0,
                 (t2 - t1) / 1000.0, (t3 - t2) / 1000.0);
        return fromOwned(r);
    }
#endif
    if (!v8::Script::Compile(c, src, &origin).ToLocal(&script) || !script->Run(c).ToLocal(&r))
        return caught(ctx, tc);
    return fromOwned(r);
}

JSValue JS_ParseJSON(JSContext *ctx, const char *buf, size_t buf_len, const char *)
{
    ENTER(ctx);
    v8::TryCatch tc(iso);
    Local<v8::String> s;
    if (!v8::String::NewFromUtf8(iso, buf, v8::NewStringType::kNormal, (int)buf_len).ToLocal(&s))
        return throwMsg(ctx, kRangeError, "JSON text too large");
    Local<Value> r;
    if (!v8::JSON::Parse(c, s).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

JSValue JS_NewPromiseCapability(JSContext *ctx, JSValue *resolving_funcs)
{
    ENTER(ctx);
    v8::TryCatch tc(iso);
    if (ctx->promiseHelper.IsEmpty()) {
        Local<v8::String> src = v8::String::NewFromUtf8Literal(
            iso, "(function(){var a,b;var p=new Promise(function(x,y){a=x;b=y;});return [p,a,b];})");
        Local<v8::Script> s;
        Local<Value> f;
        if (!v8::Script::Compile(c, src).ToLocal(&s) || !s->Run(c).ToLocal(&f)) return caught(ctx, tc);
        ctx->promiseHelper.Reset(iso, f.As<v8::Function>());
    }
    Local<Value> arr;
    if (!Local<v8::Function>::New(iso, ctx->promiseHelper)->Call(c, v8::Undefined(iso), 0, nullptr).ToLocal(&arr))
        return caught(ctx, tc);
    Local<v8::Array> a = arr.As<v8::Array>();
    Local<Value> p, res, rej;
    if (!a->Get(c, 0).ToLocal(&p) || !a->Get(c, 1).ToLocal(&res) || !a->Get(c, 2).ToLocal(&rej))
        return caught(ctx, tc);
    resolving_funcs[0] = fromOwned(res);
    resolving_funcs[1] = fromOwned(rej);
    return fromOwned(p);
}

// ==== conversions, strings ============================================================================================

int JS_ToBool(JSContext *ctx, JSValueConst v)
{
    switch (v.tag) {
    case JS_TAG_INT:
    case JS_TAG_BOOL: return v.u.int32 != 0;
    case JS_TAG_FLOAT64: return v.u.float64 != 0 && !isnan(v.u.float64);
    case JS_TAG_V8_REF:
    case JS_TAG_V8_LOCAL: {
        ENTER(ctx);
        return toLocal(v)->BooleanValue(iso);
    }
    default: return 0;
    }
}

int JS_ToInt32(JSContext *ctx, int32_t *pres, JSValueConst v)
{
    switch (v.tag) {
    case JS_TAG_INT:
    case JS_TAG_BOOL: *pres = v.u.int32; return 0;
    case JS_TAG_FLOAT64: *pres = doubleToInt32(v.u.float64); return 0;
    case JS_TAG_V8_REF:
    case JS_TAG_V8_LOCAL: {
        ENTER(ctx);
        v8::TryCatch tc(iso);
        v8::Maybe<int32_t> r = toLocal(v)->Int32Value(c);
        if (r.IsNothing()) {
            *pres = 0;
            caught(ctx, tc);
            return -1;
        }
        *pres = r.FromJust();
        return 0;
    }
    default: *pres = 0; return 0;
    }
}

int JS_ToFloat64(JSContext *ctx, double *pres, JSValueConst v)
{
    switch (v.tag) {
    case JS_TAG_INT:
    case JS_TAG_BOOL: *pres = v.u.int32; return 0;
    case JS_TAG_FLOAT64: *pres = v.u.float64; return 0;
    case JS_TAG_NULL: *pres = 0; return 0;
    case JS_TAG_V8_REF:
    case JS_TAG_V8_LOCAL: {
        PROF_COUNT(kCntConv);
        ENTER(ctx);
        v8::TryCatch tc(iso);
        v8::Maybe<double> r = toLocal(v)->NumberValue(c);
        if (r.IsNothing()) {
            *pres = NAN;
            caught(ctx, tc);
            return -1;
        }
        *pres = r.FromJust();
        return 0;
    }
    default: *pres = NAN; return 0;
    }
}

const char *JS_ToCStringLen2(JSContext *ctx, size_t *plen, JSValueConst v, JS_BOOL)
{
    PROF_COUNT(kCntStr);
    ENTER(ctx);
    Local<Value> l = toLocal(v);
    Local<v8::String> s;
    if (l->IsString()) {
        s = l.As<v8::String>();
    } else {
        v8::TryCatch tc(iso);
        if (!l->ToString(c).ToLocal(&s)) {
            caught(ctx, tc);
            if (plen) *plen = 0;
            return nullptr;
        }
    }
    const int n = s->Utf8Length(iso);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        JS_ThrowOutOfMemory(ctx);
        if (plen) *plen = 0;
        return nullptr;
    }
    s->WriteUtf8(iso, buf, n, nullptr, v8::String::NO_NULL_TERMINATION | v8::String::REPLACE_INVALID_UTF8);
    buf[n] = 0;
    if (plen) *plen = (size_t)n;
    return buf;
}

void JS_FreeCString(JSContext *, const char *ptr) { free((void *)ptr); }

namespace {
// Text kept in C memory: V8 frees it when the string dies, and it does not
// count against the JS heap limit.
class ExtOneByte : public v8::String::ExternalOneByteStringResource {
public:
    ExtOneByte(char *d, size_t n) : d_(d), n_(n) {}
    const char *data() const override { return d_; }
    size_t length() const override { return n_; }
    void Dispose() override { free(d_); delete this; }
private:
    char *d_; size_t n_;
};
class ExtTwoByte : public v8::String::ExternalStringResource {
public:
    ExtTwoByte(uint16_t *d, size_t n) : d_(d), n_(n) {}
    const uint16_t *data() const override { return d_; }
    size_t length() const override { return n_; }
    void Dispose() override { free(d_); delete this; }
private:
    uint16_t *d_; size_t n_;
};

constexpr uint32_t kBadUtf8 = 0xFFFFFFFFu;
// One UTF-8 code point at s[i], or kBadUtf8 for invalid input.
inline uint32_t utf8Next(const uint8_t *s, size_t n, size_t &i)
{
    const uint8_t c = s[i];
    if (c < 0x80) { ++i; return c; }
    const int k = c >= 0xF0 && c <= 0xF4 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (k < 0 || i + (size_t)k >= n) return kBadUtf8;
    uint32_t cp = c & (k == 1 ? 0x1F : k == 2 ? 0x0F : 0x07);
    for (int j = 1; j <= k; ++j) {
        const uint8_t b = s[i + j];
        if ((b & 0xC0) != 0x80) return kBadUtf8;
        cp = (cp << 6) | (b & 0x3F);
    }
    static const uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
    if (cp < kMin[k] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return kBadUtf8;
    i += (size_t)k + 1;
    return cp;
}
}  // namespace

JSValue JS_V8_NewExternalStringUtf8(JSContext *ctx, const char *str, size_t len)
{
    const uint8_t *s = reinterpret_cast<const uint8_t *>(str);
    if (len == 0 || len > 0x1fffffe8) return JS_NewStringLen(ctx, str, len);
    // Fast path for pure ASCII (Troops.json 12.5MB, CommonEvents.json 5.75MB):
    // 8-byte word high-bit check + single memcpy instead of two byte-by-byte UTF-8 passes.
    bool pureAscii = true;
    size_t k = 0;
    while (k + 8 <= len) {
        uint64_t w;
        memcpy(&w, s + k, 8);
        if (w & 0x8080808080808080ULL) { pureAscii = false; break; }
        k += 8;
    }
    if (pureAscii) {
        while (k < len) {
            if (s[k] & 0x80) { pureAscii = false; break; }
            ++k;
        }
    }
    if (pureAscii) {
        ENTER(ctx);
        char *d = (char *)malloc(len);
        if (!d) return JS_NewStringLen(ctx, str, len);
        memcpy(d, s, len);
        ExtOneByte *r = new (std::nothrow) ExtOneByte(d, len);
        if (!r) { free(d); return JS_NewStringLen(ctx, str, len); }
        Local<v8::String> out;
        if (!v8::String::NewExternalOneByte(iso, r).ToLocal(&out)) { r->Dispose(); return JS_NewStringLen(ctx, str, len); }
        return fromOwned(out);
    }
    // Resume from offset k (bytes [0, k) are already verified pure ASCII).
    // Fast-forward 8-byte ASCII runs inside both the length/latin1 scan and
    // the decode pass so big mostly-ASCII JSONs (Troops.json 12.5MB) avoid
    // byte-by-byte UTF-8 overhead.
    size_t units = k;
    bool latin1 = true;
    for (size_t i = k; i < len;) {
        if (s[i] < 0x80) {
            while (i + 8 <= len) {
                uint64_t w;
                memcpy(&w, s + i, 8);
                if (w & 0x8080808080808080ULL) break;
                i += 8;
                units += 8;
            }
            while (i < len && s[i] < 0x80) { ++i; ++units; }
            continue;
        }
        const uint32_t cp = utf8Next(s, len, i);
        // Invalid UTF-8: V8's own decoder decides the replacement characters.
        if (cp == kBadUtf8) return JS_NewStringLen(ctx, str, len);
        if (cp > 0xFF) latin1 = false;
        units += cp > 0xFFFF ? 2 : 1;
    }
    if (units == 0 || units > 0x1fffffe8) return JS_NewStringLen(ctx, str, len);
    ENTER(ctx);
    Local<v8::String> out;
    if (latin1) {
        char *d = (char *)malloc(units);
        if (!d) return JS_NewStringLen(ctx, str, len);
        if (k > 0) memcpy(d, s, k);
        size_t o = k;
        for (size_t i = k; i < len;) {
            if (s[i] < 0x80) {
                const size_t start = i;
                while (i + 8 <= len) {
                    uint64_t w;
                    memcpy(&w, s + i, 8);
                    if (w & 0x8080808080808080ULL) break;
                    i += 8;
                }
                while (i < len && s[i] < 0x80) ++i;
                const size_t run = i - start;
                memcpy(d + o, s + start, run);
                o += run;
                continue;
            }
            d[o++] = (char)utf8Next(s, len, i);
        }
        ExtOneByte *r = new (std::nothrow) ExtOneByte(d, units);
        if (!r) { free(d); return JS_NewStringLen(ctx, str, len); }
        if (!v8::String::NewExternalOneByte(iso, r).ToLocal(&out)) { r->Dispose(); return JS_NewStringLen(ctx, str, len); }
    } else {
        uint16_t *d = (uint16_t *)malloc(units * sizeof(uint16_t));
        if (!d) return JS_NewStringLen(ctx, str, len);
        size_t o = 0;
        for (; o + 8 <= k; o += 8) {
            d[o + 0] = s[o + 0]; d[o + 1] = s[o + 1]; d[o + 2] = s[o + 2]; d[o + 3] = s[o + 3];
            d[o + 4] = s[o + 4]; d[o + 5] = s[o + 5]; d[o + 6] = s[o + 6]; d[o + 7] = s[o + 7];
        }
        for (; o < k; ++o) d[o] = s[o];
        for (size_t i = k; i < len;) {
            if (s[i] < 0x80) {
                while (i + 8 <= len) {
                    uint64_t w;
                    memcpy(&w, s + i, 8);
                    if (w & 0x8080808080808080ULL) break;
                    d[o + 0] = s[i + 0]; d[o + 1] = s[i + 1]; d[o + 2] = s[i + 2]; d[o + 3] = s[i + 3];
                    d[o + 4] = s[i + 4]; d[o + 5] = s[i + 5]; d[o + 6] = s[i + 6]; d[o + 7] = s[i + 7];
                    i += 8;
                    o += 8;
                }
                while (i < len && s[i] < 0x80) d[o++] = s[i++];
                continue;
            }
            const uint32_t cp = utf8Next(s, len, i);
            if (cp > 0xFFFF) {
                d[o++] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
                d[o++] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
            } else {
                d[o++] = (uint16_t)cp;
            }
        }
        ExtTwoByte *r = new (std::nothrow) ExtTwoByte(d, units);
        if (!r) { free(d); return JS_NewStringLen(ctx, str, len); }
        if (!v8::String::NewExternalTwoByte(iso, r).ToLocal(&out)) { r->Dispose(); return JS_NewStringLen(ctx, str, len); }
    }
    return fromOwned(out);
}

JSValue JS_NewStringLen(JSContext *ctx, const char *str1, size_t len1)
{
    ENTER(ctx);
    Local<v8::String> s;
    if (len1 > 0x1fffffe8 ||
        !v8::String::NewFromUtf8(iso, str1, v8::NewStringType::kNormal, (int)len1).ToLocal(&s))
        return throwMsg(ctx, kRangeError, "string too long");
    return fromOwned(s);
}

// ==== exceptions ===============================================================================================================

JSValue JS_Throw(JSContext *ctx, JSValue obj)
{
    setPending(ctx, obj);
    return JS_EXCEPTION;
}

JSValue JS_GetException(JSContext *ctx)
{
    if (!ctx->hasPending) return JS_UNINITIALIZED;
    JSValue v = ctx->pending;
    ctx->pending = JS_UNINITIALIZED;
    ctx->hasPending = false;
    return v;
}

JS_BOOL JS_HasException(JSContext *ctx) { return ctx->hasPending; }

JSValue JS_ThrowTypeError(JSContext *ctx, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    JSValue r = throwV(ctx, kTypeError, fmt, ap);
    va_end(ap);
    return r;
}

JSValue JS_ThrowRangeError(JSContext *ctx, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    JSValue r = throwV(ctx, kRangeError, fmt, ap);
    va_end(ap);
    return r;
}

JSValue JS_ThrowInternalError(JSContext *ctx, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    JSValue r = throwV(ctx, kError, fmt, ap);
    va_end(ap);
    return r;
}

JSValue JS_ThrowOutOfMemory(JSContext *ctx) { return throwMsg(ctx, kRangeError, "out of memory"); }

// ==== binary data =================================================================================================================

JSValue JS_NewArrayBuffer(JSContext *ctx, uint8_t *buf, size_t len, JSFreeArrayBufferDataFunc *free_func,
                          void *opaque, JS_BOOL)
{
    ENTER(ctx);
    std::unique_ptr<v8::BackingStore> bs =
        v8::ArrayBuffer::NewBackingStore(buf, len, freeOwnedBacking, new ArrayBufferOwner{free_func, opaque});
    return fromOwned(v8::ArrayBuffer::New(iso, std::move(bs)));
}

JSValue JS_NewArrayBufferCopy(JSContext *ctx, const uint8_t *buf, size_t len)
{
    // Allocate via global operator new(nothrow): on Vita, allocations >= 256 KB
    // go straight to the zero-fragmentation kernel MMU pool (vita_mem) with
    // cache reclaim, and failure throws a recoverable JS OOM exception.
    void *p = ::operator new(len ? len : 1, std::nothrow);
    if (!p) return JS_ThrowOutOfMemory(ctx);
    if (len) memcpy(p, buf, len);
    ENTER(ctx);
    std::unique_ptr<v8::BackingStore> bs = v8::ArrayBuffer::NewBackingStore(p, len, freeMallocBacking, nullptr);
    return fromOwned(v8::ArrayBuffer::New(iso, std::move(bs)));
}

uint8_t *JS_GetArrayBuffer(JSContext *ctx, size_t *psize, JSValueConst obj)
{
    ENTER(ctx);
    Local<Value> l = toLocal(obj);
    if (!l->IsArrayBuffer()) {
        *psize = 0;
        throwMsg(ctx, kTypeError, "not an ArrayBuffer");
        return nullptr;
    }
    Local<v8::ArrayBuffer> ab = l.As<v8::ArrayBuffer>();
    *psize = ab->ByteLength();
    void *d = ab->Data();
    return d ? (uint8_t *)d : g_emptyBuffer;
}

JSValue JS_GetTypedArrayBuffer(JSContext *ctx, JSValueConst obj, size_t *pbyte_offset, size_t *pbyte_length,
                               size_t *pbytes_per_element)
{
    ENTER(ctx);
    Local<Value> l = toLocal(obj);
    if (!l->IsTypedArray()) return throwMsg(ctx, kTypeError, "not a TypedArray");
    Local<v8::TypedArray> ta = l.As<v8::TypedArray>();
    if (pbyte_offset) *pbyte_offset = ta->ByteOffset();
    if (pbyte_length) *pbyte_length = ta->ByteLength();
    if (pbytes_per_element) {
        size_t bpe = 1;
        if (l->IsInt16Array() || l->IsUint16Array()) bpe = 2;
        else if (l->IsInt32Array() || l->IsUint32Array() || l->IsFloat32Array()) bpe = 4;
        else if (l->IsFloat64Array() || l->IsBigInt64Array() || l->IsBigUint64Array()) bpe = 8;
        *pbytes_per_element = bpe;
    }
    return fromOwned(ta->Buffer());
}

JSValue JS_NewTypedArray(JSContext *ctx, int argc, JSValueConst *argv, JSTypedArrayEnum array_type)
{
    ENTER(ctx);
    v8::TryCatch tc(iso);
    Local<Value> ctor;
    if (!c->Global()->Get(c, key(typedArrayCtor(array_type))).ToLocal(&ctor) || !ctor->IsFunction())
        return tc.HasCaught() ? caught(ctx, tc) : throwMsg(ctx, kTypeError, "typed array type missing");
    LocalArgs args(argc, argv);
    Local<v8::Object> r;
    if (!ctor.As<v8::Function>()->NewInstance(c, argc, args.p).ToLocal(&r)) return caught(ctx, tc);
    return fromOwned(r);
}

// ---- Direct-V8 internal bridge (v8_fast_bridge.h) ---------------------------
namespace v8bridge {

v8::Isolate *isolate() { return g_iso; }

v8::Local<v8::Context> context(JSContext *ctx) {
    return Local<v8::Context>::New(g_iso, ctx->context);
}

v8::Local<v8::Value> toLocal(JSValueConst v) {
    return ::toLocal(v);
}

void *getOpaque(v8::Local<v8::Object> obj, JSClassID class_id) {
    if (obj.IsEmpty() || obj->InternalFieldCount() < 1) return nullptr;
    ObjRec *rec = (ObjRec *)obj->GetAlignedPointerFromInternalField(0);
    return (rec && rec->magic == kObjMagic && rec->id == class_id) ? rec->opaque : nullptr;
}

v8::Local<v8::Object> newClassObject(JSContext *ctx, JSClassID class_id, void *opaque) {
    Local<v8::Context> c = Local<v8::Context>::New(g_iso, ctx->context);
    Local<v8::ObjectTemplate> t = Local<v8::ObjectTemplate>::New(g_iso, ctx->classTemplate);
    Local<v8::Object> o;
    if (!t->NewInstance(c).ToLocal(&o)) return Local<v8::Object>();
    ObjRec *rec = new ObjRec;
    rec->id = class_id;
    rec->opaque = opaque;
    o->SetAlignedPointerInInternalField(0, rec);
    rec->weak.Reset(g_iso, o);
    rec->weak.SetWeak(rec, finalizeFirstPass, v8::WeakCallbackType::kParameter);
    JSValue proto = (size_t)class_id < g_classes.size() ? g_classes[class_id].proto : JS_NULL;
    if (JS_IsObject(proto)) {
        (void)o->SetPrototype(c, ::toLocal(proto));
    }
    return o;
}

} // namespace v8bridge
