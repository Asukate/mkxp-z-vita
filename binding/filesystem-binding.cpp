/*
 ** filesystem-binding.cpp
 **
 ** This file is part of mkxp.
 **
 ** Copyright (C) 2013 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
 **
 ** mkxp is free software: you can redistribute it and/or modify
 ** it under the terms of the GNU General Public License as published by
 ** the Free Software Foundation, either version 2 of the License, or
 ** (at your option) any later version.
 **
 ** mkxp is distributed in the hope that it will be useful,
 ** but WITHOUT ANY WARRANTY; without even the implied warranty of
 ** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 ** GNU General Public License for more details.
 **
 ** You should have received a copy of the GNU General Public License
 ** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "src/config.h"

#include "binding-util.h"

#include "filesystem.h"
#include "sharedstate.h"
#include "src/util/util.h"
#include "data-stream.h"
#include "asset_prefetch.h"
#include <climits>
#include <cstdio>
#include <cstring>
#include <vector>
#include <SDL_timer.h>

#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#endif

#if RAPI_FULL > 187
#include "ruby/encoding.h"
#include "ruby/intern.h"
#else
#include "intern.h"
#endif

#if RAPI_MAJOR >= 2
#include <ruby/thread.h>
#endif

static void fileIntFreeInstance(void *inst) {
    delete static_cast<DataStream *>(inst);
}

#if RAPI_FULL > 187
DEF_TYPE_CUSTOMFREE(FileInt, fileIntFreeInstance);
#else
DEF_ALLOCFUNC_CUSTOMFREE(FileInt, fileIntFreeInstance);
#endif

static VALUE fileIntForPath(const char *path, bool rubyExc) {
    VALUE klass = rb_const_get(rb_cObject, rb_intern("FileInt"));
    
    VALUE obj = rb_obj_alloc(klass);
    
    SDL_RWops *ops = SDL_AllocRW();
    
    try {
        shState->fileSystem().openReadRaw(*ops, path);
    } catch (const Exception &e) {
        SDL_FreeRW(ops);
        
        throw e;
    }

    /* A directory opens here but has no size. RGSS failed to open it with
     * an error games rescue; Pokemon Essentials v16/v17 relies on that for
     * empty autotile slots ("Graphics/Autotiles/"). */
    if (SDL_RWsize(ops) < 0) {
        SDL_RWclose(ops);
        SDL_FreeRW(ops);
        throw Exception(Exception::NoFileError, "%s", path);
    }
    
    DataStream *stream;
    try {
        stream = new DataStream(ops);
    } catch (...) {
        SDL_RWclose(ops);
        SDL_FreeRW(ops);
        throw;
    }
    setPrivateData(obj, stream);
    
    return obj;
}

#if RAPI_MAJOR >= 2
typedef struct {
    DataStream *stream;
    void *dst;
    int length;
    size_t result;
} fileIntReadCbArgs;

void call_RWread_cb(fileIntReadCbArgs *args) {
    args->result = args->stream->read(args->dst, args->length);
}
#endif

RB_METHOD(fileIntRead) {
    
    int length = -1;
    rb_get_args(argc, argv, "|i", &length RB_ARG_END);
    
    DataStream *stream = getPrivateData<DataStream>(self);
    if (stream->closed()) rb_raise(rb_eIOError, "closed stream");
    if (argc && length < 0) rb_raise(rb_eArgError, "negative length");
    
    if (length == -1) {
        Sint64 remaining = stream->remaining();
        if (remaining > INT_MAX)
            rb_raise(rb_eIOError, "invalid stream size");
        if (remaining < 0) {
            /* No size or position (an archive entry, a directory): read to
             * the end, as IO#read does. */
            std::string all;
            char chunk[32768];
            size_t got;
            while ((got = stream->read(chunk, sizeof(chunk))) > 0)
                all.append(chunk, got);
            return rb_str_new(all.data(), (long)all.size());
        }
        length = int(remaining);
    }
    
    if (length == 0)
        return rb_str_new("", 0);
    
    VALUE data = rb_str_new(0, length);
    
    
    
#if RAPI_MAJOR >= 2
    fileIntReadCbArgs cbargs {stream, RSTRING_PTR(data), length, 0};
    rb_thread_call_without_gvl([](void* args) -> void* {
        call_RWread_cb((fileIntReadCbArgs*)args);
        return 0;
    }, (void*)&cbargs, 0, 0);
    size_t count = cbargs.result;
#else
    size_t count = stream->read(RSTRING_PTR(data), length);
#endif
    rb_str_set_len(data, count);
    if (!count && argc) return Qnil;
    
    return data;
}

RB_METHOD(fileIntClose) {
    RB_UNUSED_PARAM;
    
    getPrivateData<DataStream>(self)->close();
    
    return Qnil;
}

RB_METHOD(fileIntGetByte) {
    RB_UNUSED_PARAM;
    
    DataStream *stream = getPrivateData<DataStream>(self);
    if (stream->closed()) rb_raise(rb_eIOError, "closed stream");
    int byte = stream->getByte();
    return byte >= 0 ? rb_fix_new(byte) : Qnil;
}

RB_METHOD(fileIntBinmode) {
    RB_UNUSED_PARAM;
    
    return self;
}

#if RAPI_FULL <= 187
RB_METHOD(fileIntPos) {
    DataStream *stream = getPrivateData<DataStream>(self);
    if (stream->closed()) rb_raise(rb_eIOError, "closed stream");
    long long pos = stream->position();
    return LL2NUM(pos);
}
#endif

/* A big data file, such as an RPG Maker map with hundreds of events, turns
 * into a million or more Ruby objects (Hylics map 28 is 7.5 MB on disk and
 * about 50 MB in memory). For such a file:
 * - Collect first. The map loaded before it is usually garbage already, but
 *   Ruby has not collected it yet and would grow the heap for the new
 *   objects first; on the Vita's fixed heap the two maps do not fit together.
 * - Pause the collector during the load. Nearly everything the load creates
 *   stays alive, so collections only re-mark the growing map (about 2 of
 *   the 6 seconds map 28 takes on the Vita).
 * - On the Vita, read the file into a kernel memory block instead of a Ruby
 *   string, so the heap never needs the whole file in one contiguous piece.
 *   Marshal copies every string it keeps, so the block is freed right after
 *   the load. */
static const Sint64 kLoadDataCollectBytes = 1024 * 1024;

struct BigLoad {
    VALUE data;
    bool gcPaused;
    Sint64 size; /* 0: a small file, left as Marshal made it */
#ifdef __vita__
    SceUID block;
#endif
};

/* Text repeated across a big data file shares one buffer (issue 51).
 * Event lists repeat the same script lines, comments and picture calls
 * thousands of times, and Marshal makes a separate heap copy of each:
 * Vitamin Quest 2ND's 27 MB CommonEvents.rvdata2 holds 13 MB of text in
 * 322 K heap strings, only 5.6 MB of it distinct. After the load, every
 * plain String with the same bytes and encoding as an earlier one is made a
 * copy-on-write share of it (String#replace semantics), so its own buffer is
 * freed. Objects stay distinct and writable: a game that changes one gets a
 * private copy at that moment, exactly as with any shared Ruby string.
 * Runs while the collector is paused, so the table needs no marking. The
 * walk is bounded by the file size, so a cyclic structure cannot keep it
 * going. */
namespace {
/* Scratch memory for the pass: a kernel block on the Vita, so the table
 * neither needs nor fragments the heap the load just filled. */
struct LoadTextScratch {
    void *ptr = nullptr;
#ifdef __vita__
    SceUID block = -1;
#endif
    bool alloc(size_t bytes) {
#ifdef __vita__
        const SceSize whole = (SceSize(bytes) + 4095u) & ~4095u;
        block = sceKernelAllocMemBlock("hardrpg_text_share", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, whole, NULL);
        if (block >= 0 && sceKernelGetMemBlockBase(block, &ptr) >= 0 && ptr) {
            memset(ptr, 0, bytes);
            return true;
        }
        if (block >= 0)
            sceKernelFreeMemBlock(block);
        block = -1;
#endif
        ptr = calloc(1, bytes);
        return ptr != nullptr;
    }
    void release() {
#ifdef __vita__
        if (block >= 0) {
            sceKernelFreeMemBlock(block);
            block = -1;
            ptr = nullptr;
            return;
        }
#endif
        free(ptr);
        ptr = nullptr;
    }
};
struct LoadTextSlot {
    uint32_t hash; /* 0: empty */
    VALUE str;
};
struct LoadTextShare {
    LoadTextScratch mem;
    LoadTextSlot *slots = nullptr;
    size_t mask = 0, used = 0;
    long long budget = 0;
    size_t shared = 0, sharedBytes = 0;
    bool full = false; /* no memory for a bigger table: stop sharing */
    struct Frame { VALUE v; long at; int depth; };
    Frame stack[256];
    int top = 0;

    static uint32_t hashOf(const char *p, long len, int enc) {
        uint32_t h = 2166136261u ^ uint32_t(enc);
        for (long i = 0; i < len; ++i)
            h = (h ^ uint8_t(p[i])) * 16777619u;
        return h ? h : 1;
    }
    bool grow() {
        const size_t cap = slots ? (mask + 1) * 2 : 65536;
        LoadTextScratch next;
        if (!next.alloc(cap * sizeof(LoadTextSlot)))
            return false;
        LoadTextSlot *fresh = static_cast<LoadTextSlot *>(next.ptr);
        for (size_t i = 0; slots && i <= mask; ++i) {
            if (!slots[i].hash)
                continue;
            size_t j = slots[i].hash & (cap - 1);
            while (fresh[j].hash)
                j = (j + 1) & (cap - 1);
            fresh[j] = slots[i];
        }
        mem.release();
        mem = next;
        slots = fresh;
        mask = cap - 1;
        return true;
    }
    void text(VALUE s) {
        if (full || RBASIC_CLASS(s) != rb_cString || RB_OBJ_FROZEN_RAW(s) ||
            !RB_FL_TEST_RAW(s, RSTRING_NOEMBED))
            return;
        const char *p = RSTRING_PTR(s);
        const long len = RSTRING_LEN(s);
        const int enc = rb_enc_get_index(s);
        const uint32_t h = hashOf(p, len, enc);
        size_t i = h & mask;
        for (; slots[i].hash; i = (i + 1) & mask) {
            if (slots[i].hash != h)
                continue;
            VALUE first = slots[i].str;
            if (RSTRING_LEN(first) != len || rb_enc_get_index(first) != enc ||
                memcmp(RSTRING_PTR(first), p, size_t(len)))
                continue;
            if (first == s || RSTRING_PTR(first) == p)
                return;
            sharedBytes += size_t(len);
            ++shared;
            /* The first string becomes a share of a frozen root holding its
             * buffer, and this one a share of that root. */
            rb_str_replace(s, first);
            return;
        }
        if ((used + 1) * 10 > (mask + 1) * 7) {
            if (!grow()) {
                full = true;
                return;
            }
            for (i = h & mask; slots[i].hash; i = (i + 1) & mask) {}
        }
        slots[i].hash = h;
        slots[i].str = s;
        ++used;
    }
    void push(VALUE v, int depth) {
        if (RB_SPECIAL_CONST_P(v) || --budget < 0)
            return;
        switch (RB_BUILTIN_TYPE(v)) {
        case T_STRING:
            text(v);
            break;
        case T_ARRAY: case T_HASH: case T_OBJECT:
            /* Deeper than RPG Maker data ever goes: left as loaded. */
            if (top < int(sizeof(stack) / sizeof(stack[0])))
                stack[top++] = Frame{v, 0, depth};
            break;
        default:
            break;
        }
    }
    static int ivar(ID, VALUE v, st_data_t arg) {
        auto *self = reinterpret_cast<LoadTextShare *>(arg);
        self->push(v, self->current + 1);
        return ST_CONTINUE;
    }
    static int pair(VALUE k, VALUE v, VALUE arg) {
        auto *self = reinterpret_cast<LoadTextShare *>(arg);
        (void)k; /* Hash keys are frozen copies; leave them. */
        self->push(v, self->current + 1);
        return ST_CONTINUE;
    }
    int current = 0;
    void run(VALUE root) {
        if (!grow())
            return;
        push(root, 0);
        while (top > 0 && budget >= 0) {
            Frame &f = stack[top - 1];
            current = f.depth;
            if (RB_BUILTIN_TYPE(f.v) == T_ARRAY) {
                /* One element at a time: a 500 K element list needs no
                 * stack of its own. */
                if (f.at >= RARRAY_LEN(f.v)) {
                    --top;
                    continue;
                }
                VALUE e = RARRAY_AREF(f.v, f.at++);
                push(e, current + 1);
                continue;
            }
            /* Objects and hashes: their few members go on the stack in
             * place of the container. */
            VALUE v = f.v;
            --top;
            if (RB_BUILTIN_TYPE(v) == T_HASH)
                rb_hash_foreach(v, pair, reinterpret_cast<VALUE>(this));
            else
                rb_ivar_foreach(v, ivar, reinterpret_cast<st_data_t>(this));
        }
        mem.release();
    }
};
size_t g_loadTextShared = 0, g_loadTextSharedBytes = 0;
}

static VALUE fileIntShareText(VALUE arg) {
    const VALUE *v = reinterpret_cast<const VALUE *>(arg);
    LoadTextShare share;
    share.budget = (long long)NUM2LL(v[1]) + 1024;
    share.run(v[0]);
    g_loadTextShared += share.shared;
    g_loadTextSharedBytes += share.sharedBytes;
    return Qnil;
}

static VALUE fileIntMarshalLoad(VALUE arg) {
    BigLoad *load = reinterpret_cast<BigLoad *>(arg);
    VALUE data = load->data;
    VALUE marsh = rb_const_get(rb_cObject, rb_intern("Marshal"));
    VALUE result = rb_funcall2(marsh, rb_intern("load"), 1, &data);
#ifdef __vita__
    /* A game may replace Marshal.load with one that hands back the data
     * itself (Pokemon Essentials reads non-Marshal files from its archive
     * that way, e.g. Uranium's 1.4 MB messages.dat). The block is freed after
     * the load, so a result still in it is copied out first. */
    if (load->block >= 0 && RB_TYPE_P(result, T_STRING)) {
        const char *base = RSTRING_PTR(data);
        const char *at = RSTRING_PTR(result);
        if (at >= base && at < base + RSTRING_LEN(data)) {
            VALUE copy = rb_str_new(at, RSTRING_LEN(result));
            rb_enc_copy(copy, result);
            result = copy;
        }
    }
#endif
    if (load->size > 0) {
        const uint64_t from = SDL_GetPerformanceCounter();
        const size_t before = g_loadTextShared, beforeBytes = g_loadTextSharedBytes;
        VALUE args[2] = {result, LL2NUM((long long)load->size)};
        fileIntShareText(reinterpret_cast<VALUE>(args));
        RB_GC_GUARD(result);
        std::fprintf(stderr, "load_data: %lld bytes, %u repeated strings share text (%u KB) in %u ms\n",
                     (long long)load->size, unsigned(g_loadTextShared - before),
                     unsigned((g_loadTextSharedBytes - beforeBytes) >> 10),
                     unsigned((SDL_GetPerformanceCounter() - from) * 1000 / SDL_GetPerformanceFrequency()));
    }
    return result;
}
static VALUE fileIntEndBigLoad(VALUE arg) {
    BigLoad *load = reinterpret_cast<BigLoad *>(arg);
    if (load->gcPaused)
        rb_gc_enable();
#ifdef __vita__
    if (load->block >= 0) {
        /* Nothing may read the block once it is freed. */
        rb_str_set_len(load->data, 0);
        sceKernelFreeMemBlock(load->block);
    }
#endif
    return Qnil;
}

#ifdef __vita__
static SceUID fileIntReadBlock(DataStream *stream, Sint64 size, VALUE *data) {
    const SceSize whole = (SceSize(size) + 4095u) & ~4095u;
    SceUID block = sceKernelAllocMemBlock("hardrpg_load_data", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, whole, NULL);
    void *base = NULL;
    if (block < 0)
        return block;
    if (sceKernelGetMemBlockBase(block, &base) < 0 || !base) {
        sceKernelFreeMemBlock(block);
        return -1;
    }
    /* Once reading has started, the plain path can no longer read the whole file. */
    if (stream->read(base, size_t(size)) != size_t(size)) {
        sceKernelFreeMemBlock(block);
        rb_raise(rb_eIOError, "short read of a %lld byte data file", (long long)size);
    }
    VALUE args[2] = {reinterpret_cast<VALUE>(base), VALUE(size)};
    int state = 0;
    *data = rb_protect([](VALUE a) -> VALUE {
        const VALUE *v = reinterpret_cast<const VALUE *>(a);
        return rb_str_new_static(reinterpret_cast<const char *>(v[0]), long(v[1]));
    }, reinterpret_cast<VALUE>(args), &state);
    if (state) {
        sceKernelFreeMemBlock(block);
        rb_jump_tag(state);
    }
    return block;
}
#endif

static VALUE fileIntLoad(VALUE port) {
    DataStream *stream = getPrivateData<DataStream>(port);
    Sint64 size = stream->remaining();
    BigLoad load;
    load.gcPaused = false;
    load.size = 0;
#ifdef __vita__
    load.block = -1;
#endif
    if (size < kLoadDataCollectBytes) {
        load.data = fileIntRead(0, nullptr, port);
        return fileIntMarshalLoad(reinterpret_cast<VALUE>(&load));
    }
    rb_gc_start();
    load.size = size;
#ifdef __vita__
    if (size <= INT_MAX)
        load.block = fileIntReadBlock(stream, size, &load.data);
    if (load.block < 0)
#endif
        load.data = fileIntRead(0, nullptr, port);
    load.gcPaused = !RTEST(rb_gc_disable());
    VALUE result = rb_ensure(fileIntMarshalLoad, reinterpret_cast<VALUE>(&load),
                             fileIntEndBigLoad, reinterpret_cast<VALUE>(&load));
    RB_GC_GUARD(load.data);
    return result;
}
static VALUE fileIntRaw(VALUE port) {
    return fileIntRead(0, nullptr, port);
}
static VALUE fileIntEnsureClose(VALUE port) {
    return fileIntClose(0, nullptr, port);
}
static VALUE fileIntEnsureCloseRelease(VALUE port) {
    AssetPrefetch::releaseWorker();
    return fileIntClose(0, nullptr, port);
}
VALUE kernelLoadDataInt(const char *filename, bool rubyExc, bool raw) {
    VALUE port = fileIntForPath(filename, rubyExc);
    if (raw)
        return rb_ensure(fileIntRaw, port, fileIntEnsureClose, port);
    /* The prefetch worker starts nothing new while the game loads data (see holdWorker). */
    AssetPrefetch::holdWorker();
    return rb_ensure(fileIntLoad, port, fileIntEnsureCloseRelease, port);
}

RB_METHOD_GUARD(kernelLoadData) {
    RB_UNUSED_PARAM;
    
    VALUE filename;
    VALUE raw;
    rb_scan_args(argc, argv, "11", &filename, &raw);
    SafeStringValue(filename);
    
    bool rawv;
    rb_bool_arg(raw, &rawv);
    return kernelLoadDataInt(RSTRING_PTR(filename), true, rawv);
}
RB_METHOD_GUARD_END

RB_METHOD(kernelSaveData) {
    RB_UNUSED_PARAM;
    
    VALUE obj;
    VALUE filename;
    
    rb_get_args(argc, argv, "oS", &obj, &filename RB_ARG_END);
    
    VALUE file = rb_file_open_str(filename, "wb");
    
    VALUE marsh = rb_const_get(rb_cObject, rb_intern("Marshal"));
    
    VALUE v[] = {obj, file};
    rb_funcall2(marsh, rb_intern("dump"), ARRAY_SIZE(v), v);
    
    rb_io_close(file);
    
    return Qnil;
}
#if RAPI_FULL > 187
#if RAPI_FULL < 270
static VALUE stringForceUTF8(VALUE arg)
#else
static VALUE stringForceUTF8(RB_BLOCK_CALL_FUNC_ARGLIST(arg, callback_arg))
#endif
{
    if (RB_TYPE_P(arg, RUBY_T_STRING) && ENCODING_IS_ASCII8BIT(arg))
        rb_enc_associate_index(arg, rb_utf8_encindex());
    
    return arg;
}

#if RAPI_FULL < 270
static VALUE customProc(VALUE arg, VALUE proc) {
    VALUE obj = stringForceUTF8(arg);
    obj = rb_funcall2(proc, rb_intern("call"), 1, &obj);
    
    return obj;
}
#endif

#if RAPI_FULL >= 270
static VALUE marshalUTF8Call(VALUE, VALUE arg)
{
    if (RB_TYPE_P(arg, RUBY_T_STRING) && ENCODING_IS_ASCII8BIT(arg))
        rb_enc_associate_index(arg, rb_utf8_encindex());
    return arg;
}
#endif

RB_METHOD(_marshalLoad) {
    RB_UNUSED_PARAM;
#if RAPI_FULL < 270
    VALUE port, proc = Qnil;
    rb_get_args(argc, argv, "o|o", &port, &proc RB_ARG_END);
#else
    VALUE port;
    rb_get_args(argc, argv, "o", &port RB_ARG_END);
#endif
    
    VALUE utf8Proc;
#if RAPI_FULL < 270
    if (NIL_P(proc))
        
        utf8Proc = rb_proc_new(RUBY_METHOD_FUNC(stringForceUTF8), Qnil);
    else
        utf8Proc = rb_proc_new(RUBY_METHOD_FUNC(customProc), proc);
#else
    /* Not a Proc: Marshal calls `call` once per loaded object, and RGSS1/2 games get a Ruby
     * Proc#call wrapper (HardRPGProcReturn, legacy_ruby_compat.rb) that made each of those calls
     * a Ruby method with a rescue (Pokemon Uranium: 5 s to load its battle animations). Marshal
     * takes any object that answers `call`; this one is C all the way. */
    static VALUE utf8Caller = Qnil;
    if (NIL_P(utf8Caller)) {
        VALUE k = rb_define_class_under(rb_cObject, "HardRPGMarshalUTF8", rb_cObject);
        rb_define_method(k, "call", RUBY_METHOD_FUNC(marshalUTF8Call), 1);
        utf8Caller = rb_obj_alloc(k);
        rb_gc_register_mark_object(utf8Caller);
    }
    utf8Proc = utf8Caller;
#endif
    
    VALUE marsh = rb_const_get(rb_cObject, rb_intern("Marshal"));
    
    VALUE v[] = {port, utf8Proc};
    return rb_funcall2(marsh, rb_intern("_mkxp_load_alias"), ARRAY_SIZE(v), v);
}
#endif

void fileIntBindingInit() {
    VALUE klass = rb_define_class("FileInt", rb_cIO);
#if RAPI_FULL > 187
    rb_define_alloc_func(klass, classAllocate<&FileIntType>);
#else
    rb_define_alloc_func(klass, FileIntAllocate);
#endif
    
    _rb_define_method(klass, "read", fileIntRead);
    _rb_define_method(klass, "getbyte", fileIntGetByte);
#if RAPI_FULL <= 187
    // Ruby doesn't see this as an initialized stream,
    // so either that has to be fixed or necessary
    // IO functions have to be overridden
    rb_define_alias(klass, "getc", "getbyte");
    _rb_define_method(klass, "pos", fileIntPos);
#endif
    _rb_define_method(klass, "binmode", fileIntBinmode);
    _rb_define_method(klass, "close", fileIntClose);
    
    _rb_define_module_function(rb_mKernel, "load_data", kernelLoadData);
    _rb_define_module_function(rb_mKernel, "save_data", kernelSaveData);
    
#if RAPI_FULL > 187
    /* We overload the built-in 'Marshal::load()' function to silently
     * insert our utf8proc that ensures all read strings will be
     * UTF-8 encoded */
    VALUE marsh = rb_const_get(rb_cObject, rb_intern("Marshal"));
    rb_define_alias(rb_singleton_class(marsh), "_mkxp_load_alias", "load");
    _rb_define_module_function(marsh, "load", _marshalLoad);
#endif
}
