/*
 ** bitmap.cpp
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

#ifdef __vita__
#include <png.h>
#endif
#include "asset_prefetch.h"
#include "bitmap.h"
#include "image-crop.h"
#include "frame_profile.h"
#if defined(__vita__) && defined(__ARM_NEON)
#include "cpu-blit-neon.h"
#endif

#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <SDL.h>
#include <SDL_image.h>
#include <SDL_ttf.h>
#include <SDL_rect.h>
#include <SDL_surface.h>

#ifdef __vita__
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
extern "C" void *vglGetTexDataPointerByID(unsigned int texture);
extern "C" void vitaBeginPixelTransfer(const void *pixels);
extern "C" void vitaEndPixelTransfer(void);
extern "C" void vitaAllowMappedTexture(int allowed);
extern "C" {
extern unsigned int vgl_upload_barrier_count;
extern unsigned long long vgl_upload_barrier_us;
}
#endif

#include <pixman.h>

#include "gl-util.h"
#include "gl-meta.h"
#include "tex16.h"
#include "quad.h"
#include "quadarray.h"
#include "transform.h"
#include "vita_diagnostic.h"
#ifdef __vita__
#include "vita_error_report.h"
#endif
#include "exception.h"

#include "sharedstate.h"
#include "glstate.h"
#include "texpool.h"
#include "shader.h"
#include "filesystem.h"
#include "font.h"
#include "eventthread.h"
#include "graphics.h"
#include "system.h"
#include "util/util.h"

#include "debugwriter.h"

#include "sigslot/signal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef __vita__
#include <malloc.h>
#endif

extern "C" {
#include "libnsgif/libnsgif.h"
#include <physfs.h>
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/clib.h>
#endif
}

#define GUARD_MEGA \
{ \
if (p->megaSurface) \
throw Exception(Exception::MKXPError, \
"Operation not supported for mega surfaces"); \
}

#define GUARD_ANIMATED \
{ \
if (p->animation.enabled) \
throw Exception(Exception::MKXPError, \
"Operation not supported for animated bitmaps"); \
}

#define GUARD_UNANIMATED \
{ \
if (!p->animation.enabled) \
throw Exception(Exception::MKXPError, \
"Operation not supported for static bitmaps"); \
}

#define OUTLINE_SIZE 1

/* Normalize (= ensure width and
 * height are positive) */
static IntRect normalizedRect(const IntRect &rect)
{
    IntRect norm = rect;
    
    if (norm.w < 0)
    {
        norm.w = -norm.w;
        norm.x -= norm.w;
    }
    
    if (norm.h < 0)
    {
        norm.h = -norm.h;
        norm.y -= norm.h;
    }
    
    return norm;
}

/* Normalize and intersect rect with [0, width) x [0, height). */
static IntRect cpuClip(const IntRect &rect, int width, int height)
{
    const IntRect r = normalizedRect(rect);
    const int x0 = std::max(r.x, 0), y0 = std::max(r.y, 0);
    const int x1 = std::min<int64_t>((int64_t)r.x + r.w, width);
    const int y1 = std::min<int64_t>((int64_t)r.y + r.h, height);
    return IntRect(x0, y0, std::max(x1 - x0, 0), std::max(y1 - y0, 0));
}


// libnsgif loading callbacks, taken pretty much straight from their tests

static void *gif_bitmap_create(int width, int height)
{
    if (width <= 0 || height <= 0 || width > glState.caps.maxTexSize || height > glState.caps.maxTexSize)
        return nullptr;
    return calloc(static_cast<size_t>(width) * height, 4);
}


static void gif_bitmap_set_opaque(void *bitmap, bool opaque)
{
    (void) opaque;  /* unused */
    (void) bitmap;  /* unused */
    assert(bitmap);
}


static bool gif_bitmap_test_opaque(void *bitmap)
{
    (void) bitmap;  /* unused */
    assert(bitmap);
    return false;
}


static unsigned char *gif_bitmap_get_buffer(void *bitmap)
{
    assert(bitmap);
    return (unsigned char *)bitmap;
}


static void gif_bitmap_destroy(void *bitmap)
{
    assert(bitmap);
    free(bitmap);
}


static void gif_bitmap_modified(void *bitmap)
{
    (void) bitmap;  /* unused */
    assert(bitmap);
    return;
}

// --------------------

struct BitmapPrivate;
static void clearArm(BitmapPrivate *p);
static void clearRead(BitmapPrivate *p);
static void clearFullOverwrite(BitmapPrivate *p);
static bool cpuSync(BitmapPrivate *p);
static void bindDrawFallback();
static void cpuPromote(BitmapPrivate *p);
/* Parked file images (see "Parked file images"): every bitmap is listed so
 * memory pressure can find images not drawn lately; ensureResident brings a
 * parked one back before anything reads its texture. */
static std::list<BitmapPrivate *> allBitmapList;
static void ensureResident(BitmapPrivate *p);
static unsigned cpuFrame = 0;
#ifdef __vita__
static SceUID parkOwnerThread = 0;
static volatile int parkListBusy = 0;
#endif
static size_t parkedBytes = 0;
static unsigned parkedCount = 0;
/* RAM held by the compressed copies of parked images. */
static size_t parkCopyBytes = 0;

/* Dithered 16-bit file images (Vita).
 *
 * A decoded image file that nothing draws into is stored on the GPU as
 * RGB565 (opaque), RGBA5551 (alpha only 0 or 255) or RGBA4444 (soft alpha),
 * with a 4x4 Bayer dither (tex16.h): half the graphics memory of RGBA8.
 * Such a texture (TEXFBO::fmt16) is only ever sampled: sprites, planes,
 * windows and GPU blits read it as they read any texture. Anything that
 * needs the real pixels gets them from the file again, never from the
 * dithered copy:
 * - drawing into the bitmap (text, fills, blits into it, clear, hue change)
 *   or reading its texture memory (tilemap atlas builds, copies, large
 *   get_pixel) turns it back into an ordinary 32-bit texture first
 *   (tex16Promote);
 * - CPU blits from it and small get_pixel reads use the readback copy, which
 *   is filled from the file (tex16FillExact) while the texture stays 16-bit.
 * Only if the file can no longer be read (changed on disk) are the dithered
 * pixels expanded instead; that is counted as "lossy" in the statistics.
 *
 * Off with ux0:/data/hardrpg/tex16_off.flag; soft-alpha images stay 32-bit
 * with ux0:/data/hardrpg/tex16_soft32.flag. Both read once per launch. */
namespace Tex16
{
/* Set while Bitmap(filename) builds the texture of a decoded file. */
static bool fileLoad = false;
static const char *fileName = nullptr;
/* Set by Bitmap::setExactLoads: file loads stay ordinary 32-bit textures. */
static bool force32 = false;
static int mode = -1; /* 0 off, 1 on, 2 on but soft alpha stays 32-bit */
static const size_t minPixels = 4096;
struct Stats
{
    unsigned images[4] = {0, 0, 0, 0};    /* by format, cumulative */
    uint64_t bytes32[4] = {0, 0, 0, 0};   /* RGBA8 size of those */
    unsigned promoted = 0, promotedExact = 0, lossy = 0, exactReads = 0, blankPromotes = 0;
    uint64_t promotedBytes = 0;
    double packMs = 0, decodeMs = 0;
};
static Stats stats;
static unsigned logged = 0;

static int currentMode()
{
    if (mode < 0)
    {
#ifdef __vita__
        /* The player's choice (launcher: Display > Image quality, default
         * 16-bit); the flag files are test switches for A/B runs. */
        SceIoStat st;
        if (shState->config().textureDepth == 32 ||
            sceIoGetstat("ux0:/data/hardrpg/tex16_off.flag", &st) >= 0)
            mode = 0;
        else if (sceIoGetstat("ux0:/data/hardrpg/tex16_soft32.flag", &st) >= 0)
            mode = 2;
        else
            mode = 1;
        fprintf(stderr, "[tex16] mode=%d depth=%d neon=%d\n", mode, shState->config().textureDepth, tex16::usingNeon() ? 1 : 0);
#else
        mode = 0;
#endif
    }
    return mode;
}

struct FileLoadScope
{
    bool was;
    const char *wasName;
    explicit FileLoadScope(const char *name) : was(fileLoad), wasName(fileName) { fileLoad = true; fileName = name; }
    ~FileLoadScope() { fileLoad = was; fileName = wasName; }
};

/* XP's tilemap builds its atlas from the tileset's and autotiles' texture
 * memory on the CPU, which would turn them back to 32-bit at every map
 * load (with a second full decode): keep those 32-bit from the start. */
static bool excluded(const char *name)
{
    if (!name || rgssVer != 1)
        return false;
    return strcasestr(name, "Tilesets/") || strcasestr(name, "Autotiles/") ||
           strcasestr(name, "Tilesets\\") || strcasestr(name, "Autotiles\\");
}
} // namespace Tex16

static void tex16Promote(BitmapPrivate *p, const char *why, bool discardContents = false);
static bool tex16FillExact(BitmapPrivate *p, uint8_t *dst, size_t dstPitch, bool *exact);
static bool bandsCurrent(BitmapPrivate *p);

/* One band of a banded image (see initFromBands): a crop of the logical
 * image showing rows ownTop..ownBottom. Band 0's texture and crop are the
 * bitmap's own gl and imageCrop, so every path that rebuilds a cropped image
 * first also rebuilds a banded one. */
struct ImageBand
{
    TEXFBO tex;
    ImageCrop crop;
    int ownTop, ownBottom;
};

struct BitmapPrivate
{
    Bitmap *self;
    ImageCrop imageCrop;
    std::vector<ImageBand> bands;
    uint32_t directReadVersion = ~0u;
    
    struct {
        int width;
        int height;
        
        bool enabled;
        bool playing;
        bool needsReset;
        bool loop;
        std::vector<TEXFBO> frames;
        float fps;
        int lastFrame;
        double startTime, playTime;
        
        inline unsigned int currentFrameIRaw() {
            if (fps <= 0) return lastFrame;
            return floor(lastFrame + (playTime / (1 / fps)));
        }
        
        unsigned int currentFrameI() {
            if (!playing || needsReset) return lastFrame;
            int i = currentFrameIRaw();
            return (loop) ? fmod(i, frames.size()) : (i > (int)frames.size() - 1) ? (int)frames.size() - 1 : i;
        }
        
        inline TEXFBO &currentFrame() {
            int i = currentFrameI();
            return frames[i];
        }
        
        inline void play() {
            playing = true;
            needsReset = true;
        }
        
        inline void stop() {
            lastFrame = currentFrameI();
            playing = false;
        }
        
        inline void seek(int frame) {
            lastFrame = clamp(frame, 0, (int)frames.size());
        }
        
        void updateTimer() {
            if (needsReset) {
                lastFrame = currentFrameI();
                playTime = 0;
                startTime = shState->runTime();
                needsReset = false;
                return;
            }
            
            playTime = shState->runTime() - startTime;
            return;
        }
    } animation;
    
    sigslot::connection prepareCon;
    
    TEXFBO gl;
    
    Font *font;
    
    /* "Mega surfaces" are a hack to allow Tilesets to be used
     * whose Bitmaps don't fit into a regular texture. They're
     * kept in RAM and will throw an error if they're used in
     * any context other than as Tilesets */
    SDL_Surface *megaSurface;
    
    /* A cached version of the bitmap in client memory, for
     * getPixel calls. Is invalidated any time the bitmap
     * is modified */
    SDL_Surface *surface;
    SDL_PixelFormat *format;
    
    /* The 'tainted' area describes which parts of the
     * bitmap are not cleared, ie. don't have 0 opacity.
     * If we're blitting / drawing text to a cleared part
     * with full opacity, we can disregard any old contents
     * in the texture and blit to it directly, saving
     * ourselves the expensive blending calculation */
    pixman_region32_t tainted;

    // For high-resolution texture replacement.
    Bitmap *selfHires;
    Bitmap *selfLores;
    bool assumingRubyGC;

    /* Deferred full-bitmap clear: logical state only, no GPU work here.
     * Bitmap::clear() sets it; a draw op fuses it by issuing the GL clear
     * after binding the same target, a read op materializes it first, a
     * repeated full clear replaces it, disposal drops it. Partial clears
     * keep immediate behavior. Mutable so const blit sources and const
     * Bitmap::getGLTypes can materialize before sampling. */
    mutable bool pendingClear;
    mutable Vec4 pendingColor;

    /* CPU-composed bitmap (see "CPU-composed bitmaps" below). While set,
     * these pixels are the bitmap; the texture is only a copy for sampling
     * and there is no framebuffer. */
    SDL_Surface *cpu;
    TEX::ID windowTex = TEX::ID(0);
    IntRect windowRect;
    uint32_t windowVersion = ~0u;
    bool cpuDirty;
    IntRect cpuDirtyRect;
    /* Bounding box of everything drawn since the last full clear; pixels
     * outside it are known to be transparent. Lets clear() erase and
     * re-upload only what was drawn in a large, mostly empty bitmap. */
    IntRect cpuContent;
    /* Positions in the lists of CPU-composed bitmaps and of read-back
     * copies, so memory pressure can find and release them. */
    std::list<BitmapPrivate *>::iterator cpuIter, readIter;
    bool readListed;
    /* Frame of the last write to the CPU pixels (see Bitmap::frameTick). */
    unsigned cpuStamp = 0;
    /* Frames in a row with a large scaled blit into the CPU pixels, and the
     * frame of the last one (see Bitmap::stretchBlt). */
    unsigned cpuScaledRun = 0;
    unsigned cpuScaledFrame = 0;
    /* Bumped by every change of the pixels (onModified). */
    uint32_t contentVersion = 0;
    /* Loaded from an image file (see "Reused file images"): the name the game
     * asked for, the file PhysFS opened, its size and time, and contentVersion
     * right after loading. */
    std::string fileKey, filePath;
    int64_t fileSize = -1, fileTime = -1;
    uint32_t fileVersion = ~0u;
    /* For blits from this bitmap: per row, the columns [first, end) outside
     * which every pixel is fully transparent (see cpuRowSpans). */
    std::vector<uint32_t> rowSpans;
    uint32_t spansVersion = ~0u, spansSeenVersion = ~0u;
    const void *spansPixels = 0, *spansSeenPixels = 0;
    /* Parked: a dithered 16-bit file image or idle composed 32-bit target whose
     * texture was given back under memory pressure; gl keeps its size and
     * format, gl.tex (and gl.fbo for targets) is 0 until ensureResident
     * restores it. useFrame / writeFrame track the last draw/write (cpuFrame). */
    bool parked = false;
    bool parked32 = false;
    unsigned useFrame = 0;
    unsigned writeFrame = 0;
    /* While parked: the texture's 16-bit pixels run-length coded (see
     * Park::keepCopy), so the restore needs no file read or decode. Empty
     * when the image did not compress well or the copy budget was full. */
    std::vector<uint16_t> parkCopy;
    /* While parked32: lossless 32-bit RLE of a composed FBO target's pixels. */
    std::vector<uint32_t> parkCopy32;
    /* Ever sampled for drawing (sprites, planes, windows): such images are
     * parked only after a much longer idle time, since bringing one back
     * shows as a hitch when it comes on screen. */
    bool everShown = false;
    unsigned parkPin = 0;
    std::list<BitmapPrivate *>::iterator allIter;
    
    BitmapPrivate(Bitmap *self)
    : self(self),
    megaSurface(0),
    selfHires(0),
    selfLores(0),
    surface(0),
    assumingRubyGC(false),
    pendingClear(false),
    pendingColor(),
    cpu(0),
    cpuDirty(false),
    readListed(false)
    {
        format = SDL_AllocFormat(SDL_PIXELFORMAT_ABGR8888);
        
        animation.width = 0;
        animation.height = 0;
        animation.enabled = false;
        animation.playing = false;
        animation.loop = true;
        animation.playTime = 0;
        animation.startTime = 0;
        animation.fps = 0;
        animation.lastFrame = 0;
        
        prepareCon = shState->prepareDraw.connect(&BitmapPrivate::prepare, this);
        
        font = &shState->defaultFont();
        pixman_region32_init(&tainted);
        useFrame = cpuFrame;
        writeFrame = cpuFrame;
#ifdef __vita__
        if (!parkOwnerThread)
            parkOwnerThread = sceKernelGetThreadId();
#endif
        allIter = allBitmapList.insert(allBitmapList.end(), this);
    }
    
    ~BitmapPrivate()
    {
        allBitmapList.erase(allIter);
        if (parked)
        {
            parkedBytes -= size_t(gl.width) * gl.height * (parked32 ? 4 : 2);
            --parkedCount;
        }
        parkCopyBytes -= parkCopy.size() * 2 + parkCopy32.size() * 4;
        prepareCon.disconnect();
        if (windowTex != TEX::ID(0))
            TEX::del(windowTex);
        dropReadback();
        releaseCpuPixels();
        SDL_FreeFormat(format);
        pixman_region32_fini(&tainted);
    }
    
    void releaseCpuPixels();
    void dropReadback();

    /* Callers render into or blit from the result: GPU storage is required. */
    TEXFBO &getGLTypes() {
        ensureResident(this);
        cpuPromote(this);
        return (animation.enabled) ? animation.currentFrame() : gl;
    }
    
    void prepare()
    {
        if (!animation.enabled || !animation.playing) return;
        
        animation.updateTimer();
    }
    
    void allocSurface()
    {
        surface = SDL_CreateRGBSurface(0, gl.width, gl.height, format->BitsPerPixel,
                                       format->Rmask, format->Gmask,
                                       format->Bmask, format->Amask);
    }
    
    void clearTaintedArea()
    {
        pixman_region32_fini(&tainted);
        pixman_region32_init(&tainted);
    }
    
    void addTaintedArea(const IntRect &rect)
    {
        IntRect norm = normalizedRect(rect);
        pixman_region32_union_rect
        (&tainted, &tainted, norm.x, norm.y, norm.w, norm.h);
    }
    
    void substractTaintedArea(const IntRect &rect)
    {
        if (!touchesTaintedArea(rect))
            return;
        
        pixman_region32_t m_reg;
        pixman_region32_init_rect(&m_reg, rect.x, rect.y, rect.w, rect.h);
        
        pixman_region32_subtract(&tainted, &m_reg, &tainted);
        
        pixman_region32_fini(&m_reg);
    }
    
    bool touchesTaintedArea(const IntRect &rect)
    {
        pixman_box32_t box;
        box.x1 = rect.x;
        box.y1 = rect.y;
        box.x2 = rect.x + rect.w;
        box.y2 = rect.y + rect.h;
        
        pixman_region_overlap_t result =
        pixman_region32_contains_rectangle(&tainted, &box);
        
        return result != PIXMAN_REGION_OUT;
    }
    
    void bindTexture(ShaderBase &shader, bool substituteLoresSize = true, bool allowImageCrop = false)
    {
        if (selfHires) {
            selfHires->bindTex(shader, substituteLoresSize);
            return;
        }

        if (animation.enabled) {
            if (selfLores) {
                Debug() << "BUG: High-res BitmapPrivate bindTexture for animations not implemented";
            }

            TEXFBO cframe = animation.currentFrame();
            TEX::bind(cframe.tex);
            shader.setTexSize(Vec2i(cframe.width, cframe.height));
            return;
        }
        /* Sampling this bitmap as a texture observes its pixels. */
        ensureResident(this);
        everShown = true;
        clearRead(this);
        if (imageCrop.active() && !allowImageCrop)
            cpuPromote(this);
        if (cpuSync(this))
            TEX::bind(gl.tex);
        else
            bindDrawFallback();
        if (selfLores && substituteLoresSize) {
            shader.setTexSize(Vec2i(selfLores->width(), selfLores->height()));
        }
        else {
            shader.setTexSize(Vec2i(gl.width, gl.height));
        }
        if (imageCrop.active())
            shader.setTexOrigin(Vec2i(imageCrop.x, imageCrop.y));
    }
    
    void bindFBO()
    {
        cpuPromote(this);
        FBO::bind((animation.enabled) ? animation.currentFrame().fbo : gl.fbo);
    }
    
    void pushSetViewport(ShaderBase &shader) const
    {
        glState.viewport.pushSet(IntRect(0, 0, gl.width, gl.height));
        shader.applyViewportProj();
    }
    
    void popViewport() const
    {
        glState.viewport.pop();
    }
    
    void blitQuad(Quad &quad)
    {
        glState.blend.pushSet(false);
        quad.draw();
        glState.blend.pop();
    }
    
    void fillRect(const IntRect &rect,
                  const Vec4 &color)
    {
        const IntRect clipped = cpuClip(rect, gl.width, gl.height);
        if (clipped.w <= 0 || clipped.h <= 0)
            return;

        bindFBO();
        
        glState.scissorTest.pushSet(true);
        glState.scissorBox.pushSet(clipped);
        glState.clearColor.pushSet(color);
        
        FBO::clear();
        
        glState.clearColor.pop();
        glState.scissorBox.pop();
        glState.scissorTest.pop();
    }
    
    // HOST-TEST-EXTRACT-BEGIN argbToAbgrInPlace
    /* In-place ARGB8888 -> ABGR8888 swizzle for TTF Blended output.
     * Same pixels, no allocation: R/B channels permuted per 32-bit pixel,
     * alpha preserved bit-exactly (outlines/shadows untouched). Returns
     * false for any other pair so callers fall back to SDL conversion.
     * Self-contained for host extraction tests (SDL API + stdint only). */
    static bool argbToAbgrInPlace(SDL_Surface *surf)
    {
        if (!surf || !surf->pixels || !surf->format ||
            surf->format->format != SDL_PIXELFORMAT_ARGB8888 ||
            surf->format->BitsPerPixel != 32)
            return false;
        if ((surf->flags & SDL_RLEACCEL) != 0)
            return false;
        /* No colorkey guard: neither the engine nor the Vita SDL shim ever
         * sets a color key (SDL_SetColorKey is absent from both trees), so
         * TTF/IMG surfaces reaching here carry none. */
        /* Allocate the replacement format BEFORE touching pixels: if this
         * fails we must leave the surface exactly as found so the generic
         * fallback still sees valid ARGB data. */
        SDL_PixelFormat *fmt = SDL_AllocFormat(SDL_PIXELFORMAT_ABGR8888);
        if (!fmt)
            return false;
        const int w = surf->w, h = surf->h;
        const size_t pitch = (size_t)surf->pitch;
        for (int y = 0; y < h; ++y)
        {
            uint32_t *row = (uint32_t *)((uint8_t *)surf->pixels + (size_t)y * pitch);
            for (int x = 0; x < w; ++x)
            {
                const uint32_t p = row[x];
                row[x] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p << 16) & 0xFF0000u);
            }
        }
        SDL_FreeFormat(surf->format);
        surf->format = fmt;
        return true;
    }
    // HOST-TEST-EXTRACT-END

    static void ensureFormat(SDL_Surface *&surf, Uint32 format)
    {
        FrameProfile::Scope profile(FrameProfile::FormatConvert);
        if (surf->format->format == format)
            return;

        /* Fast path first: TTF Blended glyphs arrive as ARGB8888 and the
         * engine canonical format is ABGR8888. The in-place swizzle avoids
         * SDL_ConvertSurfaceFormat's allocate/convert/free round-trip. */
        if (format != SDL_PIXELFORMAT_ABGR8888 || !argbToAbgrInPlace(surf))
        {
            SDL_Surface *converted = SDL_ConvertSurfaceFormat(surf, format, 0);
            SDL_FreeSurface(surf);
            surf = converted;
        }
    }
    
    void onModified(bool freeSurface = true)
    {
        ++contentVersion;
        writeFrame = cpuFrame;
        if (surface && freeSurface)
            dropReadback();
        
        self->modified();
    }
};

/* Deferred full-bitmap clears. Bitmap::clear() records intent; helpers
 * below enforce the contract: draws fuse (GPU clear piggybacks on the
 * target bind the draw already needs), reads materialize first, repeated
 * full clears replace, disposal discards. */
#ifdef __vita__
/* Large file textures need no render pass or second image just to become
 * transparent. In particular, do not depend on a large FBO clear reaching
 * every texel. The GPU must release all earlier reads/writes before the CPU
 * changes its mapped linear RGBA storage. Small targets keep the GPU path. */
static bool clearMappedImage(BitmapPrivate *p, const Vec4 &color)
{
    if (bandsCurrent(p))
        return false;
    if (p->gl.fmt16)
        tex16Promote(p, "clear", !p->imageCrop.active());
    if (p->cpu || color.x || color.y || color.z || color.w ||
        (!p->imageCrop.active() && size_t(p->gl.width) * p->gl.height < 1024u * 1024u))
        return false;
    gl.Finish();
    void *pixels = vglGetTexDataPointerByID(p->gl.tex.gl);
    if (!pixels)
        return false;
    const size_t pitch = size_t((p->gl.width + 7) & ~7) * 4;
    memset(pixels, 0, pitch * p->gl.height);
    if (p->imageCrop.active())
        p->imageCrop.background = 0;
    return true;
}
#endif

static void materializeClear(BitmapPrivate *p)
{
    if (!p || !p->pendingClear)
        return;
    p->pendingClear = false;
    if (p->animation.enabled || p->megaSurface)
        return;
    const Vec4 color = p->pendingColor;
#ifdef __vita__
    if (clearMappedImage(p, color))
    {
        p->clearTaintedArea();
        return;
    }
#endif
    /* Materialization often runs mid-pass (e.g. getGLTypes/blitSource or
     * bindTexture after the caller bound a *different* destination FBO).
     * Save and restore the bound target so the clear cannot redirect the
     * caller's subsequent draws into this bitmap. Viewport does not affect
     * glClear, but an outer scissored scope would clip it, so clear
     * unscissored. */
    const FBO::ID saved = FBO::boundFramebufferID;
    p->bindFBO();
    glState.scissorTest.pushSet(false);
    glState.clearColor.pushSet(color);
    FBO::clear();
    glState.clearColor.pop();
    glState.scissorTest.pop();
    FBO::bind(saved);

    vitaDiagLog("DEBUG-aoni", "materialize tex=%dx%d upbar=%u upbar_us=%llu",
                p->gl.width, p->gl.height,
#ifdef __vita__
                vgl_upload_barrier_count, vgl_upload_barrier_us
#else
                0u, 0ull
#endif
                );

#ifdef __vita__
    /* vitaGL executes glClear on the GPU at the next flush, while CPU
     * texture uploads (uploadSubImage memcpy) land immediately. Without
     * a barrier, this queued clear would execute after uploads that
     * logically follow it, wiping one-shot draws such as window text.
     * glFinish also bumps vitaGL's finish epoch, keeping the COW
     * recently-used tracking exact for the uploads that follow. */
    {
        FrameProfile::Scope syncScope(FrameProfile::ClearSync);
        gl.Finish();
    }
#endif

    p->clearTaintedArea();
}

static void clearArm(BitmapPrivate *p)
{
    if (!p)
        return;
    if (p->pendingClear)
    {
        FrameProfile::Scope replaced(FrameProfile::ClearReplaced);
    }
    p->pendingClear = true;
    p->pendingColor = Vec4();
    FrameProfile::Scope full(FrameProfile::ClearFull);
}

/* Pixels will be observed: sample paths (bindTexture, blit sources,
 * readbacks, filters reading neighbors). Keep tainted bookkeeping and
 * CPU-surface invalidation immediate via the materialized path. */
static void clearRead(BitmapPrivate *p)
{
    if (p && p->pendingClear)
    {
        FrameProfile::Scope materialized(FrameProfile::ClearNextRead);
        materializeClear(p);
    }
}

/* A partial write preserves pixels outside its destination. Materialize
 * the pending full clear first so those pixels cannot retain the previous
 * frame. Only a full overwrite may discard the clear without executing it. */
static void clearBeforePartialWrite(BitmapPrivate *p)
{
    if (p && p->pendingClear)
    {
        FrameProfile::Scope materialized(FrameProfile::ClearNextDraw);
        materializeClear(p);
    }
}

/* Full CPU overwrite without reading prior pixels (replaceRaw): the
 * pending clear is dead, drop it with no GPU work. */
static void clearFullOverwrite(BitmapPrivate *p)
{
    if (p && p->pendingClear)
    {
        p->pendingClear = false;
        FrameProfile::Scope fused(FrameProfile::ClearNextDraw);
    }
}


/* ---- CPU-composed bitmaps ------------------------------------------------
 *
 * A bitmap made with Bitmap.new(width, height) starts as plain pixels in
 * memory. Fills, clears, text, pixel access and blits whose source pixels
 * are available in memory are done on the CPU, and the result is uploaded
 * to a texture once, when something draws the bitmap.
 *
 * On the Vita every write to a GPU bitmap is its own render-target pass, and
 * text adds a texture upload the GPU has to be flushed for. A window refresh
 * with a hundred draw_text calls spent about 220 ms waiting for that; here
 * it is a hundred small memory blends and one upload.
 *
 * The first operation without a CPU version (hue change, blur, a blit the
 * GPU must do, direct use as a render target) hands the bitmap to the GPU
 * for good; after that it behaves like any loaded image. */
#ifdef __vita__
#define MKXPZ_CPU_BITMAPS 1
#endif

/* CPU pixels come from the same heap as Ruby and the game's data, so the
 * total is capped; past it, new bitmaps start on the GPU as before. */
static size_t cpuBitmapBytes = 0;
static const size_t cpuBitmapBudget = 56u * 1024 * 1024;
static std::list<BitmapPrivate *> cpuBitmapList;
/* Frame counter incremented on every Graphics.update (declared above BitmapPrivate). */
/* The part of cpuBitmapBytes that sits in the C heap: the SDL layer gives
 * buffers of 128 KiB and more a kernel memory block of their own until the
 * kernel pixel-block budget is full, after which larger surfaces also land on
 * the newlib C heap (VITA_SURFACE_POOL_PIXELS is unset). Track actual C-heap
 * residency so frameTick() still drains spilled large bitmaps. */
static size_t cpuHeapBytes = 0;
static const size_t cpuHeapResident = 128u * 1024;
#ifdef __vita__
static constexpr uint32_t kVitaSurfacePoolPixels = 0x40000000u;
static inline size_t cpuSurfaceHeapBytes(const SDL_Surface *s)
{
    if (!s)
        return 0;
    return (s->flags & kVitaSurfacePoolPixels) ? 0 : (size_t)s->w * s->h * 4;
}
#else
static inline size_t cpuSurfaceHeapBytes(const SDL_Surface *s)
{
    if (!s)
        return 0;
    const size_t bytes = (size_t)s->w * s->h * 4;
    return bytes < cpuHeapResident ? bytes : 0;
}
#endif

/* Read-back copies of GPU bitmaps (get_pixel, blit sources), oldest first.
 * They can always be made again, so they are held to a budget and dropped
 * first when memory runs short. */
static size_t readbackBytes = 0;
static const size_t readbackBudget = 12u * 1024 * 1024;
static std::list<BitmapPrivate *> readbackList;

void BitmapPrivate::dropReadback()
{
    if (!surface)
        return;
    if (readListed)
    {
        readbackBytes -= (size_t)surface->w * surface->h * 4;
        readbackList.erase(readIter);
        readListed = false;
    }
    SDL_FreeSurface(surface);
    surface = 0;
}

static void dropAllReadbacks()
{
    while (!readbackList.empty())
        readbackList.front()->dropReadback();
}

static bool cpuBitmapEligible(int width, int height)
{
#ifdef MKXPZ_CPU_BITMAPS
    if (shState->config().enableHires || width <= 0 || height <= 0)
        return false;

    /* Long window contents need the same CPU composition as short ones.
     * Rendering them in separate GPU passes can discard earlier pixels on
     * Vita. Bound their storage with the shared budget, not a per-bitmap
     * pixel cutoff that changes rendering as a list grows. */
    const uint64_t bytes = (uint64_t)width * (uint64_t)height * 4;
    return cpuBitmapBytes <= cpuBitmapBudget &&
           bytes <= cpuBitmapBudget - cpuBitmapBytes;
#else
    (void)width; (void)height;
    return false;
#endif
}

static bool cpuOversized(const BitmapPrivate *p)
{
    return p->cpu && (p->cpu->w > glState.caps.maxTexSize ||
                      p->cpu->h > glState.caps.maxTexSize);
}

void BitmapPrivate::releaseCpuPixels()
{
    if (!cpu)
        return;
    cpuBitmapBytes -= (size_t)cpu->w * cpu->h * 4;
    cpuHeapBytes -= cpuSurfaceHeapBytes(cpu);
    cpuBitmapList.erase(cpuIter);
    SDL_FreeSurface(cpu);
    cpu = 0;
}

/* rect must already lie inside the bitmap. */
static void cpuMarkDirty(BitmapPrivate *p, const IntRect &rect)
{
    if (rect.w <= 0 || rect.h <= 0)
        return;
    p->cpuStamp = cpuFrame;
    if (!p->cpuDirty)
    {
        p->cpuDirty = true;
        p->cpuDirtyRect = rect;
        return;
    }
    const IntRect &d = p->cpuDirtyRect;
    const int x0 = std::min(d.x, rect.x), y0 = std::min(d.y, rect.y);
    const int x1 = std::max(d.x + d.w, rect.x + rect.w);
    const int y1 = std::max(d.y + d.h, rect.y + rect.h);
    p->cpuDirtyRect = IntRect(x0, y0, x1 - x0, y1 - y0);
}

/* A write that may leave visible pixels in rect (already inside the bitmap). */
static void cpuTouch(BitmapPrivate *p, const IntRect &rect)
{
    if (rect.w <= 0 || rect.h <= 0)
        return;
    cpuMarkDirty(p, rect);
    IntRect &c = p->cpuContent;
    if (c.w <= 0 || c.h <= 0)
    {
        c = rect;
        return;
    }
    const int x0 = std::min(c.x, rect.x), y0 = std::min(c.y, rect.y);
    const int x1 = std::max(c.x + c.w, rect.x + rect.w);
    const int y1 = std::max(c.y + c.h, rect.y + rect.h);
    c = IntRect(x0, y0, x1 - x0, y1 - y0);
}

/* The texture must be bound. */
static void cpuUpload(BitmapPrivate *p, const IntRect &rect)
{
    SDL_Surface *s = p->cpu;
    const uint8_t *first = (const uint8_t *)s->pixels + (size_t)rect.y * s->pitch;
    /* Whole rows need no copy. A wide rectangle is sent as whole rows too:
     * a few more bytes to the GPU instead of a temporary as large as the
     * rectangle, which a long session's fragmented heap may not have. */
    if (s->pitch == s->w * 4 && rect.w == s->w)
    {
        TEX::uploadSubImage(0, rect.y, s->w, rect.h, first, GL_RGBA);
        return;
    }
#ifdef __vita__
    /* vitaGL reads the rows in place at the bitmap's pitch: only the changed
     * columns are sent and nothing is copied first (the 3D dungeon redraws
     * the middle half of its double-width layers). Not for a rect at x 0:
     * vitaGL then takes the rows as packed and copies them as one block,
     * which scrambles them (message text left over, letters cut off). */
    if (s->pitch % 4 == 0 && rect.x > 0)
    {
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, s->pitch / 4);
        TEX::uploadSubImage(rect.x, rect.y, rect.w, rect.h, first + (size_t)rect.x * 4, GL_RGBA);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        return;
    }
#endif
    if (s->pitch == s->w * 4 && (size_t)rect.w * 2 >= (size_t)s->w)
    {
        TEX::uploadSubImage(0, rect.y, s->w, rect.h, first, GL_RGBA);
        return;
    }
    static std::vector<uint8_t> rows;
    rows.resize((size_t)rect.w * rect.h * 4);
    for (int y = 0; y < rect.h; ++y)
        memcpy(&rows[(size_t)y * rect.w * 4], first + (size_t)y * s->pitch + (size_t)rect.x * 4,
               (size_t)rect.w * 4);
    TEX::uploadSubImage(rect.x, rect.y, rect.w, rect.h, rows.data(), GL_RGBA);
}

/* Set when a bitmap was skipped for lack of graphics memory; the next
 * Ruby safe point (Graphics.update) collects harder before the retry. */
static bool reclaimRequested = false;

bool Bitmap::takeReclaimRequest()
{
    const bool requested = reclaimRequested;
    reclaimRequested = false;
    return requested;
}

void Bitmap::requestReclaim()
{
    reclaimRequested = true;
}

/* One transparent texel, bound in place of a bitmap whose texture could not
 * be allocated mid-draw: it shows as empty for that frame. Made on the first
 * upload of any CPU bitmap, while memory is still available. */
static TEX::ID drawFallbackTex = TEX::ID(0);

static void ensureDrawFallback()
{
    if (drawFallbackTex != TEX::ID(0))
        return;
    TEX::ID id = TEX::gen();
    TEX::bind(id);
    TEX::setRepeat(false);
    TEX::setSmooth(false);
    const uint32_t clear = 0;
    try
    {
        TEX::uploadImage(1, 1, &clear, GL_RGBA);
    }
    catch (const Exception &)
    {
        TEX::del(id);
        return;
    }
    drawFallbackTex = id;
}

static void bindDrawFallback()
{
    TEX::bind(drawFallbackTex);
}

/* Bring the sampling texture up to date; called just before it is bound.
 * False when the texture could not be allocated: this happens mid-draw
 * (a frame, a transition), where the only way out used to be an exception
 * that ended the game. The caller draws nothing for this bitmap instead,
 * and the next frame tries again after the safe point has reclaimed. */
static bool cpuSync(BitmapPrivate *p)
{
    if (!p->cpu || (!p->cpuDirty && p->gl.tex != TEX::ID(0)))
        return p->gl.tex != TEX::ID(0) || !p->cpu;
    if (p->gl.tex == TEX::ID(0))
    {
        /* A failure is pending reclamation: don't pay vitaGL's full
         * collection cycle again on every frame of a transition. */
        if (reclaimRequested)
            return false;
        ensureDrawFallback();
        texMakeRoom((size_t)p->gl.width * p->gl.height * 4);
        p->gl.tex = TEX::gen();
        TEX::bind(p->gl.tex);
        TEX::setRepeat(false);
        TEX::setSmooth(false);
        try
        {
#ifdef __vita__
            struct MappedTextureScope {
                MappedTextureScope() { vitaAllowMappedTexture(1); }
                ~MappedTextureScope() { vitaAllowMappedTexture(0); }
            } mappedTextureScope;
#endif
            try
            {
                TEX::allocEmpty(p->gl.width, p->gl.height);
            }
            catch (const Exception &)
            {
                /* Pooled render targets have no owner; give their storage
                 * back and try once more. */
                shState->texPool().clearCache();
                TEX::bind(p->gl.tex);
                TEX::allocEmpty(p->gl.width, p->gl.height);
            }
        }
        catch (const Exception &)
        {
            TEX::del(p->gl.tex);
            p->gl.tex = TEX::ID(0);
#ifdef __vita__
            if (!reclaimRequested)
                vitaErrorMemoryEvent("draw-skipped", "CPU bitmap texture");
#endif
            reclaimRequested = true;
            return false;
        }
        p->cpuDirty = true;
        p->cpuDirtyRect = IntRect(0, 0, p->cpu->w, p->cpu->h);
    }
    else
        TEX::bind(p->gl.tex);
    cpuUpload(p, p->cpuDirtyRect);
    p->cpuDirty = false;
    return true;
}

/* vitaGL moves a texture to new storage when pixels are uploaded while the
 * GPU may still read the old ones, but a framebuffer keeps the address it
 * was attached with: later draws into the bitmap would land in the released
 * storage and never show. Attach again after uploading into a render
 * target. Same size, so the render target itself is kept. */
static void relinkAfterUpload(TEXFBO &target)
{
#ifdef __vita__
    if (target.fbo == FBO::ID(0) || target.tex == TEX::ID(0))
        return;
    const FBO::ID bound = FBO::boundFramebufferID;
    TEXFBO::linkFBO(target);
    FBO::bind(bound);
#else
    (void)target;
#endif
}

/* Band textures other than band 0 (which is p->gl). */
static void releaseExtraBands(BitmapPrivate *p)
{
    for (size_t i = 1; i < p->bands.size(); ++i)
        shState->texPool().releaseUncached(p->bands[i].tex);
    p->bands.clear();
}

/* Bands are current only while band 0 is still the bitmap's texture. */
static bool bandsCurrent(BitmapPrivate *p)
{
    if (p->bands.empty())
        return false;
    if (p->bands[0].tex.tex == p->gl.tex && p->imageCrop.active())
        return true;
    releaseExtraBands(p);
    return false;
}

/* Hand the bitmap to the GPU: from here on it is an ordinary render target. */
static void cpuPromote(BitmapPrivate *p)
{
#ifdef __vita__
    ensureResident(p);
    if (bandsCurrent(p))
    {
        const ImageCrop logical = p->imageCrop;
        const FBO::ID bound = FBO::boundFramebufferID;
        TEXFBO full = shState->texPool().request(logical.logicalWidth, logical.logicalHeight);
        try
        {
            gl.Finish();
            std::vector<const void *> sources(p->bands.size());
            for (size_t i = 0; i < p->bands.size(); ++i)
            {
                sources[i] = vglGetTexDataPointerByID(p->bands[i].tex.tex.gl);
                if (!sources[i])
                    throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
            }
            std::vector<uint32_t> row(logical.logicalWidth);
            TEX::bind(full.tex);
            size_t band = 0;
            for (int y = 0; y < logical.logicalHeight; ++y)
            {
                while (band < p->bands.size() && p->bands[band].ownBottom <= y)
                    ++band;
                if (band < p->bands.size() && p->bands[band].ownTop <= y)
                {
                    const ImageBand &b = p->bands[band];
                    if (b.tex.fmt16 != 0)
                    {
                        std::fill(row.begin(), row.end(), logical.background);
                        if (y >= b.crop.y && y < b.crop.y + b.crop.height)
                        {
                            const size_t pitch16 = size_t((b.crop.width + 7) & ~7);
                            const uint16_t *src16 = static_cast<const uint16_t *>(sources[band]) +
                                                    pitch16 * size_t(y - b.crop.y);
                            for (int x = 0; x < b.crop.width; ++x)
                            {
                                uint8_t rgba[4];
                                tex16::unpack(src16[x], b.tex.fmt16, rgba);
                                uint32_t px = 0;
                                memcpy(&px, rgba, 4);
                                row[size_t(b.crop.x + x)] = px;
                            }
                        }
                    }
                    else
                    {
                        copyImageCropRow(b.crop, sources[band], ((b.crop.width + 7) & ~7) * 4, y, row.data());
                    }
                }
                else
                    std::fill(row.begin(), row.end(), logical.background);
                TEX::uploadSubImage(0, y, logical.logicalWidth, 1, row.data(), GL_RGBA);
            }
            relinkAfterUpload(full);
        }
        catch (...)
        {
            shState->texPool().releaseUncached(full);
            FBO::bind(bound);
            throw;
        }
        const FBO::ID restored = bound == p->gl.fbo ? full.fbo : bound;
        releaseExtraBands(p);
        shState->texPool().releaseUncached(p->gl);
        p->gl = full;
        p->imageCrop = ImageCrop();
        FBO::bind(restored);
    }
    else if (p->gl.fmt16)
    {
        tex16Promote(p, "draw");
    }
    else if (p->imageCrop.active())
    {
        const ImageCrop crop = p->imageCrop;
        const FBO::ID bound = FBO::boundFramebufferID;
        TEXFBO full = shState->texPool().request(crop.logicalWidth, crop.logicalHeight);
        try
        {
            gl.Finish();
            const void *source = vglGetTexDataPointerByID(p->gl.tex.gl);
            if (!source)
                throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
            const int pitch = ((crop.width + 7) & ~7) * 4;
            std::vector<uint32_t> row(crop.logicalWidth);
            TEX::bind(full.tex);
            for (int y = 0; y < crop.logicalHeight; ++y)
            {
                copyImageCropRow(crop, source, pitch, y, row.data());
                TEX::uploadSubImage(0, y, crop.logicalWidth, 1, row.data(), GL_RGBA);
            }
            relinkAfterUpload(full);
        }
        catch (...)
        {
            shState->texPool().releaseUncached(full);
            FBO::bind(bound);
            throw;
        }
        const FBO::ID restored = bound == p->gl.fbo ? full.fbo : bound;
        shState->texPool().releaseUncached(p->gl);
        p->gl = full;
        p->imageCrop = ImageCrop();
        FBO::bind(restored);
    }
#endif
    if (!p->cpu)
        return;
    SDL_Surface *pixels = p->cpu;
    if (cpuOversized(p))
        throw Exception(Exception::MKXPError,
                        "This operation requires a full GPU texture for bitmap %dx%d; "
                        "the texture limit is %d", pixels->w, pixels->h, glState.caps.maxTexSize);
    /* This can run in the middle of a draw pass (a blit that samples this
     * bitmap). Creating a render target binds its framebuffer, so put the
     * caller's target back afterwards. */
    const FBO::ID bound = FBO::boundFramebufferID;
    /* May throw; the bitmap is still intact and CPU-composed then. */
    TEXFBO full = shState->texPool().request(pixels->w, pixels->h);
    FBO::bind(bound);
    if (p->gl.tex != TEX::ID(0))
        TEX::del(p->gl.tex);
    p->gl = full;
    p->gl.selfHires = nullptr;
    p->cpuDirty = false;
    TEX::bind(p->gl.tex);
    TEX::uploadSubImage(0, 0, pixels->w, pixels->h, pixels->pixels, GL_RGBA);
    relinkAfterUpload(p->gl);
    p->releaseCpuPixels();
    /* Which pixels are still transparent is no longer tracked. */
    p->clearTaintedArea();
    p->addTaintedArea(IntRect(0, 0, p->gl.width, p->gl.height));
}

static inline uint32_t cpuPack(const Vec4 &c)
{
    const uint32_t r = (uint32_t)lround(clamp<float>(c.x, 0, 1) * 255.0f);
    const uint32_t g = (uint32_t)lround(clamp<float>(c.y, 0, 1) * 255.0f);
    const uint32_t b = (uint32_t)lround(clamp<float>(c.z, 0, 1) * 255.0f);
    const uint32_t a = (uint32_t)lround(clamp<float>(c.w, 0, 1) * 255.0f);
    return r | (g << 8) | (b << 16) | (a << 24);
}

/* rect must already lie inside the surface. */
static void cpuFill(SDL_Surface *s, const IntRect &rect, uint32_t pixel)
{
    for (int y = rect.y; y < rect.y + rect.h; ++y)
        std::fill_n((uint32_t *)((uint8_t *)s->pixels + (size_t)y * s->pitch) + rect.x, rect.w, pixel);
}

/* The colour ramp is defined on the requested rect and sampled at pixel
 * centres, like the interpolated quad the GPU path draws. */
/* The colour only changes along one axis, so each column (horizontal) or
 * row (vertical) is packed once and copied: a 352x168 window background
 * took 20 ms per pixel on the Vita and now takes well under 1 ms. */
static uint32_t cpuGradientAt(int offset, int extent, const Vec4 &c1, const Vec4 &c2)
{
    const float t = (offset + 0.5f) / extent;
    return cpuPack(Vec4(c1.x + (c2.x - c1.x) * t, c1.y + (c2.y - c1.y) * t,
                        c1.z + (c2.z - c1.z) * t, c1.w + (c2.w - c1.w) * t));
}

static void cpuGradient(SDL_Surface *s, const IntRect &rect, const IntRect &clip,
                        const Vec4 &c1, const Vec4 &c2, bool vertical)
{
    if (clip.w <= 0 || clip.h <= 0)
        return;
    const int extent = vertical ? rect.h : rect.w;
    if (vertical)
    {
        for (int y = clip.y; y < clip.y + clip.h; ++y)
            std::fill_n((uint32_t *)((uint8_t *)s->pixels + (size_t)y * s->pitch) + clip.x, clip.w,
                        cpuGradientAt(y - rect.y, extent, c1, c2));
        return;
    }
    uint32_t *first = (uint32_t *)((uint8_t *)s->pixels + (size_t)clip.y * s->pitch) + clip.x;
    for (int x = 0; x < clip.w; ++x)
        first[x] = cpuGradientAt(clip.x + x - rect.x, extent, c1, c2);
    for (int y = clip.y + 1; y < clip.y + clip.h; ++y)
        std::memcpy((uint32_t *)((uint8_t *)s->pixels + (size_t)y * s->pitch) + clip.x, first,
                    (size_t)clip.w * 4);
}

/* 16.16 reciprocals of 1..255, so the blend needs no division (the Cortex-A9
 * has no integer divide instruction). */
static const uint32_t *cpuReciprocals()
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 1; i < 256; ++i)
            table[i] = (65536 + i / 2) / i;
    return table;
}

/* Source over destination for straight (not premultiplied) RGBA, the same
 * result as the bitmapBlit shader: a = sa + da(1 - sa),
 * rgb = (src*sa + dst*da(1 - sa)) / a. */
static inline uint32_t cpuOver(uint32_t d, uint32_t s, uint32_t opacity, const uint32_t *recip)
{
    uint32_t sa = s >> 24;
    if (opacity != 255)
        sa = (sa * opacity + 127) / 255;
    if (sa == 0)
        return d;
    const uint32_t da = d >> 24;
    if (sa == 255 || da == 0)
        return (s & 0x00FFFFFF) | (sa << 24);
    const uint32_t co2 = (da * (255 - sa) + 127) / 255;
    const uint32_t ra = sa + co2;
    const uint32_t inv = recip[ra];
    uint32_t out = ra << 24;
    for (int shift = 0; shift < 24; shift += 8)
    {
        const uint32_t v = ((((s >> shift) & 0xFF) * sa + ((d >> shift) & 0xFF) * co2) * inv + 0x8000) >> 16;
        out |= (v > 255 ? 255 : v) << shift;
    }
    return out;
}

static inline uint32_t cpuLerp(uint32_t a, uint32_t b, uint32_t f)
{
    /* f is 0..256 */
    const uint32_t rb = ((a & 0x00FF00FF) * (256 - f) + (b & 0x00FF00FF) * f) >> 8;
    const uint32_t ga = (((a >> 8) & 0x00FF00FF) * (256 - f) + ((b >> 8) & 0x00FF00FF) * f);
    return (rb & 0x00FF00FF) | (ga & 0xFF00FF00);
}

/* A copy of a GPU bitmap's pixels in memory, kept until the bitmap changes.
 * The caller has materialized any pending clear. */
static bool readbackSurface(BitmapPrivate *p)
{
#ifdef __vita__
    const bool exact16 = p->gl.fmt16 && !p->imageCrop.active() && !p->animation.enabled;
    if (!exact16)
#endif
    cpuPromote(p);
    if (p->surface)
    {
        if (p->readListed)
            readbackList.splice(readbackList.end(), readbackList, p->readIter);
        return true;
    }
    p->allocSurface();
    if (!p->surface)
    {
        dropAllReadbacks();
        p->allocSurface();
        if (!p->surface)
            return false;
    }
    readbackBytes += (size_t)p->surface->w * p->surface->h * 4;
    p->readIter = readbackList.insert(readbackList.end(), p);
    p->readListed = true;
    while (readbackBytes > readbackBudget && readbackList.front() != p)
        readbackList.front()->dropReadback();

#ifdef __vita__
        if (exact16)
        {
            bool exact = false;
            if (tex16FillExact(p, static_cast<uint8_t *>(p->surface->pixels), p->surface->pitch, &exact))
                return true;
            p->dropReadback();
            return false;
        }
        /*
         * vitaGL keeps ordinary RGBA8 texture storage in CPU-visible mapped
         * memory.  Reading that storage directly is both cheaper and safer
         * than glReadPixels on Vita: the latter can return zeroes for an FBO
         * texture (breaking VX Ace's windowskin colour sampling) and has also
         * faulted the physical Vita GPU in diagnostic captures.
         */
        glFinish();
        const Uint8 *texturePixels = static_cast<const Uint8 *>(
            vglGetTexDataPointerByID(p->gl.tex.gl));
        if (texturePixels)
        {
            const size_t sourcePitch =
                static_cast<size_t>((p->gl.width + 7) & ~7) * 4;
            const size_t copyWidth = static_cast<size_t>(p->gl.width) * 4;
            Uint8 *surfacePixels = static_cast<Uint8 *>(p->surface->pixels);
            for (int row = 0; row < p->gl.height; ++row)
                std::memcpy(surfacePixels + row * p->surface->pitch,
                            texturePixels + row * sourcePitch, copyWidth);
        }
        else
        {
            vitaDiagLog("BITMAP", "get_pixel_texture_data_missing tex=%u size=%dx%d",
                        p->gl.tex.gl, p->gl.width, p->gl.height);
            FBO::bind(p->gl.fbo);
            glState.viewport.pushSet(IntRect(0, 0, p->gl.width, p->gl.height));
            gl.ReadPixels(0, 0, p->gl.width, p->gl.height, GL_RGBA, GL_UNSIGNED_BYTE,
                          p->surface->pixels);
            glState.viewport.pop();
        }
#else
        FBO::bind(p->gl.fbo);
        glState.viewport.pushSet(IntRect(0, 0, p->gl.width, p->gl.height));
        gl.ReadPixels(0, 0, p->gl.width, p->gl.height, GL_RGBA, GL_UNSIGNED_BYTE, p->surface->pixels);
        glState.viewport.pop();
#endif
    return true;
}

/* Pixels of a blit source in memory, or null when only the GPU can do the
 * blit. Loaded images are read back once and the copy is kept until they
 * change; very large ones are left to the GPU. */
static SDL_Surface *cpuSourcePixels(const Bitmap &source, BitmapPrivate *sp)
{
    if (source.megaSurface())
        return source.megaSurface();
    if (source.isAnimated() || source.hasHires())
        return 0;
    if (sp->cpu)
        return sp->cpu;
    if ((int64_t)source.width() * source.height() > 2048 * 1024)
        return 0;
    clearRead(sp);
    return readbackSurface(sp) ? sp->surface : 0;
}

/* Blend one colour over dst[x0..x1) x [y0..y1), exactly as cpuOver would
 * pixel by pixel. Over an opaque pixel each output channel depends only on
 * the same destination channel, so those are looked up in tables built with
 * cpuOver itself. */
static void cpuBlendConstant(SDL_Surface *dst, int x0, int y0, int x1, int y1,
                             uint32_t s, int opacity, const uint32_t *recip)
{
    uint32_t sa = s >> 24;
    if (opacity != 255)
        sa = (sa * opacity + 127) / 255;
    if (sa == 0)
        return;
    uint8_t *dp = (uint8_t *)dst->pixels;
    const uint32_t overClear = (s & 0x00FFFFFF) | (sa << 24);
    if (sa == 255)
    {
        cpuFill(dst, IntRect(x0, y0, x1 - x0, y1 - y0), overClear);
        return;
    }
    uint32_t red[256], green[256], blue[256];
    uint32_t alpha = 0;
    for (uint32_t c = 0; c < 256; ++c)
    {
        const uint32_t o = cpuOver(0xFF000000u | (c * 0x010101u), s, opacity, recip);
        red[c] = o & 0xFF;
        green[c] = o & 0xFF00;
        blue[c] = o & 0xFF0000;
        alpha = o & 0xFF000000u;
    }
    /* Tints are drawn in layers, so most pixels under a later one are
     * already half covered, and those areas are mostly one colour: the
     * last blend is kept and reused for the same pixel. */
    uint32_t lastIn = 0, lastOut = overClear;
    for (int y = y0; y < y1; ++y)
    {
        uint32_t *row = (uint32_t *)(dp + (size_t)y * dst->pitch);
        const uint8_t *next = (const uint8_t *)row + dst->pitch;
        const bool more = y + 1 < y1;
        for (int x = x0; x < x1; ++x)
        {
            if (more && ((x - x0) & 7) == 0)
                __builtin_prefetch(next + (size_t)x * 4, 1);
            const uint32_t d = row[x];
            if (d == lastIn)
            {
                row[x] = lastOut;
                continue;
            }
            const uint32_t da = d >> 24;
            lastIn = d;
            if (da == 255)
                lastOut = alpha | red[d & 0xFF] | green[(d >> 8) & 0xFF] | blue[(d >> 16) & 0xFF];
            else if (da == 0)
                lastOut = overClear;
            else
                lastOut = cpuOver(d, s, opacity, recip);
            row[x] = lastOut;
        }
    }
}

/* Blend src[sourceRect] over dst[destRect]. Both rects have positive size
 * and were already shrunk to their bitmaps by the caller; they are clipped
 * again here so a rounding step can never index outside either surface. */
/* Per row of a blit source, the columns [first, end) holding every pixel that
 * is not fully transparent (first == end for an empty row). A blit draws
 * nothing for a clear source pixel, so it only has to visit these columns:
 * the 3D dungeon walls are trapezoids in rectangles about five times their
 * size. Worked out the second time an unchanged image is drawn from, so an
 * image that changes between every use never pays for the scan. */
static void cpuFindRowSpans(const SDL_Surface *s, uint32_t *spans)
{
    for (int y = 0; y < s->h; ++y)
    {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)s->pixels + (size_t)y * s->pitch);
        int first = 0, end = s->w;
        while (first < end && (row[first] >> 24) == 0)
            ++first;
        while (end > first && (row[end - 1] >> 24) == 0)
            --end;
        spans[(size_t)y * 2] = first;
        spans[(size_t)y * 2 + 1] = end;
    }
}

static const uint32_t *cpuRowSpans(BitmapPrivate *sp, SDL_Surface *s)
{
    if (sp->spansVersion == sp->contentVersion && sp->spansPixels == s->pixels &&
        sp->rowSpans.size() == (size_t)s->h * 2)
        return sp->rowSpans.data();
    if (sp->spansSeenVersion != sp->contentVersion || sp->spansSeenPixels != s->pixels)
    {
        sp->spansSeenVersion = sp->contentVersion;
        sp->spansSeenPixels = s->pixels;
        return 0;
    }
    sp->rowSpans.resize((size_t)s->h * 2);
    cpuFindRowSpans(s, sp->rowSpans.data());
    sp->spansVersion = sp->contentVersion;
    sp->spansPixels = s->pixels;
    return sp->rowSpans.data();
}

static void cpuBlit(SDL_Surface *dst, const IntRect &destRect, SDL_Surface *src,
                    const IntRect &sourceRect, int opacity, bool smooth,
                    const uint32_t *spans = 0)
{
    const uint32_t *recip = cpuReciprocals();
    const int x0 = std::max(destRect.x, 0), y0 = std::max(destRect.y, 0);
    const int x1 = std::min(destRect.x + destRect.w, dst->w);
    const int y1 = std::min(destRect.y + destRect.h, dst->h);
    if (x1 <= x0 || y1 <= y0 || src->w <= 0 || src->h <= 0)
        return;
    const int sx0 = clamp(sourceRect.x, 0, src->w - 1), sy0 = clamp(sourceRect.y, 0, src->h - 1);
    const int sx1 = clamp(sourceRect.x + sourceRect.w - 1, sx0, src->w - 1);
    const int sy1 = clamp(sourceRect.y + sourceRect.h - 1, sy0, src->h - 1);
    const uint8_t *sp = (const uint8_t *)src->pixels;
    uint8_t *dp = (uint8_t *)dst->pixels;

    if (sourceRect.w == destRect.w && sourceRect.h == destRect.h)
    {
        /* Clip once against the source as well, then run plain rows. */
        const int offX = sourceRect.x - destRect.x, offY = sourceRect.y - destRect.y;
        const int cx0 = std::max(x0, -offX), cx1 = std::min(x1, src->w - offX);
        const int cy0 = std::max(y0, -offY), cy1 = std::min(y1, src->h - offY);
        if (cx1 <= cx0)
            return;
        for (int y = cy0; y < cy1; ++y)
        {
            int rx0 = cx0, rx1 = cx1;
            if (spans)
            {
                rx0 = std::max(rx0, (int)spans[(size_t)(y + offY) * 2] - offX);
                rx1 = std::min(rx1, (int)spans[(size_t)(y + offY) * 2 + 1] - offX);
                if (rx1 <= rx0)
                    continue;
            }
            const int count = rx1 - rx0;
            const uint32_t *in = (const uint32_t *)(sp + (size_t)(y + offY) * src->pitch) + rx0 + offX;
            uint32_t *out = (uint32_t *)(dp + (size_t)y * dst->pitch) + rx0;
            /* The loop waits on memory, not on arithmetic (28 ns a pixel
             * on the Vita against 2 for a fill), so the next row of both
             * images is fetched while this one is drawn, one cache line in
             * eight pixels. */
            const bool more = y + 1 < cy1;
            const uint8_t *nextIn = (const uint8_t *)in + src->pitch;
            const uint8_t *nextOut = (const uint8_t *)out + dst->pitch;
            int i = 0;
#if defined(__vita__) && defined(__ARM_NEON)
            i = cpuBlitOpaquePrefix(out, in, count, opacity);
#endif
            if (opacity == 255)
            {
                /* Four pixels at a time: walls are mostly runs that are all
                 * opaque (copied) or all clear (skipped). Mixed groups go
                 * pixel by pixel below. (Copying opaque runs with memcpy was
                 * measured slower on the Vita: 5.8 ms against 2.2 ms for a
                 * 171x336 wall.) */
                for (; i + 4 <= count; i += 4)
                {
                    if (more && (i & 7) == 0)
                    {
                        __builtin_prefetch(nextIn + (size_t)i * 4);
                        __builtin_prefetch(nextOut + (size_t)i * 4, 1);
                    }
                    const uint32_t s0 = in[i], s1 = in[i + 1], s2 = in[i + 2], s3 = in[i + 3];
                    if ((s0 & s1 & s2 & s3) >= 0xFF000000u)
                    {
                        out[i] = s0; out[i + 1] = s1; out[i + 2] = s2; out[i + 3] = s3;
                        continue;
                    }
                    if (((s0 | s1 | s2 | s3) >> 24) == 0)
                        continue;
                    for (int k = i; k < i + 4; ++k)
                    {
                        const uint32_t s = in[k];
                        const uint32_t sa = s >> 24;
                        if (sa == 0)
                            continue;
                        if (sa == 255 || (out[k] >> 24) == 0)
                            out[k] = s;
                        else
                            out[k] = cpuOver(out[k], s, 255, recip);
                    }
                }
                for (; i < count; ++i)
                {
                    const uint32_t s = in[i];
                    const uint32_t sa = s >> 24;
                    if (sa == 0)
                        continue;
                    /* Opaque source, or nothing underneath: a plain copy. */
                    if (sa == 255 || (out[i] >> 24) == 0)
                        out[i] = s;
                    else
                        out[i] = cpuOver(out[i], s, 255, recip);
                }
            }
            else
            {
                for (; i < count; ++i)
                {
                    if (more && (i & 7) == 0)
                    {
                        __builtin_prefetch(nextIn + (size_t)i * 4);
                        __builtin_prefetch(nextOut + (size_t)i * 4, 1);
                    }
                    if (in[i] >> 24)
                        out[i] = cpuOver(out[i], in[i], opacity, recip);
                }
            }
        }
        return;
    }

    /* One source pixel stretched over the rect: a colour tint drawn from a
     * 1x1 bitmap (3D dungeon darkness, screen fades). Interpolating a pixel
     * with itself gives the pixel, so every destination pixel gets the same
     * source colour and the blit is a fill or a single blend. */
    if (sx0 == sx1 && sy0 == sy1)
    {
        cpuBlendConstant(dst, x0, y0, x1, y1,
                         ((const uint32_t *)(sp + (size_t)sy0 * src->pitch))[sx0], opacity, recip);
        return;
    }

    /* Scaled: map destination pixel centres into the source rect (16.16). */
    const int64_t stepX = ((int64_t)sourceRect.w << 16) / destRect.w;
    const int64_t stepY = ((int64_t)sourceRect.h << 16) / destRect.h;
    /* Every row samples the same columns; work them out once. */
    static std::vector<uint32_t> columns;
    columns.resize(x1 - x0);
    for (int x = x0; x < x1; ++x)
    {
        int64_t u = (int64_t)(x - destRect.x) * stepX + stepX / 2 - (smooth ? 0x8000 : 0);
        if (u < 0) u = 0;
        const uint32_t sx = (uint32_t)clamp(sourceRect.x + (int)(u >> 16), sx0, sx1);
        const uint32_t fx = smooth ? (uint32_t)((u & 0xFFFF) >> 8) : 0;
        columns[x - x0] = sx | (fx << 24);
    }
    for (int y = y0; y < y1; ++y)
    {
        int64_t v = (int64_t)(y - destRect.y) * stepY + stepY / 2 - (smooth ? 0x8000 : 0);
        if (v < 0) v = 0;
        int sy = sourceRect.y + (int)(v >> 16);
        const uint32_t fy = smooth ? (uint32_t)((v & 0xFFFF) >> 8) : 0;
        sy = clamp(sy, sy0, sy1);
        const int syn = std::min(sy + 1, sy1);
        const uint32_t *srow = (const uint32_t *)(sp + (size_t)sy * src->pitch);
        const uint32_t *srown = (const uint32_t *)(sp + (size_t)syn * src->pitch);
        uint32_t *drow = (uint32_t *)(dp + (size_t)y * dst->pitch);
        for (int x = x0; x < x1; ++x)
        {
            const uint32_t column = columns[x - x0];
            const int sx = (int)(column & 0xFFFFFF);
            uint32_t s;
            if (smooth)
            {
                const uint32_t fx = column >> 24;
                const int sxn = std::min(sx + 1, sx1);
                s = cpuLerp(cpuLerp(srow[sx], srow[sxn], fx), cpuLerp(srown[sx], srown[sxn], fx), fy);
            }
            else
                s = srow[sx];
            drow[x] = cpuOver(drow[x], s, opacity, recip);
        }
    }
}

#ifdef __vita__
/* A cropped file bitmap can be a blit source without expanding it into a
 * full GPU texture. Treat its stored rectangle as a surface with a padded
 * stride. Pixels outside it are transparent and leave the destination alone. */
static bool cpuBlitCropped(SDL_Surface *dst, const IntRect &destRect,
                           BitmapPrivate *src, const IntRect &sourceRect, int opacity)
{
    const ImageCrop &crop = src->imageCrop;
    if (!crop.active() || !src->bands.empty() || (crop.background >> 24) != 0 ||
        sourceRect.w != destRect.w || sourceRect.h != destRect.h)
        return false;

    const IntRect local(sourceRect.x - crop.x, sourceRect.y - crop.y,
                        sourceRect.w, sourceRect.h);
    const IntRect visible = cpuClip(local, crop.width, crop.height);
    if (!visible.w || !visible.h)
        return true;

    /* glFinish is required if this source is a previous render target. */
    gl.Finish();
    SDL_Surface pixels{};
    pixels.pixels = vglGetTexDataPointerByID(src->gl.tex.gl);
    if (!pixels.pixels)
        return false;
    pixels.w = crop.width;
    pixels.h = crop.height;
    pixels.pitch = ((crop.width + 7) & ~7) * 4;
    const IntRect target(destRect.x + visible.x - local.x, destRect.y + visible.y - local.y,
                         visible.w, visible.h);
    cpuBlit(dst, target, &pixels, visible, opacity, false);
    return true;
}
#endif

static SDL_Surface *readImageStream(SDL_RWops &ops, const char *ext)
{
#ifdef __vita__
    // The Vita decoder reads the archive stream itself. A whole-file vector
    // here duplicates the compressed input and can exhaust the C heap before
    // the graphics allocator has a chance to reclaim cached textures.
    (void)ext;
    return IMG_LoadTyped_RW(&ops, 1, "VITA_BITMAP");
#else
    std::vector<uint8_t> bytes;
    const Sint64 length = SDL_RWsize(&ops);
    if (length > 0 && length < (64 << 20))
    {
        bytes.resize(size_t(length));
        if (SDL_RWread(&ops, bytes.data(), 1, bytes.size()) != bytes.size())
            bytes.clear();
    }
    if (!bytes.empty())
    {
        SDL_RWclose(&ops);
        return IMG_LoadTyped_RW(SDL_RWFromConstMem(bytes.data(), int(bytes.size())), 1, ext);
    }
    SDL_RWseek(&ops, 0, RW_SEEK_SET);
    return IMG_LoadTyped_RW(&ops, 1, ext);
#endif
}

struct BitmapOpenHandler : FileSystem::OpenHandler
{
    // Non-GIF
    SDL_Surface *surface;
    
    // GIF
    std::string error;
    gif_animation *gif;
    std::vector<unsigned char> gifData;
    
    
    // The file that was read, for "Reused file images".
    std::string path;
    int64_t size = -1, mtime = -1;

    BitmapOpenHandler()
    : surface(0), gif(0)
    {}

    ~BitmapOpenHandler() { resetGif(); }

    void resetGif()
    {
        if (gif) {
            gif_finalise(gif);
            delete gif;
            gif = nullptr;
        }
    }

    void opening(const char *physfsPath) override
    {
        path = physfsPath;
        PHYSFS_Stat st;
        if (PHYSFS_stat(physfsPath, &st))
        {
            size = st.filesize;
            mtime = st.modtime;
        }
        else
            size = mtime = -1;
    }
    
    bool tryRead(SDL_RWops &ops, const char *ext)
    {
        error.clear();
        if (IMG_isGIF(&ops)) {
            auto closeStream = [](SDL_RWops *rw) { SDL_RWclose(rw); };
            std::unique_ptr<SDL_RWops, decltype(closeStream)> stream(&ops, closeStream);
            const Sint64 length = SDL_RWsize(stream.get());
            if (length <= 0 || uint64_t(length) > gifData.max_size()) {
                error = "Invalid GIF stream size";
                return false;
            }
            gifData.resize(static_cast<size_t>(length));
            if (SDL_RWseek(stream.get(), 0, RW_SEEK_SET) < 0 ||
                SDL_RWread(stream.get(), gifData.data(), 1, gifData.size()) != gifData.size()) {
                error = "Incomplete GIF stream read";
                return false;
            }
            stream.reset();

            // Use libnsgif to initialise the gif data
            gif = new gif_animation;
            
            gif_bitmap_callback_vt gif_bitmap_callbacks = {
                gif_bitmap_create,
                gif_bitmap_destroy,
                gif_bitmap_get_buffer,
                gif_bitmap_set_opaque,
                gif_bitmap_test_opaque,
                gif_bitmap_modified
            };
            
            gif_create(gif, &gif_bitmap_callbacks);
            
            int status;
            do {
                status = gif_initialise(gif, gifData.size(), gifData.data());
                if (status != GIF_OK && status != GIF_WORKING) {
                    resetGif();
                    error = "Failed to initialize GIF (Error " + std::to_string(status) + ")";
                    return false;
                }
            } while (status != GIF_OK);
            
            // Decode the first frame
            status = gif_decode_frame(gif, 0);
            if (status != GIF_OK && status != GIF_WORKING) {
                error = "Failed to decode first GIF frame. (Error " + std::to_string(status) + ")";
                resetGif();
                return false;
            }
        } else {
            surface = readImageStream(ops, ext);
        }
#ifdef MKXPZ_VITA_DIAGNOSTICS
        if (!surface && !gif)
        {
            const Sint64 streamSize = ops.size ? ops.size(&ops) : -1;
            unsigned char magic[8] = {0};
            if (ops.seek && ops.seek(&ops, 0, RW_SEEK_SET) == 0 && ops.read)
                ops.read(&ops, magic, 1, sizeof(magic));
            vitaDiagLog("IMGDIAG",
                        "decode_failed ext=%s stream_size=%lld magic=%02x%02x%02x%02x%02x%02x%02x%02x sdl_error=%s",
                        ext ? ext : "<null>", (long long)streamSize,
                        magic[0], magic[1], magic[2], magic[3],
                        magic[4], magic[5], magic[6], magic[7],
                        SDL_GetError());
        }
#endif
        return (surface || gif);
    }
};

/* The 32-bit pixels a dithered 16-bit image stands for, in its stored
 * layout (gl.width x gl.height, the crop rectangle for a cropped image),
 * written to dst. From the file when it still reads the same (exact),
 * otherwise expanded from the 16-bit texels. */
static bool tex16FillExact(BitmapPrivate *p, uint8_t *dst, size_t dstPitch, bool *exact)
{
#ifdef __vita__
    const int w = p->gl.width, h = p->gl.height;
    *exact = false;
    const Uint64 t0 = SDL_GetPerformanceCounter();
    SDL_Surface *s = 0;
    if (!p->fileKey.empty())
    {
        AssetPrefetch::FileInfo file;
        s = AssetPrefetch::takeImage(p->fileKey, &file);
        if (s && file.size >= 0 && (file.size != p->fileSize || file.mtime != p->fileTime))
        {
            SDL_FreeSurface(s);
            s = 0;
        }
        if (!s)
        {
            BitmapOpenHandler handler;
            try { shState->fileSystem().openRead(handler, p->fileKey.c_str()); } catch (...) {}
            if (handler.surface && handler.size == p->fileSize && handler.mtime == p->fileTime)
                s = handler.surface;
            else if (handler.surface)
                SDL_FreeSurface(handler.surface);
        }
    }
    if (s && SDL_VitaGetImageBands(s))
    {
        SDL_FreeSurface(s);
        s = 0;
    }
    if (s)
    {
        SDL_VitaImageCrop dc;
        const bool packed = SDL_VitaGetImageCrop(s, &dc);
        if (!packed)
            BitmapPrivate::ensureFormat(s, SDL_PIXELFORMAT_ABGR8888);
        const uint8_t *src = 0;
        size_t pitch = 0;
        const ImageCrop &c = p->imageCrop;
        if (packed)
        {
            if (c.active() && dc.x == c.x && dc.y == c.y && dc.width == w && dc.height == h)
                src = static_cast<const uint8_t *>(s->pixels), pitch = size_t(w) * 4;
        }
        else if (s && c.active())
        {
            if (s->w == c.logicalWidth && s->h == c.logicalHeight)
                src = static_cast<const uint8_t *>(s->pixels) + size_t(c.y) * s->pitch + size_t(c.x) * 4,
                pitch = s->pitch;
        }
        else if (s && s->w == w && s->h == h)
            src = static_cast<const uint8_t *>(s->pixels), pitch = s->pitch;
        if (src)
        {
            for (int y = 0; y < h; ++y)
                memcpy(dst + y * dstPitch, src + y * pitch, size_t(w) * 4);
            *exact = true;
        }
        if (s)
            SDL_FreeSurface(s);
    }
    if (!*exact)
    {
        if (p->parked || p->gl.tex == TEX::ID(0))
            return false;
        gl.Finish();
        const uint8_t *texels = static_cast<const uint8_t *>(vglGetTexDataPointerByID(p->gl.tex.gl));
        if (!texels)
            return false;
        const size_t pitch = size_t((w + 7) & ~7) * 2;
        for (int y = 0; y < h; ++y)
        {
            const uint8_t *row = texels + y * pitch;
            uint8_t *out = dst + y * dstPitch;
            for (int x = 0; x < w; ++x)
                tex16::unpack(uint16_t(row[2 * x] | (row[2 * x + 1] << 8)), p->gl.fmt16, out + 4 * x);
        }
        Tex16::stats.lossy++;
        if (Tex16::logged < 64)
        {
            ++Tex16::logged;
            fprintf(stderr, "[tex16] lossy %dx%d %.120s (file unreadable or changed)\n", w, h, p->fileKey.c_str());
        }
    }
    Tex16::stats.exactReads++;
    Tex16::stats.decodeMs += double(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                             double(SDL_GetPerformanceFrequency());
    return true;
#else
    (void)p; (void)dst; (void)dstPitch; *exact = false;
    return false;
#endif
}

/* Turn a dithered 16-bit image back into an ordinary 32-bit render target
 * holding the file's pixels (or no defined pixels with discardContents, for
 * a full clear). The bitmap's crop and file identity stay as they were. */
static void tex16Promote(BitmapPrivate *p, const char *why, bool discardContents)
{
#ifdef __vita__
    if (!p->gl.fmt16)
        return;
    ensureResident(p);
    const int w = p->gl.width, h = p->gl.height;
    const FBO::ID bound = FBO::boundFramebufferID;
    TEXFBO full;
    bool exact = false;
    if (discardContents)
    {
        full = shState->texPool().request(w, h);
        Tex16::stats.blankPromotes++;
    }
    else
    {
        full = shState->texPool().request(w, h);
        try
        {
            gl.Finish();
            uint8_t *dst = static_cast<uint8_t *>(vglGetTexDataPointerByID(full.tex.gl));
            if (dst)
            {
                const size_t pitch = size_t((w + 7) & ~7) * 4;
                if (!tex16FillExact(p, dst, pitch, &exact))
                    throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
            }
            else
            {
                std::vector<uint8_t> pixels;
                try { pixels.resize(size_t(w) * h * 4); }
                catch (const std::bad_alloc &)
                {
                    throw Exception(Exception::MKXPError,
                                    "Bitmap %dx%d: out of memory restoring 16-bit image", w, h);
                }
                if (!tex16FillExact(p, pixels.data(), size_t(w) * 4, &exact))
                    throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
                TEXFBO::uploadImage(full, w, h, pixels.data(), GL_RGBA);
                relinkAfterUpload(full);
            }
        }
        catch (...)
        {
            shState->texPool().releaseUncached(full);
            FBO::bind(bound);
            throw;
        }
    }
    FBO::bind(bound);
    TEXFBO old = p->gl;
    full.selfHires = old.selfHires;
    p->gl = full;
    shState->texPool().releaseUncached(old);
    Tex16::stats.promoted++;
    if (exact)
        Tex16::stats.promotedExact++;
    Tex16::stats.promotedBytes += uint64_t(w) * h * 4;
    if (Tex16::logged < 64)
    {
        ++Tex16::logged;
        fprintf(stderr, "[tex16] promote %s %dx%d %s %.120s\n", why, w, h,
                discardContents ? "blank" : exact ? "exact" : "lossy", p->fileKey.c_str());
    }
#else
    (void)p; (void)why; (void)discardContents;
#endif
}

/* Parked file images.
 *
 * Games keep many loaded images they no longer draw: LonaRPG holds every
 * character part sheet it ever composed a sprite from (@chs_materials, ~80
 * MB of 16-bit textures at the title), and only blits from them when a
 * character changes clothes. With graphics memory that full, the next scene
 * has nowhere to go.
 *
 * A dithered 16-bit image is a copy of its file (Tex16), so when graphics
 * memory runs low the ones not used for a while give their texture back and
 * keep only their size, format and file identity. The first use after that
 * (a sprite drawing it, a blit from it, anything that reads its texture: see
 * ensureResident) reads the file again. Images used this frame are never
 * parked, and the GPU may still read a parked texture from the frame before:
 * vitaGL frees texture storage only after the frames that use it.
 *
 * Off with ux0:/data/hardrpg/park_off.flag (read once per launch). */
namespace Park
{
#ifdef __vita__
/* Below this much free graphics memory (both pools) images are parked... */
constexpr size_t lowFree = 24u << 20;
/* ...until this much is free. */
constexpr size_t targetFree = 40u << 20;
/* Not used for this many frames: 5 s for images only ever blitted from
 * (part sheets, tilesets), 60 s for images that were on screen. */
constexpr unsigned idleFrames = 300;
constexpr unsigned idleShownFrames = 3600;
static int enabled = -1;
#endif
struct Stats
{
    unsigned parked = 0, restored = 0, failed = 0;
    uint64_t parkedBytes = 0, restoredBytes = 0;
    double restoreMs = 0, maxRestoreMs = 0;
    /* Compressed copies kept, refused (poor ratio or budget), and used. */
    unsigned copies = 0, copyRefused = 0, copyRestores = 0, copyRaw = 0;
    uint64_t copyRawBytes = 0, copyPackedBytes = 0;
    double copyMs = 0, maxCopyMs = 0, fileRestoreMs = 0, maxFileRestoreMs = 0;
    /* Part of copyMs spent reading the texture out of graphics memory. */
    double copyReadMs = 0;
    unsigned copyBulk = 0, copySkippedCode = 0, poolDrops = 0;
};
static Stats stats;
static unsigned logged = 0;

#ifdef __vita__
static bool on()
{
    if (enabled < 0)
    {
        SceIoStat st;
        enabled = sceIoGetstat("ux0:/data/hardrpg/park_off.flag", &st) >= 0 ? 0 : 1;
    }
    return enabled == 1;
}

static bool parkable(const BitmapPrivate *p)
{
    return !p->parked && !p->parkPin && p->gl.fmt16 && p->gl.tex != TEX::ID(0) && p->gl.fbo == FBO::ID(0) &&
           !p->cpu && p->bands.empty() && !p->animation.enabled && !p->selfHires &&
           !p->selfLores && !p->megaSurface && !p->pendingClear && !p->fileKey.empty() &&
           p->fileSize >= 0 && p->contentVersion == p->fileVersion;
}

/* Idle composed 32-bit FBO targets (e.g. dynamically assembled character sheets
 * in LonaRPG that hold >100 MiB of VRAM/RAM across maps). Only large targets
 * (>= 64K pixels) not currently bound and not drawn/written recently are
 * eligible, and only when they RLE-compress cleanly into a lossless copy. */
static bool parkableTarget(const BitmapPrivate *p)
{
    return !p->parked && !p->parkPin && !p->gl.fmt16 && p->gl.tex != TEX::ID(0) && p->gl.fbo != FBO::ID(0) &&
           !p->cpu && p->bands.empty() && !p->animation.enabled && !p->selfHires &&
           !p->selfLores && !p->megaSurface && !p->pendingClear && p->fileKey.empty() &&
           size_t(p->gl.width) * p->gl.height >= 65536u &&
           p->gl.fbo != FBO::boundFramebufferID;
}

/* At most this much RAM for compressed copies; a copy may be at most
 * 1/copyRatio of the image (part sheets are mostly transparent). */
constexpr size_t copyBudget = 24u << 20;
constexpr size_t copyRatio = 3;
/* Images that do not compress (tilesets, opaque sheets) are kept as they
 * are, within the same budget, while the C heap keeps this much free. */
constexpr size_t rawHeapFloor = 24u << 20;
/* Minimum free C heap required to keep a lossless 32-bit target copy. */
constexpr size_t targetHeapFloor = 12u << 20;

static size_t heapFree()
{
    const struct mallinfo mi = mallinfo();
    return size_t(mi.fordblks);
}

static size_t kernelUserFree()
{
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) == 0 && info.size_user > 0)
        return size_t(info.size_user);
    return 0;
}

/* p->parkCopy as literal runs: the w x h words with a header per 32768. */
static bool keepRaw(BitmapPrivate *p, const uint16_t *tex, size_t pitch)
{
    const int w = p->gl.width, h = p->gl.height;
    const size_t pixels = size_t(w) * h;
    const size_t words = pixels + (pixels + 0x7fff) / 0x8000;
    if (parkCopyBytes + words * 2 > copyBudget || heapFree() < rawHeapFloor + words * 2)
        return false;
    std::vector<uint16_t> &out = p->parkCopy;
    try { out.resize(words); }
    catch (const std::bad_alloc &) { std::vector<uint16_t>().swap(out); return false; }
    uint16_t *o = out.data();
    size_t left = 0; /* words left in the open literal run */
    for (int y = 0; y < h; ++y)
    {
        const uint16_t *row = tex + pitch * y;
        int x = 0;
        while (x < w)
        {
            if (!left)
            {
                const size_t done = size_t(y) * w + x;
                left = std::min(pixels - done, size_t(0x8000));
                *o++ = uint16_t(left - 1);
            }
            const size_t n = std::min(left, size_t(w - x));
            sceClibMemcpy(o, row + x, n * 2);
            o += n;
            x += int(n);
            left -= n;
        }
    }
    return o == out.data() + out.size();
}

/* Run-length codes the w x h 16-bit texture of p (rows padded to 8 pixels)
 * into p->parkCopy. Word h: bit 15 set = (h & 0x7fff) + 1 copies of the
 * next word; clear = the next h + 1 words as they are. Gives up when the
 * code grows past the ratio limit or the budget. */
/* Words the run-length code of one row would take on its own (an estimate:
 * runs and literal groups that cross rows are counted per row). */
static size_t rowCodeWords(const uint16_t *r, int w)
{
    size_t words = 0;
    bool inLit = false;
    int x = 0;
    while (x < w)
    {
        const uint16_t v = r[x];
        int e = x + 1;
        while (e < w && r[e] == v)
            ++e;
        if (e - x >= 2)
        {
            words += 2;
            inLit = false;
        }
        else
        {
            words += inLit ? 1 : 2;
            inLit = true;
        }
        x = e;
    }
    return words;
}

static void keepCopy(BitmapPrivate *p)
{
    const int w = p->gl.width, h = p->gl.height;
    const size_t pixels = size_t(w) * h;
    const size_t limit = std::min(pixels / copyRatio, (copyBudget - std::min(copyBudget, parkCopyBytes)) / 2);
    const uint16_t *tex = static_cast<const uint16_t *>(vglGetTexDataPointerByID(p->gl.tex.gl));
    if (!tex || limit < 64 || kernelUserFree() < (12u << 20))
    {
        ++stats.copyRefused;
        return;
    }
    const Uint64 t0 = SDL_GetPerformanceCounter();
    const size_t pitch = size_t((w + 7) & ~7);
    /* Graphics memory is not cached, so reading it pixel by pixel is slow.
     * Rows are taken into ordinary RAM in 64 KiB chunks with the system
     * memcpy vitaGL uses for such memory. A fixed small buffer, never one
     * the size of the image: parking runs when memory is shortest, and a
     * large block then could come from the kernel pages the texture
     * fallback needs. Sixteen sample rows tell first whether the image will
     * code at all; opaque ones (tilesets, painted sheets) go straight to
     * the raw copy instead of coding a third of the image first. */
    const size_t chunkRows = std::max<size_t>(1, 32768 / pitch);
    std::vector<uint16_t> chunk(chunkRows * pitch);
    bool tryCode = true;
    if (h >= 32)
    {
        size_t est = 0;
        for (int k = 0; k < 16; ++k)
        {
            sceClibMemcpy(chunk.data(), tex + pitch * size_t((2 * k + 1) * h / 32), pitch * 2);
            est += rowCodeWords(chunk.data(), w);
        }
        if (est * size_t(h) / 16 > limit + limit / 4)
        {
            tryCode = false;
            ++stats.copySkippedCode;
        }
    }
    stats.copyReadMs += double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    std::vector<uint16_t> &out = p->parkCopy;
    out.clear();
    if (tryCode)
        out.reserve(std::min(limit, size_t(4096)));
    size_t litAt = SIZE_MAX; /* index of the open literal header */
    uint16_t prev = 0;
    size_t runLen = 0;
    bool ok = tryCode;
    auto flushRun = [&]()
    {
        while (runLen)
        {
            if (runLen == 1)
            {
                if (litAt == SIZE_MAX || out[litAt] == 0x7fff)
                {
                    litAt = out.size();
                    out.push_back(0xffff); /* count 0 after the increment below */
                }
                ++out[litAt];
                out.push_back(prev);
                runLen = 0;
                break;
            }
            const size_t n = std::min(runLen, size_t(0x8000));
            out.push_back(uint16_t(0x8000 | (n - 1)));
            out.push_back(prev);
            litAt = SIZE_MAX;
            runLen -= n;
        }
    };
    size_t chunkAt = 0, chunkEnd = 0; /* rows held in chunk: [chunkAt, chunkEnd) */
    for (int y = 0; y < h && ok; ++y)
    {
        if (size_t(y) >= chunkEnd)
        {
            chunkAt = size_t(y);
            chunkEnd = std::min(size_t(h), chunkAt + chunkRows);
            const Uint64 r0 = SDL_GetPerformanceCounter();
            sceClibMemcpy(chunk.data(), tex + pitch * chunkAt, (chunkEnd - chunkAt) * pitch * 2);
            stats.copyReadMs += double(SDL_GetPerformanceCounter() - r0) * 1000.0 / double(SDL_GetPerformanceFrequency());
            ++stats.copyBulk;
        }
        const uint16_t *r = chunk.data() + pitch * (size_t(y) - chunkAt);
        int x = 0;
        while (x < w)
        {
            const uint16_t v = r[x];
            int e = x + 1;
            while (e < w && r[e] == v)
                ++e;
            if (runLen && v == prev)
                runLen += size_t(e - x);
            else
            {
                flushRun();
                prev = v;
                runLen = size_t(e - x);
            }
            x = e;
        }
        if (out.size() > limit)
            ok = false;
    }
    if (ok)
        flushRun();
    bool raw = false;
    if (!ok || out.size() > limit)
    {
        std::vector<uint16_t>().swap(out);
        raw = keepRaw(p, tex, pitch);
        if (!raw)
            std::vector<uint16_t>().swap(out);
    }
    const double ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    stats.copyMs += ms;
    stats.maxCopyMs = std::max(stats.maxCopyMs, ms);
    if (out.empty())
    {
        ++stats.copyRefused;
        return;
    }
    if (raw)
        ++stats.copyRaw;
    out.shrink_to_fit();
    parkCopyBytes += out.size() * 2;
    ++stats.copies;
    stats.copyRawBytes += pixels * 2;
    stats.copyPackedBytes += out.size() * 2;
}

/* Decodes p->parkCopy into dst (w * h words, no padding). */
static bool expandCopy(const BitmapPrivate *p, uint16_t *dst)
{
    const size_t want = size_t(p->gl.width) * p->gl.height;
    const uint16_t *in = p->parkCopy.data(), *end = in + p->parkCopy.size();
    size_t at = 0;
    while (in < end)
    {
        const uint16_t head = *in++;
        const size_t n = size_t(head & 0x7fff) + 1;
        if (at + n > want)
            return false;
        if (head & 0x8000)
        {
            if (in >= end)
                return false;
            std::fill(dst + at, dst + at + n, *in++);
        }
        else
        {
            if (size_t(end - in) < n)
                return false;
            memcpy(dst + at, in, n * 2);
            in += n;
        }
        at += n;
    }
    return at == want;
}

/* Evicts reloadable 16-bit file-image RAM copies (oldest first) so lossless
 * 32-bit composed target copies can fit inside copyBudget without growing
 * total RAM usage. The file images stay parked and reload from disk on use. */
static size_t evictFileCopies(size_t needBytes, bool force = false)
{
    if (!force && parkCopyBytes + needBytes <= copyBudget)
        return 0;
    std::vector<BitmapPrivate *> files;
    for (BitmapPrivate *b : allBitmapList)
        if (b->parked && !b->parked32 && !b->parkCopy.empty())
            files.push_back(b);
    std::sort(files.begin(), files.end(),
              [](const BitmapPrivate *a, const BitmapPrivate *b)
              { return a->useFrame < b->useFrame; });
    size_t freed = 0;
    for (BitmapPrivate *b : files)
    {
        if (force ? (freed >= needBytes) : (parkCopyBytes + needBytes <= copyBudget))
            break;
        const size_t sz = b->parkCopy.size() * 2;
        parkCopyBytes -= sz;
        freed += sz;
        std::vector<uint16_t>().swap(b->parkCopy);
    }
    return freed;
}

static size_t rowCodeWords32(const uint32_t *r, int w)
{
    size_t words = 0;
    bool inLit = false;
    int x = 0;
    while (x < w)
    {
        const uint32_t v = r[x];
        int e = x + 1;
        while (e < w && r[e] == v)
            ++e;
        if (e - x >= 2)
        {
            words += 2;
            inLit = false;
        }
        else
        {
            words += inLit ? 1 : 2;
            inLit = true;
        }
        x = e;
    }
    return words;
}

/* RLE-encodes a 32-bit FBO target into p->parkCopy32 (lossless) and frees its
 * GPU texture + FBO. Returns bytes freed from GPU pools, or 0 if skipped. */
static size_t parkTarget(BitmapPrivate *p, bool &finishedGpu)
{
    const int w = p->gl.width, h = p->gl.height;
    const size_t pixels = size_t(w) * h;
    const size_t maxWords = pixels * 5 / 8;
    const size_t maxBytes = maxWords * 4;
    if (heapFree() < targetHeapFloor + std::min<size_t>(maxBytes, 1u << 20) ||
        kernelUserFree() < (10u << 20) + std::min<size_t>(maxBytes, 1u << 20))
        return 0;
    if (parkCopyBytes + maxBytes > copyBudget)
        evictFileCopies(maxBytes);
    const size_t budgetWords = (copyBudget - std::min(copyBudget, parkCopyBytes)) / 4;
    const size_t limit = std::min(maxWords, budgetWords);
    if (limit < 64)
    {
        ++stats.copyRefused;
        return 0;
    }
    if (!finishedGpu)
    {
        gl.Finish();
        finishedGpu = true;
    }
    const uint32_t *tex = static_cast<const uint32_t *>(vglGetTexDataPointerByID(p->gl.tex.gl));
    if (!tex)
    {
        ++stats.copyRefused;
        return 0;
    }
    const Uint64 t0 = SDL_GetPerformanceCounter();
    const size_t pitch = size_t((w + 7) & ~7);
    const size_t chunkRows = std::max<size_t>(1, 16384 / pitch);
    std::vector<uint32_t> chunk(chunkRows * pitch);
    if (h >= 32)
    {
        size_t est = 0;
        for (int k = 0; k < 16; ++k)
        {
            sceClibMemcpy(chunk.data(), tex + pitch * size_t((2 * k + 1) * h / 32), pitch * 4);
            est += rowCodeWords32(chunk.data(), w);
        }
        if (est * size_t(h) / 16 > limit + limit / 4)
        {
            ++stats.copySkippedCode;
            ++stats.copyRefused;
            return 0;
        }
    }
    std::vector<uint32_t> &out = p->parkCopy32;
    out.clear();
    bool ok = true;
    try
    {
    out.reserve(std::min(limit, size_t(4096)));
    size_t litAt = SIZE_MAX;
    uint32_t prev = 0;
    size_t runLen = 0;
    auto flushRun = [&]()
    {
        while (runLen)
        {
            if (runLen == 1)
            {
                if (litAt == SIZE_MAX || out[litAt] == 0x7fffffffu)
                {
                    litAt = out.size();
                    out.push_back(0xffffffffu);
                }
                ++out[litAt];
                out.push_back(prev);
                runLen = 0;
                break;
            }
            const size_t n = std::min<size_t>(runLen, 0x7fffffffu);
            out.push_back(uint32_t(0x80000000u | (n - 1)));
            out.push_back(prev);
            litAt = SIZE_MAX;
            runLen -= n;
        }
    };
    size_t chunkAt = 0, chunkEnd = 0;
    for (int y = 0; y < h && ok; ++y)
    {
        if (size_t(y) >= chunkEnd)
        {
            chunkAt = size_t(y);
            chunkEnd = std::min(size_t(h), chunkAt + chunkRows);
            const Uint64 r0 = SDL_GetPerformanceCounter();
            sceClibMemcpy(chunk.data(), tex + pitch * chunkAt, (chunkEnd - chunkAt) * pitch * 4);
            stats.copyReadMs += double(SDL_GetPerformanceCounter() - r0) * 1000.0 / double(SDL_GetPerformanceFrequency());
            ++stats.copyBulk;
        }
        const uint32_t *r = chunk.data() + pitch * (size_t(y) - chunkAt);
        int x = 0;
        while (x < w)
        {
            const uint32_t v = r[x];
            int e = x + 1;
            while (e < w && r[e] == v)
                ++e;
            if (runLen && v == prev)
                runLen += size_t(e - x);
            else
            {
                flushRun();
                prev = v;
                runLen = size_t(e - x);
            }
            x = e;
        }
        if (out.size() > limit)
            ok = false;
    }
    if (ok)
        flushRun();
    }
    catch (const std::bad_alloc &)
    {
        ok = false;
    }
    const double ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    stats.copyMs += ms;
    stats.maxCopyMs = std::max(stats.maxCopyMs, ms);
    if (!ok || out.empty() || out.size() > limit)
    {
        std::vector<uint32_t>().swap(out);
        ++stats.copyRefused;
        return 0;
    }
    out.shrink_to_fit();
    parkCopyBytes += out.size() * 4;
    ++stats.copies;
    stats.copyRawBytes += pixels * 4;
    stats.copyPackedBytes += out.size() * 4;

    const size_t bytes = pixels * 4;
    p->dropReadback();
    TEXFBO old = p->gl;
    shState->texPool().releaseUncached(old);
    p->gl.tex = TEX::ID(0);
    p->gl.fbo = FBO::ID(0);
    p->parked = true;
    p->parked32 = true;
    p->spansVersion = ~0u;
    p->spansPixels = 0;
    ++stats.parked;
    stats.parkedBytes += bytes;
    ++parkedCount;
    parkedBytes += bytes;
    return bytes;
}

static bool expandCopy32(const BitmapPrivate *p, uint32_t *dst, size_t dstPitch)
{
    const int w = p->gl.width, h = p->gl.height;
    const uint32_t *in = p->parkCopy32.data(), *end = in + p->parkCopy32.size();
    std::vector<uint32_t> rowBuf(static_cast<size_t>(w));
    int y = 0, x = 0;
    while (in < end)
    {
        const uint32_t head = *in++;
        const size_t n = size_t(head & 0x7fffffffu) + 1;
        if (head & 0x80000000u)
        {
            if (in >= end)
                return false;
            const uint32_t v = *in++;
            size_t left = n;
            while (left)
            {
                if (y >= h)
                    return false;
                const size_t take = std::min(left, size_t(w - x));
                std::fill(rowBuf.begin() + x, rowBuf.begin() + x + take, v);
                x += int(take);
                left -= take;
                if (x == w)
                {
                    sceClibMemcpy(dst + dstPitch * size_t(y), rowBuf.data(), size_t(w) * 4);
                    x = 0;
                    ++y;
                }
            }
        }
        else
        {
            if (size_t(end - in) < n)
                return false;
            size_t left = n;
            while (left)
            {
                if (y >= h)
                    return false;
                const size_t take = std::min(left, size_t(w - x));
                memcpy(rowBuf.data() + x, in, take * 4);
                in += take;
                x += int(take);
                left -= take;
                if (x == w)
                {
                    sceClibMemcpy(dst + dstPitch * size_t(y), rowBuf.data(), size_t(w) * 4);
                    x = 0;
                    ++y;
                }
            }
        }
    }
    return y == h && x == 0;
}

static size_t park(BitmapPrivate *p)
{
    const size_t bytes = size_t(p->gl.width) * p->gl.height * 2;
    keepCopy(p);
    p->dropReadback();
    TEXFBO old = p->gl;
    shState->texPool().releaseUncached(old);
    p->gl.tex = TEX::ID(0);
    p->gl.fbo = FBO::ID(0);
    p->parked = true;
    p->spansVersion = ~0u;
    p->spansPixels = 0;
    ++stats.parked;
    stats.parkedBytes += bytes;
    ++parkedCount;
    parkedBytes += bytes;
    return bytes;
}

/* Parks the least recently used images idle for at least minIdle frames
 * until freeNow + what was parked reaches want. Returns the bytes parked. */
static size_t parkIdle(size_t freeNow, size_t want, unsigned minIdle, unsigned minIdleShown,
                       bool allowTargets = false, unsigned minTargetIdle = 5)
{
    if (!on() || freeNow >= want)
        return 0;
    parkListBusy = 1;
    std::vector<BitmapPrivate *> candidates;
    for (BitmapPrivate *p : allBitmapList)
        if (cpuFrame - p->useFrame >= (p->everShown ? minIdleShown : minIdle) && parkable(p))
            candidates.push_back(p);
    /* Never-shown images first, then the least recently used. */
    std::sort(candidates.begin(), candidates.end(),
              [](const BitmapPrivate *a, const BitmapPrivate *b)
              {
                  if (a->everShown != b->everShown)
                      return !a->everShown;
                  return a->useFrame < b->useFrame;
              });
    size_t parked = 0;
    unsigned n = 0;
    unsigned nTargets = 0;
    for (BitmapPrivate *p : candidates)
    {
        if (freeNow + parked >= want)
            break;
        parked += park(p);
        ++n;
    }
    /* If file images alone did not restore headroom and caller allows target
     * parking (true low-VRAM fallback, not pre-GC safepoint), park idle
     * composed 32-bit FBO targets (lossless RLE). Default minTargetIdle=5
     * (> vitaGL's FRAME_PURGE_FREQ=4) so storage frees immediately. */
    if (allowTargets && freeNow + parked < want)
    {
        const unsigned targetIdle = std::max(minIdle, minTargetIdle);
        std::vector<BitmapPrivate *> targets;
        for (BitmapPrivate *p : allBitmapList)
            if (cpuFrame - p->useFrame >= targetIdle &&
                cpuFrame - p->writeFrame >= targetIdle &&
                parkableTarget(p))
                targets.push_back(p);
        std::sort(targets.begin(), targets.end(),
                  [](const BitmapPrivate *a, const BitmapPrivate *b)
                  {
                      if (a->everShown != b->everShown)
                          return !a->everShown;
                      return a->useFrame < b->useFrame;
                  });
        bool finishedGpu = false;
        for (BitmapPrivate *p : targets)
        {
            if (freeNow + parked >= want)
                break;
            const size_t freed = parkTarget(p, finishedGpu);
            if (freed)
            {
                parked += freed;
                ++n;
                ++nTargets;
            }
        }
    }
    parkListBusy = 0;
    if (n && (logged < 24 || freeNow < (12u << 20)))
    {
        ++logged;
        fprintf(stderr, "[park] %u images (%u targets), %u KiB (free was %u KiB, idle >= %u frames); %u parked now\n",
                n, nTargets, unsigned(parked >> 10), unsigned(freeNow >> 10), minIdle, parkedCount);
    }
    return parked;
}
#endif
} // namespace Park

#ifdef __vita__
extern "C" bool vitaDropReloadableParkCopies(size_t needBytes)
{
    if (!parkCopyBytes || parkListBusy || !parkOwnerThread || sceKernelGetThreadId() != parkOwnerThread)
        return false;
    parkListBusy = 1;
    const size_t target = std::max<size_t>(needBytes, 4u << 20);
    const size_t freed = Park::evictFileCopies(target, true);
    parkListBusy = 0;
    return freed > 0;
}
#endif

/* Called before anything reads the texture of p: notes the use, and loads a
 * parked image from its file again. */
static void ensureResident(BitmapPrivate *p)
{
    p->useFrame = cpuFrame;
#ifdef __vita__
    if (!p->parked)
        return;
    const Uint64 t0 = SDL_GetPerformanceCounter();
    const int w = p->gl.width, h = p->gl.height;
    if (p->parked32)
    {
        const FBO::ID bound = FBO::boundFramebufferID;
        TEXFBO tex = shState->texPool().request(w, h);
        try
        {
            gl.Finish();
            uint32_t *dst = static_cast<uint32_t *>(vglGetTexDataPointerByID(tex.tex.gl));
            if (dst)
            {
                const size_t pitch = size_t((w + 7) & ~7);
                if (!Park::expandCopy32(p, dst, pitch))
                    throw Exception(Exception::MKXPError, "Corrupt parked 32-bit bitmap %dx%d", w, h);
            }
            else
            {
                std::vector<uint32_t> pixels(size_t(w) * h);
                if (!Park::expandCopy32(p, pixels.data(), size_t(w)))
                    throw Exception(Exception::MKXPError, "Corrupt parked 32-bit bitmap %dx%d", w, h);
                TEXFBO::uploadImage(tex, w, h, pixels.data(), GL_RGBA);
                relinkAfterUpload(tex);
            }
        }
        catch (...)
        {
            shState->texPool().releaseUncached(tex);
            FBO::bind(bound);
            throw;
        }
        FBO::bind(bound);
        tex.selfHires = p->gl.selfHires;
        p->gl = tex;
        p->parked = false;
        p->parked32 = false;
        parkedBytes -= size_t(w) * h * 4;
        --parkedCount;
        parkCopyBytes -= p->parkCopy32.size() * 4;
        std::vector<uint32_t>().swap(p->parkCopy32);
        const double ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
        ++Park::stats.restored;
        ++Park::stats.copyRestores;
        Park::stats.restoredBytes += size_t(w) * h * 4;
        Park::stats.restoreMs += ms;
        Park::stats.maxRestoreMs = std::max(Park::stats.maxRestoreMs, ms);
        return;
    }
    const uint8_t fmt = p->gl.fmt16;
    if (!p->parkCopy.empty())
    {
        std::vector<uint16_t> words;
        try { words.resize(size_t(w) * h); }
        catch (const std::bad_alloc &)
        {
            throw Exception(Exception::MKXPError, "Out of memory restoring a %dx%d image", w, h);
        }
        if (Park::expandCopy(p, words.data()))
        {
            TEXFBO tex = shState->texPool().requestImage16(w, h, words.data(), fmt);
            tex.selfHires = p->gl.selfHires;
            p->gl = tex;
            p->parked = false;
            parkedBytes -= size_t(w) * h * 2;
            --parkedCount;
            parkCopyBytes -= p->parkCopy.size() * 2;
            std::vector<uint16_t>().swap(p->parkCopy);
            const double ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
            ++Park::stats.restored;
            ++Park::stats.copyRestores;
            Park::stats.restoredBytes += size_t(w) * h * 2;
            Park::stats.restoreMs += ms;
            Park::stats.maxRestoreMs = std::max(Park::stats.maxRestoreMs, ms);
            return;
        }
        /* A damaged copy: read the file instead. */
        parkCopyBytes -= p->parkCopy.size() * 2;
        std::vector<uint16_t>().swap(p->parkCopy);
    }
    std::vector<uint8_t> pixels;
    try { pixels.resize(size_t(w) * h * 4); }
    catch (const std::bad_alloc &)
    {
        throw Exception(Exception::MKXPError, "Out of memory restoring a %dx%d image", w, h);
    }
    bool exact = false;
    if (!tex16FillExact(p, pixels.data(), size_t(w) * 4, &exact) || !exact)
    {
        /* The file no longer reads the same: nothing to restore from. */
        std::fill(pixels.begin(), pixels.end(), 0);
        ++Park::stats.failed;
        fprintf(stderr, "[park] %dx%d %.120s: file changed, restored blank\n", w, h, p->fileKey.c_str());
    }
    tex16::pack(pixels.data(), pixels.data(), w, h, 0, fmt);
    /* Throws with the image still parked when memory is out. */
    TEXFBO tex = shState->texPool().requestImage16(w, h, pixels.data(), fmt);
    tex.selfHires = p->gl.selfHires;
    p->gl = tex;
    p->parked = false;
    parkedBytes -= size_t(w) * h * 2;
    --parkedCount;
    const double ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    ++Park::stats.restored;
    Park::stats.restoredBytes += size_t(w) * h * 2;
    Park::stats.restoreMs += ms;
    Park::stats.maxRestoreMs = std::max(Park::stats.maxRestoreMs, ms);
    Park::stats.fileRestoreMs += ms;
    Park::stats.maxFileRestoreMs = std::max(Park::stats.maxFileRestoreMs, ms);
    /* Writing to the card costs tens of ms: only the slow ones, and few. */
    if (Park::logged < 16 && ms >= 100)
    {
        ++Park::logged;
        fprintf(stderr, "[park] restored %dx%d in %.1f ms %.120s\n", w, h, ms, p->fileKey.c_str());
    }
#endif
}

const char *vitaPressureGcStats();
size_t vitaParkStats(char *out, size_t capacity)
{
    const Park::Stats &t = Park::stats;
    const int n = snprintf(out, capacity,
        "parked_now=%u parked_now_bytes=%u parked=%u parked_bytes=%llu restored=%u restored_bytes=%llu "
        "failed=%u restore_ms=%.1f max_restore_ms=%.1f copies=%u copy_refused=%u copy_restores=%u "
        "copy_kept_raw=%u copy_raw=%llu copy_packed=%llu copy_now=%u copy_ms=%.1f max_copy_ms=%.1f file_restore_ms=%.1f "
        "max_file_restore_ms=%.1f copy_read_ms=%.1f copy_bulk=%u copy_skip_code=%u pool_drops=%u",
        parkedCount, unsigned(parkedBytes), t.parked, (unsigned long long)t.parkedBytes, t.restored,
        (unsigned long long)t.restoredBytes, t.failed, t.restoreMs, t.maxRestoreMs, t.copies, t.copyRefused,
        t.copyRestores, t.copyRaw, (unsigned long long)t.copyRawBytes, (unsigned long long)t.copyPackedBytes,
        unsigned(parkCopyBytes), t.copyMs, t.maxCopyMs, t.fileRestoreMs, t.maxFileRestoreMs, t.copyReadMs, t.copyBulk, t.copySkippedCode, t.poolDrops);
    if (n > 0 && size_t(n) < capacity)
    {
        const int m = snprintf(out + n, capacity - n, " %s", vitaPressureGcStats());
        if (m > 0) return std::min(size_t(n + m), capacity - 1);
    }
    return n > 0 ? std::min(size_t(n), capacity - 1) : 0;
}

/* Statistics line for System.vita_tex16_stats and memory probes. */
size_t vitaTex16Stats(char *out, size_t capacity)
{
    const Tex16::Stats &t = Tex16::stats;
    const int n = snprintf(out, capacity,
        "mode=%d live16=%u live16_bytes=%u n565=%u n5551=%u n4444=%u b32_565=%llu b32_5551=%llu b32_4444=%llu "
        "promoted=%u exact=%u blank=%u lossy=%u exact_reads=%u promoted_b32=%llu pack_ms=%.1f decode_ms=%.1f",
        Tex16::mode, tex16LiveCount, (unsigned)tex16LiveBytes, t.images[1], t.images[2], t.images[3],
        (unsigned long long)t.bytes32[1], (unsigned long long)t.bytes32[2], (unsigned long long)t.bytes32[3],
        t.promoted, t.promotedExact, t.blankPromotes, t.lossy, t.exactReads,
        (unsigned long long)t.promotedBytes, t.packMs, t.decodeMs);
    if (n > 0 && size_t(n) + 2 < capacity)
    {
        out[n] = ' ';
        return size_t(n) + 1 + vitaParkStats(out + n + 1, capacity - size_t(n) - 1);
    }
    return n > 0 ? std::min(size_t(n), capacity - 1) : 0;
}

/* Reused file images.
 *
 * RPG Maker games dispose cached images and load the same files again soon
 * after: XP's Spriteset_Map disposes its tileset, and many games dispose the
 * pictures of a scene and load them again when the scene comes back (a menu
 * closing). Each load reads, decodes and uploads the file again (10-90 ms on
 * the Vita). When an image is disposed with its pixels unchanged since it
 * was loaded, its texture is kept here instead, and the next load of the same
 * name takes it back if the file still has the same size and time.
 *
 * At most reuseCount images and reuseBudget bytes are kept, oldest dropped
 * first. Nothing is kept while graphics memory is low, and everything is let
 * go when memory runs short (releaseRecreatableMemory). */
namespace
{
struct ReusedImage
{
    std::string key, path;
    int64_t size, mtime;
    TEXFBO tex;
    size_t bytes;
    ImageCrop crop;
};
std::list<ReusedImage> reusedImages;
size_t reusedBytes = 0;
bool reuseSuspended = false;
/* An XP map rebuild disposes ~30 images at once (tileset, autotiles, the
 * shown pictures: To the Moon keeps ~15 screen-sized ones up), so the pool
 * must hold a whole scene or the oldest are dropped before they come back.
 * Each kept image also holds one of vitaGL's framebuffer slots (1024 in all,
 * shared with live bitmaps and TexPool's 64), so the count stays moderate.
 *
 * Pocket Mirror shows map-sized light and shadow overlays as pictures
 * (1152x1696 up to 2480x3508, 8-33 MB each) and stock VX Ace disposes them
 * when the menu opens; decoding them again on close took 1-5 s. Such images
 * are kept too: the pool only holds memory the scene was already using, and
 * texMakeRoom gives it back before any new texture could run short. */
constexpr size_t reuseBudget = 160u << 20;
constexpr size_t reuseCount = 96;
constexpr size_t reuseImageMax = 48u << 20;
#ifdef __vita__
/* Graphics memory that must stay free (both pools) for an image to be kept. */
constexpr size_t reuseMemFloor = 32u << 20;
/* Images of 8 MB or more can live in kernel memory blocks instead of the
 * pools (pixel blocks handed to vitaGL), which the pool figures do not see.
 * Keeping them while kernel memory is short pushed the next map's large
 * pictures into the C heap, which then had no piece large enough (Pocket
 * Mirror: map 63's 66 MB held through two maps, then the Rose Labyrinth's
 * 50 MB pictures failed). */
constexpr size_t reuseKernelImage = 8u << 20;
constexpr size_t reuseKernelFloor = 64u << 20;

size_t kernelUserFree()
{
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) < 0)
        return 0;
    return (size_t)info.size_user;
}
#endif

void dropReused(std::list<ReusedImage>::iterator it)
{
    reusedBytes -= it->bytes;
    shState->texPool().release(it->tex);
    reusedImages.erase(it);
}

bool takeReused(const char *key, ReusedImage &out)
{
    for (auto it = reusedImages.begin(); it != reusedImages.end(); ++it)
    {
        if (it->key != key)
            continue;
        PHYSFS_Stat st;
        if (!PHYSFS_stat(it->path.c_str(), &st) || st.filesize != it->size || st.modtime != it->mtime)
        {
            dropReused(it);
            return false;
        }
        out = *it;
        reusedBytes -= it->bytes;
        reusedImages.erase(it);
        return true;
    }
    return false;
}

/* Called while a bitmap is released: true if its texture was kept. */
bool keepReused(BitmapPrivate *p)
{
    if (reuseSuspended || p->fileKey.empty() || p->filePath.empty() || p->fileSize < 0 ||
        p->contentVersion != p->fileVersion || p->pendingClear || p->selfHires || p->selfLores ||
        p->megaSurface || p->animation.enabled || p->cpu || !p->bands.empty() ||
        p->gl.tex == TEX::ID(0) || (p->gl.fbo == FBO::ID(0) && !p->gl.fmt16))
        return false;
    const size_t bytes = size_t(p->gl.width) * p->gl.height * (p->gl.fmt16 ? 2 : 4);
    if (bytes > reuseImageMax)
        return false;
#ifdef __vita__
    /* Keeping a texture uses no more memory than the scene already had; the
     * floor only stops the pool from holding on while memory is short.
     * texMakeRoom frees kept images before a new texture needs the space. */
    if (vitaGraphicsFreeBytes() < reuseMemFloor)
        return false;
    if (bytes >= reuseKernelImage && kernelUserFree() < reuseKernelFloor)
        return false;
#endif
    for (auto it = reusedImages.begin(); it != reusedImages.end(); ++it)
        if (it->key == p->fileKey)
        {
            dropReused(it);
            break;
        }
    reusedImages.push_front({p->fileKey, p->filePath, p->fileSize, p->fileTime, p->gl, bytes, p->imageCrop});
    reusedBytes += bytes;
    while (reusedImages.size() > reuseCount || reusedBytes > reuseBudget)
        dropReused(std::prev(reusedImages.end()));
    return true;
}
} // namespace

bool Bitmap::hasReusedImage(const char *name)
{
    for (auto &r : reusedImages)
        if (r.key == name)
            return true;
    return false;
}

void Bitmap::releaseReusedImages()
{
    while (!reusedImages.empty())
        dropReused(reusedImages.begin());
}

size_t Bitmap::parkForRoom(size_t wantFree, unsigned minIdleFrames)
{
#ifdef __vita__
    return Park::parkIdle(vitaGraphicsFreeBytes(), wantFree, minIdleFrames, minIdleFrames);
#else
    (void)wantFree; (void)minIdleFrames;
    return 0;
#endif
}

bool Bitmap::trimReusedImages(size_t wantFree)
{
    bool dropped = false;
#ifdef __vita__
    /* Freed outright: TexPool would only cache the textures again. vitaGL
     * may hand the storage back only after the frame, so count what was
     * let go instead of reading the free figure again. */
    size_t freeNow = vitaGraphicsFreeBytes();
    while (!reusedImages.empty() && freeNow < wantFree)
    {
        auto last = std::prev(reusedImages.end());
        freeNow += last->bytes;
        reusedBytes -= last->bytes;
        shState->texPool().releaseUncached(last->tex);
        reusedImages.erase(last);
        dropped = true;
    }
#else
    (void)wantFree;
#endif
    return dropped;
}

void Bitmap::trimReusedForKernel()
{
#ifdef __vita__
    bool large = false;
    for (auto &r : reusedImages)
        if (r.bytes >= reuseKernelImage)
        {
            large = true;
            break;
        }
    if (!large || kernelUserFree() >= reuseKernelFloor)
        return;
    for (auto it = reusedImages.begin(); it != reusedImages.end(); )
    {
        auto cur = it++;
        if (cur->bytes < reuseKernelImage)
            continue;
        reusedBytes -= cur->bytes;
        shState->texPool().releaseUncached(cur->tex);
        reusedImages.erase(cur);
    }
#endif
}

void texMakeRoom(size_t bytes)
{
#ifdef __vita__
    if (!reusedImages.empty())
        Bitmap::trimReusedImages(bytes + reuseMemFloor);
    /* Park textures idle >= 4 frames first (> vitaGL's FRAME_PURGE_FREQ=3), so
     * gpu_free_texture_data frees them immediately with vgl_free instead of
     * deferring them into mark_as_dirty until the next swap. */
    size_t freeNow = vitaGraphicsFreeBytes();
    if (freeNow < bytes + (8u << 20))
    {
        Park::parkIdle(freeNow, bytes + (16u << 20), 4, 4, true);
        freeNow = vitaGraphicsFreeBytes();
        if (freeNow < bytes + (8u << 20))
        {
            ++Park::stats.poolDrops;
            shState->texPool().clearCache();
            freeNow = vitaGraphicsFreeBytes();
        }
        if (freeNow < bytes + (8u << 20))
        {
            Park::parkIdle(freeNow, bytes + (12u << 20), 2, 2, true);
            freeNow = vitaGraphicsFreeBytes();
        }
        if (freeNow < bytes + (4u << 20) && !reusedImages.empty())
        {
            Bitmap::releaseReusedImages();
        }
    }
#else
    (void)bytes;
#endif
}

struct ScopedParkPin
{
    BitmapPrivate *bp;
    explicit ScopedParkPin(BitmapPrivate *b = nullptr) : bp(b)
    {
        if (bp) ++bp->parkPin;
    }
    ~ScopedParkPin()
    {
        if (bp) --bp->parkPin;
    }
    void reset(BitmapPrivate *b)
    {
        if (bp) --bp->parkPin;
        bp = b;
        if (bp) ++bp->parkPin;
    }
    ScopedParkPin(const ScopedParkPin &) = delete;
    ScopedParkPin &operator=(const ScopedParkPin &) = delete;
};

bool texReclaimOnOOM(size_t bytes, int tier)
{
#ifdef __vita__
    bool freed = false;
    if (tier == 0 && !reusedImages.empty())
    {
        Bitmap::releaseReusedImages();
        freed = true;
    }
    const size_t want = std::max<size_t>(bytes * 4, 16u << 20);
    if (tier <= 0)
    {
        if (Park::parkIdle(0, want, 5, 5, true, 5) > 0)
            return true;
    }
    if (tier <= 1)
    {
        if (Park::parkIdle(0, want, 2, 2, true, 2) > 0)
            return true;
    }
    /* Last resort before throwing MKXPError: reclaim unpinned reloadable 16-bit
     * file images even if touched on this frame (e.g. source parts already
     * blitted during a single-frame map character build) and unpinned targets
     * from earlier frames (>= 1 frame idle). vitaGL's unsafe allocator drains
     * the deferred purge ring on retry after glFinish(). */
    if (Park::parkIdle(0, want, 0, 0, true, 1) > 0)
    {
        gl.Finish();
        return true;
    }
    return freed;
#else
    (void)bytes;
    (void)tier;
    return false;
#endif
}

void Bitmap::suspendImageReuse(bool suspend)
{
    reuseSuspended = suspend;
    if (suspend)
        releaseReusedImages();
}

bool Bitmap::setExactLoads(bool on)
{
    const bool was = Tex16::force32;
    Tex16::force32 = on;
    return was;
}

Bitmap::Bitmap(const char *filename)
{
    FrameProfile::Scope profile(FrameProfile::BitmapFile);

    std::string hiresPrefix = "Hires/";
    std::string filenameStd = filename;
    Bitmap *hiresBitmap = nullptr;
    // TODO: once C++20 is required, switch to filenameStd.starts_with(hiresPrefix)
    if (shState->config().enableHires && filenameStd.compare(0, hiresPrefix.size(), hiresPrefix) != 0) {
        // Look for a high-res version of the file.
        std::string hiresFilename = hiresPrefix + filenameStd;
        try {
            hiresBitmap = new Bitmap(hiresFilename.c_str());
            hiresBitmap->setLores(this);
        }
        catch (const Exception &e)
        {
            Debug() << "No high-res Bitmap found at" << hiresFilename;
            hiresBitmap = nullptr;
        }
    }

    if (!hiresBitmap)
    {
        ReusedImage reused;
        bool fromPool = takeReused(filename, reused);
        if (fromPool && Tex16::force32 && reused.tex.fmt16)
        {
            /* Kept as 16-bit: drawing into it would read the file again. */
            shState->texPool().release(reused.tex);
            fromPool = false;
        }
        if (fromPool)
        {
            p = new BitmapPrivate(this);
            p->gl = reused.tex;
            p->imageCrop = reused.crop;
            p->fileKey = reused.key;
            p->filePath = reused.path;
            p->fileSize = reused.size;
            p->fileTime = reused.mtime;
            p->addTaintedArea(rect());
            p->fileVersion = p->contentVersion;
            return;
        }
    }
#ifdef __vita__
    /* Prepared on another core from this game's load history. */
    if (!hiresBitmap)
    {
        AssetPrefetch::FileInfo file;
        if (SDL_Surface *ready = AssetPrefetch::takeImage(filename, &file))
        {
            {
                Tex16::FileLoadScope fileLoad(filename);
                initFromSurface(ready, nullptr, false);
            }
            /* The worker found the file; without that (an old kept copy),
             * find it without reading it, so this image can be kept for
             * reuse like one the game thread loaded. On the Vita a lookup
             * costs up to ~80 ms for a file in the RTP. */
            if (file.size < 0)
            {
                struct FileOnly : FileSystem::OpenHandler
                {
                    AssetPrefetch::FileInfo *file;
                    explicit FileOnly(AssetPrefetch::FileInfo *file) : file(file) {}
                    void opening(const char *physfsPath) override
                    {
                        file->path = physfsPath;
                        PHYSFS_Stat st;
                        if (PHYSFS_stat(physfsPath, &st))
                        {
                            file->size = st.filesize;
                            file->mtime = st.modtime;
                        }
                    }
                    bool tryRead(SDL_RWops &ops, const char *) override
                    {
                        SDL_RWclose(&ops);
                        return true;
                    }
                } found(&file);
                try { shState->fileSystem().openRead(found, filename); } catch (...) { file.size = -1; }
            }
            if (!p->megaSurface && file.size >= 0)
            {
                p->fileKey = filename;
                p->filePath = file.path;
                p->fileSize = file.size;
                p->fileTime = file.mtime;
                p->fileVersion = p->contentVersion;
            }
            return;
        }
    }
    const Uint64 loadBegan = SDL_GetPerformanceCounter();
#endif
    BitmapOpenHandler handler;
    try {
        { FrameProfile::Scope decode(FrameProfile::ImageReadDecode); AssetPrefetch::ForegroundLoad first; shState->fileSystem().openRead(handler, filename); }
#ifdef __vita__
        if (handler.surface && !hiresBitmap)
        {
            const double ms = double(SDL_GetPerformanceCounter() - loadBegan) * 1000.0 /
                              double(SDL_GetPerformanceFrequency());
            AssetPrefetch::noteImage(filename, ms);
            AssetPrefetch::keepImage(filename, handler.surface, ms, {handler.path, handler.size, handler.mtime});
        }
#endif
        
        if (!handler.error.empty()) {
            // Not loaded with SDL, but I want it to be caught with the same exception type
            throw Exception(Exception::SDLError, "Error loading image '%s': %s", filename, handler.error.c_str());
        }
        else if (!handler.gif && !handler.surface) {
            throw Exception(Exception::SDLError, "Error loading image '%s': %s",
                            filename, SDL_GetError());
        }
    } catch (const Exception &e) {
        if (hiresBitmap)
            delete hiresBitmap;
        throw e;
    }

    /* CONTENT allowlisted: first file-bitmap loads per boot (save-list crash). */
    {
        static int n = 0;
        if (n < 48)
        {
            ++n;
            vitaDiagLog("CONTENT", "bitmap #%d file=%.120s gif=%d %dx%d", n, filename,
                        handler.gif ? 1 : 0,
                        handler.gif ? (int)handler.gif->width : (handler.surface ? handler.surface->w : -1),
                        handler.gif ? (int)handler.gif->height : (handler.surface ? handler.surface->h : -1));
        }
    }

    if (handler.gif) {
        if (handler.gif->width >= (uint32_t)glState.caps.maxTexSize || handler.gif->height > (uint32_t)glState.caps.maxTexSize)
        {
            if (hiresBitmap)
                delete hiresBitmap;
            throw Exception(Exception::MKXPError, "Animation too large (%ix%i, max %ix%i)",
                                handler.gif->width, handler.gif->height, glState.caps.maxTexSize, glState.caps.maxTexSize);
        }
        
        p = new BitmapPrivate(this);
        
        p->selfHires = hiresBitmap;
        
        if (handler.gif->frame_count == 1) {
            TEXFBO texfbo;
            try {
                texfbo = shState->texPool().request(handler.gif->width, handler.gif->height);
            }
            catch (const Exception &e)
            {
                delete p;
                if (hiresBitmap)
                    delete hiresBitmap;
                
                throw e;
            }
            
            TEXFBO::uploadImage(texfbo, handler.gif->width, handler.gif->height, handler.gif->frame_image, GL_RGBA);
            p->gl = texfbo;
            if (p->selfHires != nullptr) {
                p->gl.selfHires = &p->selfHires->getGLTypes();
            }
            p->addTaintedArea(rect());
            return;
        }
        
        p->animation.enabled = true;
        p->animation.width = handler.gif->width;
        p->animation.height = handler.gif->height;
        
        // Guess framerate based on the first frame's delay
        const int delay = handler.gif->frames[handler.gif->decoded_frame].frame_delay;
        p->animation.fps = delay > 0 ? 100.0f / delay : shState->graphics().getFrameRate();
        
        // Loop gif (Either it's looping or it's not, at the moment)
        p->animation.loop = handler.gif->loop_count >= 0;
        
        int fcount = handler.gif->frame_count;
        int fcount_partial = handler.gif->frame_count_partial;
        if (fcount > fcount_partial) {
            Debug() << "Non-fatal error reading" << filename << ": Only decoded" << fcount_partial << "out of" << fcount << "frames";
        }
        for (int i = 0; i < fcount_partial; i++) {
            if (i > 0) {
                int status = gif_decode_frame(handler.gif, i);
                if (status != GIF_OK && status != GIF_WORKING) {
                    releaseResources();
                    
                    throw Exception(Exception::MKXPError, "Failed to decode GIF frame %i out of %i (Status %i)",
                                    i + 1, fcount_partial, status);
                }
            }
            
            TEXFBO texfbo;
            try {
                texfbo = shState->texPool().request(p->animation.width, p->animation.height);
            }
            catch (const Exception &e)
            {
                releaseResources();
                
                throw e;
            }
            
            TEXFBO::uploadImage(texfbo, p->animation.width, p->animation.height, handler.gif->frame_image, GL_RGBA);
            p->animation.frames.push_back(texfbo);
        }
        
        p->addTaintedArea(rect());
        return;
    }

    SDL_Surface *imgSurf = handler.surface;

    {
        Tex16::FileLoadScope fileLoad(filename);
        initFromSurface(imgSurf, hiresBitmap, false);
    }
    if (!hiresBitmap && !p->megaSurface)
    {
        p->fileKey = filename;
        p->filePath = handler.path;
        p->fileSize = handler.size;
        p->fileTime = handler.mtime;
        p->fileVersion = p->contentVersion;
    }
}

Bitmap::Bitmap(int width, int height, bool isHires)
{    SharedState *instWatchEntry = SharedState::instance;
#define INSTWATCH(step) do { \
    SharedState *instWatchNow = SharedState::instance; \
    if (instWatchNow != instWatchEntry) \
        vitaDiagLog("ERROR", "INSTWATCH ctor=%p w=%d h=%d hires=%d step=%s entry=%p now=%p", \
                    (void *)this, width, height, (int)isHires, step, \
                    (void *)instWatchEntry, (void *)instWatchNow); \
} while (0)
    if (!instWatchEntry)
        vitaDiagLog("ERROR", "INSTWATCH ctor=%p w=%d h=%d hires=%d step=%s entry=%p",
                    (void *)this, width, height, (int)isHires, "at_entry", (void *)instWatchEntry);
    vitaDiagLogVglPool("bitmap_ctor");

    if (width <= 0 || height <= 0)
        throw Exception(Exception::RGSSError, "failed to create bitmap");
    
    Bitmap *hiresBitmap = nullptr;

    if (shState->config().enableHires && !isHires) {
        // Create a high-res version as well.
        double scalingFactor = shState->config().textureScalingFactor;
        int hiresWidth = (int)lround(scalingFactor * width);
        int hiresHeight = (int)lround(scalingFactor * height);
        hiresBitmap = new Bitmap(hiresWidth, hiresHeight, true);
        hiresBitmap->setLores(this);
    }

    if (!hiresBitmap && !isHires && cpuBitmapEligible(width, height))
    {
        BitmapPrivate *composed = new BitmapPrivate(this);
        /* SDL_CreateRGBSurface zero-fills: the bitmap starts transparent. */
        composed->cpu = SDL_CreateRGBSurface(0, width, height, composed->format->BitsPerPixel,
                                             composed->format->Rmask, composed->format->Gmask,
                                             composed->format->Bmask, composed->format->Amask);
        if (composed->cpu)
        {
            p = composed;
            cpuBitmapBytes += (size_t)width * height * 4;
            cpuHeapBytes += cpuSurfaceHeapBytes(composed->cpu);
            p->cpuIter = cpuBitmapList.insert(cpuBitmapList.end(), p);
            p->cpuStamp = cpuFrame;
            p->gl.width = width;
            p->gl.height = height;
            return;
        }
        /* No heap for the pixels: release what can be made again and let
         * the GPU hold this bitmap, as it did before. */
        delete composed;
        dropAllReadbacks();
    }

#ifdef MKXPZ_CPU_BITMAPS
    /* An oversized bitmap cannot fall back to a full GPU allocation. Keep
     * allocation failures distinct from unsupported texture dimensions. */
    if (!hiresBitmap && !isHires && !shState->config().enableHires &&
        (width > glState.caps.maxTexSize || height > glState.caps.maxTexSize))
        throw Exception(Exception::SDLError,
                        "Error creating bitmap %dx%d: out of memory allocating CPU pixels within the bitmap memory budget", width, height);
#endif

    TEXFBO tex;
    try {
        tex = shState->texPool().request(width, height);
    } catch (const Exception &e) {
        if (hiresBitmap)
            delete hiresBitmap;
        throw e;
    }
    INSTWATCH("after_texpool");

    p = new BitmapPrivate(this);
    p->gl = tex;
    p->selfHires = hiresBitmap;
    if (p->selfHires != nullptr) {
        p->gl.selfHires = &p->selfHires->getGLTypes();
    }

    INSTWATCH("after_private");
    clear();
#undef INSTWATCH
}

Bitmap::Bitmap(void *pixeldata, int width, int height)
{

    SDL_Surface *surface = SDL_CreateRGBSurface(0, width, height, p->format->BitsPerPixel,
                                                p->format->Rmask,
                                                p->format->Gmask,
                                                p->format->Bmask,
                                                p->format->Amask);
    
    if (!surface)
        throw Exception(Exception::SDLError, "Error creating Bitmap: %s",
                        SDL_GetError());
    
    memcpy(surface->pixels, pixeldata, width*height*(p->format->BitsPerPixel/8));
    
    if (surface->w > glState.caps.maxTexSize || surface->h > glState.caps.maxTexSize)
    {
        p = new BitmapPrivate(this);
        p->megaSurface = surface;
        SDL_SetSurfaceBlendMode(p->megaSurface, SDL_BLENDMODE_NONE);
    }
    else
    {
        TEXFBO tex;
        
        try
        {
            tex = shState->texPool().requestImage(surface->w, surface->h, surface->pixels);
        }
        catch (const Exception &e)
        {
            SDL_FreeSurface(surface);
            throw e;
        }
        
        p = new BitmapPrivate(this);
        vitaDiagLog("BITMAP", "ctor private created w=%d h=%d", width, height);
        p->gl = tex;
        vitaDiagLog("BITMAP", "ctor gl assigned");
        
        vitaDiagLog("BITMAP", "ctor upload done");
        
        SDL_FreeSurface(surface);
    }
    
    p->addTaintedArea(rect());
}

// frame is -2 for "any and all", -1 for "current", anything else for a specific frame
Bitmap::Bitmap(const Bitmap &other, int frame)
{

    other.guardDisposed();
    other.ensureNonMega();
    if (frame > -2) other.ensureAnimated();
    ensureResident(other.p);
    ScopedParkPin pinOther(other.p);
    
    if (other.hasHires()) {
        Debug() << "BUG: High-res Bitmap from animation not implemented";
    }

    p = new BitmapPrivate(this);

    /* A copy of a small loaded image starts CPU-composed from the image's pixels in memory (read
     * back once and kept while the image is unchanged). Scripts that copy a light or a face every
     * frame, draw on the copy and blit it into a CPU-composed bitmap no longer wait for the GPU
     * to read each new copy back (Khas's lantern: a glFinish per frame). Larger images (animation
     * sheets, fullscreen pictures) copy directly on the GPU so they do not bloat readback or CPU
     * bitmap memory. */
    SDL_Surface *loaded = 0;
    if (!other.isAnimated() && !other.p->cpu && frame == -2 && !other.hasHires() &&
        !other.megaSurface() && !other.p->selfLores && other.p->gl.tex != TEX::ID(0) &&
        size_t(other.width()) * other.height() <= 512u * 512u &&
        cpuBitmapEligible(other.width(), other.height()))
        loaded = cpuSourcePixels(other, other.p);

    if (!other.isAnimated() && (other.p->cpu || loaded))
    {
        /* A copy of a CPU-composed bitmap is CPU-composed too. */
        SDL_Surface *from = other.p->cpu ? other.p->cpu : loaded;
        if (cpuBitmapEligible(from->w, from->h))
            p->cpu = SDL_CreateRGBSurface(0, from->w, from->h, p->format->BitsPerPixel,
                                          p->format->Rmask, p->format->Gmask,
                                          p->format->Bmask, p->format->Amask);
        if (p->cpu)
        {
            for (int y = 0; y < from->h; ++y)
                memcpy((uint8_t *)p->cpu->pixels + (size_t)y * p->cpu->pitch,
                       (const uint8_t *)from->pixels + (size_t)y * from->pitch, (size_t)from->w * 4);
            cpuBitmapBytes += (size_t)from->w * from->h * 4;
            cpuHeapBytes += cpuSurfaceHeapBytes(p->cpu);
            p->cpuIter = cpuBitmapList.insert(cpuBitmapList.end(), p);
            p->cpuStamp = cpuFrame;
            p->gl.width = from->w;
            p->gl.height = from->h;
            p->cpuContent = other.p->cpu ? other.p->cpuContent : IntRect(0, 0, from->w, from->h);
            p->addTaintedArea(rect());
            return;
        }
        if (other.p->cpu && cpuOversized(other.p))
        {
            delete p;
            throw Exception(Exception::SDLError,
                            "Error copying bitmap %dx%d: out of memory allocating CPU pixels within the bitmap memory budget", from->w, from->h);
        }
        /* No room on the CPU side: copy on the GPU, as before. */
        cpuPromote(other.p);
    }

#ifdef __vita__
    if (!other.isAnimated() && !other.hasHires() && other.p->gl.fmt16)
    {
        /* Copy a dithered 16-bit image directly into a 32-bit target without
         * promoting the cached source or allocating a heap copy buffer. */
        clearRead(other.p);
        const FBO::ID bound = FBO::boundFramebufferID;
        try
        {
            p->gl = shState->texPool().request(other.p->gl.width, other.p->gl.height);
            gl.Finish();
            uint8_t *dst = static_cast<uint8_t *>(vglGetTexDataPointerByID(p->gl.tex.gl));
            if (!dst)
                throw Exception(Exception::MKXPError, "Bitmap copy target storage is unavailable");
            const size_t pitch = size_t((other.p->gl.width + 7) & ~7) * 4;
            bool exact = false;
            if (!tex16FillExact(other.p, dst, pitch, &exact))
                throw Exception(Exception::MKXPError, "Bitmap copy source storage is unavailable");
            p->imageCrop = other.p->imageCrop;
            p->addTaintedArea(rect());
        }
        catch (...)
        {
            if (p->gl.tex != TEX::ID(0))
                shState->texPool().releaseUncached(p->gl);
            FBO::bind(bound);
            delete p;
            throw;
        }
        FBO::bind(bound);
        return;
    }

    if (!other.isAnimated() && !other.hasHires() &&
        size_t(other.width()) * other.height() >= 1024u * 1024u)
    {
        /* Large RGBA textures are mapped into the CPU address space.
         * A bitmap copy needs no render pass or large GXM render target.
         * Keep a sparse source sparse, including its logical dimensions.
         * Small copies retain the existing asynchronous GPU path. */
        clearRead(other.p);
        if (bandsCurrent(other.p))
            cpuPromote(other.p);
        const FBO::ID bound = FBO::boundFramebufferID;
        try
        {
            p->gl = shState->texPool().request(other.p->gl.width, other.p->gl.height);
            gl.Finish();
            const auto *pixels = static_cast<const uint8_t *>(vglGetTexDataPointerByID(other.p->gl.tex.gl));
            if (!pixels)
                throw Exception(Exception::MKXPError, "Bitmap copy source storage is unavailable");
            const size_t pitch = size_t((other.p->gl.width + 7) & ~7) * 4;
            TEX::bind(p->gl.tex);
            for (int y = 0; y < p->gl.height; ++y)
                TEX::uploadSubImage(0, y, p->gl.width, 1, pixels + size_t(y) * pitch, GL_RGBA);
            relinkAfterUpload(p->gl);
            p->imageCrop = other.p->imageCrop;
            p->addTaintedArea(rect());
        }
        catch (...)
        {
            if (p->gl.tex != TEX::ID(0))
                shState->texPool().releaseUncached(p->gl);
            FBO::bind(bound);
            delete p;
            throw;
        }
        FBO::bind(bound);
        return;
    }
#endif
    
    // TODO: Clean me up
    if (!other.isAnimated() || frame >= -1) {
        try {
            p->gl = shState->texPool().request(other.width(), other.height());
        } catch (const Exception &e) {
            delete p;
            throw e;
        }
        
        GLMeta::blitBegin(p->gl, false, SameScale);
        /* Copy pass samples the source bitmap; materialize first. */
        clearRead(other.p);
        // Blit just the current frame of the other animated bitmap
        if (!other.isAnimated() || frame == -1) {
            GLMeta::blitSource(other.getGLTypesForSampling(), SameScale);
        }
        else {
            auto &frames = other.getFrames();
            GLMeta::blitSource(frames[clamp(frame, 0, (int)frames.size() - 1)], SameScale);
        }
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }
    else {
        p->animation.enabled = true;
        p->animation.fps = other.getAnimationFPS();
        p->animation.width = other.width();
        p->animation.height = other.height();
        p->animation.lastFrame = 0;
        p->animation.playTime = 0;
        p->animation.startTime = 0;
        p->animation.loop = other.getLooping();
        
        for (TEXFBO &sourceframe : other.getFrames()) {
            TEXFBO newframe;
            try {
                newframe = shState->texPool().request(p->animation.width, p->animation.height);
            } catch(const Exception &e) {
                releaseResources();
                throw e;
            }
            
            GLMeta::blitBegin(newframe, false, SameScale);
            /* Per-frame source sampling; materialize first. */
            clearRead(other.p);
            GLMeta::blitSource(sourceframe, SameScale);
            GLMeta::blitRectangle(rect(), rect());
            GLMeta::blitEnd();
            
            p->animation.frames.push_back(newframe);
        }
    }
    
    p->addTaintedArea(rect());
}

Bitmap::Bitmap(TEXFBO &other)
{

    Bitmap *hiresBitmap = nullptr;

    if (other.selfHires != nullptr) {
        // Create a high-res version as well.
        hiresBitmap = new Bitmap(*other.selfHires);
        hiresBitmap->setLores(this);
    }

    p = new BitmapPrivate(this);
    p->selfHires = hiresBitmap;

    try {
        p->gl = shState->texPool().request(other.width, other.height);
    } catch (const Exception &e) {
        delete p;
        throw e;
    }

    if (p->selfHires != nullptr) {
        p->gl.selfHires = &p->selfHires->getGLTypes();
    }

    // Skip blitting to lores texture, since only the hires one will be displayed.
    if (p->selfHires == nullptr) {
        GLMeta::blitBegin(p->gl, false, SameScale);
        GLMeta::blitSource(other, SameScale);
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }

    p->addTaintedArea(rect());
}

Bitmap::Bitmap(SDL_Surface *imgSurf, SDL_Surface *imgSurfHires, bool forceMega)
{

    Bitmap *hiresBitmap = nullptr;

    if (imgSurfHires != nullptr) {
        // Create a high-res version as well.
        hiresBitmap = new Bitmap(imgSurfHires, nullptr);
        hiresBitmap->setLores(this);
    }

    initFromSurface(imgSurf, hiresBitmap, forceMega);
}

Bitmap::~Bitmap()
{
    vitaDiagLog("BITMAP", "dtor self=%p signal=%p", (void *)this,
                (void *)&wasDisposed);
    const bool diagnosticMega = p && p->megaSurface;
    if (diagnosticMega)
        vitaDiagLog("BITMAP", "mega_destructor_begin self=%p surface=%p",
                    (void *)this, (void *)p->megaSurface);
    dispose();

    if (diagnosticMega)
        vitaDiagLog("BITMAP", "mega_destructor_done self=%p", (void *)this);

    loresDispCon.disconnect();
}

void Bitmap::initFromSurface(SDL_Surface *imgSurf, Bitmap *hiresBitmap, bool forceMega)
{
    ImageCrop crop;
#ifdef __vita__
    /* Too large for any single allocation left (Pocket Mirror's map-sized
     * pictures late in a session): separate textures of 128 rows each, cut
     * to their contents. Sprites draw the bands; anything else makes the
     * ordinary full texture first, as for a cropped image. */
    if (const SDL_VitaImageBands *bandInfo = SDL_VitaGetImageBands(imgSurf))
    {
        if (hiresBitmap || forceMega || bandInfo->logicalWidth > glState.caps.maxTexSize ||
            bandInfo->logicalHeight > glState.caps.maxTexSize)
        {
            delete hiresBitmap;
            SDL_FreeSurface(imgSurf);
            throw Exception(Exception::MKXPError, "Banded image decode requires an ordinary bitmap without a hires companion");
        }
        std::vector<ImageBand> bands;
        try
        {
            for (int i = 0; i < bandInfo->count; ++i)
            {
                const SDL_VitaImageBand &b = bandInfo->band[i];
                ImageBand band;
                band.crop.x = b.x; band.crop.y = b.y;
                band.crop.width = b.width; band.crop.height = b.height;
                band.crop.logicalWidth = bandInfo->logicalWidth;
                band.crop.logicalHeight = bandInfo->logicalHeight;
                band.crop.background = bandInfo->background;
                band.ownTop = b.ownTop; band.ownBottom = b.ownBottom;
                band.tex = shState->texPool().requestImage(b.width, b.height, b.pixels);
                bands.push_back(band);
                SDL_VitaReleaseImageBand(imgSurf, i);
            }
        }
        catch (...)
        {
            for (ImageBand &band : bands)
                shState->texPool().releaseUncached(band.tex);
            SDL_FreeSurface(imgSurf);
            throw;
        }
        char geometry[80];
        snprintf(geometry, sizeof(geometry), "%dx%d -> %d bands", bandInfo->logicalWidth,
                 bandInfo->logicalHeight, (int)bands.size());
        vitaErrorMemoryEvent("streamed-bands", geometry);
        SDL_FreeSurface(imgSurf);
        p = new BitmapPrivate(this);
        p->gl = bands[0].tex;
        p->imageCrop = bands[0].crop;
        p->bands = std::move(bands);
        p->addTaintedArea(rect());
        return;
    }
    SDL_VitaImageCrop decodedCrop;
    const bool alreadyPacked = SDL_VitaGetImageCrop(imgSurf, &decodedCrop);
    if (alreadyPacked)
    {
        if (hiresBitmap || forceMega || decodedCrop.logicalWidth > glState.caps.maxTexSize ||
            decodedCrop.logicalHeight > glState.caps.maxTexSize)
        {
            delete hiresBitmap;
            SDL_FreeSurface(imgSurf);
            throw Exception(Exception::MKXPError, "Sparse image decode requires an ordinary bitmap without a hires companion");
        }
        crop.x = decodedCrop.x; crop.y = decodedCrop.y;
        crop.width = decodedCrop.width; crop.height = decodedCrop.height;
        crop.logicalWidth = decodedCrop.logicalWidth; crop.logicalHeight = decodedCrop.logicalHeight;
        crop.background = decodedCrop.background;
        char geometry[80];
        snprintf(geometry, sizeof(geometry), "%dx%d -> %dx%d", crop.logicalWidth, crop.logicalHeight,
                 crop.width, crop.height);
        vitaErrorMemoryEvent("streamed-sparse", geometry);
    }
#endif
    p->ensureFormat(imgSurf, SDL_PIXELFORMAT_ABGR8888);
    
    if (imgSurf->w > glState.caps.maxTexSize || imgSurf->h > glState.caps.maxTexSize || forceMega)
    {
        /* Mega surface */

        p = new BitmapPrivate(this);
        p->selfHires = hiresBitmap;
        p->megaSurface = imgSurf;
        SDL_SetSurfaceBlendMode(p->megaSurface, SDL_BLENDMODE_NONE);
    }
    else
    {
        /* Regular surface */
        TEXFBO tex;
#ifdef __vita__
        if (!alreadyPacked)
        {
            if (!hiresBitmap)
                crop = findImageCrop(imgSurf->pixels, imgSurf->w, imgSurf->h, imgSurf->pitch);
            if (crop.active())
                packImageCrop(imgSurf->pixels, imgSurf->pitch, crop);
        }
#endif
        
#ifdef __vita__
        /* Dithered 16-bit storage for a decoded file (see Tex16). Its rows
         * must be packed: a crop is (packImageCrop), a whole image is when
         * the pitch is the row. */
        uint8_t fmt16 = 0;
        const int storeW = crop.active() ? crop.width : imgSurf->w;
        const int storeH = crop.active() ? crop.height : imgSurf->h;
        if (Tex16::fileLoad && !Tex16::force32 && !hiresBitmap && !forceMega && Tex16::currentMode() &&
            !Tex16::excluded(Tex16::fileName) &&
            size_t(storeW) * storeH >= Tex16::minPixels &&
            (crop.active() || imgSurf->pitch == storeW * 4))
        {
            const Uint64 t0 = SDL_GetPerformanceCounter();
            fmt16 = tex16::classify(static_cast<const uint8_t *>(imgSurf->pixels), size_t(storeW) * storeH);
            if (fmt16 == tex16::k4444 && Tex16::currentMode() == 2)
                fmt16 = tex16::kRgba8;
            if (fmt16 != tex16::kRgba8)
            {
                /* In place: the decoded pixels are not needed after the upload. */
                tex16::pack(static_cast<const uint8_t *>(imgSurf->pixels),
                            static_cast<uint8_t *>(imgSurf->pixels), storeW, storeH, 0, fmt16);
            }
            Tex16::stats.packMs += double(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                                   double(SDL_GetPerformanceFrequency());
        }
#endif
        try
        {
#ifdef __vita__
          if (fmt16 != tex16::kRgba8)
          {
            tex = shState->texPool().requestImage16(storeW, storeH, imgSurf->pixels, fmt16);
            Tex16::stats.images[fmt16]++;
            Tex16::stats.bytes32[fmt16] += uint64_t(storeW) * storeH * 4;
          }
          else
          {
#endif
#ifdef __vita__
            // A streamed crop already has an allocation sized to its rectangle.
            vitaBeginPixelTransfer(!crop.active() || alreadyPacked ? imgSurf->pixels : nullptr);
#endif
            tex = shState->texPool().requestImage(crop.active() ? crop.width : imgSurf->w,
                                                  crop.active() ? crop.height : imgSurf->h,
                                                  imgSurf->pixels);
#ifdef __vita__
            vitaEndPixelTransfer();
          }
#endif
        }
        catch (const Exception &e)
        {
#ifdef __vita__
            vitaEndPixelTransfer();
            /* When a giant image (e.g. 2304x2624 sheet) cannot fit in a single
             * contiguous VRAM/RAM block due to fragmentation, fall back to
             * 128-row horizontal bands (same path as SDL_VitaImageBands). */
            if (e.type == Exception::MKXPError &&
                e.msg.find("out of memory") != std::string::npos &&
                !hiresBitmap && !forceMega && storeH > 128 &&
                storeW <= glState.caps.maxTexSize && storeH <= glState.caps.maxTexSize &&
                (fmt16 != tex16::kRgba8 || crop.active() || imgSurf->pitch == storeW * 4))
            {
                const int logW = crop.active() ? crop.logicalWidth : imgSurf->w;
                const int logH = crop.active() ? crop.logicalHeight : imgSurf->h;
                const int baseX = crop.active() ? crop.x : 0;
                const int baseY = crop.active() ? crop.y : 0;
                const uint32_t bg = crop.active() ? crop.background : 0;
                const size_t rowBytes = (fmt16 != tex16::kRgba8) ? size_t(storeW) * 2
                                                                 : size_t(storeW) * 4;
                const uint8_t *basePx = static_cast<const uint8_t *>(imgSurf->pixels);
                std::vector<ImageBand> bands;
                try
                {
                    for (int y0 = 0; y0 < storeH; y0 += 128)
                    {
                        const int bh = std::min(128, storeH - y0);
                        ImageBand band;
                        band.crop.x = baseX;
                        band.crop.y = baseY + y0;
                        band.crop.width = storeW;
                        band.crop.height = bh;
                        band.crop.logicalWidth = logW;
                        band.crop.logicalHeight = logH;
                        band.crop.background = bg;
                        band.ownTop = baseY + y0;
                        band.ownBottom = baseY + y0 + bh;
                        const uint8_t *strip = basePx + size_t(y0) * rowBytes;
                        if (fmt16 != tex16::kRgba8)
                            band.tex = shState->texPool().requestImage16(storeW, bh, strip, fmt16);
                        else
                            band.tex = shState->texPool().requestImage(storeW, bh, strip);
                        bands.push_back(band);
                    }
                    if (fmt16 != tex16::kRgba8)
                    {
                        Tex16::stats.images[fmt16]++;
                        Tex16::stats.bytes32[fmt16] += uint64_t(storeW) * storeH * 4;
                    }
                    char geometry[80];
                    snprintf(geometry, sizeof(geometry), "%dx%d -> %d bands%s", logW, logH,
                             (int)bands.size(), fmt16 != tex16::kRgba8 ? " (16-bit)" : "");
                    vitaErrorMemoryEvent("oom-bands", geometry);
                    SDL_FreeSurface(imgSurf);
                    p = new BitmapPrivate(this);
                    p->gl = bands[0].tex;
                    p->imageCrop = bands[0].crop;
                    p->bands = std::move(bands);
                    p->addTaintedArea(rect());
                    return;
                }
                catch (...)
                {
                    for (ImageBand &band : bands)
                        shState->texPool().releaseUncached(band.tex);
                }
            }
#endif
            if (hiresBitmap)
                delete hiresBitmap;
            SDL_FreeSurface(imgSurf);
            throw e;
        }
        
        p = new BitmapPrivate(this);
        p->imageCrop = crop;
        p->selfHires = hiresBitmap;
        p->gl = tex;
        if (p->selfHires != nullptr) {
            p->gl.selfHires = &p->selfHires->getGLTypes();
        }
        
        SDL_FreeSurface(imgSurf);
    }
    
    p->addTaintedArea(rect());
}

int Bitmap::width() const
{
    guardDisposed();
    if (p->imageCrop.active())
        return p->imageCrop.logicalWidth;
    
    if (p->megaSurface) {
        return p->megaSurface->w;
    }
    
    if (p->animation.enabled) {
        return p->animation.width;
    }
    
    return p->gl.width;
}

int Bitmap::height() const
{
    guardDisposed();
    if (p->imageCrop.active())
        return p->imageCrop.logicalHeight;
    
    if (p->megaSurface)
        return p->megaSurface->h;
    
    if (p->animation.enabled)
        return p->animation.height;
    
    return p->gl.height;
}

bool Bitmap::hasHires() const{
    guardDisposed();

    return p->selfHires;
}

DEF_ATTR_RD_SIMPLE(Bitmap, Hires, Bitmap*, p->selfHires)

void Bitmap::setHires(Bitmap *hires) {
    guardDisposed();

    Debug() << "BUG: High-res Bitmap setHires not fully implemented, expect bugs";
    hires->setLores(this);
    p->selfHires = hires;
}

void Bitmap::setLores(Bitmap *lores) {
    guardDisposed();

    p->selfLores = lores;
    loresDispCon = lores->wasDisposed.connect(&Bitmap::loresDisposal, this);

    if (p->font && p->font != &shState->defaultFont())
        p->font->setHiresMult((float)width() / (float)lores->width());
}

uint32_t Bitmap::contentVersion() const
{
    guardDisposed();
    return p->contentVersion;
}

bool Bitmap::isMega() const{
    guardDisposed();
    
    return p->megaSurface || cpuOversized(p);
}

bool Bitmap::isAnimated() const {
    guardDisposed();
    
    return p->animation.enabled;
}

IntRect Bitmap::rect() const
{
    guardDisposed();
    
    return IntRect(0, 0, width(), height());
}

void Bitmap::blt(int x, int y,
                 const Bitmap &source, const IntRect &rect,
                 int opacity)
{
    if (source.isDisposed())
        return;
    
    stretchBlt(IntRect(x, y, abs(rect.w), abs(rect.h)),
               source, rect, opacity);
}

static bool shrinkRects(float &sourcePos, float &sourceLen, const int &sBitmapLen,
                         float &destPos, float &destLen, const int &dBitmapLen, bool normalize = false)
{
    float sStart = sourceLen > 0 ? sourcePos : sourceLen + sourcePos;
    float sEnd = sourceLen > 0 ? sourceLen + sourcePos : sourcePos;
    float sLength = sEnd - sStart;
    
    if (sStart >= 0 && sEnd < sBitmapLen)
        return false;
    
    if (sStart >= sBitmapLen || sEnd < 0)
        return true;
    
    float dStart = destLen > 0 ? destPos: destLen + destPos;
    float dEnd = destLen > 0 ? destLen + destPos : destPos;
    float dLength = dEnd - dStart;
    
    float delta = sEnd - sBitmapLen;
    float dDelta;
    if (delta > 0)
    {
        dDelta = (delta / sLength) * dLength;
        sLength -= delta;
        sEnd = sBitmapLen;
        dEnd -= dDelta;
        dLength -= dDelta;
    }
    if (sStart < 0)
    {
        dDelta = (sStart / sLength) * dLength;
        sLength += sStart;
        sStart = 0;
        dStart -= dDelta;
        dLength += dDelta;
    }
    
    if (!normalize)
    {
        sourcePos = sourceLen > 0 ? sStart : sEnd;
        sourceLen = sourceLen > 0 ? sLength : -sLength;
        destPos = destLen > 0  ? dStart : dEnd;
        destLen = destLen > 0 ? dLength : -dLength;
    }
    else
    {
        // Ensure the source rect has positive dimensions, for blitting from mega surfaces
        destPos = (destLen > 0 == sourceLen > 0) ? dStart : dEnd;
        destLen = (destLen > 0 == sourceLen > 0) ? dLength : -dLength;
        sourcePos = sStart;
        sourceLen = sLength;
    }
    
    return false;
}

static bool shrinkRects(int &sourcePos, int &sourceLen, const int &sBitmapLen,
                         int &destPos, int &destLen, const int &dBitmapLen)
{
    float fSourcePos = sourcePos;
    float fSourceLen = sourceLen;
    float fDestPos = destPos;
    float fDestLen = destLen;
    
    bool ret = shrinkRects(fSourcePos, fSourceLen, sBitmapLen, fDestPos, fDestLen, dBitmapLen, true);
    
    if (!ret)
        ret = shrinkRects(fDestPos, fDestLen, dBitmapLen, fSourcePos, fSourceLen, sBitmapLen);
    
    sourcePos = round(fSourcePos);
    sourceLen = round(fSourceLen);
    destPos = round(fDestPos);
    destLen = round(fDestLen);
    
    return ret || sourceLen == 0 || destLen == 0;
}

static float bltNormOpacity(enum Bitmap::BitmapBltMode mode, int opacity)
{
    opacity = clamp(opacity, 0, 255);

    switch (mode)
    {
        case Bitmap::NORMAL:
            return (float)opacity / 255.0f;

        case Bitmap::KGL_SUBTRACT:
            return opacity >= 255 ? 1.0f : (float)opacity / 256.0f;
    }

    /* Unknown modes use normal opacity normalization. */
    return (float)opacity / 255.0f;
}

static void bltFilter(enum Bitmap::BitmapBltMode mode, uint32_t &dst_pixel, uint32_t src_pixel, float norm_opacity)
{
    switch (mode)
    {
        case Bitmap::NORMAL:
            __builtin_unreachable();
            break;

        case Bitmap::KGL_SUBTRACT:
            for (size_t i = 0; i < 3; ++i)
            {
                uint8_t &old_component = ((uint8_t *)&dst_pixel)[i];
                uint8_t old_component_with_opacity = (uint8_t)std::round(norm_opacity * (float)old_component);
                uint8_t new_component = ((uint8_t *)&src_pixel)[i];
                old_component = new_component > old_component_with_opacity ? new_component - old_component_with_opacity : 0;
            }
            ((uint8_t *)&dst_pixel)[3] = 255;
            break;
    }
}

void Bitmap::drawExternalTexture(unsigned int glTexture, int texWidth, int texHeight)
{
    guardDisposed();
    ensureResident(p);
    GUARD_MEGA;
    GUARD_ANIMATED;

    if (texWidth <= 0 || texHeight <= 0)
        return;

    if (hasHires()) {
        p->selfHires->drawExternalTexture(glTexture, texWidth, texHeight);
        return;
    }

    if (p->cpu)
        cpuPromote(p);

    /* Every pixel is overwritten, so a pending clear fuses with the draw. */
    clearRead(p);

    TEXFBO source;
    source.tex = TEX::ID(glTexture);
    source.width = texWidth;
    source.height = texHeight;

    const IntRect dest(0, 0, width(), height());
    GLMeta::blitBegin(getGLTypes());
    GLMeta::blitSource(source);
    GLMeta::blitRectangle(IntRect(0, 0, texWidth, texHeight), dest,
                          texWidth != dest.w || texHeight != dest.h);
    GLMeta::blitEnd();

    p->addTaintedArea(dest);
    p->onModified();
}

void Bitmap::stretchBlt(IntRect destRect,
                        const Bitmap &source, IntRect sourceRect,
                        int opacity, bool smooth,
                        enum BitmapBltMode mode)
{
    FrameProfile::Scope profile(FrameProfile::BlitPrepare);
    guardDisposed();
    ensureResident(p);
    ScopedParkPin pinDst(p);

    // Don't need this, right? This function is fine with megasurfaces it seems
    //GUARD_MEGA;

    /* CONTENT allowlisted: first blts per boot (save-list crash site). */
    {
        static int n = 0;
        if (n < 48)
        {
            ++n;
            vitaDiagLog("CONTENT", "blt #%d dst=%dx%d+%d+%d src=%dx%d+%d+%d op=%d",
                        n, width(), height(), destRect.x, destRect.y,
                        source.width(), source.height(), sourceRect.x, sourceRect.y,
                        opacity);
        }
    }

    if (source.isDisposed())
        return;
    ensureResident(source.p);
    ScopedParkPin pinSrc(source.p);

    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = destRect.x * p->selfHires->width() / width();
        destY = destRect.y * p->selfHires->height() / height();
        destWidth = destRect.w * p->selfHires->width() / width();
        destHeight = destRect.h * p->selfHires->height() / height();

        p->selfHires->stretchBlt(IntRect(destX, destY, destWidth, destHeight), source, sourceRect, opacity);
        return;
    }

    if (source.hasHires()) {
        int sourceX, sourceY, sourceWidth, sourceHeight;
        sourceX = sourceRect.x * source.getHires()->width() / source.width();
        sourceY = sourceRect.y * source.getHires()->height() / source.height();
        sourceWidth = sourceRect.w * source.getHires()->width() / source.width();
        sourceHeight = sourceRect.h * source.getHires()->height() / source.height();

        stretchBlt(destRect, *source.getHires(), IntRect(sourceX, sourceY, sourceWidth, sourceHeight), opacity);
        return;
    }

    opacity = clamp(opacity, 0, 255);
    
    if (opacity == 0)
        switch (mode) {
            case NORMAL:
                return;
            case KGL_SUBTRACT:
                break;
        }
    
    float normOpacity = bltNormOpacity(mode, opacity);
    
    if(shrinkRects(sourceRect.x, sourceRect.w, source.width(), destRect.x, destRect.w, width()))
        return;
    if(shrinkRects(sourceRect.y, sourceRect.h, source.height(), destRect.y, destRect.h, height()))
        return;
    
    if (p->cpu)
    {
        /* A large scaled blit costs the CPU 50-100 ns a pixel, and the bitmap
         * is then uploaded whole. Repeated on every frame (a sight limit or
         * spotlight redrawn around a walking player: a 256x256 shadow
         * stretched to 768x768 in N.P.C. Dreams, 30 ms a frame) it belongs
         * on the GPU, where it is one textured draw. After three frames in a
         * row the bitmap moves there for good. A one-off scaled blit stays
         * on the CPU. */
        const bool scaled = sourceRect.w != destRect.w || sourceRect.h != destRect.h;
        if (scaled && !cpuOversized(p))
        {
            const IntRect area = cpuClip(destRect, p->cpu->w, p->cpu->h);
            if ((int64_t)area.w * area.h >= 128 * 128)
            {
                p->cpuScaledRun = cpuFrame - p->cpuScaledFrame <= 1 ? p->cpuScaledRun + (cpuFrame != p->cpuScaledFrame) : 1;
                p->cpuScaledFrame = cpuFrame;
                if (p->cpuScaledRun >= 3)
                {
                    try
                    {
                        cpuPromote(p);
                    }
                    catch (const Exception &)
                    {
                        /* No texture for it now: stay on the CPU. */
                        p->cpuScaledRun = 0;
                    }
                }
            }
        }
    }

#ifdef __vita__
    /* A large blit from a dithered 16-bit image with no pixels in memory:
     * reading them (decoding the file again, or reading texture memory) costs
     * ~70 ms for a 768x496 sheet, a GPU draw almost nothing. The bitmap moves
     * to the GPU, where it goes anyway once a sprite shows it. LonaRPG builds
     * each character sheet from several such parts: 21 s before its title. */
    if (p->cpu && source.p != p && source.p->gl.fmt16 && !source.p->cpu && !source.p->surface &&
        !source.megaSurface() && !source.isAnimated() && !source.hasHires() &&
        (int64_t)sourceRect.w * sourceRect.h >= 64 * 64)
    {
        try
        {
            cpuPromote(p);
        }
        catch (const Exception &)
        {
            /* No texture for it now: the CPU blit below. */
        }
    }
#endif

    if (p->cpu)
    {
        SDL_Surface *pixels = 0;
        bool copied = false;
        if (mode == NORMAL && source.p != p && sourceRect.w > 0 && sourceRect.h > 0 &&
            destRect.w > 0 && destRect.h > 0)
        {
#ifdef __vita__
            copied = cpuBlitCropped(p->cpu, destRect, source.p, sourceRect, opacity);
#endif
            if (!copied)
                pixels = cpuSourcePixels(source, source.p);
        }
        if (pixels || copied)
        {
            if (pixels)
            {
                const bool unscaled = sourceRect.w == destRect.w && sourceRect.h == destRect.h;
                const uint32_t *spans = 0;
                if (unscaled && (pixels == source.p->cpu || pixels == source.p->surface))
                    spans = cpuRowSpans(source.p, pixels);
                cpuBlit(p->cpu, destRect, pixels, sourceRect, opacity, smooth && !unscaled, spans);
            }
            const IntRect changed = cpuClip(destRect, p->cpu->w, p->cpu->h);
            p->addTaintedArea(changed);
            cpuTouch(p, changed);
            p->onModified();
            return;
        }
        cpuPromote(p);
    }

    SDL_Surface *srcSurf = source.megaSurface();
    /* A CPU-composed source drawn into a GPU bitmap is uploaded from its
     * pixels, like text and mega surfaces, and stays CPU-composed. */
    if (!srcSurf && !source.isAnimated() && source.p->cpu)
        srcSurf = source.p->cpu;
    SDL_Surface *blitTemp = 0;
    /* Source pixels are observed; dest is overwritten by the blit below,
     * so the pending clear fuses with it. Source first so a self-blit
     * materializes conservatively as a read. */
    clearRead(source.p);
    /* Sub-rect blit below must observe pending pixels everywhere it does
     * not opaquely overwrite. Conservative choice: materialize whenever
     * the blit is not provably an opaque full-bitmap overwrite. The
     * tainted-area fast path only skips blending for untainted (already
     * clear) regions, so a pending clear must be materialized first even
     * for opaque blits: otherwise the copy pass blends source over stale
     * storage instead of clear. */
    clearRead(p);
    bool touchesTaintedArea = mode != NORMAL || opacity < 255 || p->touchesTaintedArea(destRect);
    bool unpack_subimage = srcSurf && gl.unpack_subimage;

    const bool scaleIsOne = sourceRect.w == destRect.w && sourceRect.h == destRect.h;
    if (scaleIsOne) {
        smooth = false;
    }

    if (!srcSurf && !touchesTaintedArea)
    {
        FrameProfile::Scope submit(FrameProfile::BlitSubmit);
        /* Fast blit */
        // TODO: Use bitmapSmoothScaling/bitmapSmoothScalingDown configs for this.
        GLMeta::blitBegin(getGLTypes());
        GLMeta::blitSource(source.getGLTypesForSampling());
        GLMeta::blitRectangle(sourceRect, destRect, smooth);
        GLMeta::blitEnd();
    }
    else
    {
        if (srcSurf)
        {
            SDL_Rect srcRect = sourceRect;
            bool subImageFix = shState->config().subImageFix;
            bool srcRectTooBig = srcRect.w > glState.caps.maxTexSize ||
                                 srcRect.h > glState.caps.maxTexSize;
            bool srcSurfTooBig = !unpack_subimage && (
                                     srcSurf->w > glState.caps.maxTexSize || 
                                     srcSurf->h > glState.caps.maxTexSize
                                 );
            
            if (srcRectTooBig || srcSurfTooBig)
            {
                int error;
                if (srcRectTooBig)
                {
                    /* We have to resize it here anyway, so use software resizing */
                    blitTemp =
                        SDL_CreateRGBSurface(0, abs(destRect.w), abs(destRect.h), p->format->BitsPerPixel,
                                             p->format->Rmask, p->format->Gmask,
                                             p->format->Bmask, p->format->Amask);
                    if (!blitTemp)
                        throw Exception(Exception::SDLError, "Error creating temporary surface for blitting: %s",
                                        SDL_GetError());
                    
                    if (smooth)
                    {
                        if (mode == NORMAL)
                            error = SDL_SoftStretchLinear(srcSurf, &srcRect, blitTemp, 0);
                        else
                        {

                            double w_ratio = (double)srcRect.w / (double)destRect.w;
                            double h_ratio = (double)srcRect.h / (double)destRect.h;
                            for (size_t r = 0; r < (size_t)blitTemp->h; ++r)
                                for (size_t c = 0; c < (size_t)blitTemp->w; ++c)
                                {
                                    size_t src_c0 = (size_t)std::floor(w_ratio * c);
                                    size_t src_r0 = (size_t)std::floor(h_ratio * r);
                                    double src_w0 = w_ratio * c - src_c0;
                                    double src_h0 = h_ratio * r - src_r0;
                                    double src_00 = ((uint32_t *)srcSurf->pixels)[(size_t)srcSurf->w * ((size_t)srcRect.y + src_r0) + ((size_t)srcRect.x + src_c0)];
                                    double src_01 = src_c0 + 1 >= (size_t)srcRect.w
                                        ? src_00
                                        : ((uint32_t *)srcSurf->pixels)[(size_t)srcSurf->w * ((size_t)srcRect.y + src_r0) + ((size_t)srcRect.x + src_c0 + 1)];
                                    double src_10 = src_r0 + 1 >= (size_t)srcRect.h
                                        ? src_00
                                        : ((uint32_t *)srcSurf->pixels)[(size_t)srcSurf->w * ((size_t)srcRect.y + src_r0 + 1) + ((size_t)srcRect.x + src_c0)];
                                    double src_11 = src_c0 + 1 >= (size_t)srcRect.w
                                        ? src_10
                                        : (size_t)src_r0 + 1 >= (size_t)srcRect.h
                                        ? src_01
                                        : ((uint32_t *)srcSurf->pixels)[(size_t)srcSurf->w * ((size_t)srcRect.y + src_r0 + 1) + ((size_t)srcRect.x + src_c0 + 1)];
                                    uint32_t &dst_pixel = ((uint32_t *)blitTemp->pixels)[(size_t)blitTemp->w * r + c];
                                    uint32_t src_pixel = std::round(
                                        src_00 * (1. - src_w0) * (1. - src_h0)
                                            + src_01 * (1. - src_w0) * src_h0
                                            + src_10 * src_w0 * (1. - src_h0)
                                            + src_11 * src_w0 * src_h0
                                    );
                                    bltFilter(mode, dst_pixel, src_pixel, normOpacity);
                                }
                        }
                        smooth = false;
                    }
                    else if (mode == NORMAL)
                    {
                        SDL_Rect tmpRect = {0, 0, blitTemp->w, blitTemp->h};
                        error = SDL_LowerBlitScaled(srcSurf, &srcRect, blitTemp, &tmpRect);
                    }
                    else
                    {
                        double w_ratio = (double)srcRect.w / (double)destRect.w;
                        double h_ratio = (double)srcRect.h / (double)destRect.h;
                        for (size_t r = 0; r < (size_t)blitTemp->h; ++r)
                            for (size_t c = 0; c < (size_t)blitTemp->w; ++c)
                            {
                                uint32_t &dst_pixel = ((uint32_t *)blitTemp->pixels)[(size_t)blitTemp->w * r + c];
                                uint32_t src_pixel = ((uint32_t *)srcSurf->pixels)[(size_t)srcSurf->w * ((size_t)srcRect.y + (size_t)std::round(h_ratio * r)) + ((size_t)srcRect.x + (size_t)std::round(w_ratio * c))];
                                bltFilter(mode, dst_pixel, src_pixel, normOpacity);
                            }
                    }
                    unpack_subimage = false;
                }
                else
                {
                    /* Just crop it, let the shader resize it later */
                    blitTemp =
                        SDL_CreateRGBSurface(0, sourceRect.w, sourceRect.h, p->format->BitsPerPixel,
                                             p->format->Rmask, p->format->Gmask,
                                             p->format->Bmask, p->format->Amask);
                    if (!blitTemp)
                        throw Exception(Exception::SDLError, "Error creating temporary surface for blitting: %s",
                                        SDL_GetError());
                    
                    SDL_Rect tmpRect = {0, 0, blitTemp->w, blitTemp->h};
                    error = SDL_LowerBlit(srcSurf, &srcRect, blitTemp, &tmpRect);
                }
                
                if (error)
                {
                    SDL_FreeSurface(blitTemp);
                    throw Exception(Exception::SDLError, "Failed to blit surface: %s", SDL_GetError());
                }
                
                srcSurf = blitTemp;
                
                sourceRect.w = srcSurf->w;
                sourceRect.h = srcSurf->h;
                sourceRect.x = 0;
                sourceRect.y = 0;
            }
            
            if (!touchesTaintedArea)
            {
                if (!subImageFix &&
                    sourceRect.w == destRect.w && sourceRect.h == destRect.h &&
                    (unpack_subimage || (srcSurf->w == sourceRect.w && srcSurf->h == sourceRect.h))
                   )
                {
                    /* No scaling needed */
                    TEX::bind(getGLTypes().tex);
                    if (unpack_subimage)
                    {
                        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                    }
                    TEX::uploadSubImage(destRect.x, destRect.y,
                                        destRect.w, destRect.h,
                                        srcSurf->pixels, GL_RGBA);
                    relinkAfterUpload(getGLTypes());
                    vitaDiagLog("DEBUG-aoni", "direct-upload tex=%dx%d rect=%d,%d %dx%d upbar=%u upbar_us=%llu",
                                p->gl.width, p->gl.height,
                                destRect.x, destRect.y, destRect.w, destRect.h,
#ifdef __vita__
                                vgl_upload_barrier_count, vgl_upload_barrier_us
#else
                                0u, 0ull
#endif
                                );
                    
                    if (unpack_subimage)
                        GLMeta::subRectImageEnd();
                }
                else
                {
                    /* Resizing or subImageFix involved: need to use intermediary TexFBO */
                    TEXFBO *gpTF;
#ifdef __vita__
                    if (!unpack_subimage)
                        gpTF = &shState->uploadScratchFBO(srcSurf->w, srcSurf->h, srcSurf->pixels);
                    else
#endif
                    {
                        if (unpack_subimage)
                            gpTF = &shState->gpTexFBO(sourceRect.w, sourceRect.h);
                        else
                            gpTF = &shState->gpTexFBO(srcSurf->w, srcSurf->h);
                        TEX::bind(gpTF->tex);

                        if (unpack_subimage)
                        {
                            gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                            gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                            gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                            sourceRect.x = 0;
                            sourceRect.y = 0;
                            TEX::uploadSubImage(0, 0, sourceRect.w, sourceRect.h, srcSurf->pixels, GL_RGBA);
                            GLMeta::subRectImageEnd();
                        }
                        else
                        {
                            TEX::uploadSubImage(0, 0, srcSurf->w, srcSurf->h, srcSurf->pixels, GL_RGBA);
                        }

                    }
                    GLMeta::blitBegin(getGLTypes());
                    GLMeta::blitSource(*gpTF);
                    GLMeta::blitRectangle(sourceRect, destRect, smooth);
                    GLMeta::blitEnd();
                }
            }
        }
        if (touchesTaintedArea)
        {
            /* We're touching a tainted area or still need to reduce opacity */

            /* Fragment pipeline */

            TEXFBO &gpTex = shState->gpTexFBO(abs(destRect.w), abs(destRect.h));
            Vec2i gpTexSize;

            { FrameProfile::Scope copy(FrameProfile::DestinationCopy);
            /* Dest pixels are read into the scratch copy; materialize first.
             * Note: the materialized clear runs on this bitmap's own FBO,
             * then this binds gpTex, so it does not fuse the later blit. */
            clearRead(p);
            GLMeta::blitBegin(gpTex, false, SameScale);
            GLMeta::blitSource(getGLTypes(), SameScale);
            GLMeta::blitRectangle(destRect, IntRect(0, 0, abs(destRect.w), abs(destRect.h)));
            GLMeta::blitEnd();

            }
            int sourceWidth, sourceHeight;
            FloatRect bltSubRect;
            if (srcSurf)
            {
#ifdef __vita__
                if (!unpack_subimage)
                {
                    shState->uploadScratchTexture(srcSurf->w, srcSurf->h,
                                                  srcSurf->pixels, gpTexSize);
                    sourceWidth = gpTexSize.x;
                    sourceHeight = gpTexSize.y;
                }
                else
#endif
                {
                    if (unpack_subimage)
                    {
                        shState->ensureTexSize(sourceRect.w, sourceRect.h, gpTexSize);
                    }
                    else
                    {
                        shState->ensureTexSize(srcSurf->w, srcSurf->h, gpTexSize);
                    }
                    sourceWidth = gpTexSize.x;
                    sourceHeight = gpTexSize.y;

                    shState->bindTex();

                    if (unpack_subimage)
                    {
                        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                        sourceRect.x = 0;
                        sourceRect.y = 0;

                        TEX::uploadSubImage(0, 0, sourceRect.w, sourceRect.h, srcSurf->pixels, GL_RGBA);
                        GLMeta::subRectImageEnd();
                    }
                    else
                    {
                        TEX::uploadSubImage(0, 0, srcSurf->w, srcSurf->h, srcSurf->pixels, GL_RGBA);
                    }
                }
            }
            else
            {
                sourceWidth = source.width();
                sourceHeight = source.height();
            }
            FrameProfile::Scope submit(FrameProfile::BlitSubmit);
            bltSubRect = FloatRect((float) sourceRect.x / sourceWidth,
                                   (float) sourceRect.y / sourceHeight,
                                   ((float) sourceWidth / sourceRect.w) * ((float) abs(destRect.w) / gpTex.width),
                                   ((float) sourceHeight / sourceRect.h) * ((float) abs(destRect.h) / gpTex.height));
            
            BltShader &shader = mode == KGL_SUBTRACT
                ? static_cast<KglSubtractShader &>(shState->shaders().kglSubtract)
                : static_cast<BltShader &>(shState->shaders().blt);
            shader.bind();
            if (srcSurf)
            {
                shader.setTexSize(gpTexSize);
            }
            else
            {
                source.p->bindTexture(shader, false);
            }
            shader.setSource();
            shader.setDestination(gpTex.tex);
            shader.setSubRect(bltSubRect);
            shader.setOpacity(normOpacity);
            
            Quad &quad = shState->gpQuad();
            quad.setTexPosRect(sourceRect, destRect);
            quad.setColor(Vec4(1, 1, 1, normOpacity));
            
            p->bindFBO();
            p->pushSetViewport(shader);
            
            if (smooth)
                TEX::setSmooth(true);
            
            p->blitQuad(quad);
            
            p->popViewport();
            
            if (smooth)
                TEX::setSmooth(false);
        }
    }
    
    if (blitTemp)
        SDL_FreeSurface(blitTemp);
    
    p->addTaintedArea(destRect);
    p->onModified();
}

void Bitmap::fillRect(int x, int y,
                      int width, int height,
                      const Vec4 &color)
{
    fillRect(IntRect(x, y, width, height), color);
}

void Bitmap::fillRect(const IntRect &rect, const Vec4 &color)
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->fillRect(IntRect(destX, destY, destWidth, destHeight), color);
    }

    if (p->cpu)
    {
        const IntRect clip = cpuClip(rect, p->cpu->w, p->cpu->h);
        cpuFill(p->cpu, clip, cpuPack(color));
        if (color.w == 0)
            p->substractTaintedArea(clip);
        else
            p->addTaintedArea(clip);
        cpuTouch(p, clip);
        p->onModified();
        return;
    }

    const IntRect clip = cpuClip(rect, p->gl.width, p->gl.height);
    if (clip.w <= 0 || clip.h <= 0)
        return;

    /* Clear untouched pixels before painting this partial rectangle. */
    { FrameProfile::Scope partial(FrameProfile::ClearPartial); }
    clearBeforePartialWrite(p);

    p->fillRect(clip, color);
    
    if (color.w == 0)
    /* Clear op */
        p->substractTaintedArea(clip);
    else
    /* Fill op */
        p->addTaintedArea(clip);
    
    p->onModified();
}

void Bitmap::gradientFillRect(int x, int y,
                              int width, int height,
                              const Vec4 &color1, const Vec4 &color2,
                              bool vertical)
{
    gradientFillRect(IntRect(x, y, width, height), color1, color2, vertical);
}

void Bitmap::gradientFillRect(const IntRect &rect,
                              const Vec4 &color1, const Vec4 &color2,
                              bool vertical)
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->gradientFillRect(IntRect(destX, destY, destWidth, destHeight), color1, color2, vertical);
    }

    if (p->cpu)
    {
        const IntRect whole = normalizedRect(rect);
        const IntRect clip = cpuClip(rect, p->cpu->w, p->cpu->h);
        if (clip.w > 0 && clip.h > 0)
            cpuGradient(p->cpu, whole, clip, color1, color2, vertical);
        p->addTaintedArea(clip);
        cpuTouch(p, clip);
        p->onModified();
        return;
    }

    /* Clear untouched pixels before painting this partial gradient. */
    clearBeforePartialWrite(p);

    SimpleColorShader &shader = shState->shaders().simpleColor;
    shader.bind();
    shader.setTranslation(Vec2i());
    
    Quad &quad = shState->gpQuad();
    
    if (vertical)
    {
        quad.vert[0].color = color1;
        quad.vert[1].color = color1;
        quad.vert[2].color = color2;
        quad.vert[3].color = color2;
    }
    else
    {
        quad.vert[0].color = color1;
        quad.vert[3].color = color1;
        quad.vert[1].color = color2;
        quad.vert[2].color = color2;
    }
    
    quad.setPosRect(rect);
    
    p->bindFBO();
    p->pushSetViewport(shader);
    
    p->blitQuad(quad);
    
    p->popViewport();
    
    p->addTaintedArea(rect);
    
    p->onModified();
}

void Bitmap::clearRect(int x, int y, int width, int height)
{
    clearRect(IntRect(x, y, width, height));
}

void Bitmap::clearRect(const IntRect &rect)
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->clearRect(IntRect(destX, destY, destWidth, destHeight));
    }

    if (p->cpu)
    {
        /* Pixels outside what was drawn are already clear, so only the
         * overlap is erased and re-uploaded (a 3D dungeon clears four
         * 1064x416 bitmaps on every step). */
        const IntRect clip = cpuClip(rect, p->cpu->w, p->cpu->h);
        const IntRect &c = p->cpuContent;
        const int ox0 = std::max(clip.x, c.x), oy0 = std::max(clip.y, c.y);
        const int ox1 = std::min(clip.x + clip.w, c.x + c.w);
        const int oy1 = std::min(clip.y + clip.h, c.y + c.h);
        if (ox1 > ox0 && oy1 > oy0)
        {
            const IntRect overlap(ox0, oy0, ox1 - ox0, oy1 - oy0);
            cpuFill(p->cpu, overlap, 0);
            cpuMarkDirty(p, overlap);
        }
        /* Everything drawn is gone: start the box again. */
        if (clip.x <= c.x && clip.y <= c.y &&
            clip.x + clip.w >= c.x + c.w && clip.y + clip.h >= c.y + c.h)
            p->cpuContent = IntRect(0, 0, 0, 0);
        p->onModified();
        return;
    }

    const IntRect clip = cpuClip(rect, p->gl.width, p->gl.height);
    if (clip.w <= 0 || clip.h <= 0)
        return;

    /* The partial scissored clear cannot replace a pending full clear. */
    { FrameProfile::Scope partial(FrameProfile::ClearPartial); }
    clearBeforePartialWrite(p);

    p->fillRect(clip, Vec4());
    
    p->onModified();
}

/* Several clear_rect calls at once, with the same result as calling clearRect on each in order
 * (cleared pixels are all zero, so the order does not matter). On a GPU bitmap one draw of flat
 * quads replaces a scissored clear per rectangle: Khas's moving shadows clear several hundred
 * one-pixel strips of a light every frame. */
void Bitmap::clearRects(const IntRect *rects, size_t count)
{
    guardDisposed();
    ensureResident(p);
    if (count == 0)
        return;
    if (p->cpu || hasHires() || p->selfLores || p->megaSurface || p->animation.enabled ||
        p->gl.tex == TEX::ID(0) || count == 1)
    {
        for (size_t i = 0; i < count; ++i)
            clearRect(rects[i]);
        return;
    }

    SimpleQuadArray quads;
    quads.resize(count);
    size_t used = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const IntRect r = cpuClip(rects[i], p->gl.width, p->gl.height);
        if (r.w <= 0 || r.h <= 0)
            continue;
        Quad::setPosRect(&quads.vertices[used * 4], FloatRect(r.x, r.y, r.w, r.h));
        ++used;
    }
    if (used == 0)
    {
        p->onModified();
        return;
    }
    quads.resize(used);
    quads.commit();

    { FrameProfile::Scope partial(FrameProfile::ClearPartial); }
    clearBeforePartialWrite(p);
    p->bindFBO();
    glState.viewport.pushSet(IntRect(0, 0, p->gl.width, p->gl.height));
    glState.scissorTest.pushSet(false);
    glState.blend.pushSet(false);
    FlatColorShader &shader = shState->shaders().flatColor;
    shader.bind();
    shader.applyViewportProj();
    shader.setColor(Vec4());
    quads.draw();
    glState.blend.pop();
    glState.scissorTest.pop();
    glState.viewport.pop();
    p->onModified();
}

#ifdef __vita__
bool Bitmap::tryComposeOpaque(const Vec4 &background, const OpaqueLayer *commands, size_t commandCount)
{
    if (isDisposed() || background.w != 1.f || hasHires() || p->selfLores ||
        p->animation.enabled || p->megaSurface || commandCount == 0 ||
        commandCount > maxOpaqueCommands)
        return false;

    constexpr size_t maxVisibleLayers = 24;
    OpaqueLayer layers[maxVisibleLayers];
    IntRect clipped[maxVisibleLayers];
    size_t count = 0;
    std::vector<int> xs, ys;
    xs.reserve(maxVisibleLayers * 2);
    ys.reserve(maxVisibleLayers * 2);
    ScopedParkPin pinDst(p);
    ScopedParkPin pinLayers[maxVisibleLayers];
    for (size_t i = 0; i < commandCount; ++i) {
        const auto &layer = commands[i];
        auto *source = layer.source;
        if (!source || source->isDisposed() || layer.width <= 0 || layer.height <= 0)
            return false;
        ensureResident(source->p);
        if (count < maxVisibleLayers)
            pinLayers[count].reset(source->p);
        if (layer.opacity <= 0)
            continue;
        const IntRect dest(layer.x, layer.y, std::min(source->width(), layer.width),
                           std::min(source->height(), layer.height));
        const auto r = cpuClip(dest, width(), height());
        if (!r.w || !r.h)
            continue;
        if (count == maxVisibleLayers || source == this || source->hasHires() ||
            source->p->selfLores || source->isAnimated() || source->megaSurface() ||
            source->p->pendingClear || (!source->p->cpu && source->p->gl.tex == TEX::ID(0)))
            return false;
        layers[count] = layer;
        clipped[count++] = r;
        xs.push_back(r.x);
        xs.push_back(r.x + r.w);
        ys.push_back(r.y);
        ys.push_back(r.y + r.h);
    }
    /* A CPU-composed light (a copy of a loaded image) is sampled from its texture copy,
     * brought up to date here; a static light uploads once. */
    for (size_t i = 0; i < count; ++i)
        if (layers[i].source->p->cpu && !cpuSync(layers[i].source->p))
            return false;
    // Partition the surface at clipped light edges. Each rectangle has one
    // constant ordered set of sources, so fragments need no coverage tests.
    const auto unique = [](std::vector<int> &edges) {
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    };
    unique(xs);
    unique(ys);
    struct Region { uint32_t mask; IntRect rect; };
    std::vector<Region> regions;
    regions.reserve(32);
    for (size_t y = 1; y < ys.size(); ++y) {
        uint32_t row = 0;
        for (size_t i = 0; i < count; ++i)
            if (ys[y - 1] >= clipped[i].y && ys[y - 1] < clipped[i].y + clipped[i].h)
                row |= 1u << i;
        uint32_t previousMask = 0;
        for (size_t x = 1; x < xs.size(); ++x) {
            uint32_t mask = 0;
            for (uint32_t active = row; active; active &= active - 1) {
                const unsigned i = __builtin_ctz(active);
                if (xs[x - 1] >= clipped[i].x && xs[x - 1] < clipped[i].x + clipped[i].w)
                    mask |= 1u << i;
            }
            if (__builtin_popcount(mask) > OpaqueComposeWideShader::layers)
                return false;
            if (mask) {
                if (previousMask == mask)
                    regions.back().rect.w = xs[x] - regions.back().rect.x;
                else {
                    if (regions.size() == 384)
                        return false;
                    regions.push_back({mask, IntRect(xs[x - 1], ys[y - 1], xs[x] - xs[x - 1], ys[y] - ys[y - 1])});
                }
            }
            previousMask = mask;
        }
    }
    // Regions of up to four layers first (the narrow shader), then the rest (the wide one).
    const auto wide = [](uint32_t mask) { return __builtin_popcount(mask) > 4; };
    std::sort(regions.begin(), regions.end(), [&](const Region &a, const Region &b) {
        return wide(a.mask) != wide(b.mask) ? !wide(a.mask) : a.mask < b.mask;
    });

    // Prepare fallible resources before pushing any draw state. The caller
    // still has its original bitmap to draw into if allocation fails.
    const auto previous = FBO::boundFramebufferID;
    OpaqueComposeShader *shaderPtr;
    OpaqueComposeWideShader *wideShader = nullptr;
    try {
        OpaqueComposeShader &shader = shState->shaders().opaqueCompose;
        shaderPtr = &shader;
        if (!regions.empty() && wide(regions.back().mask))
            wideShader = &shState->shaders().opaqueComposeWide;
        p->bindFBO();
    } catch (const Exception &) {
        FBO::bind(previous);
        return false;
    }
    auto &shader = *shaderPtr;
    clearFullOverwrite(p);
    const IntRect target(0, 0, p->gl.width, p->gl.height);
    glState.viewport.pushSet(target);
    glState.scissorTest.pushSet(false);
    glState.blend.pushSet(false);
    const uint32_t packed = cpuPack(background);
    const Vec4 ambient((packed & 0xff) / 255.f, ((packed >> 8) & 0xff) / 255.f,
                       ((packed >> 16) & 0xff) / 255.f, 1.f);
    glState.clearColor.pushSet(ambient);
    FBO::clear();
    glState.clearColor.pop();
    Quad &quad = shState->gpQuad();
    shader.bind();
    shader.applyViewportProj();
    shader.setup(ambient);

    uint32_t lastMask = 0;
    bool wideBound = false;
    for (const auto &region : regions) {
        if (wide(region.mask)) {
            if (!wideBound) {
                wideBound = true;
                wideShader->bind();
                wideShader->applyViewportProj();
                wideShader->setup(ambient);
            }
            if (region.mask != lastMask) {
                lastMask = region.mask;
                float weights[OpaqueComposeWideShader::layers] = {};
                const auto first = __builtin_ctz(lastMask);
                uint32_t active = lastMask;
                for (int j = 0; j < OpaqueComposeWideShader::layers; ++j) {
                    const auto &layer = layers[active ? __builtin_ctz(active) : first];
                    auto &source = *layer.source;
                    const float invW = 1.f / source.width(), invH = 1.f / source.height();
                    gl.ActiveTexture(GL_TEXTURE0 + j);
                    TEX::bind(source.p->gl.tex);
                    wideShader->setLayer(j, Vec4(invW, invH, -layer.x * invW, -layer.y * invH));
                    if (active) {
                        weights[j] = std::min(255, layer.opacity);
                        active &= active - 1;
                    }
                }
                wideShader->setWeights(weights);
            }
            quad.setPosRect(region.rect);
            quad.draw();
            continue;
        }
        if (region.mask != lastMask) {
            lastMask = region.mask;
            float weights[4] = {};
            const auto first = __builtin_ctz(lastMask);
            uint32_t active = lastMask;
            for (int j = 0; j < 4; ++j) {
                const auto &layer = layers[active ? __builtin_ctz(active) : first];
                auto &source = *layer.source;
                const float invW = 1.f / source.width(), invH = 1.f / source.height();
                gl.ActiveTexture(GL_TEXTURE0 + j);
                TEX::bind(source.p->gl.tex);
                shader.setLayer(j, Vec4(invW, invH, -layer.x * invW, -layer.y * invH));
                if (active) {
                    weights[j] = std::min(255, layer.opacity);
                    active &= active - 1;
                }
            }
            shader.setWeights(weights);
        }
        quad.setPosRect(region.rect);
        quad.draw();
    }
    gl.ActiveTexture(GL_TEXTURE0);
    glState.blend.pop();
    glState.scissorTest.pop();
    glState.viewport.pop();
    FBO::bind(previous);
    p->addTaintedArea(target);
    p->onModified();
    return true;
}
#endif

void Bitmap::blur()
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->blur();
    }

    /* Blur samples existing pixels; materialize before the filter pass. */
    clearRead(p);

    // TODO: Is there some kind of blur radius that we need to handle for high-res mode?

    Quad &quad = shState->gpQuad();
    FloatRect rect(0, 0, width(), height());
    quad.setTexPosRect(rect, rect);
    
    TEXFBO auxTex = shState->texPool().request(width(), height());
    
    BlurShader &shader = shState->shaders().blur;
    BlurShader::HPass &pass1 = shader.pass1;
    BlurShader::VPass &pass2 = shader.pass2;
    
    glState.blend.pushSet(false);
    glState.viewport.pushSet(IntRect(0, 0, width(), height()));
    
    TEX::bind(p->gl.tex);
    FBO::bind(auxTex.fbo);
    
    pass1.bind();
    pass1.setTexSize(Vec2i(width(), height()));
    pass1.applyViewportProj();
    
    quad.draw();
    
    TEX::bind(auxTex.tex);
    p->bindFBO();
    
    pass2.bind();
    pass2.setTexSize(Vec2i(width(), height()));
    pass2.applyViewportProj();
    
    quad.draw();
    
    glState.viewport.pop();
    glState.blend.pop();
    
    shState->texPool().release(auxTex);
    
    p->onModified();
}

void Bitmap::radialBlur(int angle, int divisions)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->radialBlur(angle, divisions);
        return;
    }

    /* Radial blur samples existing pixels; materialize first. */
    clearRead(p);

    angle     = clamp<int>(angle, 0, 359);
    divisions = clamp<int>(divisions, 2, 100);
    
    const int _width = width();
    const int _height = height();
    
    float angleStep = (float) angle / (divisions-1);
    float opacity   = 1.0f / divisions;
    float baseAngle = -((float) angle / 2);
    
    ColorQuadArray qArray;
    qArray.resize(5);
    
    std::vector<Vertex> &vert = qArray.vertices;
    
    int i = 0;
    
    /* Center */
    FloatRect texRect(0, 0, _width, _height);
    FloatRect posRect(0, 0, _width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Upper */
    posRect = FloatRect(0, 0, _width, -_height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Lower */
    posRect = FloatRect(0, _height*2, _width, -_height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Left */
    posRect = FloatRect(0, 0, -_width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Right */
    posRect = FloatRect(_width*2, 0, -_width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    for (int i = 0; i < 4*5; ++i)
        vert[i].color = Vec4(1, 1, 1, opacity);
    
    qArray.commit();
    
    TEXFBO newTex = shState->texPool().request(_width, _height);
    
    FBO::bind(newTex.fbo);
    
    glState.clearColor.pushSet(Vec4());
    FBO::clear();
    
    Transform trans;
    trans.setOrigin(Vec2(_width / 2.0f, _height / 2.0f));
    trans.setPosition(Vec2(_width / 2.0f, _height / 2.0f));
    
    glState.blendMode.pushSet(BlendAddition);
    
    SimpleMatrixShader &shader = shState->shaders().simpleMatrix;
    shader.bind();
    
    tex16Promote(p, "filter");
    p->bindTexture(shader, false);
    TEX::setSmooth(true);
    
    p->pushSetViewport(shader);
    
    for (int i = 0; i < divisions; ++i)
    {
        trans.setRotation(baseAngle + i*angleStep);
        shader.setMatrix(trans.getMatrix());
        qArray.draw();
    }
    
    p->popViewport();
    
    TEX::setSmooth(false);
    
    glState.blendMode.pop();
    glState.clearColor.pop();
    
    shState->texPool().release(p->gl);
    p->gl = newTex;
    
    p->onModified();
}

void Bitmap::clear()
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->clear();
    }

    if (p->cpu)
    {
        /* Only what was drawn can be visible; erase and re-upload just that. */
        const IntRect drawn = p->cpuContent;
        if (drawn.w > 0 && drawn.h > 0)
        {
            cpuFill(p->cpu, drawn, 0);
            cpuMarkDirty(p, drawn);
        }
        p->cpuContent = IntRect(0, 0, 0, 0);
        p->clearTaintedArea();
        p->onModified();
        return;
    }

    /* Deferred: record intent only. Tainted bookkeeping and modification
     * notification stay immediate so dimensions, disposal checks and
     * observers behave as before; no GPU work happens here. */
    p->clearTaintedArea();
    p->onModified();
    clearArm(p);

}

static uint32_t &getPixelAt(SDL_Surface *surf, SDL_PixelFormat *form, int x, int y)
{
    size_t offset = x*form->BytesPerPixel + y*surf->pitch;
    uint8_t *bytes = (uint8_t*) surf->pixels + offset;
    
    return *((uint32_t*) bytes);
}

Color Bitmap::getPixel(int x, int y) const
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling getPixel on low-res Bitmap; you may want to patch the game to improve graphics quality.";

        int xHires = x * p->selfHires->width() / width();
        int yHires = y * p->selfHires->height() / height();

        // We take the average color from the high-res Bitmap.
        // RGB channels skip fully transparent pixels when averaging.
        int w = p->selfHires->width() / width();
        int h = p->selfHires->height() / height();

        if (w >= 1 && h >= 1) {
            double rSum = 0.;
            double gSum = 0.;
            double bSum = 0.;
            double aSum = 0.;

            long long rgbCount = 0;
            long long aCount = 0;

            for (int thisX = xHires; thisX < xHires+w && thisX < p->selfHires->width(); thisX++) {
                for (int thisY = yHires; thisY < yHires+h && thisY < p->selfHires->height(); thisY++) {
                    Color thisColor = p->selfHires->getPixel(thisX, thisY);
                    if (thisColor.getAlpha() >= 1.0) {
                        rSum += thisColor.getRed();
                        gSum += thisColor.getGreen();
                        bSum += thisColor.getBlue();
                        rgbCount++;
                    }
                    aSum += thisColor.getAlpha();
                    aCount++;
                }
            }

            double rAvg = rSum / (double)rgbCount;
            double gAvg = gSum / (double)rgbCount;
            double bAvg = bSum / (double)rgbCount;
            double aAvg = aSum / (double)aCount;

            return Color(rAvg, gAvg, bAvg, aAvg);
        }
    }

    if (x < 0 || y < 0 || x >= width() || y >= height())
        return Vec4();

    clearRead(p);
#ifdef __vita__
    if (!p->cpu && (p->imageCrop.active() || size_t(width()) * height() >= 1024u * 1024u))
    {
        /* Observing one pixel of a large image must not allocate a complete
         * RGBA readback. Synchronize once per content version, then read its
         * CPU-visible texture storage. Small, frequently sampled windowskins
         * retain their existing readback cache. */
        if (p->gl.fmt16)
            tex16Promote(p, "get_pixel");
        if (p->directReadVersion != p->contentVersion)
        {
            gl.Finish();
            p->directReadVersion = p->contentVersion;
        }
        if (bandsCurrent(p))
        {
            for (const ImageBand &b : p->bands)
                if (y >= b.ownTop && y < b.ownBottom)
                {
                    const void *bandPixels = vglGetTexDataPointerByID(b.tex.tex.gl);
                    if (!bandPixels)
                        throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
                    const uint32_t v = imageCropPixel(b.crop, bandPixels, ((b.crop.width + 7) & ~7) * 4, x, y);
                    return Color(v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24);
                }
            const uint32_t v = p->imageCrop.background;
            return Color(v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24);
        }
        const void *pixels = vglGetTexDataPointerByID(p->gl.tex.gl);
        if (!pixels)
            throw Exception(Exception::MKXPError, "Bitmap image storage is unavailable");
        const int pitch = ((p->gl.width + 7) & ~7) * 4;
        const uint32_t value = p->imageCrop.active() ? imageCropPixel(p->imageCrop, pixels, pitch, x, y) :
            reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(pixels) + size_t(y) * pitch)[x];
        return Color(value & 255, (value >> 8) & 255, (value >> 16) & 255, value >> 24);
    }
#endif

    if (p->cpu)
    {
        const uint32_t pixel = getPixelAt(p->cpu, p->format, x, y);
        return Color((pixel >> p->format->Rshift) & 0xFF,
                     (pixel >> p->format->Gshift) & 0xFF,
                     (pixel >> p->format->Bshift) & 0xFF,
                     (pixel >> p->format->Ashift) & 0xFF);
    }

    /* Pixel observation; materialize a pending clear first. */
    clearRead(p);

    if (!readbackSurface(p))
        throw Exception(Exception::MKXPError, "Bitmap#get_pixel: out of memory copying %dx%d pixels",
                        p->gl.width, p->gl.height);

    uint32_t pixel = getPixelAt(p->surface, p->format, x, y);
    
    return Color((pixel >> p->format->Rshift) & 0xFF,
                 (pixel >> p->format->Gshift) & 0xFF,
                 (pixel >> p->format->Bshift) & 0xFF,
                 (pixel >> p->format->Ashift) & 0xFF);
}

void Bitmap::setPixel(int x, int y, const Color &color)
{
    guardDisposed();
    ensureResident(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    /* Single-pixel write follows a pending full clear; materialize first
     * so the untouched pixels stay clear, then the upload overwrites one. */
    clearBeforePartialWrite(p);
    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling setPixel on low-res Bitmap; you may want to patch the game to improve graphics quality.";

        int xHires = x * p->selfHires->width() / width();
        int yHires = y * p->selfHires->height() / height();

        int w = p->selfHires->width() / width();
        int h = p->selfHires->height() / height();

        if (w >= 1 && h >= 1) {
            for (int thisX = xHires; thisX < xHires+w && thisX < p->selfHires->width(); thisX++) {
                for (int thisY = yHires; thisY < yHires+h && thisY < p->selfHires->height(); thisY++) {
                    p->selfHires->setPixel(thisX, thisY, color);
                }
            }
        }
    }

    uint8_t pixel[] =
    {
        (uint8_t) clamp<double>(color.red,   0, 255),
        (uint8_t) clamp<double>(color.green, 0, 255),
        (uint8_t) clamp<double>(color.blue,  0, 255),
        (uint8_t) clamp<double>(color.alpha, 0, 255)
    };
    
    if (p->cpu)
    {
        if (x < 0 || y < 0 || x >= p->cpu->w || y >= p->cpu->h)
            return;
        getPixelAt(p->cpu, p->format, x, y) = SDL_MapRGBA(p->format, pixel[0], pixel[1], pixel[2], pixel[3]);
        p->addTaintedArea(IntRect(x, y, 1, 1));
        cpuTouch(p, IntRect(x, y, 1, 1));
        p->onModified(false);
        return;
    }

    cpuPromote(p);
    TEX::bind(p->gl.tex);
    TEX::uploadSubImage(x, y, 1, 1, &pixel, GL_RGBA);
    relinkAfterUpload(p->gl);
    
    p->addTaintedArea(IntRect(x, y, 1, 1));
    
    /* Setting just a single pixel is no reason to throw away the
     * whole cached surface; we can just apply the same change */
    
    if (p->surface)
    {
        uint32_t &surfPixel = getPixelAt(p->surface, p->format, x, y);
        surfPixel = SDL_MapRGBA(p->format, pixel[0], pixel[1], pixel[2], pixel[3]);
    }
    
    p->onModified(false);
}

bool Bitmap::getRaw(void *output, int output_size)
{
    if (output_size != width()*height()*4) return false;
    
    guardDisposed();
    ensureResident(p);
    if (p->cpu)
    {
        for (int y = 0; y < p->cpu->h; ++y)
            memcpy((uint8_t *)output + (size_t)y * p->cpu->w * 4,
                   (const uint8_t *)p->cpu->pixels + (size_t)y * p->cpu->pitch, (size_t)p->cpu->w * 4);
        return true;
    }
    
    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling getRaw on low-res Bitmap; you may want to patch the game to improve graphics quality.";
    }

    /* Raw pixel observation; materialize first. */
    clearRead(p);

    if (!p->animation.enabled && (p->surface || p->megaSurface)) {
        void *src = (p->megaSurface) ? p->megaSurface->pixels : p->surface->pixels;
        memcpy(output, src, output_size);
    }
    else {
#ifdef __vita__
        /* Same fast path as getPixel: ordinary RGBA8 texture storage is
         * CPU-visible mapped memory. Read it directly instead of
         * glReadPixels, which faulted the physical GPU on FBO readback
         * during game-save snapshots. Row pitch matches getPixel. */
        glFinish();
        const Uint8 *texturePixels = static_cast<const Uint8 *>(
            vglGetTexDataPointerByID(getGLTypes().tex.gl));
        if (texturePixels)
        {
            const size_t sourcePitch =
                static_cast<size_t>((width() + 7) & ~7) * 4;
            const size_t copyWidth = static_cast<size_t>(width()) * 4;
            Uint8 *outPixels = static_cast<Uint8 *>(output);
            for (int row = 0; row < height(); ++row)
                std::memcpy(outPixels + row * copyWidth,
                            texturePixels + row * sourcePitch, copyWidth);
        }
        else
        {
            vitaDiagLog("ERROR", "GETRAW texture_data_missing tex=%u size=%dx%d",
                        getGLTypes().tex.gl, width(), height());
            FBO::bind(getGLTypes().fbo);
            gl.ReadPixels(0,0,width(),height(),GL_RGBA,GL_UNSIGNED_BYTE,output);
        }
#else
        FBO::bind(getGLTypes().fbo);
        gl.ReadPixels(0,0,width(),height(),GL_RGBA,GL_UNSIGNED_BYTE,output);
#endif
    }
    return true;
}

void Bitmap::replaceRaw(void *pixel_data, int size)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling replaceRaw on low-res Bitmap; you may want to patch the game to improve graphics quality.";
    }

    int w = width();
    int h = height();
    int requiredsize = w*h*4;
    
    if (size != w*h*4)
        throw Exception(Exception::MKXPError, "Replacement bitmap data is not large enough (given %i bytes, need %i)", size, requiredsize);

    /* Full CPU overwrite: the pending clear is dead (no pixels survive),
     * so drop it without GPU work. Counts as a draw-fusion. */
    if (p->pendingClear)
    {
        p->pendingClear = false;
        FrameProfile::Scope fused(FrameProfile::ClearNextDraw);
    }

    TEXFBO::uploadImage(getGLTypes(), w, h, pixel_data, GL_RGBA);
    relinkAfterUpload(getGLTypes());
    
    taintArea(IntRect(0,0,w,h));
    p->onModified();
}

bool Bitmap::dllReadPixels(std::vector<uint8_t> &scratch, const uint8_t **pixels, int *pitch)
{
    guardDisposed();
    const int w = width(), h = height();
    if (w <= 0 || h <= 0)
        return false;
    SDL_Surface *s = 0;
    if (!isAnimated() && !hasHires())
        s = cpuSourcePixels(*this, p);
    if (s && s->w == w && s->h == h)
    {
        *pixels = static_cast<const uint8_t *>(s->pixels);
        *pitch = s->pitch;
        return true;
    }
    if (isMega() || isAnimated())
        return false;
    cpuPromote(p);
    clearRead(p);
    scratch.resize((size_t)w * h * 4);
    if (!getRaw(scratch.data(), (int)scratch.size()))
        return false;
    *pixels = scratch.data();
    *pitch = w * 4;
    return true;
}

bool Bitmap::dllEditPixels(const IntRect &rect, const std::function<void(uint8_t *pixels, int pitch)> &edit)
{
    guardDisposed();
    if (isMega() || isAnimated())
        return false;
    const IntRect area = cpuClip(rect, width(), height());
    if (area.w <= 0 || area.h <= 0)
        return true;
    clearBeforePartialWrite(p);
    if (p->cpu)
    {
        edit(static_cast<uint8_t *>(p->cpu->pixels), p->cpu->pitch);
        p->addTaintedArea(area);
        cpuTouch(p, area);
        p->onModified();
        return true;
    }
    cpuPromote(p);
    clearRead(p);
    const int w = width(), h = height();
    /* A GPU bitmap moves to the CPU, where a new bitmap of its size would have
     * started: one readback now, then edits in place and one upload of the
     * changed rows per frame. HN_Light cuts each light into its darkness layer
     * every frame; through the GPU that cost a flush, a full readback and a
     * full upload per light. (Vita3K also ignores uploads into a texture it
     * renders to, so the layer stayed white there.) */
    if (!hasHires() && !p->selfLores && p->bands.empty() && !p->imageCrop.active() &&
        p->gl.selfHires == nullptr && cpuBitmapEligible(w, h))
    {
        SDL_Surface *s = SDL_CreateRGBSurface(0, w, h, p->format->BitsPerPixel, p->format->Rmask,
                                              p->format->Gmask, p->format->Bmask, p->format->Amask);
        if (s && s->pitch == w * 4 && getRaw(s->pixels, w * h * 4))
        {
            edit(static_cast<uint8_t *>(s->pixels), s->pitch);
            p->dropReadback();
            shState->texPool().release(p->gl);
            p->gl = TEXFBO();
            p->gl.width = w;
            p->gl.height = h;
            p->cpu = s;
            cpuBitmapBytes += (size_t)w * h * 4;
            cpuHeapBytes += cpuSurfaceHeapBytes(s);
            p->cpuIter = cpuBitmapList.insert(cpuBitmapList.end(), p);
            p->cpuStamp = cpuFrame;
            p->cpuDirty = false;
            p->cpuContent = IntRect(0, 0, w, h);
            p->addTaintedArea(IntRect(0, 0, w, h));
            p->onModified();
            Debug() << "Bitmap DLL edit: moved" << w << "x" << h << "bitmap to the CPU";
            return true;
        }
        if (s)
            SDL_FreeSurface(s);
    }
    static bool reported = false;
    if (!reported)
    {
        reported = true;
        Debug() << "Bitmap DLL edit through the GPU (readback + upload):" << w << "x" << h;
    }
    std::vector<uint8_t> pixels((size_t)w * h * 4);
    if (!getRaw(pixels.data(), (int)pixels.size()))
        return false;
    edit(pixels.data(), w * 4);
    replaceRaw(pixels.data(), (int)pixels.size());
    return true;
}

void Bitmap::saveToFile(const char *filename)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    
    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling saveToFile on low-res Bitmap; you may want to patch the game to improve graphics quality.";
    }

    /* File snapshot observes pixels; materialize first. */
    clearRead(p);

    SDL_Surface *surf;
    
    if (p->surface || p->megaSurface) {
        surf = (p->surface) ? p->surface : p->megaSurface;
    }
    else {
        surf = SDL_CreateRGBSurface(0, width(), height(),p->format->BitsPerPixel, p->format->Rmask,p->format->Gmask,p->format->Bmask,p->format->Amask);
        
        if (!surf)
            throw Exception(Exception::SDLError, "Failed to prepare bitmap for saving: %s", SDL_GetError());
        
        getRaw(surf->pixels, surf->w * surf->h * 4);
    }
    
    // Try and determine the intended image format from the filename extension
    const char *period = strrchr(filename, '.');
    int filetype = 0;
    if (period) {
        period++;
        std::string ext;
        for (int i = 0; i < (int)strlen(period); i++) {
            ext += tolower(period[i]);
        }
        
        if (!ext.compare("png")) {
            filetype = 1;
        }
        else if (!ext.compare("jpg") || !ext.compare("jpeg")) {
            filetype = 2;
        }
    }
    
    std::string fn_normalized = shState->fileSystem().normalize(filename, 1, 1);
    int rc;
    switch (filetype) {
        case 2:
            rc = IMG_SaveJPG(surf, fn_normalized.c_str(), 90);
            break;
        case 1:
#ifdef __vita__
        {
            /* The Vita SDL_image shim cannot write PNG (its IMG_SavePNG always
             * fails), so Bitmap#save, to_file and the bitmap DLL stand-ins'
             * PngSaveA raised. libpng is linked already: write it here. The
             * surface is ABGR8888, RGBA in memory. */
            png_image image;
            memset(&image, 0, sizeof image);
            image.version = PNG_IMAGE_VERSION;
            image.width = surf->w;
            image.height = surf->h;
            image.format = PNG_FORMAT_RGBA;
            rc = png_image_write_to_file(&image, fn_normalized.c_str(), 0, surf->pixels, surf->pitch, nullptr) ? 0 : -1;
            if (rc)
                SDL_SetError("%s", image.message);
            png_image_free(&image);
            break;
        }
#else
            rc = IMG_SavePNG(surf, fn_normalized.c_str());
            break;
#endif
        case 0: default:
            rc = SDL_SaveBMP(surf, fn_normalized.c_str());
            break;
    }
    
    if (!p->surface && !p->megaSurface)
        SDL_FreeSurface(surf);
    
    if (rc) throw Exception(Exception::SDLError, "%s", SDL_GetError());
}

void Bitmap::hueChange(int hue)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->hueChange(hue);
        return;
    }

    /* Hue pass samples existing pixels; materialize first. */
    clearRead(p);

    if ((hue % 360) == 0)
        return;
    
    TEXFBO newTex = shState->texPool().request(width(), height());
    
    FloatRect texRect(rect());
    
    Quad &quad = shState->gpQuad();
    quad.setTexPosRect(texRect, texRect);
    quad.setColor(Vec4(1, 1, 1, 1));
    
    HueShader &shader = shState->shaders().hue;
    shader.bind();
    /* Shader expects normalized value */
    shader.setHueAdjust(wrapRange(hue, 0, 359) / 360.0f);
    
    FBO::bind(newTex.fbo);
    p->pushSetViewport(shader);
    tex16Promote(p, "filter");
    p->bindTexture(shader, false);
    
    p->blitQuad(quad);
    
    p->popViewport();
    
    TEX::unbind();
    
    shState->texPool().release(p->gl);
    p->gl = newTex;
    
    p->onModified();
}

void Bitmap::drawText(int x, int y,
                      int width, int height,
                      const char *str, int align)
{
    drawText(IntRect(x, y, width, height), str, align);
}

/* ---- rendered text cache ---------------------------------------------------
 *
 * Rasterizing a string (FreeType, then shadow and outline composition) takes
 * about a millisecond on the Vita, and games redraw the same strings over
 * and over: a status window refresh repeats every name and number it showed
 * a second ago. Finished text surfaces are kept, most recently used last,
 * under a small byte budget. The key holds everything the pixels depend on. */
struct TextCacheEntry
{
    SDL_Surface *surface;
    /* textSize of the string, so a hit skips measuring it again. */
    int alignW, alignH;
    std::list<const std::string *>::iterator order;
};
static std::unordered_map<std::string, TextCacheEntry> textCache;
static std::list<const std::string *> textCacheOrder;
static size_t textCacheBytes = 0;
static const size_t textCacheBudget = 4u * 1024 * 1024;

/* Text surfaces are 32-bit; a copy is one small allocation and a memcpy. */
static SDL_Surface *textCacheCopy(SDL_Surface *from)
{
    SDL_Surface *copy = SDL_CreateRGBSurface(0, from->w, from->h, from->format->BitsPerPixel,
                                             from->format->Rmask, from->format->Gmask,
                                             from->format->Bmask, from->format->Amask);
    if (copy)
        for (int y = 0; y < from->h; ++y)
            memcpy((uint8_t *)copy->pixels + (size_t)y * copy->pitch,
                   (const uint8_t *)from->pixels + (size_t)y * from->pitch, (size_t)from->w * 4);
    return copy;
}

/* The cached entry (owned by the cache), or null when the text has to be
 * rendered. Valid until the next textCacheStore. */
static const TextCacheEntry *textCacheFind(const std::string &key)
{
    std::unordered_map<std::string, TextCacheEntry>::iterator it = textCache.find(key);
    if (it == textCache.end())
        return 0;
    textCacheOrder.splice(textCacheOrder.end(), textCacheOrder, it->second.order);
    return &it->second;
}

static void textCacheStore(const std::string &key, SDL_Surface *surface, int alignW, int alignH)
{
    const size_t bytes = (size_t)surface->pitch * surface->h;
    if (surface->format->BitsPerPixel != 32 || bytes > textCacheBudget / 8 || textCache.count(key))
        return;
    while (textCacheBytes + bytes > textCacheBudget && !textCacheOrder.empty())
    {
        std::unordered_map<std::string, TextCacheEntry>::iterator old = textCache.find(*textCacheOrder.front());
        textCacheOrder.pop_front();
        textCacheBytes -= (size_t)old->second.surface->pitch * old->second.surface->h;
        SDL_FreeSurface(old->second.surface);
        textCache.erase(old);
    }
    /* The cache keeps its own copy; the caller still owns the original. */
    surface = textCacheCopy(surface);
    if (!surface)
        return;
    std::pair<std::unordered_map<std::string, TextCacheEntry>::iterator, bool> added =
        textCache.insert(std::make_pair(key, TextCacheEntry()));
    added.first->second.surface = surface;
    added.first->second.alignW = alignW;
    added.first->second.alignH = alignH;
    added.first->second.order = textCacheOrder.insert(textCacheOrder.end(), &added.first->first);
    textCacheBytes += bytes;
}

static void textCacheClear()
{
    for (std::unordered_map<std::string, TextCacheEntry>::iterator it = textCache.begin(); it != textCache.end(); ++it)
        SDL_FreeSurface(it->second.surface);
    textCache.clear();
    textCacheOrder.clear();
    textCacheBytes = 0;
}

static std::string fixupString(const char *str)
{
    std::string s(str);
    
    /* RMXP actually draws LF as a "missing gylph" box,
     * but since we might have accidentally converted CRs
     * to LFs when editing scripts on a Unix OS, treat them
     * as white space too. Windows draws nothing for a TAB, while our
     * font renderer draws its box (Exit Fate ends some lines with one). */
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\r' || s[i] == '\n' || s[i] == '\t')
            s[i] = ' ';
    
    return s;
}

static void applyShadow(SDL_Surface *&in, const SDL_PixelFormat &fm, const SDL_Color &c, int offset)
{
    FrameProfile::Scope profile(FrameProfile::Shadow);
    SDL_Surface *out = SDL_CreateRGBSurface
    (0, in->w+offset, in->h+offset, fm.BitsPerPixel, fm.Rmask, fm.Gmask, fm.Bmask, fm.Amask);
    
    float fr = c.r / 255.0f;
    float fg = c.g / 255.0f;
    float fb = c.b / 255.0f;
    
    /* We allocate an output surface one pixel wider and higher than the input,
     * (implicitly) blit a copy of the input with RGB values set to black into
     * it with x/y offset by 1, then blend the input surface over it at origin
     * (0,0) using the bitmap blit equation (see shader/bitmapBlit.frag) */
    
    for (int y = 0; y < in->h+offset; ++y)
        for (int x = 0; x < in->w+offset; ++x)
        {
            /* src: input pixel, shd: shadow pixel */
            uint32_t src = 0, shd = 0;
            
            /* Output pixel location */
            uint32_t *outP = ((uint32_t*) ((uint8_t*) out->pixels + y*out->pitch)) + x;
            
            if (y < in->h && x < in->w)
                src = ((uint32_t*) ((uint8_t*) in->pixels + y*in->pitch))[x];
            
            if (y >= offset && x >= offset)
                shd = ((uint32_t*) ((uint8_t*) in->pixels + (y-offset)*in->pitch))[x-offset];
            
            /* Set shadow pixel RGB values to 0 (black) */
            shd &= fm.Amask;
            
            if (x < offset || y < offset)
            {
                *outP = src;
                continue;
            }
            
            if (x >= in->w || y >= in->h)
            {
                *outP = shd;
                continue;
            }
            
            /* Input and shadow alpha values */
            uint8_t srcA, shdA;
            srcA = (src & fm.Amask) >> fm.Ashift;
            shdA = (shd & fm.Amask) >> fm.Ashift;
            
            if (srcA == 255 || shdA == 0)
            {
                *outP = src;
                continue;
            }
            
            if (srcA == 0 && shdA == 0)
            {
                *outP = 0;
                continue;
            }
            
            float fSrcA = srcA / 255.0f;
            float fShdA = shdA / 255.0f;
            
            /* Because opacity == 1, co1 == fSrcA */
            float co2 = fShdA * (1.0f - fSrcA);
            /* Result alpha */
            float fa = fSrcA + co2;
            /* Temp value to simplify arithmetic below */
            float co3 = fSrcA / fa;
            
            /* Result colors */
            uint8_t r, g, b, a;
            
            r = clamp<float>(fr * co3, 0, 1) * 255.0f;
            g = clamp<float>(fg * co3, 0, 1) * 255.0f;
            b = clamp<float>(fb * co3, 0, 1) * 255.0f;
            a = clamp<float>(fa, 0, 1) * 255.0f;
            
            *outP = SDL_MapRGBA(&fm, r, g, b, a);
        }
    
    /* Store new surface in the input pointer */
    SDL_FreeSurface(in);
    in = out;
}

/* An implementation of the bitmap blit equation (see shader/bitmapBlit.frag),
 * modified for combining text with its outline. */
static inline void blendText(SDL_Surface *txtSrf, const SDL_Rect &inRect, const SDL_Color &inColor,
                           SDL_Surface *outSrf, const SDL_Rect &outRect, const SDL_Color &outColor, bool hasShadow)
{
    FrameProfile::Scope profile(FrameProfile::OutlineBlend);
    size_t offset = (inRect.x * txtSrf->format->BytesPerPixel) + (inRect.y * txtSrf->pitch);
    uint8_t *txtStart = (uint8_t*)txtSrf->pixels + offset;
    offset = (outRect.x * outSrf->format->BytesPerPixel) + (outRect.y * outSrf->pitch);
    uint8_t *outStart = (uint8_t*)outSrf->pixels + offset;
    
    // SDL_TTF sets every pixel to the same RGB value and just adjusts the alpha
    float txtR = inColor.r;
    float txtG = inColor.g;
    float txtB = inColor.b;
    float outR = outColor.r;
    float outG = outColor.g;
    float outB = outColor.b;
    
    /* SDL_ttf blends the glyphs together, which causes overlapping
     * transparent pixels to get too opaque. RGSS probably does it, too,
     * and you'd probably have to zoom in to see it, but if you do see it
     * then it looks kind of ugly so we'll fix it.
     * I don't know if it can actually happen for non-outline text,
     * but we'll handle it, too, just in case.
     * We don't do it for non-outline text if there's a shadow, because I'm not sure how to do this workaround with shadows. */
    uint32_t fullTxtPixel = SDL_MapRGBA(outSrf->format, inColor.r, inColor.g, inColor.b, inColor.a);
    uint32_t fullOutPixel = SDL_MapRGBA(outSrf->format, outColor.r, outColor.g, outColor.b, outColor.a);
    
    for (int i=0; i < inRect.h; ++i)
    {
        uint32_t *txtPixel = (uint32_t*)(txtStart + i*txtSrf->pitch);
        uint32_t *outPixel = (uint32_t*)(outStart + i*outSrf->pitch);
        for (int j=0; j < inRect.w; ++j)
        {
            uint8_t txtA = (*txtPixel >> txtSrf->format->Ashift) & 0xFF;
            uint8_t outA = (*outPixel >> outSrf->format->Ashift) & 0xFF;
            
            if (txtA >= inColor.a)
            {
                if (hasShadow)
                {
                    *outPixel = *txtPixel;
                }
                else
                {
                    *outPixel = fullTxtPixel;
                }
            } else if (outA == 0) {
                *outPixel = *txtPixel;
            } else if (txtA != 0) {
                /* Use the full text opacity instead of 255. */
                int32_t co1 = (int)txtA * inColor.a;
                int32_t co2 = (int)std::min(outA, outColor.a) * (inColor.a - txtA);
                
                /* Result alpha */
                int32_t fa = co1 + co2;
                
                /* Result colors */
                uint8_t r, g, b, a;
                
                float faInv = 1.0f / fa;
                float co3 = co1 * faInv;
                float co4 = co2 * faInv;

                if (hasShadow)
                {
                    txtR = (*txtPixel >> txtSrf->format->Rshift) & 0xFF;
                    txtG = (*txtPixel >> txtSrf->format->Gshift) & 0xFF;
                    txtB = (*txtPixel >> txtSrf->format->Bshift) & 0xFF;
                }

                // Adding a small number to combat floating point errors.
                r = std::min<int>((txtR * co3 + outR * co4) + 0.001f, 255);
                g = std::min<int>((txtG * co3 + outG * co4) + 0.001f, 255);
                b = std::min<int>((txtB * co3 + outB * co4) + 0.001f, 255);
                
                /* RGSS seems to not round, but our blit shader seemingly does. */
                a = fa / inColor.a;
                
                *outPixel = SDL_MapRGBA(outSrf->format, r, g, b, a);
            } else if (outA > outColor.a) {
                /* SDL_ttf blends the glyphs together, which causes overlapping
                 * transparent pixels to get too opaque. */
                *outPixel = fullOutPixel;
            }
            
            ++txtPixel;
            ++outPixel;
        }
    }
}

namespace {
// Draw calls run on the RGSS thread. POD storage avoids startup-time guards.
struct TextTimingTotals {
    Uint64 count;
    double ms[8];
};
static TextTimingTotals textTimingTotals = {};
class TextTiming {
    bool enabled;
    Uint64 previous;
    double frequency;
    double elapsed[8];
public:
    TextTiming() : enabled(vitaDiagTextProfileEnabled()), previous(0),
                   frequency(1), elapsed{} {
        if (enabled) {
            frequency = static_cast<double>(SDL_GetPerformanceFrequency());
            previous = SDL_GetPerformanceCounter();
        }
    }
    void stage(int index) {
        if (!enabled) return;
        const Uint64 now = SDL_GetPerformanceCounter();
        elapsed[index] += (now - previous) * 1000.0 / frequency;
        previous = now;
    }
    void finish() {
        if (!enabled) return;
        const Uint64 count = ++textTimingTotals.count;
        for (int i = 0; i < 8; ++i) textTimingTotals.ms[i] += elapsed[i];
        // Sparse output includes later menus after startup has warmed the font.
        if ((count & (count - 1)) != 0 && count % 16 != 0) return;
        vitaDiagLog("TEXTTIME", "draws=%llu mean_ms prep=%.3f measure=%.3f raster=%.3f format_shadow=%.3f outline=%.3f upload=%.3f blit=%.3f cleanup=%.3f",
            static_cast<unsigned long long>(count),
            textTimingTotals.ms[0]/count, textTimingTotals.ms[1]/count,
            textTimingTotals.ms[2]/count, textTimingTotals.ms[3]/count,
            textTimingTotals.ms[4]/count, textTimingTotals.ms[5]/count,
            textTimingTotals.ms[6]/count, textTimingTotals.ms[7]/count);
    }
};
}

void Bitmap::drawText(const IntRect &rect, const char *str, int align)
{
    FrameProfile::Scope profile(FrameProfile::TextPrep);
    TextTiming timing;
    guardDisposed();
    ensureResident(p);

    vitaDiagLog("TEXTFLOW", "draw_text_begin rect=%d,%d %dx%d align=%d bytes=%lu outline=%d",
                rect.x, rect.y, rect.w, rect.h, align,
                static_cast<unsigned long>(str ? std::strlen(str) : 0),
                p->font ? (p->font->getOutline() ? 1 : 0) : -1);
    vitaDiagLogVglMemory("draw_text_begin");
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    // RGSS doesn't let you draw text backwards
    if (rect.w <= 0 || rect.h <= 0 || rect.x >= width() || rect.y >= height() ||
        rect.w < -rect.x || rect.h < -rect.y)
        return;
    
    if (hasHires()) {
        p->selfHires->guardDisposed();
        p->selfHires->setFont(getFont());

        int rectX = rect.x * p->selfHires->width() / width();
        int rectY = rect.y * p->selfHires->height() / height();
        int rectWidth = rect.w * p->selfHires->width() / width();
        int rectHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->drawText(IntRect(rectX, rectY, rectWidth, rectHeight), str, align);

        return;
    }

    std::string fixed = fixupString(str);
    str = fixed.c_str();
    
    if (*str == '\0')
        return;
    
    if (str[0] == ' ' && str[1] == '\0')
        return;
    
    TTF_Font *sdlFont = p->font->getSdlFont(0);
    const Color &fontColor = p->font->getColor();
    const Color &outColor = p->font->getOutColor();
    
    SDL_Color c = fontColor.toSDLColor();
    
    if (c.a == 0)
        return;
    
    // RGSS crops the the text slightly if there's an outline
    int scaledOutlineSize = 0;
    SDL_Color co;
    if (p->font->getOutline()) {
        // Handle high-res for outline.
        if (p->selfLores) {
            scaledOutlineSize = OUTLINE_SIZE * width() / p->selfLores->width();
        } else {
            scaledOutlineSize = OUTLINE_SIZE;
        }
        
        /* RGSS's outline is drawn by blitting a complete set of text four times, offset diagonally.
         * However, this looks very ugly in hires mode, so instead we'll fake the effect by
         * precomputing the final outline and text colors. */
        co = outColor.toSDLColor();

        if (c.a != 255) {
            vitaDiagLog("TEXT", "draw_text uses approximate translucent outline blending");
        }

        if (c.a != 255 || co.a != 255) {
            /* Step 1: Compute the outline alpha by layering it onto itself */
            uint8_t out_alpha = ((int)co.a * (int)c.a) / 255;
            
            int co1 = out_alpha * 255;
            int co2 = out_alpha * (255 - out_alpha);
            int fa = co1 + co2;
            co.a = (fa + 1 + (fa >> 8)) >> 8;
            /* Use this instead if we decide we want to round 
             * RGSS seems to not round, but our blit shader seemingly does. */
            //co.a = (fa + 128 + ((fa + 128) >> 8)) >> 8;
            
            if (c.a != 255) {
                /* Step 2: Compute the opacity of the outline that would have been drawn behind the text.
                 * In RGSS, there's a 1 pixel wide region at the edge of the text that only has
                 * 2 layers of outline instead of the 4 layers that's behind most of the text,
                 * which combined with the outlines having less opaque corners from how they're drawn
                 * slightly affects the appearance of the text. We can't replicate this in a way that
                 * looks nice in hires mode, however, this will have to be good enough. */
                uint8_t out_alpha_full = co.a; // compute outline alpha - 4 layers
                for (int i = 0; i < 2; ++i) {
                    int co1 = out_alpha * 255;
                    int co2 = out_alpha_full * (255 - out_alpha);
                    int fa = co1 + co2;
                    out_alpha_full = (fa + 1 + (fa >> 8)) >> 8;
                    /* Use this instead if we decide we want to round 
                     * RGSS seems to not round, but our blit shader seemingly does. */
                    //out_alpha_full = (fa + 128 + ((fa + 128) >> 8)) >> 8;
                }
                
                /* Step 3: Calculate the text color using out_alpha_full in place of co.a. */
                int co1 = c.a * 255;
                int co2 = out_alpha_full * (255 - c.a);
                int fa = co1 + co2;
                
                float faInv = 1.0f / fa;
                float co3 = co1 * faInv;
                float co4 = co2 * faInv;
                // Adding a small number to combat floating point errors.
                c.r = std::min<int>((c.r * co3 + co.r * co4) + 0.001f, 255);
                c.g = std::min<int>((c.g * co3 + co.g * co4) + 0.001f, 255);
                c.b = std::min<int>((c.b * co3 + co.g * co4) + 0.001f, 255);
                
                c.a = (fa + 1 + (fa >> 8)) >> 8;
                /* Use this instead if we decide we want to round 
                 * RGSS seems to not round, but our blit shader seemingly does. */
                //c.a = (fa + 128 + ((fa + 128) >> 8)) >> 8;
            }
        }
    }
    int doubleOutlineSize = scaledOutlineSize * 2;

    timing.stage(0);
    profile.stage(FrameProfile::TextPrep + 1);
    /* Everything the finished text surface and its measured size depend on:
     * the string, the font, the rect (the outline pass crops by it) and the
     * width the string is trimmed to. A hit needs no FreeType call at all. */
    const int limitWidth = std::min(width() - rect.x, rect.w);
    std::string textKey(str);
    {
        const SDL_Color keyColor = fontColor.toSDLColor(), keyOut = outColor.toSDLColor();
        struct
        {
            TTF_Font *font; int size, w, h, outline, limit;
            uint8_t color[4], out[4], bold, italic, solid, shadow, crop;
        } fields;
        memset(&fields, 0, sizeof(fields)); /* padding is part of the key */
        fields.font = sdlFont; fields.size = p->font->getSize();
        fields.w = rect.w; fields.h = rect.h; fields.outline = scaledOutlineSize; fields.limit = limitWidth;
        fields.color[0] = keyColor.r; fields.color[1] = keyColor.g; fields.color[2] = keyColor.b; fields.color[3] = keyColor.a;
        fields.out[0] = keyOut.r; fields.out[1] = keyOut.g; fields.out[2] = keyOut.b; fields.out[3] = keyOut.a;
        fields.bold = p->font->getBold(); fields.italic = p->font->getItalic(); fields.solid = p->font->isSolid();
        fields.shadow = p->font->getShadow(); fields.crop = shState->config().fontOutlineCrop;
        textKey.push_back('\0');
        textKey.append((const char *)&fields, sizeof(fields));
    }
    const TextCacheEntry *cached = textCacheFind(textKey);
    const bool textCached = cached != 0;
    SDL_Surface *txtSurf = 0;
    int alignmentWidth, alignmentHeight;
    float squeezeLimit = 0.5f;
    if (textCached)
    {
        txtSurf = cached->surface;
        alignmentWidth = cached->alignW;
        alignmentHeight = cached->alignH;
    }
    else
    {
    // Use the output of textSize to determine squeezing, since textSize tends to be used to determine
    // rect dimensions.
    // Also use it to determine position, because freetype sometimes treats the last character as
    // being a pixel wider than it should be, and which textSize is currently set to compensate for.
    {
        const IntRect &text_size = textSize(str);
        alignmentWidth = text_size.w;
        alignmentHeight = text_size.h;
        
        if (!alignmentWidth)
            return;
    }
    
    // Trim the text to only fill double the rect width
    int charLimit = 0;
    if (TTF_MeasureUTF8(sdlFont, str, limitWidth / squeezeLimit, nullptr, &charLimit) == 0)
    {
        if (charLimit != fixed.size())
        {
            /* TTF_MeasureUTF8 returns the charLimit in codepoints, not bytes,
             * so we have to calculate where that limit is ourselves.
             * Grabbing a few codepoints past the limit in case the next
             * character is a multi codepoint character.*/
            charLimit += 4;
            for(std::string::iterator it=fixed.begin(); it!=fixed.end() && *it != '\0'; ++it)
            {
                /* The first byte of a multibyte character starts with the first
                 * two bits set to 11, with subsequent bytes starting with 10.
                 * Single byte characters start with 0.*/
                if ((*it & 0xC0) != 0x80)
                {
                    if (charLimit-- == 0)
                    {
                        *it = '\0';
                        break;
                    }
                }
            }
        }
    }
    
    timing.stage(1);
    profile.stage(FrameProfile::TextPrep + 2);
    if (p->font->isSolid())
        txtSurf = TTF_RenderUTF8_Solid(sdlFont, str, c);
    else
        txtSurf = TTF_RenderUTF8_Blended(sdlFont, str, c);
    
    timing.stage(2);
    profile.stage(FrameProfile::TextPrep + 3);
    if (!txtSurf)
        throw Exception(Exception::SDLError, "Error creating text: %s",
                        SDL_GetError());

    vitaDiagLog("TEXTFLOW", "draw_text_surface text=%p size=%dx%d format=%08x",
                (void *)txtSurf, txtSurf->w, txtSurf->h,
                txtSurf->format ? txtSurf->format->format : 0);

    if (!textCached)
        p->ensureFormat(txtSurf, SDL_PIXELFORMAT_ABGR8888);
    vitaDiagLog("TEXTFLOW", "draw_text_format_done text=%p size=%dx%d format=%08x",
                (void *)txtSurf, txtSurf->w, txtSurf->h,
                txtSurf->format ? txtSurf->format->format : 0);
    
    if (!textCached && p->font->getShadow())
    {
        int scaledShadowSize = 1;
        if (p->selfLores) {
            scaledShadowSize = scaledShadowSize * width() / p->selfLores->width();
        }

        applyShadow(txtSurf, *p->format, c, scaledShadowSize);
    }
    
    }

    int alignX = rect.x;
    
    switch (align)
    {
        default:
        case Left :
            break;
            
        case Center :
            // Yes, half of the outline size.
            alignX += (rect.w - (alignmentWidth + scaledOutlineSize)) / 2;
            break;
            
        case Right :
            // I don't know why it's double the outline size, but it is.
            alignX += rect.w - alignmentWidth - doubleOutlineSize;
            break;
    }
    
    if (alignX < rect.x)
        alignX = rect.x;
    
    int alignY = rect.y + ((rect.h - alignmentHeight) / 2) - scaledOutlineSize;
    
    alignY = std::max(alignY, rect.y);
    
    /* FIXME: RGSS begins squeezing the text before it fills the rect.
     * While this is extremely undesirable, a number of games will understandably
     * have made the rects bigger to compensate, so we should probably match it */
    float squeeze = (float) rect.w / alignmentWidth;
    
    squeeze = clamp(squeeze, squeezeLimit, 1.0f);

    timing.stage(3);
    profile.stage(FrameProfile::TextPrep + 4);
    if (scaledOutlineSize && !textCached)
    {
        SDL_Surface *outline;
        TTF_Font *sdlOutline;
        try {
            sdlOutline = p->font->getSdlFont(scaledOutlineSize);
        } catch (const Exception &e) {
            SDL_FreeSurface(txtSurf);
            throw e;
        }
        if (p->font->isSolid())
            outline = TTF_RenderUTF8_Solid(sdlOutline, str, co);
        else
            outline = TTF_RenderUTF8_Blended(sdlOutline, str, co);
        
        if (!outline) {
            SDL_FreeSurface(txtSurf);
            throw Exception(Exception::SDLError, "Error creating text outline: %s",
                            SDL_GetError());
        }

        vitaDiagLog("TEXTFLOW", "draw_text_outline_surface outline=%p size=%dx%d format=%08x",
                    (void *)outline, outline->w, outline->h,
                    outline->format ? outline->format->format : 0);

        p->ensureFormat(outline, SDL_PIXELFORMAT_ABGR8888);
        vitaDiagLog("TEXTFLOW", "draw_text_outline_format_done outline=%p size=%dx%d format=%08x",
                    (void *)outline, outline->w, outline->h,
                    outline->format ? outline->format->format : 0);

        // Enterbrain's runtime crops the top row and left column of the text
        // when blitting it onto the outline. We allow the user to optionally
        // disable this cropping, since it's arguably quite ugly.
        int outlineCropUndo = shState->config().fontOutlineCrop ? 0 : scaledOutlineSize;

        /* outline should always be at least doubleOutlineSize bigger than txtSurf,
         * but we may as well validate it here anyway. */
        SDL_Rect inRect = {scaledOutlineSize - outlineCropUndo, scaledOutlineSize - outlineCropUndo,
                           std::min<int>({(int)(rect.w / squeeze) - doubleOutlineSize,
                                          txtSurf->w - scaledOutlineSize,
                                          outline->w - doubleOutlineSize
                                         }) + outlineCropUndo,
                           std::min<int>({rect.h - doubleOutlineSize,
                                          txtSurf->h - scaledOutlineSize,
                                          outline->h - doubleOutlineSize
                                         }) + outlineCropUndo};
        SDL_Rect outRect = {doubleOutlineSize - outlineCropUndo, doubleOutlineSize - outlineCropUndo, 0, 0};
        
        vitaDiagLog("TEXTFLOW", "draw_text_blend_begin text=%p outline=%p in=%d,%d %dx%d out=%d,%d",
                    (void *)txtSurf, (void *)outline,
                    inRect.x, inRect.y, inRect.w, inRect.h,
                    outRect.x, outRect.y);
        blendText(txtSurf, inRect, c, outline, outRect, co, p->font->getShadow());
        vitaDiagLog("TEXTFLOW", "draw_text_blend_done outline=%p size=%dx%d",
                    (void *)outline, outline->w, outline->h);
        SDL_FreeSurface(txtSurf);
        txtSurf = outline;
    }
    
    if (!textCached)
        textCacheStore(textKey, txtSurf, alignmentWidth, alignmentHeight);

    timing.stage(4);
    profile.stage(FrameProfile::TextPrep + 5);
    IntRect destRect(alignX, alignY,
                    std::min(rect.w, (int)(txtSurf->w * squeeze)),
                    std::min(rect.h, txtSurf->h));
    
    destRect.w = std::min(destRect.w, width() - destRect.x);
    destRect.h = std::min(destRect.h, height() - destRect.y);
    
    IntRect sourceRect(scaledOutlineSize, scaledOutlineSize, destRect.w / squeeze, destRect.h);
    bool smooth = squeeze != 1.0f;

    if (p->cpu)
    {
        /* CPU-composed contents (window text): blend the text pixels in
         * directly, as stretchBlt would, without a temporary bitmap or a
         * copy of the cached surface. */
        timing.stage(5);
        profile.stage(FrameProfile::TextPrep + 6);
        if (!shrinkRects(sourceRect.x, sourceRect.w, txtSurf->w, destRect.x, destRect.w, width()) &&
            !shrinkRects(sourceRect.y, sourceRect.h, txtSurf->h, destRect.y, destRect.h, height()) &&
            sourceRect.w > 0 && sourceRect.h > 0 && destRect.w > 0 && destRect.h > 0)
        {
            cpuBlit(p->cpu, destRect, txtSurf, sourceRect, 255,
                    smooth && !(sourceRect.w == destRect.w && sourceRect.h == destRect.h));
            const IntRect changed = cpuClip(destRect, p->cpu->w, p->cpu->h);
            p->addTaintedArea(changed);
            cpuTouch(p, changed);
            p->onModified();
        }
        if (!textCached)
            SDL_FreeSurface(txtSurf);
        timing.stage(6);
        profile.stage(FrameProfile::TextPrep + 7);
    }
    else
    {
    /* The temporary bitmap owns its surface; a cached one is copied. */
    if (textCached)
    {
        txtSurf = textCacheCopy(txtSurf);
        if (!txtSurf)
            throw Exception(Exception::SDLError, "Error copying cached text: %s", SDL_GetError());
    }
    Bitmap txtBitmap(txtSurf, nullptr, true);
    timing.stage(5);
    profile.stage(FrameProfile::TextPrep + 6);
    vitaDiagLog("TEXTFLOW", "draw_text_stretch_begin text=%p dest=%d,%d %dx%d source=%d,%d %dx%d smooth=%d",
                (void *)txtSurf, destRect.x, destRect.y, destRect.w, destRect.h,
                sourceRect.x, sourceRect.y, sourceRect.w, sourceRect.h,
                smooth ? 1 : 0);
    stretchBlt(destRect, txtBitmap, sourceRect, 255, smooth);
    timing.stage(6);
    profile.stage(FrameProfile::TextPrep + 7);
    }
    timing.stage(7);
    timing.finish();
    vitaDiagLog("TEXTFLOW", "draw_text_done");
}

/* http://www.lemoda.net/c/utf8-to-ucs2/index.html */
static uint16_t utf8_to_ucs2(const char *_input,
                             const char **end_ptr)
{
    const unsigned char *input =
    reinterpret_cast<const unsigned char*>(_input);
    *end_ptr = _input;
    
    if (input[0] == 0)
        return -1;
    
    if (input[0] < 0x80)
    {
        *end_ptr = _input + 1;
        
        return input[0];
    }
    
    if ((input[0] & 0xE0) == 0xE0)
    {
        if (input[1] == 0 || input[2] == 0)
            return -1;
        
        *end_ptr = _input + 3;
        
        return (input[0] & 0x0F)<<12 |
        (input[1] & 0x3F)<<6  |
        (input[2] & 0x3F);
    }
    
    if ((input[0] & 0xC0) == 0xC0)
    {
        if (input[1] == 0)
            return -1;
        
        *end_ptr = _input + 2;
        
        return (input[0] & 0x1F)<<6  |
        (input[1] & 0x3F);
    }
    
    return -1;
}

IntRect Bitmap::textSize(const char *str)
{
    guardDisposed();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    // TODO: High-res Bitmap textSize not implemented, but I think it's the same as low-res?
    // Need to double-check this.

    TTF_Font *sdlFont = p->font->getSdlFont(0);
    
    // freetype sometimes treats the last character of the string as being
    // a pixel wider than it should be. Adding a space at the end and then
    // removing it's width should make character-by-character text
    // more accurate.
    std::string fixed = fixupString(str) + " ";
    
    int w, h;
    TTF_SizeUTF8(sdlFont, fixed.c_str(), &w, &h);
    
    int ws;
    TTF_SizeUTF8(sdlFont, " ", &ws, 0);
    w -= ws;
    
    /* If str is one character long, *endPtr == 0 */
    const char *endPtr;
    uint16_t ucs2 = utf8_to_ucs2(str, &endPtr);
    
    /* For cursive characters, returning the advance
     * as width yields better results */
    if (p->font->getItalic() && *endPtr == '\0')
        TTF_GlyphMetrics(sdlFont, ucs2, 0, 0, 0, 0, &w);

    if (shState->config().fontHeightReporting == 0) {
        if(!w) {
            h = 0;
        } else {
            /* RGSS normalizes the reported heights.
             * Note that this may result in the bottoms
             * of some characters being cut off. */
             h = TTF_FontHeight(sdlFont);
        }
    }
    
    return IntRect(0, 0, w, h);
}

DEF_ATTR_RD_SIMPLE(Bitmap, Font, Font&, *p->font)

void Bitmap::setFont(Font &value)
{
    *p->font = value;
}

void Bitmap::setInitFont(Font *value)
{
    if (value != &shState->defaultFont()) {
        if (p->selfLores)
            value->setHiresMult((float)width() / (float)p->selfLores->width());
        else
            value->setHiresMult(1.0f);
    }

    p->font = value;
}

TEXFBO &Bitmap::getGLTypesForSampling() const
{
    ensureResident(p);
    clearRead(p);
    if (p->gl.fmt16 && !p->animation.enabled && !p->imageCrop.active() && !p->selfHires)
        return p->gl;
    return p->getGLTypes();
}

TEXFBO &Bitmap::getGLTypes() const
{
    /* Direct texture access (tilemap atlas builds, sprite pattern sampling,
     * transition maps) observes pixels; materialize a pending clear so the
     * sampled storage matches the logical cleared state. */
    clearRead(p);
    return p->getGLTypes();
}

bool Bitmap::isKnownTransparent() const
{
    if (isDisposed() || !p || p->megaSurface || p->animation.enabled || hasHires())
        return false;
    if (p->pendingClear)
        return p->pendingColor == Vec4();
    if (!p->cpu)
        return false;
    /* CPU-composed: these pixels are the bitmap. Bitmap.new starts zeroed. */
    const SDL_Surface *s = p->cpu;
    const size_t rowBytes = (size_t)s->w * 4;
    for (int y = 0; y < s->h; ++y)
    {
        const uint8_t *row = (const uint8_t *)s->pixels + (size_t)y * s->pitch;
        for (size_t b = 0; b < rowBytes; ++b)
            if (row[b])
                return false;
    }
    return true;
}

SDL_Surface *Bitmap::surface() const
{
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap surface not implemented";
    }

    return p->cpu ? p->cpu : p->surface;
}

SDL_Surface *Bitmap::megaSurface() const
{
    if (hasHires()) {
        if (p->megaSurface) {
            Debug() << "BUG: High-res Bitmap megaSurface not implemented (low-res has megaSurface)";
        }
        if (p->selfHires->megaSurface()) {
            Debug() << "BUG: High-res Bitmap megaSurface not implemented (high-res has megaSurface)";
        }
    }

    return p->megaSurface ? p->megaSurface : (cpuOversized(p) ? p->cpu : nullptr);
}

/* A full overwrite written by one texture upload from memory: a pending
 * clear is dropped, never rendered. A GPU clear followed by a CPU upload into
 * the same texture can leave the clear on screen (seen in Vita3K, which keeps
 * sampling its rendered copy of the surface); this texture is only ever
 * written from memory. Used for the regions a Sprite shows of a bitmap larger
 * than the texture limit. */
bool Bitmap::uploadMemoryRegion(const Bitmap &source, const IntRect &region)
{
    guardDisposed();
    source.guardDisposed();
    SDL_Surface *src = source.megaSurface();
    if (!src || p->cpu || p->megaSurface || p->surface || p->animation.enabled || hasHires() ||
        p->selfLores || p->gl.tex == TEX::ID(0) || p->gl.fmt16 ||
        src->format->format != p->format->format ||
        region.w <= 0 || region.h <= 0 || region.x < 0 || region.y < 0 ||
        region.x + region.w > src->w || region.y + region.h > src->h)
        return false;

    const int w = p->gl.width, h = p->gl.height;
    SDL_Surface *pixels = SDL_CreateRGBSurface(0, w, h, p->format->BitsPerPixel,
                                               p->format->Rmask, p->format->Gmask,
                                               p->format->Bmask, p->format->Amask);
    if (!pixels)
        throw Exception(Exception::SDLError, "Error creating surface for a bitmap region: %s",
                        SDL_GetError());
    if (w == region.w && h == region.h)
    {
        for (int y = 0; y < h; ++y)
            memcpy((uint8_t *)pixels->pixels + (size_t)y * pixels->pitch,
                   (const uint8_t *)src->pixels + (size_t)(region.y + y) * src->pitch + (size_t)region.x * 4,
                   (size_t)w * 4);
    }
    else
    {
        SDL_Rect from = { region.x, region.y, region.w, region.h };
        if (SDL_SoftStretchLinear(src, &from, pixels, 0) != 0)
        {
            SDL_FreeSurface(pixels);
            throw Exception(Exception::SDLError, "Failed to scale a bitmap region: %s", SDL_GetError());
        }
    }

    clearFullOverwrite(p);
    TEX::bind(p->gl.tex);
    TEX::uploadSubImage(0, 0, w, h, pixels->pixels, GL_RGBA);
    relinkAfterUpload(p->gl);
    SDL_FreeSurface(pixels);
    p->addTaintedArea(rect());
    p->onModified();
    return true;
}

void Bitmap::ensureNonMega() const
{
    if (isDisposed())
        return;
    
    GUARD_MEGA;
}

void Bitmap::ensureNonAnimated() const
{
    if (isDisposed())
        return;
    
    GUARD_ANIMATED;
}

void Bitmap::ensureAnimated() const
{
    if (isDisposed())
        return;
    
    GUARD_UNANIMATED;
}

void Bitmap::stop()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    if (!p->animation.playing) return;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap stop not implemented";
    }

    p->animation.stop();
}

void Bitmap::play()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    if (p->animation.playing) return;

    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap play not implemented";
    }

    p->animation.play();
}

bool Bitmap::isPlaying() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap isPlaying not implemented";
    }

    if (!p->animation.playing)
        return false;
    
    if (p->animation.loop)
        return true;
    
    return p->animation.currentFrameIRaw() < p->animation.frames.size();
}

void Bitmap::gotoAndStop(int frame)
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap gotoAndStop not implemented";
    }

    p->animation.stop();
    p->animation.seek(frame);
}
void Bitmap::gotoAndPlay(int frame)
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap gotoAndPlay not implemented";
    }

    p->animation.stop();
    p->animation.seek(frame);
    p->animation.play();
}

int Bitmap::numFrames() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap numFrames not implemented";
    }

    if (!p->animation.enabled) return 1;
    return (int)p->animation.frames.size();
}

int Bitmap::currentFrameI() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap currentFrameI not implemented";
    }

    if (!p->animation.enabled) return 0;
    return p->animation.currentFrameI();
}

int Bitmap::addFrame(Bitmap &source, int position)
{
    guardDisposed();
    ensureResident(p);
    ScopedParkPin pinDst(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    source.guardDisposed();
    ScopedParkPin pinSrc(source.p);
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap addFrame dest not implemented";
    }

    if (source.hasHires()) {
        Debug() << "BUG: High-res Bitmap addFrame source not implemented";
    }

    if (source.height() != height() || source.width() != width())
        throw Exception(Exception::MKXPError, "Animations with varying dimensions are not supported (%ix%i vs %ix%i)",
                        source.width(), source.height(), width(), height());
    
    TEXFBO newframe = shState->texPool().request(source.width(), source.height());
    
    // Convert the bitmap into an animated bitmap if it isn't already one
    if (!p->animation.enabled) {
        p->animation.width = p->gl.width;
        p->animation.height = p->gl.height;
        p->animation.enabled = true;
        p->animation.lastFrame = 0;
        p->animation.playTime = 0;
        p->animation.startTime = 0;
        
        if (p->animation.fps <= 0)
            p->animation.fps = shState->graphics().getFrameRate();
        
        p->animation.frames.push_back(p->gl);
        
        p->dropReadback();
        p->gl = TEXFBO();
    }
    
    if (source.surface()) {
        TEXFBO::uploadImage(newframe, source.width(), source.height(), source.surface()->pixels, GL_RGBA);
        p->dropReadback();
    }
    else {
        /* Source frame pixels observed by the copy pass; materialize. */
        clearRead(source.p);
        GLMeta::blitBegin(newframe, false, SameScale);
        GLMeta::blitSource(source.getGLTypesForSampling(), SameScale);
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }
    
    int ret;
    
    if (position < 0) {
        p->animation.frames.push_back(newframe);
        ret = (int)p->animation.frames.size();
    }
    else {
        p->animation.frames.insert(p->animation.frames.begin() + clamp(position, 0, (int)p->animation.frames.size()), newframe);
        ret = position;
    }
    
    return ret;
}

void Bitmap::removeFrame(int position) {
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap removeFrame not implemented";
    }

    /* The last frame cannot go: the index below would be -1 or 0 of an empty vector. */
    if (p->animation.frames.size() < 2)
        throw Exception(Exception::MKXPError,
                        "Cannot remove the only frame of an animated bitmap");

    int pos = (position < 0) ? (int)p->animation.frames.size() - 1 : clamp(position, 0, (int)(p->animation.frames.size() - 1));
    shState->texPool().release(p->animation.frames[pos]);
    p->animation.frames.erase(p->animation.frames.begin() + pos);
    
    // Change the animated bitmap back to a normal one if there's only one frame left
    if (p->animation.frames.size() == 1) {
        
        p->animation.enabled = false;
        p->animation.playing = false;
        p->animation.width = 0;
        p->animation.height = 0;
        p->animation.lastFrame = 0;
        
        p->gl = p->animation.frames[0];
        p->animation.frames.erase(p->animation.frames.begin());
        
        FBO::bind(p->gl.fbo);
        taintArea(rect());
    }
}

void Bitmap::nextFrame()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap nextFrame not implemented";
    }

    stop();
    if ((uint32_t)p->animation.lastFrame >= p->animation.frames.size() - 1)  {
        if (!p->animation.loop) return;
        p->animation.lastFrame = 0;
        return;
    }
    
    p->animation.lastFrame++;
}

void Bitmap::previousFrame()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap previousFrame not implemented";
    }

    stop();
    if (p->animation.lastFrame <= 0) {
        if (!p->animation.loop) {
            p->animation.lastFrame = 0;
            return;
        }
        p->animation.lastFrame = (int)p->animation.frames.size() - 1;
        return;
    }
    
    p->animation.lastFrame--;
}

void Bitmap::setAnimationFPS(float FPS)
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap setAnimationFPS not implemented";
    }

    bool restart = p->animation.playing;
    p->animation.stop();
    p->animation.fps = (FPS < 0) ? 0 : FPS;
    if (restart) p->animation.play();
}

std::vector<TEXFBO> &Bitmap::getFrames() const
{
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getFrames not implemented";
    }

    return p->animation.frames;
}

float Bitmap::getAnimationFPS() const
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getAnimationFPS not implemented";
    }

    return p->animation.fps;
}

void Bitmap::setLooping(bool loop)
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap setLooping not implemented";
    }

    p->animation.loop = loop;
}

bool Bitmap::getLooping() const
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getLooping not implemented";
    }

    return p->animation.loop;
}

void Bitmap::kglInvert()
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    GUARD_ANIMATED;

    if (hasHires()) {
        p->selfHires->kglInvert();
        return;
    }

    /* Filter pass samples existing pixels via bindTexture; materialize. */
    clearRead(p);

    if (isMega()) {
        for (size_t i = 0; i < (size_t)p->megaSurface->w * (size_t)p->megaSurface->h; ++i) {
            for (size_t j = 0; j < 3; ++j) {
                ((uint8_t *)p->megaSurface->pixels)[4 * i + j] = ~((uint8_t *)p->megaSurface->pixels)[4 * i + j];
            }
        }
    } else {
        TEXFBO newTex = shState->texPool().request(width(), height());

        FloatRect texRect(rect());

        Quad &quad = shState->gpQuad();
        quad.setTexPosRect(texRect, texRect);
        quad.setColor(Vec4(1, 1, 1, 1));

        KglInvertShader &shader = shState->shaders().kglInvert;
        shader.bind();

        FBO::bind(newTex.fbo);
        p->pushSetViewport(shader);
        tex16Promote(p, "filter");
        p->bindTexture(shader, false);

        p->blitQuad(quad);

        p->popViewport();

        TEX::unbind();

        shState->texPool().release(p->gl);
        p->gl = newTex;
    }

    p->onModified();
}

void Bitmap::kglCompressAlpha()
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    GUARD_ANIMATED;

    if (hasHires()) {
        p->selfHires->kglInvert();
        return;
    }

    /* Filter pass samples existing pixels via bindTexture; materialize. */
    clearRead(p);

    if (isMega()) {
        for (size_t i = 0; i < (size_t)p->megaSurface->w * (size_t)p->megaSurface->h; ++i) {
            for (size_t j = 0; j < 3; ++j) {
                ((uint8_t *)p->megaSurface->pixels)[4 * i + j] =
                    std::round(((float)((uint8_t *)p->megaSurface->pixels)[4 * i + 3] / 255.0f) * ((uint8_t *)p->megaSurface->pixels)[4 * i + j]);
            }
            ((uint8_t *)p->megaSurface->pixels)[4 * i + 3] = 0;
        }
    } else {
        TEXFBO newTex = shState->texPool().request(width(), height());

        FloatRect texRect(rect());

        Quad &quad = shState->gpQuad();
        quad.setTexPosRect(texRect, texRect);
        quad.setColor(Vec4(1, 1, 1, 1));

        KglCompressAlphaShader &shader = shState->shaders().kglCompressAlpha;
        shader.bind();

        FBO::bind(newTex.fbo);
        p->pushSetViewport(shader);
        tex16Promote(p, "filter");
        p->bindTexture(shader, false);

        p->blitQuad(quad);

        p->popViewport();

        TEX::unbind();

        shState->texPool().release(p->gl);
        p->gl = newTex;
    }

    p->onModified();
}

int Bitmap::kglShadowShaderH(int x1, int x2, int y, bool soft)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    GUARD_ANIMATED;

    if (hasHires()) {
        return p->selfHires->kglShadowShaderH(x1 * p->selfHires->width() / width(), x2 * p->selfHires->width() / width(), y * p->selfHires->height() / height(), soft);
    }

    int w = width();
    int h = height();

    if (y < 0 || y >= h || y == h / 2) {
        return 111;
    }

    if (w <= 0 || h <= 0) {
        return 1;
    }

    x1 = clamp(x1, 0, w - 1);
    x2 = clamp(x2, 0, w - 1);

    int x_center = w / 2;
    int y_center = h / 2;

    double slope1 = (double)(x1 - x_center) / (double)(y - y_center);
    double slope2 = (double)(x2 - x_center) / (double)(y - y_center);

    if (isMega()) {
        uint32_t *shadowbuffer = (uint32_t *)p->megaSurface->pixels;

        int y_start, y_end;
        if (y < y_center) {
            y_start = 0;
            y_end = y - 1;
        } else {
            y_start = y;
            y_end = h - 1;
        }

        for (int i = y_start; i <= y_end; ++i) {
            double x_start_raw = std::round(slope1 * (double)(i - y_center) + (double)x_center);
            double x_end_raw = std::round(slope2 * (double)(i - y_center) + (double)x_center + 0.2f); // The original shader contains a +0.2 adjustment factor for some reason

            int x_start = (int)clamp(x_start_raw, 0., (double)w + 3.);
            int x_end = (int)clamp(x_end_raw, -4., x2 < x_center ? (double)x2 - 1. : (double)w - 1.); // This bounds check is incorrect but is consistent with the original shader

            if (x_start <= x_end) {
                std::memset(
                    shadowbuffer + (size_t)w * (size_t)i + (size_t)x_start,
                    0,
                    (size_t)4 * ((size_t)x_end - (size_t)x_start + (size_t)1)
                );
            }

            if (soft) {
                for (int j = 3; j >= 1; --j) {
                    if (
                        (x1 < x_center ? x_start - j < 0 : x_start - j < x1) // This bounds check is incorrect but is consistent with the original shader
                            || (x2 < x_center ? x_start - j >= x2 : x_start - j >= w) // This bounds check is incorrect but is consistent with the original shader
                    ) {
                        continue;
                    }
                    uint32_t *pixel = shadowbuffer + (size_t)w * (size_t)i + (size_t)x_start - (size_t)j;
                    for (size_t k = 0; k < 3; ++k) {
                        ((uint8_t *)pixel)[k] = std::lround((double)((uint8_t *)pixel)[k] * ((double)j / (double)4));
                    }
                }

                if (x2 != x_center) {
                    for (int j = 1; j <= 3; ++j) {
                        if (
                            (x1 < x_center ? x_end < -j : x_end < x1 - j) // This bounds check is incorrect but is consistent with the original shader
                                || (x2 < x_center ? x_end >= x2 - j : x_end >= w - j) // This bounds check is incorrect but is consistent with the original shader
                        ) {
                            continue;
                        }
                        uint32_t *pixel = shadowbuffer + (size_t)w * (size_t)i + (size_t)x_end + (size_t)j;
                        for (size_t k = 0; k < 3; ++k) {
                            ((uint8_t *)pixel)[k] = std::lround((double)((uint8_t *)pixel)[k] * ((double)j / (double)4));
                        }
                    }
                }
            }
        }
    } else {
        TEXFBO newTex = shState->texPool().request(width(), height());

        FloatRect texRect(rect());

        Quad &quad = shState->gpQuad();
        quad.setTexPosRect(texRect, texRect);
        quad.setColor(Vec4(1, 1, 1, 1));

        KglShadowShaderH &shader = shState->shaders().kglShadowH;
        shader.bind();
        shader.setParams(x1, x2, y, soft, w, h, x_center, y_center, slope1, slope2);

        FBO::bind(newTex.fbo);
        p->pushSetViewport(shader);
        tex16Promote(p, "filter");
        p->bindTexture(shader, false);

        p->blitQuad(quad);

        p->popViewport();

        TEX::unbind();

        shState->texPool().release(p->gl);
        p->gl = newTex;
    }

    p->onModified();

    return 1;
}

int Bitmap::kglShadowShaderV(int y1, int y2, int x, bool wall, bool soft)
{
    guardDisposed();
    ensureResident(p);
    /* No CPU version of this operation. */
    cpuPromote(p);
    GUARD_ANIMATED;

    if (hasHires()) {
        return p->selfHires->kglShadowShaderV(y1 * p->selfHires->height() / height(), y2 * p->selfHires->height() / height(), x * p->selfHires->width() / width(), wall, soft);
    }

    int w = width();
    int h = height();

    if (x < 0 || x >= h || x == w / 2) {
        return 111;
    }

    if (w <= 0 || h <= 0) {
        return 1;
    }

    y1 = clamp(y1, 0, h - 1);
    y2 = clamp(y2, 0, h - 1);

    int x_center = w / 2;
    int y_center = h / 2;

    double slope1 = (double)(y1 - y_center) / (double)(x - x_center);
    double slope2 = (double)(y2 - y_center) / (double)(x - x_center);

    if (isMega()) {
        uint32_t *shadowbuffer = (uint32_t *)p->megaSurface->pixels;

        int x_start, x_end;
        if (x < x_center) {
            x_start = 0;
            x_end = x - 1;
        } else {
            x_start = x;
            x_end = w - 1;
        }

        for (int i = x_start; i <= x_end; ++i) {
            double y_start_raw = std::round(slope1 * (double)(i - x_center) + (double)y_center);
            double y_end_raw = std::round(slope2 * (double)(i - x_center) + (double)y_center + 0.2f); // The original shader contains a +0.2 adjustment factor for some reason

            int y_start = wall && y1 >= y_center ? y1 : (int)clamp(y_start_raw, 0., (double)h + 3.);
            int y_end = wall && y2 >= y_center ? y2 - 1 : (int)clamp(y_end_raw, -4., y2 < y_center ? (double)y2 - 1. : (double)h - 1.); // This bounds check is incorrect but is consistent with the original shader

            if (y_start <= y_end) {
                for (int j = y_start; j <= y_end; ++j) {
                    shadowbuffer[(size_t)w * (size_t)j + (size_t)i] = 0;
                }
            }

            if (soft) {
                if (!wall || y1 < y_center) {
                    for (int j = 3; j >= 1; --j) {
                        if (
                            (y1 < y_center ? y_start - j < 0 : y_start - j < y1) // This bounds check is incorrect but is consistent with the original shader
                                || (y2 < y_center ? y_start - j >= y2 : y_start - j >= h) // This bounds check is incorrect but is consistent with the original shader
                        ) {
                            continue;
                        }
                        uint32_t *pixel = shadowbuffer + (size_t)w * ((size_t)y_start - (size_t)j) + (size_t)i;
                        for (size_t k = 0; k < 3; ++k) {
                            ((uint8_t *)pixel)[k] = std::lround((double)((uint8_t *)pixel)[k] * ((double)j / (double)4));
                        }
                    }
                }

                if (y2 != y_center && (!wall || y2 < y_center)) {
                    for (int j = 1; j <= 3; ++j) {
                        if (
                            (y1 < y_center ? y_end < -j : y_end < y1 - j) // This bounds check is incorrect but is consistent with the original shader
                                || (y2 < y_center ? y_end >= y2 - j : y_end >= h - j) // This bounds check is incorrect but is consistent with the original shader
                        ) {
                            continue;
                        }
                        uint32_t *pixel = shadowbuffer + (size_t)w * ((size_t)y_end + (size_t)j) + (size_t)i;
                        for (size_t k = 0; k < 3; ++k) {
                            ((uint8_t *)pixel)[k] = std::lround((double)((uint8_t *)pixel)[k] * ((double)j / (double)4));
                        }
                    }
                }
            }
        }
    } else {
        TEXFBO newTex = shState->texPool().request(width(), height());

        FloatRect texRect(rect());

        Quad &quad = shState->gpQuad();
        quad.setTexPosRect(texRect, texRect);
        quad.setColor(Vec4(1, 1, 1, 1));

        KglShadowShaderV &shader = shState->shaders().kglShadowV;
        shader.bind();
        shader.setParams(y1, y2, x, wall, soft, w, h, x_center, y_center, slope1, slope2);

        FBO::bind(newTex.fbo);
        p->pushSetViewport(shader);
        tex16Promote(p, "filter");
        p->bindTexture(shader, false);

        p->blitQuad(quad);

        p->popViewport();

        TEX::unbind();

        shState->texPool().release(p->gl);
        p->gl = newTex;
    }

    p->onModified();

    return 1;
}

int Bitmap::imageBandCount() const
{
    return bandsCurrent(p) ? (int)p->bands.size() : 0;
}

void Bitmap::imageBandRows(int index, int &ownTop, int &ownBottom) const
{
    ownTop = p->bands[index].ownTop;
    ownBottom = p->bands[index].ownBottom;
}

void Bitmap::bindImageBand(ShaderBase &shader, int index)
{
    const ImageBand &band = p->bands[index];
    TEX::bind(band.tex.tex);
    shader.setTexSize(Vec2i(band.tex.width, band.tex.height));
    shader.setTexOrigin(Vec2i(band.crop.x, band.crop.y));
}

void Bitmap::bindTex(ShaderBase &shader, bool substituteLoresSize, bool allowImageCrop)
{
    // Hires mode is handled by p->bindTexture.

    p->bindTexture(shader, substituteLoresSize, allowImageCrop);
}

bool Bitmap::drawCpuWindow(ShaderBase &shader, const IntRect &visible, float opacity)
{
    guardDisposed();
    if (!cpuOversized(p))
        return false;

    /* The bitmap keeps its complete logical contents. Only the part covered
     * by the window is uploaded, including when ox/oy are beyond a texture's
     * maximum extent. The tile size bounds staging memory, not list length. */
    const IntRect clip = cpuClip(visible, p->cpu->w, p->cpu->h);
    const int tileSize = std::min(glState.caps.maxTexSize, 1024);
    if (tileSize <= 0)
        return true;
    for (int y = clip.y; y < clip.y + clip.h; )
    {
        const int h = std::min(tileSize, clip.y + clip.h - y);
        for (int x = clip.x; x < clip.x + clip.w; )
        {
            const int w = std::min(tileSize, clip.x + clip.w - x);
            const IntRect tile(x, y, w, h);
            const IntRect previous = p->windowRect;
            if (p->windowTex == TEX::ID(0) || p->windowVersion != p->contentVersion ||
                previous.x != x || previous.y != y || previous.w != w || previous.h != h)
            {
                const bool resize = p->windowTex == TEX::ID(0) || previous.w != w || previous.h != h;
                if (p->windowTex == TEX::ID(0))
                    p->windowTex = TEX::gen();
                TEX::bind(p->windowTex);
                TEX::setRepeat(false);
                TEX::setSmooth(false);
                try
                {
                    if (resize)
                        TEX::allocEmpty(w, h);
                    const uint8_t *first = (const uint8_t *)p->cpu->pixels + (size_t)y * p->cpu->pitch;
                    if (x == 0 && w == p->cpu->w && p->cpu->pitch == w * 4)
                        TEX::uploadSubImage(0, 0, w, h, first, GL_RGBA);
                    else
                    {
                        /* Pack cropped rows without a heap-sized staging
                         * allocation. A late-game heap can be fragmented even
                         * when the logical bitmap fits its pixel budget. */
                        uint32_t pixels[8192];
                        const int rowsPerUpload = std::max(1, 8192 / w);
                        for (int row = 0; row < h; )
                        {
                            const int rows = std::min(rowsPerUpload, h - row);
                            for (int i = 0; i < rows; ++i)
                                memcpy(pixels + (size_t)i * w,
                                       first + (size_t)(row + i) * p->cpu->pitch + (size_t)x * 4,
                                       (size_t)w * 4);
                            TEX::uploadSubImage(0, row, w, rows, pixels, GL_RGBA);
                            row += rows;
                        }
                    }
                }
                catch (const Exception &)
                {
                    TEX::del(p->windowTex);
                    p->windowTex = TEX::ID(0);
                    reclaimRequested = true;
                    return true;
                }
                p->windowRect = tile;
                p->windowVersion = p->contentVersion;
            }
            TEX::bind(p->windowTex);
            shader.setTexSize(Vec2i(w, h));
            Quad &quad = shState->gpQuad();
            quad.setTexPosRect(FloatRect(0, 0, w, h), FloatRect(x, y, w, h));
            quad.setColor(Vec4(1, 1, 1, opacity));
            quad.draw();
            x += w;
        }
        y += h;
    }
    return true;
}

void Bitmap::taintArea(const IntRect &rect)
{
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->taintArea(IntRect(destX, destY, destWidth, destHeight));
    }

    p->addTaintedArea(rect);
}


/* Called when an image could not be allocated: give back every pixel copy
 * that can be made again, and move CPU-composed bitmaps to the GPU. */
/* Copies that can all be made again: cached text, read-backs, and the
 * prefetcher's decoded files (speed only). Uses no graphics memory. */
void Bitmap::releaseRecreatableMemory()
{
#ifdef __vita__
    Park::parkIdle(0, SIZE_MAX, 2, 2);
#endif
    textCacheClear();
    dropAllReadbacks();
    releaseReusedImages();
    AssetPrefetch::releaseMemory();
    for (BitmapPrivate *bitmap : cpuBitmapList)
        if (bitmap->windowTex != TEX::ID(0))
        {
            TEX::del(bitmap->windowTex);
            bitmap->windowTex = TEX::ID(0);
        }
}

void Bitmap::reclaimMemory()
{
    releaseRecreatableMemory();
    try
    {
        for (auto i = cpuBitmapList.begin(); i != cpuBitmapList.end(); )
        {
            BitmapPrivate *bitmap = *i++;
            if (!cpuOversized(bitmap))
                cpuPromote(bitmap);
        }
    }
    catch (const Exception &)
    {
        /* Graphics memory is short too; keep the rest where they are. */
    }
}

/* Once per frame. A CPU-composed bitmap that has been drawn keeps two copies:
 * its pixels here and the texture they were uploaded to. The pixels only
 * matter while the game keeps writing to it. A game that composes thousands
 * of small bitmaps once and then just shows them (To the Moon) fills the C
 * heap with those copies: 56 MiB of them left no room for anything else.
 *
 * So when the small ones, which are the ones in the heap, pass 12 MiB, those
 * not written for five seconds are handed to the GPU, which frees their
 * pixels. Large bitmaps are left alone: they do not weigh on the heap, and
 * handing over a full-screen one costs a visible hitch (measured in a BLACK
 * SOULS battle). A few per frame, so it never shows as a stall. */
void Bitmap::frameTick()
{
    ++cpuFrame;
    if (!(cpuFrame & 7))
        trimReusedForKernel();
#ifdef __vita__
    if ((cpuFrame & 15) == 8)
    {
        const size_t freeNow = vitaGraphicsFreeBytes();
        if (freeNow < Park::lowFree)
            Park::parkIdle(freeNow, Park::targetFree, Park::idleFrames, Park::idleShownFrames);
    }
#endif
    const bool heapHigh = cpuHeapBytes > 12u * 1024 * 1024;
    const bool totalHigh = cpuBitmapBytes > 24u * 1024 * 1024;
    if (!heapHigh && !totalHigh)
        return;
    int promoted = 0;
    const int limit = heapHigh ? 3 : 1;
    for (int looked = 0; looked < 24 && promoted < limit && !cpuBitmapList.empty(); ++looked)
    {
        BitmapPrivate *oldest = cpuBitmapList.front();
        const size_t bytes = (size_t)oldest->cpu->w * oldest->cpu->h * 4;
        const bool onHeap = cpuSurfaceHeapBytes(oldest->cpu) != 0;
        /* Keep active or never-shown bitmaps on CPU. Large kernel-block bitmaps
         * (>= 1 MiB) are skipped to avoid upload hitches during battles unless
         * they actually spilled onto the newlib C heap. */
        if (cpuOversized(oldest) || cpuFrame - oldest->cpuStamp <= 300 ||
            oldest->gl.tex == TEX::ID(0) || oldest->cpuDirty ||
            (!onHeap && (!totalHigh || bytes >= 1024u * 1024u)) ||
            (onHeap && bytes >= 1024u * 1024u && cpuFrame - oldest->cpuStamp <= 600))
        {
            cpuBitmapList.splice(cpuBitmapList.end(), cpuBitmapList, oldest->cpuIter);
            continue;
        }
        try
        {
            cpuPromote(oldest);
            ++promoted;
            if (bytes >= cpuHeapResident)
                break;
        }
        catch (const Exception &)
        {
            /* Graphics memory is short; leave things as they are. */
            return;
        }
    }
}

/* True when CPU-composed bitmaps hold most of their budget. Bitmaps a game
 * dropped without disposing keep their pixels until Ruby collects them, so
 * the binding collects when this turns true. */
bool Bitmap::cpuPixelsNearBudget()
{
    return cpuBitmapBytes > cpuBitmapBudget / 4 * 3;
}

size_t Bitmap::cpuPixelBytes()
{
    return cpuBitmapBytes;
}

/* For the memory snapshot: CPU-composed bitmaps (count, bytes), read-back
 * copies (bytes) and cached text (bytes). */
extern "C" void vitaBitmapMemoryFigures(size_t figures[4])
{
    figures[0] = cpuBitmapList.size();
    figures[1] = cpuBitmapBytes;
    figures[2] = readbackBytes;
    figures[3] = textCacheBytes;
}

int Bitmap::maxSize(){
    return glState.caps.maxTexSize;
}

void Bitmap::assumeRubyGC()
{
    p->assumingRubyGC = true;
}

void Bitmap::releaseResources()
{
    /* Disposal drops a pending clear: no pixels will ever be observed. A
     * cleared image is no longer the file's, so it is not kept for reuse. */
    if (p && p->pendingClear)
    {
        p->pendingClear = false;
        p->fileKey.clear();
        FrameProfile::Scope discarded(FrameProfile::ClearDiscarded);
    }
    if (p->selfHires && !p->assumingRubyGC) {
        delete p->selfHires;
    }

    if (p->megaSurface)
    {
        vitaDiagLog("BITMAP", "mega_surface_free_begin self=%p surface=%p",
                    (void *)this, (void *)p->megaSurface);
        SDL_FreeSurface(p->megaSurface);
        vitaDiagLog("BITMAP", "mega_surface_free_done self=%p", (void *)this);
    }
    else if (p->animation.enabled) {
        p->animation.enabled = false;
        p->animation.playing = false;
        for (TEXFBO &tex : p->animation.frames)
            shState->texPool().release(tex);
    }
    else if (p->cpu)
    {
        /* No framebuffer was ever made; the pixels go with the private data. */
        if (p->gl.tex != TEX::ID(0))
            TEX::del(p->gl.tex);
    }
    else if (!keepReused(p))
    {
        bandsCurrent(p);
        releaseExtraBands(p);
        shState->texPool().release(p->gl);
    }
    
    delete p;
}

void Bitmap::loresDisposal()
{
    loresDispCon.disconnect();
    dispose();
}
