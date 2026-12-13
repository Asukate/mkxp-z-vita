// QuickJS API on top of V8.
//
// The V8 build puts this directory first on the include path, so the runtime
// (jsbridge.cpp, vita_main.cpp, main.cpp) compiles unchanged against V8. Only
// the part of the QuickJS API the runtime uses is here; anything else fails to
// compile, which is the point.
//
// Values:
//   - numbers, booleans, null, undefined: stored inline, no V8 handle
//   - owned objects/strings (returned by the API, or from JS_DupValue): a
//     refcounted slot holding a v8::Global (JS_TAG_V8_REF)
//   - borrowed objects/strings (argv and this_val inside a C function): a V8
//     Local that lives until the C function returns (JS_TAG_V8_LOCAL). As in
//     QuickJS, keep one past the call with JS_DupValue.
// Exceptions: the C function returns JS_EXCEPTION and the error waits in the
// context, exactly as in QuickJS; the shim rethrows it into V8 on return.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define QUICKJS_ON_V8 1

#define JS_BOOL int
#define js_force_inline inline __attribute__((always_inline))
#define __js_printf_like(f, a) __attribute__((format(printf, f, a)))

typedef struct JSRuntime JSRuntime;
typedef struct JSContext JSContext;
typedef uint32_t JSClassID;
typedef uint32_t JSAtom;

enum {
    JS_TAG_INT = 0,
    JS_TAG_BOOL = 1,
    JS_TAG_NULL = 2,
    JS_TAG_UNDEFINED = 3,
    JS_TAG_UNINITIALIZED = 4,
    JS_TAG_EXCEPTION = 6,
    JS_TAG_FLOAT64 = 7,
    JS_TAG_V8_REF = 8,      // u.ptr = JSV8Slot*, owned
    JS_TAG_V8_LOCAL = 9,    // u.ptr = v8 handle location, borrowed
    JS_TAG_V8_FINAL = 10,   // u.ptr = object record, only inside a finalizer
};

struct JSV8Slot {
    void *global;           // a v8::Global<v8::Value>
    int32_t rc;
    uint32_t kind;          // JSV8_KIND_* bits
};
#define JSV8_KIND_OBJECT   1u
#define JSV8_KIND_FUNCTION 2u
#define JSV8_KIND_STRING   4u
#define JSV8_KIND_ARRAY    8u
#define JSV8_SLOT_QUEUED   0x80000000u   // waiting for release at the next frame

typedef struct JSValue {
    union {
        int32_t int32;
        double float64;
        void *ptr;
    } u;
    int32_t tag;
} JSValue;
#define JSValueConst JSValue

#define JS_MKVAL(t, v) (JSValue{ { (int32_t)(v) }, (t) })
#define JS_NULL JS_MKVAL(JS_TAG_NULL, 0)
#define JS_UNDEFINED JS_MKVAL(JS_TAG_UNDEFINED, 0)
#define JS_FALSE JS_MKVAL(JS_TAG_BOOL, 0)
#define JS_TRUE JS_MKVAL(JS_TAG_BOOL, 1)
#define JS_EXCEPTION JS_MKVAL(JS_TAG_EXCEPTION, 0)
#define JS_UNINITIALIZED JS_MKVAL(JS_TAG_UNINITIALIZED, 0)
#define JS_ATOM_NULL 0
#define JS_INVALID_CLASS_ID 0

#define JS_PROP_CONFIGURABLE  (1 << 0)
#define JS_PROP_WRITABLE      (1 << 1)
#define JS_PROP_ENUMERABLE    (1 << 2)
#define JS_PROP_C_W_E         (JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE | JS_PROP_ENUMERABLE)
#define JS_PROP_HAS_CONFIGURABLE (1 << 8)
#define JS_PROP_HAS_WRITABLE     (1 << 9)
#define JS_PROP_HAS_ENUMERABLE   (1 << 10)
#define JS_PROP_HAS_GET          (1 << 11)
#define JS_PROP_HAS_SET          (1 << 12)
#define JS_PROP_HAS_VALUE        (1 << 13)
#define JS_PROP_THROW            (1 << 14)

#define JS_EVAL_TYPE_GLOBAL   (0 << 0)

#define JS_GPN_STRING_MASK  (1 << 0)
#define JS_GPN_SYMBOL_MASK  (1 << 1)
#define JS_GPN_ENUM_ONLY    (1 << 4)

typedef JSValue JSCFunction(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
typedef JSValue JSCFunctionMagic(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
typedef JSValue JSCFunctionData(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValue *func_data);

typedef struct JSMemoryUsage {
    int64_t malloc_size, malloc_limit, memory_used_size;
    int64_t malloc_count;
    int64_t memory_used_count;
    int64_t atom_count, atom_size;
    int64_t str_count, str_size;
    int64_t obj_count, obj_size;
    int64_t prop_count, prop_size;
    int64_t shape_count, shape_size;
    int64_t js_func_count, js_func_size, js_func_code_size;
    int64_t js_func_pc2line_count, js_func_pc2line_size;
    int64_t c_func_count, array_count;
    int64_t fast_array_count, fast_array_elements;
    int64_t binary_object_count, binary_object_size;
} JSMemoryUsage;

typedef void JSClassFinalizer(JSRuntime *rt, JSValue val);
typedef void JSClassGCMark;   // unused by the runtime; V8 traces itself
typedef void JSClassCall;
typedef void JSClassExoticMethods;
typedef struct JSClassDef {
    const char *class_name;
    JSClassFinalizer *finalizer;
    JSClassGCMark *gc_mark;
    JSClassCall *call;
    JSClassExoticMethods *exotic;
} JSClassDef;

typedef struct JSPropertyEnum {
    JS_BOOL is_enumerable;
    JSAtom atom;
} JSPropertyEnum;

typedef void JSFreeArrayBufferDataFunc(JSRuntime *rt, void *opaque, void *ptr);
typedef void JSHostPromiseRejectionTracker(JSContext *ctx, JSValueConst promise,
                                           JSValueConst reason,
                                           JS_BOOL is_handled, void *opaque);

typedef enum JSTypedArrayEnum {
    JS_TYPED_ARRAY_UINT8C = 0,
    JS_TYPED_ARRAY_INT8,
    JS_TYPED_ARRAY_UINT8,
    JS_TYPED_ARRAY_INT16,
    JS_TYPED_ARRAY_UINT16,
    JS_TYPED_ARRAY_INT32,
    JS_TYPED_ARRAY_UINT32,
    JS_TYPED_ARRAY_BIG_INT64,
    JS_TYPED_ARRAY_BIG_UINT64,
    JS_TYPED_ARRAY_FLOAT16,
    JS_TYPED_ARRAY_FLOAT32,
    JS_TYPED_ARRAY_FLOAT64,
} JSTypedArrayEnum;

typedef enum JSCFunctionEnum {
    JS_CFUNC_generic,
    JS_CFUNC_generic_magic,
    JS_CFUNC_constructor,
    JS_CFUNC_constructor_magic,
    JS_CFUNC_constructor_or_func,
    JS_CFUNC_constructor_or_func_magic,
    JS_CFUNC_f_f,
    JS_CFUNC_f_f_f,
    JS_CFUNC_getter,
    JS_CFUNC_setter,
    JS_CFUNC_getter_magic,
    JS_CFUNC_setter_magic,
    JS_CFUNC_iterator_next,
} JSCFunctionEnum;

typedef union JSCFunctionType {
    JSCFunction *generic;
    JSValue (*generic_magic)(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
    JSCFunction *constructor;
    JSValue (*constructor_magic)(JSContext *ctx, JSValueConst new_target, int argc, JSValueConst *argv, int magic);
    JSCFunction *constructor_or_func;
    double (*f_f)(double);
    double (*f_f_f)(double, double);
    JSValue (*getter)(JSContext *ctx, JSValueConst this_val);
    JSValue (*setter)(JSContext *ctx, JSValueConst this_val, JSValueConst val);
    JSValue (*getter_magic)(JSContext *ctx, JSValueConst this_val, int magic);
    JSValue (*setter_magic)(JSContext *ctx, JSValueConst this_val, JSValueConst val, int magic);
    JSValue (*iterator_next)(JSContext *ctx, JSValueConst this_val,
                             int argc, JSValueConst *argv, int *pdone, int magic);
} JSCFunctionType;

typedef struct JSCFunctionListEntry {
    const char *name;
    uint8_t prop_flags;
    uint8_t def_type;
    int16_t magic;
    union {
        struct {
            uint8_t length;
            uint8_t cproto;
            JSCFunctionType cfunc;
        } func;
        struct {
            JSCFunctionType get;
            JSCFunctionType set;
        } getset;
        struct {
            const char *name;
            int base;
        } alias;
        struct {
            const struct JSCFunctionListEntry *tab;
            int len;
        } prop_list;
        const char *str;
        int32_t i32;
        int64_t i64;
        double f64;
    } u;
} JSCFunctionListEntry;

#define JS_DEF_CFUNC          0
#define JS_DEF_CGETSET        1
#define JS_DEF_CGETSET_MAGIC  2
#define JS_DEF_PROP_STRING    3
#define JS_DEF_PROP_INT32     4
#define JS_DEF_PROP_INT64     5
#define JS_DEF_PROP_DOUBLE    6
#define JS_DEF_PROP_UNDEFINED 7
#define JS_DEF_OBJECT         8
#define JS_DEF_ALIAS          9
#define JS_DEF_PROP_ATOM     10
#define JS_DEF_PROP_BOOL     11

#define JS_CFUNC_DEF(name, length, func1) { name, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE, JS_DEF_CFUNC, 0, .u = { .func = { length, JS_CFUNC_generic, { .generic = func1 } } } }
#define JS_CFUNC_MAGIC_DEF(name, length, func1, magic) { name, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE, JS_DEF_CFUNC, magic, .u = { .func = { length, JS_CFUNC_generic_magic, { .generic_magic = func1 } } } }
#define JS_CGETSET_DEF(name, fgetter, fsetter) { name, JS_PROP_CONFIGURABLE, JS_DEF_CGETSET, 0, .u = { .getset = { .get = { .getter = fgetter }, .set = { .setter = fsetter } } } }
#define JS_CGETSET_MAGIC_DEF(name, fgetter, fsetter, magic) { name, JS_PROP_CONFIGURABLE, JS_DEF_CGETSET_MAGIC, magic, .u = { .getset = { .get = { .getter_magic = fgetter }, .set = { .setter_magic = fsetter } } } }
#define JS_PROP_STRING_DEF(name, cstr, prop_flags) { name, prop_flags, JS_DEF_PROP_STRING, 0, .u = { .str = cstr } }
#define JS_PROP_INT32_DEF(name, val, prop_flags) { name, prop_flags, JS_DEF_PROP_INT32, 0, .u = { .i32 = val } }
#define JS_PROP_DOUBLE_DEF(name, val, prop_flags) { name, prop_flags, JS_DEF_PROP_DOUBLE, 0, .u = { .f64 = val } }
#define JS_PROP_UNDEFINED_DEF(name, prop_flags) { name, prop_flags, JS_DEF_PROP_UNDEFINED, 0, .u = { .i32 = 0 } }

// ---- inline value helpers -------------------------------------------------

void jsv8_slot_release(JSV8Slot *s);
JSValue jsv8_dup_local(JSValueConst v);
JS_BOOL jsv8_local_is(JSValueConst v, uint32_t kind);

static inline JSValue JS_DupValue(JSContext *, JSValueConst v)
{
    if (v.tag == JS_TAG_V8_REF) {
        ((JSV8Slot *)v.u.ptr)->rc++;
        return v;
    }
    if (v.tag == JS_TAG_V8_LOCAL) return jsv8_dup_local(v);
    return v;
}
// A slot whose count reaches zero stays valid until the next frame (the
// release runs in JS_ExecutePendingJob). QuickJS code often keeps using a
// value after handing it to a parent object, which is safe there because the
// parent holds the object; this keeps that idiom working.
static inline void JS_FreeValue(JSContext *, JSValue v)
{
    if (v.tag == JS_TAG_V8_REF) {
        JSV8Slot *s = (JSV8Slot *)v.u.ptr;
        if (s->rc > 0 && --s->rc == 0) jsv8_slot_release(s);
    }
}
static inline void JS_FreeValueRT(JSRuntime *, JSValue v) { JS_FreeValue(nullptr, v); }

static inline JS_BOOL jsv8_is(JSValueConst v, uint32_t kind)
{
    if (v.tag == JS_TAG_V8_REF) return (((JSV8Slot *)v.u.ptr)->kind & kind) != 0;
    if (v.tag == JS_TAG_V8_LOCAL) return jsv8_local_is(v, kind);
    return 0;
}
static inline JS_BOOL JS_IsException(JSValueConst v) { return v.tag == JS_TAG_EXCEPTION; }
static inline JS_BOOL JS_IsUndefined(JSValueConst v) { return v.tag == JS_TAG_UNDEFINED; }
static inline JS_BOOL JS_IsNull(JSValueConst v) { return v.tag == JS_TAG_NULL; }
static inline JS_BOOL JS_IsBool(JSValueConst v) { return v.tag == JS_TAG_BOOL; }
static inline JS_BOOL JS_IsNumber(JSValueConst v) { return v.tag == JS_TAG_INT || v.tag == JS_TAG_FLOAT64; }
static inline JS_BOOL JS_IsObject(JSValueConst v) { return jsv8_is(v, JSV8_KIND_OBJECT); }
static inline JS_BOOL JS_IsString(JSValueConst v) { return jsv8_is(v, JSV8_KIND_STRING); }
JS_BOOL JS_IsFunction(JSContext *ctx, JSValueConst val);
int JS_IsArray(JSContext *ctx, JSValueConst val);

static inline JSValue JS_NewBool(JSContext *, JS_BOOL val) { return JS_MKVAL(JS_TAG_BOOL, val != 0); }
static inline JSValue JS_NewInt32(JSContext *, int32_t val) { return JS_MKVAL(JS_TAG_INT, val); }
static inline JSValue JS_NewFloat64(JSContext *, double d)
{
    JSValue v;
    v.u.float64 = d;
    v.tag = JS_TAG_FLOAT64;
    return v;
}
static inline JSValue JS_NewInt64(JSContext *ctx, int64_t val)
{
    if (val == (int32_t)val) return JS_NewInt32(ctx, (int32_t)val);
    return JS_NewFloat64(ctx, (double)val);
}
static inline JSValue JS_NewUint32(JSContext *ctx, uint32_t val)
{
    if (val <= 0x7fffffff) return JS_NewInt32(ctx, (int32_t)val);
    return JS_NewFloat64(ctx, (double)val);
}

// ---- runtime / context ----------------------------------------------------

JSRuntime *JS_NewRuntime(void);
void JS_FreeRuntime(JSRuntime *rt);
void JS_SetMemoryLimit(JSRuntime *rt, size_t limit);
void JS_SetMaxStackSize(JSRuntime *rt, size_t stack_size);
void JS_RunGC(JSRuntime *rt);
/* HardRPG: total V8 GC time and count so far (minor = scavenge). */
#define JS_HRPG_HAS_GC_STATS 1
void JS_HrpgGcStats(uint64_t *minorUs, uint32_t *minorCount,
                    uint64_t *majorUs, uint32_t *majorCount);
void JS_ComputeMemoryUsage(JSRuntime *rt, JSMemoryUsage *s);
JSContext *JS_NewContext(JSRuntime *rt);
void JS_FreeContext(JSContext *s);
JSRuntime *JS_GetRuntime(JSContext *ctx);
void JS_SetContextOpaque(JSContext *ctx, void *opaque);
void *JS_GetContextOpaque(JSContext *ctx);
void JS_SetHostPromiseRejectionTracker(JSRuntime *rt, JSHostPromiseRejectionTracker *cb, void *opaque);
int JS_ExecutePendingJob(JSRuntime *rt, JSContext **pctx);

// ---- classes ---------------------------------------------------------------

JSClassID JS_NewClassID(JSClassID *pclass_id);
JSClassID JS_GetClassID(JSValue v);
int JS_NewClass(JSRuntime *rt, JSClassID class_id, const JSClassDef *class_def);
int JS_IsRegisteredClass(JSRuntime *rt, JSClassID class_id);
void JS_SetClassProto(JSContext *ctx, JSClassID class_id, JSValue obj);
JSValue JS_GetClassProto(JSContext *ctx, JSClassID class_id);
JSValue JS_NewObjectClass(JSContext *ctx, int class_id);
JSValue JS_NewObjectProtoClass(JSContext *ctx, JSValueConst proto, JSClassID class_id);
void JS_SetOpaque(JSValue obj, void *opaque);
void *JS_GetOpaque(JSValueConst obj, JSClassID class_id);

// ---- objects, properties ---------------------------------------------------

JSValue JS_NewObject(JSContext *ctx);
JSValue JS_NewArray(JSContext *ctx);
JSValue JS_NewError(JSContext *ctx);
JSValue JS_GetGlobalObject(JSContext *ctx);
JSAtom JS_NewAtom(JSContext *ctx, const char *str);
void JS_FreeAtom(JSContext *ctx, JSAtom v);
JSValue JS_GetProperty(JSContext *ctx, JSValueConst this_obj, JSAtom prop);
JSValue JS_GetPropertyStr(JSContext *ctx, JSValueConst this_obj, const char *prop);
JSValue JS_GetPropertyUint32(JSContext *ctx, JSValueConst this_obj, uint32_t idx);
int JS_SetPropertyStr(JSContext *ctx, JSValueConst this_obj, const char *prop, JSValue val);
int JS_SetPropertyUint32(JSContext *ctx, JSValueConst this_obj, uint32_t idx, JSValue val);
int JS_DefinePropertyValue(JSContext *ctx, JSValueConst this_obj, JSAtom prop, JSValue val, int flags);
int JS_DefinePropertyValueStr(JSContext *ctx, JSValueConst this_obj, const char *prop, JSValue val, int flags);
int JS_DefinePropertyGetSet(JSContext *ctx, JSValueConst this_obj, JSAtom prop,
                            JSValue getter, JSValue setter, int flags);
int JS_SetPropertyFunctionList(JSContext *ctx, JSValueConst obj,
                               const JSCFunctionListEntry *tab, int len);
int JS_SetConstructor(JSContext *ctx, JSValueConst func_obj, JSValueConst proto);
JS_BOOL JS_StrictEq(JSContext *ctx, JSValueConst op1, JSValueConst op2);

// ---- functions, calls -------------------------------------------------------

JSValue JS_NewCFunction2(JSContext *ctx, JSCFunction *func, const char *name,
                         int length, JSCFunctionEnum cproto, int magic);
static inline JSValue JS_NewCFunction(JSContext *ctx, JSCFunction *func, const char *name, int length)
{
    return JS_NewCFunction2(ctx, func, name, length, JS_CFUNC_generic, 0);
}
static inline JSValue JS_NewCFunctionMagic(JSContext *ctx, JSCFunctionMagic *func, const char *name,
                                           int length, JSCFunctionEnum cproto, int magic)
{
    JSCFunctionType ft;
    ft.generic_magic = func;
    return JS_NewCFunction2(ctx, ft.generic, name, length, cproto, magic);
}
JSValue JS_Call(JSContext *ctx, JSValueConst func_obj, JSValueConst this_obj,
                int argc, JSValueConst *argv);
JSValue JS_CallConstructor(JSContext *ctx, JSValueConst func_obj, int argc, JSValueConst *argv);
JSValue JS_Eval(JSContext *ctx, const char *input, size_t input_len,
                const char *filename, int eval_flags);
JSValue JS_ParseJSON(JSContext *ctx, const char *buf, size_t buf_len, const char *filename);
JSValue JS_NewPromiseCapability(JSContext *ctx, JSValue *resolving_funcs);

// ---- conversions, strings ---------------------------------------------------

int JS_ToBool(JSContext *ctx, JSValueConst val);
int JS_ToInt32(JSContext *ctx, int32_t *pres, JSValueConst val);
int JS_ToFloat64(JSContext *ctx, double *pres, JSValueConst val);
static inline int JS_ToUint32(JSContext *ctx, uint32_t *pres, JSValueConst val)
{
    return JS_ToInt32(ctx, (int32_t *)pres, val);
}
const char *JS_ToCStringLen2(JSContext *ctx, size_t *plen, JSValueConst val1, JS_BOOL cesu8);
static inline const char *JS_ToCStringLen(JSContext *ctx, size_t *plen, JSValueConst val1)
{
    return JS_ToCStringLen2(ctx, plen, val1, 0);
}
static inline const char *JS_ToCString(JSContext *ctx, JSValueConst val1)
{
    return JS_ToCStringLen2(ctx, nullptr, val1, 0);
}
void JS_FreeCString(JSContext *ctx, const char *ptr);
JSValue JS_NewStringLen(JSContext *ctx, const char *str1, size_t len1);
static inline JSValue JS_NewString(JSContext *ctx, const char *str)
{
    return JS_NewStringLen(ctx, str, strlen(str));
}

// ---- exceptions -------------------------------------------------------------

JSValue JS_Throw(JSContext *ctx, JSValue obj);
JSValue JS_GetException(JSContext *ctx);
JS_BOOL JS_HasException(JSContext *ctx);
JSValue __js_printf_like(2, 3) JS_ThrowTypeError(JSContext *ctx, const char *fmt, ...);
JSValue __js_printf_like(2, 3) JS_ThrowRangeError(JSContext *ctx, const char *fmt, ...);
JSValue __js_printf_like(2, 3) JS_ThrowInternalError(JSContext *ctx, const char *fmt, ...);
JSValue JS_ThrowOutOfMemory(JSContext *ctx);

// ---- binary data --------------------------------------------------------------

JSValue JS_NewArrayBuffer(JSContext *ctx, uint8_t *buf, size_t len,
                          JSFreeArrayBufferDataFunc *free_func, void *opaque,
                          JS_BOOL is_shared);
JSValue JS_NewArrayBufferCopy(JSContext *ctx, const uint8_t *buf, size_t len);
uint8_t *JS_GetArrayBuffer(JSContext *ctx, size_t *psize, JSValueConst obj);
JSValue JS_GetTypedArrayBuffer(JSContext *ctx, JSValueConst obj,
                               size_t *pbyte_offset, size_t *pbyte_length,
                               size_t *pbytes_per_element);
JSValue JS_NewTypedArray(JSContext *ctx, int argc, JSValueConst *argv,
                         JSTypedArrayEnum array_type);

// ---- V8-only extras -------------------------------------------------------------

// Flags for V8 (V8 syntax, e.g. "--single-threaded"); call before JS_NewRuntime.
void JS_V8_SetFlags(const char *flags);
// Native memory the GC should know about (canvas pixels, audio buffers).
void JS_V8_AdjustExternalMemory(JSContext *ctx, int64_t delta);
// Ask V8 to start an incremental GC (spread over the next frames) instead of
// a full one now.
void JS_V8_StartIncrementalGc(JSContext *ctx);
// Release slots freed since the last job pump now (normally once per frame).
// Only call where no freed value is used afterwards.
void JS_V8_FlushReleases(void);
// A string whose characters live in C memory (outside the JS heap limit).
JSValue JS_V8_NewExternalStringUtf8(JSContext *ctx, const char *str, size_t len);
void JS_V8_SetPumpBudgetUs(uint64_t us);
uint32_t JS_V8_PumpSaturatedCount(void);
// Up to 5 innermost JS frames as text, for diagnostics; returns its length.
int JS_V8_StackSummary(char *buf, int len);
// Total time and count of native class finalizers run so far.
void JS_HrpgFinalizerStats(uint64_t *us, uint32_t *count);
// Where the shim's own messages (uncaught microtask errors) go; default stderr.
void JS_V8_SetLogger(void (*log)(const char *msg));
// Single-file per-game V8 code cache pack: loads once at start of bootGame
// (optionally preloaded asynchronously during GL init), serves all scripts
// >= 4 KB from RAM with zero SD opens, serializes in RAM, and flushes in
// large chunks on a background thread once Scene_Boot completes.
void JS_V8_PreloadCodeCachePackAsync(const char *packKey);
void JS_V8_BeginCodeCachePack(const char *packKey);
void JS_V8_EndCodeCachePack(void);
void JS_V8_TriggerPendingCodeCacheFlush(void);
void JS_V8_WaitPendingCodeCacheFlush(void);
