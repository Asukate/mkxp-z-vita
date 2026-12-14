#include "frame_profile.h"
/*
** binding-util.cpp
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

#include "binding-util.h"
#include "bitmap.h"

#include "exception.h"
#include "sharedstate.h"
#include "src/util/util.h"

#include <assert.h>
#include <stdarg.h>
#include <string.h>

#ifdef __vita__
#include "asset_prefetch.h"
#include "vita_error_report.h"
#include <malloc.h>

/* The game's image cache (VX/VX Ace `Cache`, XP `RPG::Cache`) keeps every
 * picture, face, battler and tileset it ever loaded, as live Bitmaps the
 * collector cannot touch. On a PC that is harmless; here a long session
 * fills graphics memory with images last shown an hour ago (issue 4: 144
 * entries, then a 640x480 texture at a battle start had nowhere to go).
 *
 * Forget the cached references, as the games' own Cache.clear does (BLACK
 * SOULS II calls it on every bonfire warp): bitmaps still in use stay alive
 * through their sprites and windows, the rest become collectable, and the
 * next request loads the file again. Bitmaps are never disposed here. The
 * game's Cache.clear itself is not called, since some games redefine it to
 * dispose. Returns the number of entries released. */
static VALUE vitaReleaseImageCacheBody(VALUE)
{
  const ID cacheIvars[] = {
    rb_intern("@cache"),
    rb_intern("@chs_materials"),
    rb_intern("@parts_cache")
  };
  VALUE owners[2] = {Qnil, Qnil};
  if (rb_const_defined(rb_cObject, rb_intern("Cache")))
    owners[0] = rb_const_get(rb_cObject, rb_intern("Cache"));
  if (rb_const_defined(rb_cObject, rb_intern("RPG"))) {
    VALUE rpg = rb_const_get(rb_cObject, rb_intern("RPG"));
    if ((RB_TYPE_P(rpg, T_MODULE) || RB_TYPE_P(rpg, T_CLASS)) &&
        rb_const_defined_at(rpg, rb_intern("Cache")))
      owners[1] = rb_const_get_at(rpg, rb_intern("Cache"));
  }
  long released = 0;
  for (VALUE owner : owners) {
    if (!(RB_TYPE_P(owner, T_MODULE) || RB_TYPE_P(owner, T_CLASS)))
      continue;
    for (ID cacheIvar : cacheIvars) {
      if (!RTEST(rb_ivar_defined(owner, cacheIvar)))
        continue;
      VALUE cache = rb_ivar_get(owner, cacheIvar);
      if (!RB_TYPE_P(cache, T_HASH) || OBJ_FROZEN(cache))
        continue;
      released += RHASH_SIZE(cache);
      rb_hash_clear(cache);
    }
  }
  return LONG2NUM(released);
}

/* Same call rules as vitaGpuPressureSafePoint. Never raises. */
long vitaReleaseGameImageCache()
{
  int state = 0;
  VALUE released = rb_protect(vitaReleaseImageCacheBody, Qnil, &state);
  if (state) {
    rb_set_errinfo(Qnil);
    return 0;
  }
  const long count = NUM2LONG(released);
  if (count > 0)
    vitaErrorMemoryEvent("image-cache-released", "Cache");
  return count;
}
#endif

#ifdef __vita__
/* Ruby's collector cannot see bitmap pixels: a dropped Bitmap is a few bytes of Ruby heap holding
 * up to megabytes. Games that make bitmaps every frame and never dispose them (Pokemon Uranium's
 * battlers: two clones and a skewed shadow per Pokemon per frame, ~1.4 MB a frame) then outgrow
 * memory before Ruby collects. Tell Ruby the bytes, as a C extension does with
 * rb_gc_adjust_memory_usage: its malloc limit then starts the usual (minor) collections. Done only
 * at a safe point, never from the allocator itself. */
extern "C" uint32_t vitaPixelBlockBytes(void); /* SDL shim, lock-free */
/* Pokemon Essentials games only (essentials-natives.cpp); other games keep Ruby's own pacing. */
extern "C" volatile int vitaEssentialsMemory;
static unsigned long long g_bitmapBytesPending = 0;
#include <psp2/kernel/processmgr.h>
/* Why the pressure check collected, and what it cost (stats line, probes). */
static struct { unsigned low, deep, cpu, block, minor, parkSaved, deepWhy; double lowMs, deepMs, cpuMs, blockMs, minorMs; } g_pgc;
const char *vitaPressureGcStats()
{
  static char line[256];
  snprintf(line, sizeof line,
           "pgc_low=%u/%.0fms pgc_deep=%u/%.0fms pgc_cpu=%u/%.0fms pgc_block=%u/%.0fms pgc_minor=%u/%.0fms pgc_park_saved=%u pgc_deep_why=%u",
           g_pgc.low, g_pgc.lowMs, g_pgc.deep, g_pgc.deepMs, g_pgc.cpu, g_pgc.cpuMs, g_pgc.block, g_pgc.blockMs,
           g_pgc.minor, g_pgc.minorMs, g_pgc.parkSaved, g_pgc.deepWhy);
  return line;
}
static double pgcMs(uint64_t t0) { return (sceKernelGetProcessTimeWide() - t0) / 1000.0; }
void vitaNoteBitmapBytes(unsigned long long bytes) { g_bitmapBytesPending += bytes; }
static VALUE vitaReportBitmapBytesBody(VALUE bytes)
{
  rb_gc_adjust_memory_usage((ssize_t)NUM2LL(bytes));
  return Qnil;
}
/* A minor collection: dropped bitmaps made every frame are young, so this frees them cheaply. */
static VALUE vitaMinorCollect(VALUE)
{
  static VALUE opts = Qnil;
  if (NIL_P(opts)) {
    opts = rb_hash_new();
    rb_hash_aset(opts, ID2SYM(rb_intern("full_mark")), Qfalse);
    rb_hash_aset(opts, ID2SYM(rb_intern("immediate_sweep")), Qtrue);
    rb_gc_register_mark_object(opts);
  }
  return rb_funcallv_kw(rb_mGC, rb_intern("start"), 1, &opts, RB_PASS_KEYWORDS);
}
static bool vitaReportBitmapBytes()
{
  if (!vitaEssentialsMemory) {
    g_bitmapBytesPending = 0;
    return true;
  }
  if (g_bitmapBytesPending < 256u * 1024) return true;
  const unsigned long long bytes = g_bitmapBytesPending;
  g_bitmapBytesPending = 0;
  int state = 0;
  rb_protect(vitaReportBitmapBytesBody, LL2NUM((long long)bytes), &state);
  if (state) rb_jump_tag(state);
  return true;
}
#endif

#if defined(__vita__) && !defined(MKXPZ_VITA_DIAGNOSTICS)
#include <vitaGL.h>
#include <psp2/kernel/processmgr.h>

static VALUE vitaPressureCollect(VALUE) { return rb_gc_start(); }
static VALUE vitaPressureCollectDeep(VALUE)
{
  /* Not reclaimMemory: it moves CPU bitmaps onto the GPU, which is short. */
  GFX_LOCK;
  /* Images the game's cache and GC let go of now must really be freed, not
   * kept for reuse; the caller turns reuse back on. */
  Bitmap::suspendImageReuse(true);
  Bitmap::releaseRecreatableMemory();
  GFX_UNLOCK;
  vitaReleaseGameImageCache();
  return rb_gc_start();
}

/* Graphics memory is invisible to Ruby's collector: a Bitmap is a few bytes
 * of Ruby heap holding megabytes of texture storage. Games routinely drop
 * bitmaps without disposing them (a sprite's dispose leaves its bitmap), so
 * the texture pools can run dry long before Ruby decides to collect. Collect
 * when the pools run low and have shrunk measurably since the last pass.
 *
 * Called only at Ruby C-method entry, before native pointers, GFX_LOCK or
 * drop_gvl_guard. Never collect from an upload, finalizer or allocator. */
void vitaGpuPressureSafePoint(const char *phase)
{
  static const size_t lowWater = 24u * 1024 * 1024;
  static const size_t step = 8u * 1024 * 1024;
  static const size_t exhausted = 2u * 1024 * 1024;
  static bool collecting = false;
  static size_t ceiling = 0; /* most free memory seen since the last pass */
  static unsigned int creations = 0;
  static uint64_t lastUs = 0;
  static unsigned int frames = 0;
  if (collecting) return;
  vitaReportBitmapBytes();
  /* Last resort, used rarely: when a plain collection cannot lift the
   * pools, release the game's image cache too (see above). Also right after
   * a bitmap had to be skipped mid-draw for lack of memory. */
  static const size_t cacheFloor = 12u * 1024 * 1024;
  static uint64_t lastDeepUs = 0;
  /* A game that simply needs most of the memory must not reload its cache
   * every few seconds: each release that left the pools low doubles the
   * wait, up to 80 s; pools well above the floor reset it. */
  static uint64_t deepIntervalUs = 10000000;
  static size_t heapUsedAfterDeep = 0;
  const bool skipped = Bitmap::takeReclaimRequest();
  if (phase[0] == 'b' || (phase[0] == 'g' && !(frames & 7))) {
    if (vitaPixelBlockBytes() >= 40u * 1024 * 1024)
      AssetPrefetch::trimImages();
  }
  if (skipped || (phase[0] == 'g' && !(frames & 7))) {
    const size_t poolFree = vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
    const bool blockPressure = vitaPixelBlockBytes() >= 46u * 1024 * 1024;
    bool heapPressure = false;
    if (!(frames & 63)) {
      const struct mallinfo heap = mallinfo();
      const size_t used = static_cast<size_t>(heap.uordblks);
      if (used < heapUsedAfterDeep)
        heapUsedAfterDeep = used;
      /* Used alone is not pressure: LonaRPG runs at 78 MB used with 36 MB of
       * the heap still free, and releasing its image cache there cost a
       * one-second collection plus two seconds of reloads on menu close. */
      heapPressure = used >= 76u * 1024 * 1024 &&
                     static_cast<size_t>(heap.fordblks) < 24u * 1024 * 1024 &&
                     (lastDeepUs == 0 || used >= heapUsedAfterDeep + 8u * 1024 * 1024);
    }
    const uint64_t nowUs = sceKernelGetProcessTimeWide();
    if (poolFree >= cacheFloor + step && !blockPressure && !heapPressure)
      deepIntervalUs = 10000000;
    if (skipped || ((poolFree < cacheFloor || blockPressure || heapPressure) &&
                    nowUs - lastDeepUs >= deepIntervalUs)) {
      /* Pools low only: idle file images can be parked (kept in RAM,
       * restored on use) in milliseconds; a full collection of a large game
       * takes about a second and releasing the game's cache reloads every
       * image it shows next. */
      if (!skipped && !blockPressure && !heapPressure && poolFree < cacheFloor) {
        GFX_LOCK;
        Bitmap::parkForRoom(cacheFloor + step, 30);
        GFX_UNLOCK;
        if (vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM) >= cacheFloor) {
          ++g_pgc.parkSaved;
          return;
        }
      }
      if (!skipped && lastDeepUs && deepIntervalUs < 80000000)
        deepIntervalUs *= 2;
      collecting = true;
      int state = 0;
      const uint64_t t0 = sceKernelGetProcessTimeWide();
      rb_protect(vitaPressureCollectDeep, Qnil, &state);
      g_pgc.deepWhy |= (skipped ? 1 : 0) | (poolFree < cacheFloor ? 2 : 0) | (blockPressure ? 4 : 0) | (heapPressure ? 8 : 0);
      ++g_pgc.deep; g_pgc.deepMs += pgcMs(t0);
      Bitmap::suspendImageReuse(false);
      collecting = false;
      lastDeepUs = lastUs = sceKernelGetProcessTimeWide();
      ceiling = vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
      heapUsedAfterDeep = static_cast<size_t>(mallinfo().uordblks);
      creations = 0;
      if (state) rb_jump_tag(state);
      return;
    }
  }
  /* Reading the pool figures walks both allocators, so they are sampled on
   * every eighth frame and every fourth bitmap creation, not on each call. */
  if (phase[0] == 'b') {
    ++creations;
    /* CPU-composed bitmaps live in the C heap, which the pool figures below
     * do not see. Collect dropped ones before their budget fills. */
    /* A collection only helps if dropped bitmaps piled up since the last
     * one; a scene that simply keeps many live bitmaps must not pay for a
     * full collection every few seconds. */
    static size_t cpuAfterCollect = 0;
    /* Pixels piling up fast (a game cloning bitmaps every frame): a minor collection every 12 MB
     * of growth, at most four a second. Ruby's own malloc limit lets 32 MB pile up, more than the
     * memory left beside a large game. */
    static size_t cpuAfterMinor = 0;
    static uint64_t lastMinorUs = 0;
    if (Bitmap::cpuPixelBytes() < cpuAfterMinor)
      cpuAfterMinor = Bitmap::cpuPixelBytes();
    /* The kernel pixel blocks (VITA_BLOCK_BUDGET, 56 MB) filling up: past the budget new pixel
     * buffers go to the C heap and fragment it until Ruby cannot get a heap page (Uranium battle,
     * out-of-memory). Collect before that: minor first, a full one if that freed too little. */
    const uint32_t blockBytes = vitaPixelBlockBytes();
    const uint64_t nowUs = sceKernelGetProcessTimeWide();
    if (vitaEssentialsMemory && blockBytes >= 44u * 1024 * 1024 && nowUs - lastMinorUs >= 250000) {
      static uint64_t lastFullUs = 0;
      collecting = true;
      int state = 0;
      uint64_t t0 = sceKernelGetProcessTimeWide();
      rb_protect(vitaMinorCollect, Qnil, &state);
      ++g_pgc.minor; g_pgc.minorMs += pgcMs(t0);
      if (!state && vitaPixelBlockBytes() >= 40u * 1024 * 1024 && nowUs - lastFullUs >= 1000000) {
        t0 = sceKernelGetProcessTimeWide();
        rb_protect(vitaPressureCollect, Qnil, &state);
        ++g_pgc.block; g_pgc.blockMs += pgcMs(t0);
        lastFullUs = sceKernelGetProcessTimeWide();
      }
      collecting = false;
      cpuAfterMinor = Bitmap::cpuPixelBytes();
      lastMinorUs = sceKernelGetProcessTimeWide();
      if (state) rb_set_errinfo(Qnil);
      return;
    }
    if (vitaEssentialsMemory && Bitmap::cpuPixelBytes() >= cpuAfterMinor + 12u * 1024 * 1024 &&
        nowUs - lastMinorUs >= 250000) {
      collecting = true;
      int state = 0;
      const uint64_t t0 = sceKernelGetProcessTimeWide();
      rb_protect(vitaMinorCollect, Qnil, &state);
      ++g_pgc.minor; g_pgc.minorMs += pgcMs(t0);
      collecting = false;
      cpuAfterMinor = Bitmap::cpuPixelBytes();
      lastMinorUs = sceKernelGetProcessTimeWide();
      /* A collection that could not run must not fail the bitmap being made. */
      if (state) rb_set_errinfo(Qnil);
      return;
    }
    if (Bitmap::cpuPixelsNearBudget() &&
        Bitmap::cpuPixelBytes() >= cpuAfterCollect + 8u * 1024 * 1024 &&
        sceKernelGetProcessTimeWide() - lastUs >= 2000000) {
      collecting = true;
      int state = 0;
      const uint64_t t0 = sceKernelGetProcessTimeWide();
      rb_protect(vitaPressureCollect, Qnil, &state);
      ++g_pgc.cpu; g_pgc.cpuMs += pgcMs(t0);
      collecting = false;
      cpuAfterCollect = Bitmap::cpuPixelBytes();
      creations = 0;
      lastUs = sceKernelGetProcessTimeWide();
      if (state) rb_jump_tag(state);
      return;
    }
    if (Bitmap::cpuPixelBytes() < cpuAfterCollect)
      cpuAfterCollect = Bitmap::cpuPixelBytes();
    if (creations & 3) return;
  } else if (phase[0] == 'g' && (++frames & 7)) {
    return;
  }
  size_t freeBytes = vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
  if (freeBytes < lowWater) {
    /* Kept images for reuse go before any collection. */
    GFX_LOCK;
    bool trimmed = Bitmap::trimReusedImages(lowWater + step);
    /* Then idle file images are parked: milliseconds, where a full
     * collection of a large game costs about a second. */
    if (vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM) < lowWater &&
        Bitmap::parkForRoom(lowWater + step, 30))
      trimmed = true;
    /* Still short: images idle a few frames too; restoring one costs a few
     * milliseconds against about a second for the collection. */
    if (vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM) < lowWater &&
        Bitmap::parkForRoom(lowWater, 3))
      trimmed = true;
    GFX_UNLOCK;
    if (trimmed)
      freeBytes = vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
    if (freeBytes >= lowWater) ++g_pgc.parkSaved;
  }
  if (freeBytes > ceiling) ceiling = freeBytes;
  if (freeBytes >= lowWater) return;
  bool collect = ceiling - freeBytes >= (ceiling / 2 < step ? ceiling / 2 : step) &&
                 ceiling >= exhausted;
  if (!collect && freeBytes < cacheFloor) {
    /* Heavy map loads allocate dozens of bitmaps before Graphics.update runs;
     * collect dropped bitmaps before VRAM/RAM pools approach exhaustion. */
    collect = sceKernelGetProcessTimeWide() - lastUs >= 1500000;
  }
  if (!collect && freeBytes < exhausted) {
    /* Pools are spent and new storage is spilling into the C heap, where
     * the pool figures no longer move. Pace by bitmap creations instead. */
    collect = creations >= 8 &&
              sceKernelGetProcessTimeWide() - lastUs >= 2000000;
  }
  if (!collect) return;
  collecting = true;
  int state = 0;
  const uint64_t t0 = sceKernelGetProcessTimeWide();
  rb_protect(vitaPressureCollect, Qnil, &state);
  ++g_pgc.low; g_pgc.lowMs += pgcMs(t0);
  collecting = false;
  /* Released storage returns over the next few frames; measure from here. */
  ceiling = vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
  creations = 0;
  lastUs = sceKernelGetProcessTimeWide();
  if (state) rb_jump_tag(state);
}
#endif

#ifdef MKXPZ_VITA_DIAGNOSTICS
#include <vitaGL.h>
#include <psp2/kernel/threadmgr.h>
#include <stdio.h>

static VALUE vitaPressureCollect(VALUE) { return rb_gc_start(); }

void vitaGpuPressureSafePoint(const char *phase)
{
    FrameProfile::Scope profile(FrameProfile::HeapCheckpoint);
  /* Called only at Ruby C-method entry, before native pointers, GFX_LOCK,
   * or drop_gvl_guard. Never collect from an upload, finalizer or allocator.
   * Both experiment arms use this executable; only app0 marker differs. */
  static bool configured = false, enabled = false, collecting = false;
  static unsigned long long lastBytes = 0, lastUs = 0;
  static unsigned int checkpoints = 0;
  if (collecting) return;
  vitaReportBitmapBytes();
  if (!configured) {
    FILE *marker = fopen("app0:/gpu-pressure-gc.on", "rb");
    enabled = marker != NULL;
    if (marker) fclose(marker);
    configured = true;
    vitaDiagLog("GPUGC", "config enabled=%d low_water_bytes=50331648 "
                "upload_interval_bytes=4194304 interval_us=1000000", enabled);
    vitaDiagGpuSnapshot("initial");
  }
  const unsigned long long freeBytes =
      (unsigned long long)vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM);
  if (freeBytes >= 48ULL * 1024 * 1024) return;
  const unsigned long long bytes = vitaDiagTextureUploadBytes();
  const unsigned long long now = sceKernelGetSystemTimeWide();
  if (checkpoints && bytes - lastBytes < 4ULL * 1024 * 1024 &&
      now - lastUs < 1000000) return;
  lastBytes = bytes;
  lastUs = now;
  ++checkpoints;
  vitaDiagLog("GPUGC", "checkpoint=%u phase=%s enabled=%d tid=%d", checkpoints,
              phase, enabled, (int)sceKernelGetThreadId());
  vitaDiagGpuSnapshot("before_gc");
  if (!enabled) return;
  collecting = true;
  int state = 0;
  rb_protect(vitaPressureCollect, Qnil, &state);
  collecting = false;
  vitaDiagGpuSnapshot("after_gc");
  vitaDiagLog("GPUGC", "complete checkpoint=%u elapsed_us=%llu ruby_state=%d",
              checkpoints, (unsigned long long)(sceKernelGetSystemTimeWide() - now), state);
  if (state) rb_jump_tag(state);
}
#endif

RbData *getRbData() { return static_cast<RbData *>(shState->bindingData()); }

struct {
  RbException id;
  const char *name;
} static customExc[] = {
    {MKXP, "MKXPError"}, {PHYSFS, "PHYSFSError"}, {SDL, "SDLError"}};

RbData::RbData() {
  for (size_t i = 0; i < ARRAY_SIZE(customExc); ++i)
    exc[customExc[i].id] = rb_define_class(customExc[i].name, rb_eException);

  exc[RGSS] = rb_define_class("RGSSError", rb_eStandardError);
  exc[Reset] =
      rb_define_class(rgssVer >= 3 ? "RGSSReset" : "Reset", rb_eException);

  exc[ErrnoENOENT] = rb_const_get(rb_const_get(rb_cObject, rb_intern("Errno")),
                                  rb_intern("ENOENT"));
  exc[IOError] = rb_eIOError;
  exc[TypeError] = rb_eTypeError;
  exc[ArgumentError] = rb_eArgError;
  exc[SystemExit] = rb_eSystemExit;
  exc[RuntimeError] = rb_eRuntimeError;
}

RbData::~RbData() {}

/* Indexed with Exception::Type */
const RbException excToRbExc[] = {
    RGSS,        /* RGSSError          */
    Reset,       /* Reset/RGSSReset */
    ErrnoENOENT, /* NoFileError        */
    IOError,

    TypeError,   ArgumentError, SystemExit, RuntimeError,

    PHYSFS, /* PHYSFSError */
    SDL,    /* SDLError    */
    MKXP    /* MKXPError   */
};

void raiseRbExc(Exception *exc) {
  VALUE str = rb_str_new2(exc->msg.c_str());
  RbData *data = getRbData();
  VALUE excClass = data->exc[excToRbExc[exc->type]];

  delete exc;

  rb_exc_raise(rb_class_new_instance(1, &str, excClass));
}

void raiseDisposedAccess(VALUE self) {
#if RAPI_FULL > 187
  const char *klassName = RTYPEDDATA_TYPE(self)->wrap_struct_name;
#else
  const char *klassName = rb_obj_classname(self);
#endif
  char buf[32];

  strncpy(buf, klassName, sizeof(buf));
  buf[0] = tolower(buf[0]);

  rb_raise(getRbData()->exc[RGSS], "disposed %s", buf);
}

int rb_get_args(int argc, VALUE *argv, const char *format, ...) {
  Exception *exc = 0;
  try{
    char c;
    VALUE *arg = argv;
    va_list ap;
    bool opt = false;
    int argI = 0;

    va_start(ap, format);

    while ((c = *format++)) {
      switch (c) {
      case '|':
        break;
      default:
        // FIXME print num of needed args vs provided
        if (argc <= argI && !opt)
          rb_raise(rb_eArgError, "wrong number of arguments");

        break;
      }

      if (argI >= argc)
        break;

      switch (c) {
      case 'o': {
        if (argI >= argc)
          break;

        VALUE *obj = va_arg(ap, VALUE *);

        *obj = *arg++;
        ++argI;

        break;
      }

      case 'S': {
        if (argI >= argc)
          break;

        VALUE *str = va_arg(ap, VALUE *);
        VALUE tmp = *arg;

        if (!RB_TYPE_P(tmp, RUBY_T_STRING))
          rb_raise(rb_eTypeError, "Argument %d: Expected string", argI);

        *str = tmp;
        ++argI;

        break;
      }

      case 's': {
        if (argI >= argc)
          break;

        const char **s = va_arg(ap, const char **);
        int *len = va_arg(ap, int *);

        VALUE tmp = *arg;

        if (!RB_TYPE_P(tmp, RUBY_T_STRING))
          rb_raise(rb_eTypeError, "Argument %d: Expected string", argI);

        *s = RSTRING_PTR(tmp);
        *len = RSTRING_LEN(tmp);
        ++argI;

        break;
      }

      case 'z': {
        if (argI >= argc)
          break;

        const char **s = va_arg(ap, const char **);

        VALUE tmp = *arg++;

        if (!RB_TYPE_P(tmp, RUBY_T_STRING))
          rb_raise(rb_eTypeError, "Argument %d: Expected string", argI);

        *s = RSTRING_PTR(tmp);
        ++argI;

        break;
      }

      case 'f': {
        if (argI >= argc)
          break;

        double *f = va_arg(ap, double *);
        VALUE fVal = *arg++;

        rb_float_arg(fVal, f, argI);

        ++argI;
        break;
      }

      case 'i': {
        if (argI >= argc)
          break;

        int *i = va_arg(ap, int *);
        VALUE iVal = *arg++;

        rb_int_arg(iVal, i, argI);

        ++argI;
        break;
      }

      case 'b': {
        if (argI >= argc)
          break;

        bool *b = va_arg(ap, bool *);
        VALUE bVal = *arg++;

        rb_bool_arg(bVal, b, argI);

        ++argI;
        break;
      }

      case 'n': {
        if (argI >= argc)
          break;

        ID *sym = va_arg(ap, ID *);

        VALUE symVal = *arg++;

        if (!SYMBOL_P(symVal))
          rb_raise(rb_eTypeError, "Argument %d: Expected symbol", argI);

        *sym = SYM2ID(symVal);
        ++argI;

        break;
      }

      case '|':
        opt = true;
        break;

      default:
        rb_raise(rb_eFatal, "invalid argument specifier %c", c);
      }
    }

#ifndef NDEBUG

    /* Pop remaining arg pointers off
     * the stack to check for RB_ARG_END */
    format--;

    while ((c = *format++)) {
      switch (c) {
      case 'o':
      case 'S':
        va_arg(ap, VALUE *);
        break;

      case 's':
        va_arg(ap, const char **);
        va_arg(ap, int *);
        break;

      case 'z':
        va_arg(ap, const char **);
        break;

      case 'f':
        va_arg(ap, double *);
        break;

      case 'i':
        va_arg(ap, int *);
        break;

      case 'b':
        va_arg(ap, bool *);
        break;
      }
    }

    // FIXME print num of needed args vs provided
    if (!c && argc > argI)
      rb_raise(rb_eArgError, "wrong number of arguments");

    /* Verify correct termination */
    void *argEnd = va_arg(ap, void *);
    (void)argEnd;
    assert(argEnd == RB_ARG_END_VAL);

#endif

    va_end(ap);

    return argI;
  } catch (const Exception &e) {
    exc = new Exception(e);
  }

  /* This should always be true if we reach here */
  if (exc) {
    /* Raising here is probably fine, right?
     * If any methods allocate something with a destructor before
     * calling this then they can probably be fixed to not do that. */
    raiseRbExc(exc);
  }

  return 0;
}

#if RAPI_MAJOR >= 2
#include <ruby/thread.h>

typedef struct gvl_guard_args {
	Exception *exc;
	void *(*func)(void *);
	void *args;
} gvl_guard_args;

static void *gvl_guard(void *args) {
	gvl_guard_args *gvl_args = (gvl_guard_args*)args;
	try{
		return gvl_args->func(gvl_args->args);
	} catch (const Exception &e) {
		gvl_args->exc = new Exception(e);
	} catch (const std::bad_alloc &) {
		/* Must not unwind through Ruby's C frames: that terminates. */
		gvl_args->exc = new Exception(Exception::MKXPError, MKXPZ_NATIVE_OOM_MESSAGE);
	}
	return 0;
}

void *drop_gvl_guard(void *(*func)(void *), void *args,
                            rb_unblock_function_t *ubf, void *data2) {
	gvl_guard_args gvl_args = {0, func, args};
	
	void *ret = rb_thread_call_without_gvl(&gvl_guard, &gvl_args, ubf, data2);
	
	Exception *&exc = gvl_args.exc;
	if (exc){
		Exception e(*exc);
		delete exc;
		throw e;
	}
	return ret;
}

#endif
