#include "vita_canvas_backend.h"
#include "vita_mem.h"
#include "vita_render_thread.h"
#include <zlib.h>
#include "vita_shader_binary.h"
#include "canvas2d.h"
#include "radial_light_bounds.h"
#include "additive_layer.h"
#include "canvas_backing.h"
#include "dom_shim.h"
#include "host_iface.h"
#include "tex16.h"
#include "tile_textures.h"
#include "pending_tiles.h"
#include "upscale.h"

#include <vitaGL.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <malloc.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdarg>
#include <unordered_map>
#include <vector>
#include <set>

#ifdef VITA
extern unsigned int _newlib_heap_size_user;
#endif

namespace vita_canvas_backend {
namespace {

// Route canvas diagnostics into the crash log (vita_log writes both stdout and
// ux0:/data/fearhunger_log.txt once vita_main installs it).
extern "C" void vita_log(const char *msg);
static bool g_traceCanvas = false;
static void cbLog(const char *fmt, ...) {
    if (!g_traceCanvas &&
        (std::strncmp(fmt, "[gpu-canvas-mem]", 16) == 0 ||
         std::strncmp(fmt, "[gpu-canvas-life]", 17) == 0 ||
         std::strncmp(fmt, "[gpu-draw]", 10) == 0 ||
         std::strncmp(fmt, "[gpu-canvas] tiny target", 23) == 0)) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

struct GpuCanvas {
    GLuint texture = 0;
    GLuint framebuffer = 0;
    int width = 0;
    int height = 0;
    bool cpuValid = true;
    bool gpuValid = false;
    std::vector<uint8_t> deflated;   // [v20] compressed CPU pixels (zlib RGBA or encoded PNG/JPEG)
    bool deflatedIsEncoded = false;  // true when `deflated` stores original encoded image bytes
    uint64_t lastUseOp = 0;          // draw-op stamp; only idle backing is evicted
    uint32_t lastTargetFrame = 0;    // vitaGL frame of the last FBO use
    // Big decoded images: kTile x kTile textures, row-major, instead of
    // `texture`. Only drawImage reads them; any other use turns the canvas
    // back into one texture (untileCanvas).
    canvas2d::TileTextures tiles;
    int tileCols = 0;
    bool tiles16 = false;            // tiles hold dithered 16-bit pixels
    // A decoded image whose CPU copy (pixels or `deflated`) still matches its
    // texture: the texture can be dropped when idle and rebuilt on next use.
    bool imageCopy = false;
    uint32_t lastSampleFrame = 0;    // vitaGL frame of the last upload/sample
    // Where the texture landed: V = VRAM, R = RAM pool, S = slow pool, H = game heap.
    char mem = '?';
    // Storage of `texture`: tex16::kRgba8, or a 16-bit format for decoded
    // images (the 32-bit master copy stays on the CPU side).
    uint8_t texFmt = tex16::kRgba8;
    // Storage size when the texture is smaller than the canvas (render
    // scale); 0 = same as width/height. Draws map canvas coordinates onto it.
    int texW = 0, texH = 0;
    // Set when the entire GPU surface is known to hold a single solid RGBA
    // color (from a full clearRect or full-canvas opaque fillRect), allowing
    // redundant back-to-back full-canvas fills of the same color (e.g. Pixi
    // clearBeforeRender + Spriteset_Base._blackScreen) to be skipped.
    bool isSolid = false;
    uint32_t solidRgba = 0;
    // Pin CPU pixel copy for frequently-blitted decoded UI sheets (e.g. IconSet)
    // after their first syncToCpu readback so idle-sweep does not re-evict them
    // and trigger repeated 50 ms PNG re-decodes in menus/battles.
    bool keepCpuCopy = false;
    size_t pinnedCpuBytes = 0;
    // Set when glTexImage2D(..., nullptr) just zero-initialized the texture
    // storage in vitaGL (gpu_alloc_texture calls vgl_memset(0)), so uploadCpu()
    // can skip redundant uploadZeros() on a newly allocated blank canvas.
    bool freshlyZeroed = false;
    // Pre-packed GPU texture copy kept in newlib heap when an image texture is
    // evicted from VRAM/RAM so battle-exit restores avoid 200+ ms PNG re-decodes.
    std::vector<uint8_t> packedBackup;
    uint8_t packedFmt = tex16::kRgba8;
};
static uint64_t g_pinnedCpuBytes = 0;
static constexpr uint64_t kMaxPinnedCpuBytes = 4u << 20;
static uint64_t g_packedBackupBytes = 0;
static constexpr uint64_t kMaxPackedBackupBytes = 10ull << 20;
static uint64_t g_packedBackupHits = 0;
static constexpr int kTile = 512;

static std::unordered_map<dom::Canvas *, GpuCanvas> g_canvases;
static inline int texWidth(const GpuCanvas &g) { return g.texW ? g.texW : g.width; }
static inline int texHeight(const GpuCanvas &g) { return g.texH ? g.texH : g.height; }

struct RetiredGpuCanvas {
    GpuCanvas gpu;
    uint32_t frame = 0;
    bool framebufferReleased = false;
    bool noReuse = false;   // moved out of slow memory: never hand it out again
    bool scenePooled = false; // synced via glFinish() at scene transition; keep warm briefly for immediate reuse
};

// vitaGL queues SceGxmRenderTarget destruction for several swap frames after
// glDeleteFramebuffers(). Keep the texture backing alive beyond that window so
// Vita3K never observes a stale color surface and a newly allocated texture at
// the same base address. Intact same-size resources can be recycled directly.
static std::vector<RetiredGpuCanvas> g_retiredCanvases;
#ifdef FH_HARDWARE_BUILD
static constexpr uint32_t kFramebufferReuseFrames = 0;
#else
static constexpr uint32_t kFramebufferReuseFrames = 4;
#endif
// Emulator-scoped safety margin: delays the retired-texture delete wave well
// past boot scene construction. On the pinned Vita3K, a delete wave landing on
// the map Spriteset/Lightmask canvas allocation recycles a GL texture slot whose
// surface is still cached, causing sceGxmCreateRenderTarget to fail. See
// docs/recovery-proof/gpu-canvas-delete-wave-root-cause-2026-09-14.md
#ifdef FH_HARDWARE_BUILD
static constexpr uint32_t kTextureQuarantineFrames = 8;
#else
static constexpr uint32_t kTextureQuarantineFrames = 40;
#endif
// Hardware: release happens on its own window; the REUSE gate above is
// 0 so same-size canvases recycle their live texture+framebuffer+RT
// without delete/create churn (delete+recreate re-issues the same GXM
// slot while the old render target is still pending -> stale-slot crash).
#ifdef FH_HARDWARE_BUILD
static constexpr uint32_t kFramebufferReleaseFrames = 4;
#else
static constexpr uint32_t kFramebufferReleaseFrames = 4;
#endif

// Once a canvas has an authoritative GPU copy, retaining a full stale RGBA
// vector doubles its pixel storage for no benefit. Fear & Hunger creates many
// window/sprite canvases while entering a map; on Vita this can exhaust the
// native heap while vitaGL is also holding render targets. Keep tiny canvases
// resident to avoid readback churn, but release large CPU backing and restore
// it lazily through syncToCpu() only when a CPU fallback actually needs it.
static constexpr size_t kCpuBackingEvictBytes = 192u * 1024u;  // [vita] keep <=192KB system sheets (e.g. 192x192 Window.png) CPU-resident; deflate-evict larger images
static uint64_t g_cpuBytesEvicted = 0;
static uint64_t g_cpuBytesLive = 0;    // uncompressed CPU backing currently held
static uint64_t g_nextSweepOp = 256;   // op count at which the idle sweep runs next
static uint64_t g_cpuBytesRestored = 0;
static uint32_t g_memoryEvents = 0;

static uint64_t gpuBytes(const GpuCanvas &g) {
    if ((!g.texture && g.tiles.empty()) || g.width <= 0 || g.height <= 0) return 0;
    const unsigned bpp = g.tiles.empty() ? tex16::bytesPerPixel(g.texFmt) : (g.tiles16 ? 2u : 4u);
    if (!g.tiles.empty()) return g.tiles.attributedBytes((uint64_t)g.width * g.height * bpp);
    return (uint64_t)texWidth(g) * (uint64_t)texHeight(g) * bpp;
}

// ---- 16-bit image textures ------------------------------------------------
// Decoded images (never drawn into) get a dithered 16-bit GPU texture: half
// the memory, and the user judged the dither invisible on the Vita screen.
// The image's 32-bit copy stays the master on the CPU side (pixels or their
// compressed copy), so drawing into the image, reading it back or editing it
// on the CPU switches it to a normal 32-bit texture built from that master.
// ux0:/data/runtime_tex32.flag turns 16-bit images off.
static constexpr uint8_t kFmtUnknown = 0xFF;
static constexpr size_t kTex16MinPixels = 64 * 64;
struct ImageFmt {
    uint8_t fmt = kFmtUnknown;
    int width = 0;
    int height = 0;
};
static std::unordered_map<const dom::Canvas *, ImageFmt> g_imageFmt;
// New canvases with no CPU pixels yet: fully transparent by definition.
static std::set<const dom::Canvas *> g_blank;
static uint64_t g_blankFills = 0;

// ---- Known-transparent canvases ----
// A canvas is known fully transparent from its creation (no CPU pixels) or a
// full clear until anything but a clear writes to it (every GPU write passes
// beginTarget; CPU edits pass cpuModified). Drawing such a canvas with a
// blend that leaves the destination unchanged for a transparent source
// changes no pixel, so the draw is skipped: e.g. the empty tile layers of a
// parallax-mapped MV map, one full-screen quad each per frame.
// ux0:/data/runtime_no_empty_skip.flag turns it off.
static std::set<const dom::Canvas *> g_empty;
static bool g_inClear = false;
static uint64_t g_emptySkips = 0;
static double g_areaEmptySkip = 0;
static bool ux0FlagExists(const char *path) {
    if (!vita_mem::ux0DataMayExist(path)) return false;
    FILE *f = std::fopen(path, "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

static bool emptySkipEnabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_no_empty_skip.flag") ? 0 : 1;
    }
    return on == 1;
}
// Blends where a fully transparent source leaves the destination as it is.
static bool transparentSourceIsNoop(dom::Gco gco) {
    switch (gco) {
    case dom::Gco::SOURCE_OVER: case dom::Gco::LIGHTER: case dom::Gco::MULTIPLY:
    case dom::Gco::SCREEN: case dom::Gco::DIFFERENCE: case dom::Gco::DARKEN:
    case dom::Gco::SOURCE_ATOP: case dom::Gco::SUBTRACT:
        return true;
    default:
        return false;
    }
}
static bool skipEmptySource(const dom::Canvas *src, dom::Gco gco) {
    return transparentSourceIsNoop(gco) && g_empty.count(src) != 0 && emptySkipEnabled();
}

// ---- Render scale ----
// Games made for 1280x720 and up are shown at 0.75 or less on the 960x544
// screen, so canvases drawn into at full size spend GPU time and memory on
// detail the screen drops anyway. New big canvases that start blank get a
// texture at the screen's scale (set by vita_main from the game canvas);
// drawing maps canvas coordinates onto it. Decoded images and canvases with
// real CPU contents stay full size. ux0:/data/runtime_full_res.flag turns it off.
static float g_renderScale = 1.0f;
static std::set<const dom::Canvas *> g_decoded;   // decoded images: never scaled
static std::set<const dom::Canvas *> g_noScale;   // got real CPU contents: full size
static constexpr int64_t kScaleMinPixels = 262145;
static uint64_t g_scaledTargets = 0, g_descaled = 0;
static float g_targetSX = 1.f, g_targetSY = 1.f;  // of the bound target

static inline bool isPow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

static uint8_t *allocRestorePixels(void *ctx, int w, int h) {
    dom::Canvas *c = static_cast<dom::Canvas *>(ctx);
    const size_t count = (size_t)w * (size_t)h;
    if (w <= 0 || h <= 0 || w != c->width || h != c->height) return nullptr;
    if (!vita_mem::canAlloc(count * sizeof(dom::RGBA))) return nullptr;
    c->pixels.resize(count);
    return reinterpret_cast<uint8_t *>(c->pixels.data());
}

// Restores c->pixels from g.deflated (either original encoded image bytes
// or zlib-compressed premultiplied RGBA). Does NOT clear g.deflated.
static bool restorePixelsFromDeflated(dom::Canvas *c, const GpuCanvas &g) {
    const size_t count = (size_t)c->width * c->height;
    if (g.deflated.empty() || count == 0) return false;
    if (g.deflatedIsEncoded) {
        int w = 0, h = 0;
        int ok = host::decodeImageInto(g.deflated.data(), g.deflated.size(), &w, &h,
                                       allocRestorePixels, c);
        if (ok <= 0) {
            std::vector<dom::RGBA>().swap(c->pixels);
            uint8_t *raw = nullptr;
            if (host::decodeImage(g.deflated.data(), g.deflated.size(), &w, &h, &raw) <= 0)
                return false;
            if (w != c->width || h != c->height || !allocRestorePixels(c, w, h)) {
                host::freeImage(raw);
                return false;
            }
            std::memcpy(c->pixels.data(), raw, count * sizeof(dom::RGBA));
            host::freeImage(raw);
        }
        for (auto &px : c->pixels) {
            px.r = (unsigned(px.r) * px.a + 127) / 255;
            px.g = (unsigned(px.g) * px.a + 127) / 255;
            px.b = (unsigned(px.b) * px.a + 127) / 255;
        }
        return true;
    }
    if (!vita_mem::canAlloc(count * sizeof(dom::RGBA))) return false;
    c->pixels.resize(count);
    uLongf outLen = (uLongf)(count * sizeof(dom::RGBA));
    if (uncompress((Bytef *)c->pixels.data(), &outLen, g.deflated.data(),
                   (uLong)g.deflated.size()) != Z_OK ||
        outLen != count * sizeof(dom::RGBA)) {
        std::vector<dom::RGBA>().swap(c->pixels);
        return false;
    }
    return true;
}

static bool renderScaleAllowed() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_full_res.flag") ? 0 : 1;
    }
    return on == 1;
}

static bool lazyBlankEnabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_eager_canvas.flag") ? 0 : 1;
        cbLog("[gpu-canvas] blank canvases without CPU pixels: %s\n", on ? "on" : "off");
    }
    return on == 1;
}

static uint64_t g_tex16Images = 0, g_tex16Saved = 0, g_tex16Promoted = 0;
static uint64_t g_tex16Us = 0;              // conversion time, all images
static uint64_t g_tex16PackUs = 0;          // of which: packing (the rest is the GL copy)
static uint64_t g_tex16LastPackUs = 0, g_tex16LastScanUs = 0;
static uint64_t g_tex16ByFmt[4] = {0, 0, 0, 0};

static bool tiles32Enabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_tiles32.flag") ? 1 : 0;
    }
    return on == 1;
}

static bool deferTiledEnabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_defer_tiled.flag") ? 1 : 0;
    }
    return on == 1;
}

static bool tex16Enabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_tex32.flag") ? 0 : 1;
        cbLog("[gpu-tex16] 16-bit image textures: %s\n", on ? "on" : "off");
    }
    return on == 1;
}

static uint64_t tex16NowUs() {
    return (uint64_t)sceKernelGetProcessTimeWide();
}

static GLenum tex16GlFormat(uint8_t fmt) {
    return fmt == tex16::k565 ? GL_RGB : GL_RGBA;
}
static GLenum tex16GlType(uint8_t fmt) {
    switch (fmt) {
    case tex16::k565: return GL_UNSIGNED_SHORT_5_6_5;
    case tex16::k5551: return GL_UNSIGNED_SHORT_5_5_5_1;
    case tex16::k4444: return GL_UNSIGNED_SHORT_4_4_4_4;
    default: return GL_UNSIGNED_BYTE;
    }
}
static const char *tex16Name(uint8_t fmt) {
    switch (fmt) {
    case tex16::k565: return "565";
    case tex16::k5551: return "5551";
    case tex16::k4444: return "4444";
    default: return "8888";
    }
}

// Clears the bound texture to transparent in bands from one small zero block.
static bool uploadZeros(int w, int h, uint8_t fmt) {
    static constexpr size_t kZeroBytes = 128u << 10;
    static uint8_t *zeros = (uint8_t *)calloc(1, kZeroBytes);
    if (!zeros) return false;
    const unsigned bpp = tex16::bytesPerPixel(fmt);
    const int rowsPerBand = std::max(1, std::min(h, (int)(kZeroBytes / ((size_t)w * bpp))));
    if ((size_t)w * bpp > kZeroBytes) return false;
    for (int y = 0; y < h; y += rowsPerBand) {
        const int n = std::min(rowsPerBand, h - y);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, n, tex16GlFormat(fmt), tex16GlType(fmt), zeros);
        if (glGetError() != GL_NO_ERROR) return false;
    }
    return true;
}

// The texture format this canvas should get now. 16-bit only for a decoded
// image whose 32-bit CPU copy is at hand (first upload) or whose format was
// picked earlier (a dropped texture rebuilt from its compressed copy).
static uint8_t desiredTexFmt(const dom::Canvas *c, const GpuCanvas &g) {
    auto it = g_imageFmt.find(c);
    if (it == g_imageFmt.end()) return tex16::kRgba8;
    ImageFmt &info = it->second;
    if (!tex16Enabled() || info.width != c->width || info.height != c->height) {
        g_imageFmt.erase(it);
        return tex16::kRgba8;
    }
    if (info.fmt == kFmtUnknown) {
        const size_t count = (size_t)c->width * c->height;
        if (count < kTex16MinPixels || !g.cpuValid || c->pixels.size() < count) {
            g_imageFmt.erase(it);
            return tex16::kRgba8;
        }
        const uint64_t t0 = tex16NowUs();
        info.fmt = tex16::classify(reinterpret_cast<const uint8_t *>(c->pixels.data()), count);
        g_tex16LastScanUs = tex16NowUs() - t0;
        g_tex16Us += g_tex16LastScanUs;
    }
    return info.fmt;
}

// Packs and uploads the whole image in bands, so the 16-bit copy never needs
// a full-size block of its own.
static bool upload16(const dom::Canvas *c, uint8_t fmt) {
    static std::vector<uint8_t> band;
    const int w = c->width, h = c->height;
    g_tex16LastPackUs = 0;
    const int rowsPerBand = std::max(1, std::min(h, (int)((128u << 10) / ((unsigned)w * 2u))));
    band.resize((size_t)w * rowsPerBand * 2);
    const uint8_t *src = reinterpret_cast<const uint8_t *>(c->pixels.data());
    for (int y = 0; y < h; y += rowsPerBand) {
        const int n = std::min(rowsPerBand, h - y);
        const uint64_t p0 = tex16NowUs();
        tex16::pack(src + (size_t)y * w * 4, band.data(), w, n, y, fmt);
        g_tex16LastPackUs += tex16NowUs() - p0;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, n, tex16GlFormat(fmt),
                        tex16GlType(fmt), band.data());
        if (glGetError() != GL_NO_ERROR) return false;
    }
    return true;
}

static void noteTex16Upload(const dom::Canvas *c, uint8_t fmt, uint64_t us, const char *how) {
    ++g_tex16Images;
    g_tex16ByFmt[fmt & 3]++;
    g_tex16Saved += (uint64_t)c->width * c->height * 2u;
    g_tex16Us += us;
    g_tex16PackUs += g_tex16LastPackUs;
    if (g_tex16Images <= 48 || (g_tex16Images % 64) == 0)
        cbLog("[gpu-tex16] %s c=%p %dx%d fmt=%s us=%llu pack_us=%llu scan_us=%llu neon=%d n=%llu saved=%lluKB total_us=%llu\n",
              how, (void *)c, c->width, c->height, tex16Name(fmt),
              (unsigned long long)us, (unsigned long long)g_tex16LastPackUs,
              (unsigned long long)g_tex16LastScanUs, (int)tex16::usingNeon(), (unsigned long long)g_tex16Images,
              (unsigned long long)(g_tex16Saved >> 10),
              (unsigned long long)g_tex16Us);
}

static void logMemoryState(const char *tag) {
    uint64_t activeGpu = 0, retiredGpu = 0, cpuResident = 0;
    size_t activeSurfaces = 0;
    for (const auto &entry : g_canvases) {
        const GpuCanvas &g = entry.second;
        if (g.texture || !g.tiles.empty()) {
            activeGpu += gpuBytes(g);
            ++activeSurfaces;
        }
        const dom::Canvas *c = entry.first;
        if (c) cpuResident += (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA);
    }
    for (const auto &retired : g_retiredCanvases)
        retiredGpu += gpuBytes(retired.gpu);

    cbLog("[gpu-canvas-mem] %s active=%u gpu=%lluKB retired=%u/%lluKB cpu=%lluKB evicted=%lluKB restored=%lluKB\n",
                tag, (unsigned)activeSurfaces,
                (unsigned long long)(activeGpu / 1024u),
                (unsigned)g_retiredCanvases.size(),
                (unsigned long long)(retiredGpu / 1024u),
                (unsigned long long)(cpuResident / 1024u),
                (unsigned long long)(g_cpuBytesEvicted / 1024u),
                (unsigned long long)(g_cpuBytesRestored / 1024u));
}

static const char *g_lastOp = "none";
static const char *g_refuseWhy = "?";   // last reason a GPU draw went to the CPU
static void *g_lastOpCanvas = nullptr;

static void sweepForCorruptEntries(const char *tag) {
    for (auto &entry : g_canvases) {
        const GpuCanvas &g = entry.second;
        if (g.width < 0 || g.height < 0 || g.width > 8192 || g.height > 8192 ||
            (uintptr_t)g.texture > 0x100000u) {
            cbLog("[gpu-canvas-sweep] CORRUPT entry seen at %s: c=%p w=%d h=%d tex=%u fb=%u lastOp=%s lastOpCanvas=%p\n",
                  tag, (void *)entry.first, g.width, g.height,
                  (unsigned)g.texture, (unsigned)g.framebuffer,
                  g_lastOp, g_lastOpCanvas);
        }
    }
}

static void maybeLogMemoryState(const char *tag) {
    ++g_memoryEvents;
    sweepForCorruptEntries(tag);
    if (g_memoryEvents <= 8 || (g_memoryEvents % 16u) == 0)
        logMemoryState(tag);
}

// Eviction is a memory measure, not a per-frame ritual. Compressing a 3.7 MB
// canvas on every upload cost more than the frame loop could afford, so only
// backing that has been idle for a while is deflated.
static uint64_t g_opCounter = 0;
static const uint32_t kEvictIdleOps = 900;

// Idle canvases give their CPU backing up (deflated) so the memory win stays
// without the per-frame churn. This walks the whole canvas table on purpose: a
// canvas that is never touched again would otherwise never be reconsidered, and
// the upload path only ever sees the canvas it is uploading.
static bool evictCpuBacking(dom::Canvas *c, GpuCanvas &g, const char *reason,
                                 bool force = false, size_t compressedLimit = 0);

static size_t cachedNewlibHeapRoom() {
#ifdef VITA
    static uint32_t s_lastFrame = 0;
    static size_t s_lastRoom = 128u << 20;
    const uint32_t now = vglGetFrameNumber();
    if (s_lastFrame == 0 || (now - s_lastFrame) >= 60u) {
        s_lastFrame = now ? now : 1u;
        const struct mallinfo mi = mallinfo();
        const size_t nlRoom = _newlib_heap_size_user > (unsigned)mi.uordblks
            ? (size_t)(_newlib_heap_size_user - (unsigned)mi.uordblks) : 0;
        s_lastRoom = nlRoom + vita_mem::kernelUserHeadroomBytes();
    }
    return s_lastRoom;
#else
    return 128u << 20;
#endif
}

static bool g_inAsyncCmd = false;
struct ScopedAsyncCmd {
    bool prev;
    ScopedAsyncCmd() : prev(g_inAsyncCmd) { g_inAsyncCmd = true; }
    ~ScopedAsyncCmd() { g_inAsyncCmd = prev; }
};

static void sweepIdleEvictions(dom::Canvas *current) {
    if (g_inAsyncCmd) return;
    if (g_canvases.empty()) return;
    uint64_t cpuResident = 0;
    for (const auto &entry : g_canvases) {
        const dom::Canvas *c = entry.first;
        if (c && !c->pixels.empty())
            cpuResident += (uint64_t)c->pixels.size() * sizeof(dom::RGBA);
    }
    const size_t heapRoom = cachedNewlibHeapRoom();
    // Avoid burning main-thread time on synchronous zlib deflate while plenty
    // of newlib heap is free and resident CPU pixel buffers are modest.
    if (heapRoom >= (64u << 20) && cpuResident < (24ull << 20)) return;
    for (auto &entry : g_canvases) {
        dom::Canvas *c = entry.first;
        GpuCanvas &g = entry.second;
        if (c == current) continue;
        if (g.lastUseOp == 0) continue;
        if (g_opCounter - g.lastUseOp < kEvictIdleOps) continue;
        if (c->preferCpu && heapRoom >= (48u << 20)) continue;
        if (evictCpuBacking(c, g, "idle-sweep", false)) {
            // Cap at one synchronous deflate per sweep so idle canvases never
            // cause a multi-canvas frame stall.
            return;
        }
    }
}

static bool evictCpuBacking(dom::Canvas *c, GpuCanvas &g, const char *reason,
                                 bool force, size_t compressedLimit) {
    if (!force && g.keepCpuCopy) return false;
    if (!force && c && c->preferCpu && cachedNewlibHeapRoom() >= (48u << 20)) return false;
    if (!force && g.lastUseOp != 0) {
        if (g_opCounter - g.lastUseOp < kEvictIdleOps) return false;
    }
    // Compressed backing ownership repair
    if (!c || !g.gpuValid || c->pixels.empty()) return false;
    if (!g.cpuValid) return false; // Never preserve stale pixels after a GPU draw.
    const size_t count = (size_t)c->width * c->height;
    if (c->pixels.size() < count) return false;
    const size_t bytes = count * sizeof(dom::RGBA);
    if (bytes < kCpuBackingEvictBytes) return false;

    // [v21] skip when already in the deflated state (re-deflating identical
    // pixels every op burned CPU and inflated the evict stat)
    if (!g.cpuValid && !g.deflated.empty()) return false;
    // [v20] compress instead of dropping: restore must never glReadPixels
    // Deflate into small chunks: compressBound(bytes) required a second
    // contiguous multi-megabyte block even when the final result was tiny.
    std::vector<uint8_t> compressed;
    if (!canvas_backing::compress(reinterpret_cast<const uint8_t *>(c->pixels.data()),
                                  bytes, compressedLimit, compressed)) return false;
    const size_t outLen = compressed.size();
    g.deflated.swap(compressed);
    g.deflatedIsEncoded = false;
    std::vector<dom::RGBA>().swap(c->pixels);
    g_cpuBytesEvicted += bytes;
    cbLog("[gpu-canvas-mem] evict %s c=%p %dx%d bytes=%u deflated=%u total=%lluKB\n",
                reason, (void *)c, c->width, c->height, (unsigned)bytes,
                (unsigned)outLen,
                (unsigned long long)(g_cpuBytesEvicted / 1024u));
    return true;
}

struct Program {
    GLuint handle = 0;
    GLint wvp = -1;
    GLint pos = -1;
    GLint uv = -1;
    GLint color = -1;
    GLint alpha = -1;
    GLint rgbPremultiply = -1;
    GLint gradMode = -1;
    GLint gradP0 = -1;
    GLint gradP1 = -1;
    GLint gradRadius0 = -1;
    GLint gradRadius1 = -1;
    GLint gradCount = -1;
    GLint gradPos[4] = {-1, -1, -1, -1};
    GLint gradColor[4] = {-1, -1, -1, -1};
    GLint tone = -1;
    GLint blend = -1;
};

static Program g_solidProgram;
static Program g_textureProgram;
static Program g_spriteProgram;
static Program g_gradientProgram;
static Program g_textProgram;
static Program g_tintProgram;

struct AtlasTexture {
    GLuint texture = 0;
    int width = 0;
    int height = 0;
    uint32_t version = 0;   // TextRun::atlasVersion last uploaded
};
static std::unordered_map<const uint8_t *, AtlasTexture> g_textAtlases;

static bool buildProgram(Program &out, const char *fragmentPath,
                         bool textured, bool gradient = false, bool tint = false) {
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/canvas_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, fragmentPath);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    out.handle = glCreateProgram();
    glAttachShader(out.handle, vs);
    glAttachShader(out.handle, fs);
    glLinkProgram(out.handle);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(out.handle, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetProgramInfoLog(out.handle, sizeof(log), nullptr, log);
        cbLog("[gpu-canvas] program link failed: %s\n", log);
        glDeleteProgram(out.handle);
        out = {};
        return false;
    }

    out.wvp = glGetUniformLocation(out.handle, "wvp");
    out.pos = glGetAttribLocation(out.handle, "aPos");
    out.uv = glGetAttribLocation(out.handle, "aUV");
    if (tint) {
        out.tone = glGetUniformLocation(out.handle, "uTone");
        out.blend = glGetUniformLocation(out.handle, "uBlend");
        glUseProgram(out.handle);
        glUniform1i(glGetUniformLocation(out.handle, "uTex"), 0);
    } else if (textured) {
        out.alpha = glGetUniformLocation(out.handle, "uAlpha");
        out.rgbPremultiply = glGetUniformLocation(out.handle, "uRgbPremultiply");
        out.color = glGetUniformLocation(out.handle, "uColor");
        glUseProgram(out.handle);
        glUniform1i(glGetUniformLocation(out.handle, "uTex"), 0);
    } else if (gradient) {
        out.alpha = glGetUniformLocation(out.handle, "uAlpha");
        out.gradMode = glGetUniformLocation(out.handle, "uMode");
        out.gradP0 = glGetUniformLocation(out.handle, "uP0");
        out.gradP1 = glGetUniformLocation(out.handle, "uP1");
        out.gradRadius0 = glGetUniformLocation(out.handle, "uRadius0");
        out.gradRadius1 = glGetUniformLocation(out.handle, "uRadius1");
        out.gradCount = glGetUniformLocation(out.handle, "uStopCount");
        const char *posName[4] = {"uPos0", "uPos1", "uPos2", "uPos3"};
        const char *colorName[4] = {"uColor0", "uColor1", "uColor2", "uColor3"};
        for (int i = 0; i < 4; ++i) {
            out.gradPos[i] = glGetUniformLocation(out.handle, posName[i]);
            out.gradColor[i] = glGetUniformLocation(out.handle, colorName[i]);
        }
    } else {
        out.color = glGetUniformLocation(out.handle, "uColor");
        out.rgbPremultiply = glGetUniformLocation(out.handle, "uRgbPremultiply");
    }
    return true;
}

static void destroyProgram(Program &p) {
    if (p.handle) glDeleteProgram(p.handle);
    p = {};
}

static void buildCanvasProjection(int width, int height, float *m) {
    std::memset(m, 0, 16 * sizeof(float));
    // The offline Cg vertex shader evaluates mul(wvp, position), while
    // vitaGL uploads this matrix verbatim to the GXM uniform buffer. Keep the
    // translation in row-major slots so pixel coordinates map to clip space.
    m[0] = 2.0f / width;
    m[3] = -1.0f;
    // Canvas y=0 is stored at the texture's v=0/bottom row. Presentation
    // samples v=0 at the screen's top, preserving browser top-left semantics.
    m[5] = 2.0f / height;
    m[7] = -1.0f;
    m[10] = 1.0f;
    m[15] = 1.0f;
}

static void deleteTiles(GpuCanvas &g) {
    if (!g.tiles.empty() && !g.tiles.shared())
        glDeleteTextures((GLsizei)g.tiles.size(), g.tiles.data());
    g.tiles.reset();
    g.tileCols = 0;
    g.tiles16 = false;
}

static GLuint g_boundFb = 0;

static void unbindTarget() {
    if (g_boundFb) {
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFb = 0;
    }
}

static void clearPackedBackup(GpuCanvas &g) {
    if (!g.packedBackup.empty()) {
        const size_t sz = g.packedBackup.size();
        if (g_packedBackupBytes >= sz) g_packedBackupBytes -= sz;
        else g_packedBackupBytes = 0;
        std::vector<uint8_t>().swap(g.packedBackup);
    }
    g.packedFmt = tex16::kRgba8;
}

// Saves an already-packed GPU texture's bytes into newlib heap right before
// retireTextureOnly() so restoring it (e.g. returning to Scene_Map after a
// battle) takes a ~2 ms glTexImage2D upload instead of a 250 ms PNG re-decode.
static void savePackedBackupBeforeEvict(GpuCanvas &g, bool &finishedGpu) {
    if (!g.imageCopy || !g.texture || g.framebuffer || !g.tiles.empty() ||
        g.texW != 0 || g.width <= 0 || g.height <= 0 || !g.packedBackup.empty())
        return;
    const size_t bpp = tex16::bytesPerPixel(g.texFmt);
    const size_t tightBytes = (size_t)g.width * (size_t)g.height * bpp;
    if (tightBytes < (64u << 10)) return;
    if (g_packedBackupBytes + tightBytes > kMaxPackedBackupBytes) return;
    if (cachedNewlibHeapRoom() < tightBytes + (58u << 20)) return;

    glBindTexture(GL_TEXTURE_2D, g.texture);
    const uint8_t *src = static_cast<const uint8_t *>(vglGetTexDataPointer(GL_TEXTURE_2D));
    if (!src) return;
    if (!finishedGpu) {
        unbindTarget();
        glFinish();
        finishedGpu = true;
    }
    if (!vita_mem::canAlloc(tightBytes)) return;

    g.packedBackup.resize(tightBytes);
    const size_t alignedW = ((size_t)g.width + 7u) & ~7u;
    if (alignedW == (size_t)g.width) {
        std::memcpy(g.packedBackup.data(), src, tightBytes);
    } else {
        const size_t dstStride = (size_t)g.width * bpp;
        const size_t srcStride = alignedW * bpp;
        uint8_t *dst = g.packedBackup.data();
        for (int y = 0; y < g.height; ++y)
            std::memcpy(dst + (size_t)y * dstStride, src + (size_t)y * srcStride, dstStride);
    }
    g.packedFmt = g.texFmt;
    g_packedBackupBytes += tightBytes;
}

static void destroyGpuCanvas(GpuCanvas &g) {
    clearPackedBackup(g);
    deleteTiles(g);
    if (g.framebuffer) {
        if (g.framebuffer == g_boundFb) unbindTarget();
        glDeleteFramebuffers(1, &g.framebuffer);
    }
    if (g.texture) glDeleteTextures(1, &g.texture);
    g = {};
}

static void retireGpuCanvas(GpuCanvas &g) {
    if (g.framebuffer && g.framebuffer == g_boundFb) unbindTarget();
    // The old Canvas is gone/resized; its CPU snapshot is not a GPU resource.
    std::vector<uint8_t>().swap(g.deflated);
    g.deflatedIsEncoded = false;
    clearPackedBackup(g);
    deleteTiles(g);
    if (!g.texture && !g.framebuffer) {
        g = {};
        return;
    }
    RetiredGpuCanvas retired;
    retired.gpu = g;
    retired.frame = vglGetFrameNumber();
    g_retiredCanvases.push_back(retired);
    cbLog("[gpu-canvas-life] retire %dx%d tex=%u fb=%u frame=%u\n",
                retired.gpu.width, retired.gpu.height,
                (unsigned)retired.gpu.texture,
                (unsigned)retired.gpu.framebuffer,
                (unsigned)retired.frame);
    g = {};
}

// Hands a texture that never had an FBO to the delayed-delete list (same
// quarantine as resized canvases); the canvas keeps its CPU copies.
static void retireTextureOnly(GpuCanvas &g) {
    RetiredGpuCanvas retired;
    retired.gpu.texture = g.texture;
    retired.gpu.width = g.width;
    retired.gpu.height = g.height;
    retired.gpu.texFmt = g.texFmt;
    retired.gpu.texW = g.texW;
    retired.gpu.texH = g.texH;
    retired.frame = vglGetFrameNumber();
    retired.framebufferReleased = true;   // never reused; deleted after quarantine
    g_retiredCanvases.push_back(retired);
    g.texture = 0;
    g.width = 0;
    g.height = 0;
    g.gpuValid = false;
    g.texFmt = tex16::kRgba8;
    g.texW = g.texH = 0;
    g.mem = '?';
}

// A finished tiled image (big decoded picture) whose compressed copy is kept
// can give its tiles back: it becomes a dropped image, and uploadCpu()
// rebuilds it as one texture from that copy when it is drawn again.
static bool canEvictTiledImage(const dom::Canvas *c, const GpuCanvas &g, uint32_t now,
                               uint32_t idleFrames) {
    if (!c || g.tiles.empty() || !g.gpuValid || g.framebuffer || g.deflated.empty())
        return false;
    if (g.width != c->width || g.height != c->height) return false;
    return now - g.lastSampleFrame >= idleFrames;
}

// Retires every tile through the same quarantine as retireTextureOnly().
static void retireTiledImage(GpuCanvas &g) {
    const uint32_t now = vglGetFrameNumber();
    const size_t retiring = g.tiles.shared() ? 0 : g.tiles.size();
    for (size_t i = 0; i < retiring; ++i) {
        if (!g.tiles[i]) continue;
        RetiredGpuCanvas retired;
        retired.gpu.texture = g.tiles[i];
        retired.gpu.width = std::min(kTile, g.width - (int)(i % (size_t)g.tileCols) * kTile);
        retired.gpu.height = std::min(kTile, g.height - (int)(i / (size_t)g.tileCols) * kTile);
        retired.frame = now;
        retired.framebufferReleased = true;   // never reused; deleted after quarantine
        retired.noReuse = true;
        g_retiredCanvases.push_back(retired);
    }
    g.tiles.reset();
    g.tileCols = 0;
    g.tiles16 = false;
    g.width = 0;
    g.height = 0;
    g.gpuValid = false;
    g.cpuValid = true;       // the compressed copy is the master now
    g.imageCopy = true;
    g.texFmt = tex16::kRgba8;
    g.texW = g.texH = 0;
    g.mem = '?';
}

static bool reuseRetired(int width, int height, int texW, int texH, uint8_t fmt, GpuCanvas &g) {
    const uint32_t now = vglGetFrameNumber();
    for (size_t i = 0; i < g_retiredCanvases.size(); ++i) {
        RetiredGpuCanvas &retired = g_retiredCanvases[i];
        if (retired.framebufferReleased || retired.noReuse || retired.gpu.texFmt != fmt ||
            retired.gpu.width != width || retired.gpu.height != height ||
            texWidth(retired.gpu) != texW || texHeight(retired.gpu) != texH)
            continue;

        // The previous Canvas may have been finalized while commands that
        // sample from or render into this surface are still queued by GXM.
        // Reusing the same texture/FBO in that frame can overwrite storage
        // still referenced by pending work.  Keep the intact resource alive
        // for the same safety window used before framebuffer retirement, then
        // recycle it before collectRetired() queues glDeleteFramebuffers().
        const uint32_t age = now - retired.frame;
        if (!retired.scenePooled && age < kFramebufferReuseFrames)
            continue;

        g = retired.gpu;
        g.cpuValid = true;
        g.gpuValid = false;
        g.isSolid = false;
        g.imageCopy = false;
        g.freshlyZeroed = false;
        g.lastTargetFrame = now;
        g.lastSampleFrame = now;
        cbLog("[gpu-canvas-life] reuse %dx%d tex=%u fb=%u age=%u pooled=%d\n",
                    width, height, (unsigned)g.texture,
                    (unsigned)g.framebuffer, (unsigned)age, (int)retired.scenePooled);
        g_retiredCanvases.erase(g_retiredCanvases.begin() + i);
        return true;
    }
    return false;
}

static void collectRetired() {
    const uint32_t now = vglGetFrameNumber();
    for (size_t i = 0; i < g_retiredCanvases.size();) {
        RetiredGpuCanvas &retired = g_retiredCanvases[i];
        const uint32_t age = now - retired.frame;

        if (!retired.framebufferReleased) {
            // Keep scene-pooled VRAM FBOs warm for 45 frames (~0.75 s) so the
            // incoming scene's Tilemap/Lightmask/Window allocations recycle
            // them directly without vitaGL 2-swap GC churn or heap spills.
            const uint32_t releaseWait = retired.scenePooled ? 60u : kFramebufferReleaseFrames;
            if (age < releaseWait) {
                ++i;
                continue;
            }
            if (retired.gpu.framebuffer) {
                glDeleteFramebuffers(1, &retired.gpu.framebuffer);
                retired.gpu.framebuffer = 0;
            }
            retired.framebufferReleased = true;
            retired.scenePooled = false;
            retired.frame = now;
            cbLog("[gpu-canvas-life] release-fb %dx%d tex=%u frame=%u\n",
                        retired.gpu.width, retired.gpu.height,
                        (unsigned)retired.gpu.texture, (unsigned)now);
            ++i;
            continue;
        }

        // The framebuffer deletion above only queues vitaGL's GXM render
        // target for its own four-frame GC. Hold the texture for twice that
        // interval before returning its backing memory to vitaGL's allocator.
        if (age < kTextureQuarantineFrames) {
            ++i;
            continue;
        }
        if (retired.gpu.texture)
            glDeleteTextures(1, &retired.gpu.texture);
        cbLog("[gpu-canvas-life] release-tex %dx%d frame=%u\n",
                    retired.gpu.width, retired.gpu.height, (unsigned)now);
        g_retiredCanvases.erase(g_retiredCanvases.begin() + i);
    }
}

// GPU memory for canvases. Decoded images are the bulk of it (F&H keeps ~40 MB
// of 960x880 character sheets alive on a map) and most sit unused for long
// stretches, e.g. a whole battle. vitaGL frees a texture at once only when it
// was not used for FRAME_PURGE_FREQ (4) frames; otherwise at a later swap.
static constexpr uint64_t kImageTextureSoftBudget = 64ull << 20;
static constexpr uint32_t kSoftIdleFrames = 90;   // ~1.5 s at 60 fps
static constexpr uint32_t kHardIdleFrames = 5;    // freed immediately by vitaGL
static constexpr uint32_t kPoolsLowIdleFrames = 20;  // pools low: not just-used images
static uint64_t g_imageTexturesDropped = 0, g_imageTexturesRestored = 0;

// Dropping idle image textures is opt-in (ux0:/data/runtime_drop_idle_images.flag):
// runs 18 and 19 took the whole Vita down soon after it started dropping and
// rebuilding textures while VRAM was nearly full. Kept for later tests.
static bool dropIdleImagesEnabled() {
    static int enabled = -1;
    if (enabled < 0) {
        enabled = ux0FlagExists("ux0:/data/runtime_drop_idle_images.flag") ? 1 : 0;
        cbLog("[gpu-tex] drop idle image textures: %s\n", enabled ? "on" : "off");
    }
    return enabled == 1;
}

static bool canDropImageTexture(const dom::Canvas *c, const GpuCanvas &g,
                                uint32_t now, uint32_t idleFrames) {
    if (!c || !g.imageCopy || !g.texture || g.framebuffer || !g.tiles.empty())
        return false;
    if (g.width != c->width || g.height != c->height || !g.cpuValid) return false;
    if (now - g.lastSampleFrame < idleFrames) return false;
    return !g.deflated.empty() || c->pixels.size() >= (size_t)c->width * c->height;
}

// Drops idle image textures, least recently used first, until `wanted` bytes
// are released (or the image texture total is at most `budget`).
static uint64_t dropIdleImageTextures(uint64_t wanted, uint32_t idleFrames,
                                      const dom::Canvas *keep, const char *why) {
    if (!dropIdleImagesEnabled()) return 0;
    const uint32_t now = vglGetFrameNumber();
    std::vector<std::pair<uint32_t, dom::Canvas *>> order;
    for (auto &entry : g_canvases)
        if (entry.first != keep && canDropImageTexture(entry.first, entry.second, now, idleFrames))
            order.emplace_back(entry.second.lastSampleFrame, entry.first);
    // Textures vitaGL spilled into the game heap go first (freeing them gives
    // heap back directly), then least recently used.
    std::sort(order.begin(), order.end(),
              [](const std::pair<uint32_t, dom::Canvas *> &a,
                 const std::pair<uint32_t, dom::Canvas *> &b) {
                  const bool ah = g_canvases[a.second].mem == 'H';
                  const bool bh = g_canvases[b.second].mem == 'H';
                  if (ah != bh) return ah;
                  return a.first < b.first;
              });
    uint64_t released = 0;
    unsigned count = 0;
    std::vector<dom::Canvas *> victims;
    for (auto &item : order) {
        if (released >= wanted) break;
        released += gpuBytes(g_canvases[item.second]);
        victims.push_back(item.second);
    }
    // Wait for the GPU before deleting anything, so no queued draw can still
    // read a texture whose memory is handed back (runs 18-19 powered the Vita
    // off right after drops; the cause was never pinned down).
    if (!victims.empty()) {
        unbindTarget();
        glFinish();
    }
    for (dom::Canvas *c : victims) {
        GpuCanvas &g = g_canvases[c];
        glDeleteTextures(1, &g.texture);
        g.texture = 0;
        g.width = 0;
        g.height = 0;
        g.gpuValid = false;
        g.texFmt = tex16::kRgba8;
        g.texW = g.texH = 0;
        g.mem = '?';
        ++count;
    }
    if (count) {
        g_imageTexturesDropped += count;
        cbLog("[gpu-tex] drop-idle-images %s n=%u released=%lluKB idle>=%u total_dropped=%llu\n",
              why, count, (unsigned long long)(released >> 10), (unsigned)idleFrames,
              (unsigned long long)g_imageTexturesDropped);
    }
    return released;
}

static uint64_t poolFree() {
    return (uint64_t)vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM) +
           vglMemFree(VGL_MEM_SLOW);
}
static unsigned g_texturesInGameHeap = 0;

static void keepImageTexturesInBudget(uint64_t incoming, const dom::Canvas *keep) {
    uint64_t images = 0;
    for (const auto &entry : g_canvases)
        if (entry.second.imageCopy && entry.second.texture) images += gpuBytes(entry.second);
    if (images + incoming > kImageTextureSoftBudget)
        dropIdleImageTextures(images + incoming - kImageTextureSoftBudget,
                              kSoftIdleFrames, keep, "budget");
    // Pools nearly full: vitaGL would put this texture in the game heap.
    static constexpr uint64_t kPoolMargin = 6u << 20;
    const uint64_t free = poolFree();
    if (free < incoming + kPoolMargin)
        dropIdleImageTextures(incoming + kPoolMargin - free, kPoolsLowIdleFrames, keep, "pools-low");
}

static void pinCpuCopyIfImage(dom::Canvas *c, GpuCanvas &g, size_t bytes) {
    if (g.keepCpuCopy || bytes == 0 || bytes > kMaxPinnedCpuBytes) return;
    if (!g.imageCopy && !g_decoded.count(c)) return;
    if (g_pinnedCpuBytes + bytes > kMaxPinnedCpuBytes) return;
    g.keepCpuCopy = true;
    g.pinnedCpuBytes = bytes;
    g_pinnedCpuBytes += bytes;
}

// A tiled image used as anything but a drawImage source (target, pattern,
// readback, CPU edit): restore its CPU pixels and drop the tiles; the normal
// single-texture path then uploads it. Needs the full-size block once.
static bool untileCanvas(dom::Canvas *c, GpuCanvas &g) {
    const size_t count = (size_t)c->width * c->height;
    if (c->pixels.size() < count) {
        if (g.deflated.empty()) return false;
        cbLog("[gpu-canvas-tile] untile needs %uKB c=%p op=%s\n",
              (unsigned)(count * sizeof(dom::RGBA) >> 10), (void *)c, g_lastOp);
        if (!restorePixelsFromDeflated(c, g)) {
            cbLog("[gpu-canvas-tile] untile %dx%d: restore failed\n", c->width, c->height);
            return false;
        }
    }
    std::vector<uint8_t>().swap(g.deflated);
    g.deflatedIsEncoded = false;
    deleteTiles(g);
    g.width = 0;
    g.height = 0;
    g.cpuValid = true;
    g.gpuValid = false;
    pinCpuCopyIfImage(c, g, count * sizeof(dom::RGBA));
    cbLog("[gpu-canvas-tile] untile c=%p %dx%d pinned=%d\n", (void *)c, c->width, c->height,
          g.keepCpuCopy ? 1 : 0);
    return true;
}

// Fail fast after a failed OOM recovery. Each recovery attempt (drop and
// compress idle images, flush retired textures, retry) cost ~1.1 s on the
// Vita, and with memory still full it failed again on every draw: F&H2
// fights ran at 5 fps. While nothing was freed since the last failure, skip
// the recovery for up to 5 s; the sprite stays blank meanwhile.
static uint32_t g_oomFailFrame = 0;
static uint64_t g_oomFailPoolFree = 0;
static uint64_t g_oomFastFails = 0;
static bool oomRecoveryPointless() {
    if (!g_oomFailFrame) return false;
    if (vglGetFrameNumber() - g_oomFailFrame >= 300u) return false;
    return poolFree() <= g_oomFailPoolFree + (1ull << 20);
}

static bool allocateTextureImpl(dom::Canvas *c, GpuCanvas &g,
                                int overrideTexW, int overrideTexH) {
    if (!g.tiles.empty() && !untileCanvas(c, g)) return false;
    const uint8_t fmt = g.framebuffer ? tex16::kRgba8 : desiredTexFmt(c, g);
    // A 16-bit texture that no longer fits (CPU edit, size change): swap it
    // for a new one; the CPU copy is still the master. Its compressed copy
    // is kept below through KeptCopy.
    if (g.texture && !g.framebuffer && g.texFmt != tex16::kRgba8 && g.texFmt != fmt) {
        cbLog("[gpu-tex16] refit c=%p %dx%d %s -> %s\n", (void *)c, g.width, g.height,
              tex16Name(g.texFmt), tex16Name(fmt));
        if (!g.deflated.empty()) g.imageCopy = true;
        retireTextureOnly(g);
    }
    // A dropped image texture: its compressed copy must survive the entry
    // being replaced below (retired reuse, failure reset).
    struct KeptCopy {
        std::vector<uint8_t> deflated;
        std::vector<uint8_t> packedBackup;
        uint8_t packedFmt = tex16::kRgba8;
        bool encoded = false;
        bool image = false;
        void restore(GpuCanvas &into) {
            if (!image) return;
            into.deflated.swap(deflated);
            into.deflatedIsEncoded = encoded;
            into.packedBackup.swap(packedBackup);
            into.packedFmt = packedFmt;
            into.imageCopy = !into.framebuffer;
            into.cpuValid = true;
            image = false;
        }
    } kept;
    if (!g.texture && !g.framebuffer && g.imageCopy) {
        kept.deflated.swap(g.deflated);
        kept.packedBackup.swap(g.packedBackup);
        kept.packedFmt = g.packedFmt;
        g.packedFmt = tex16::kRgba8;
        kept.encoded = g.deflatedIsEncoded;
        g.deflatedIsEncoded = false;
        kept.image = true;
    }
    const int width = c->width > 0 ? c->width : 1;
    const int height = c->height > 0 ? c->height : 1;
    if (g.texture && g.width == width && g.height == height) {
        collectRetired();
        return true;
    }

    if (g.texture || g.framebuffer) {
        cbLog("[gpu-canvas-life] resize c=%p %dx%d -> %dx%d tex=%u fb=%u\n",
                    (void *)c, g.width, g.height, width, height,
                    (unsigned)g.texture, (unsigned)g.framebuffer);
        retireGpuCanvas(g);
    } else {
        cbLog("[gpu-canvas-life] allocate-texture c=%p %dx%d\n",
                    (void *)c, width, height);
    }

    float rs = 1.f;
    const bool allowScale = c->attachedToDOM
        ? (g_renderScale <= 0.80f)
        : (g_renderScale <= 0.80f && (int64_t)width * height >= kScaleMinPixels);
    if (allowScale && fmt == tex16::kRgba8 && renderScaleAllowed() &&
        !g_decoded.count(c) && !g_noScale.count(c)) {
        const size_t count = (size_t)width * height;
        const bool blank = g_blank.count(c) != 0 ||
                           (c->pixels.size() < count && g.deflated.empty() && !g.gpuValid);
        if (blank) rs = g_renderScale;
    }
    // Vita GXM render targets max out at 2048x2048 (and >1536^2 eats >9 MB per FBO).
    // Scale oversized blank dynamic canvases (e.g. GALV_VisibilityRange 3264x2496
    // fog bitmaps) down to fit <= 1536px per side while keeping logical coordinates.
    if (overrideTexW <= 0 && fmt == tex16::kRgba8 && !g_decoded.count(c) && !g_noScale.count(c) &&
        (width > 1536 || height > 1536)) {
        const size_t count = (size_t)width * height;
        const bool blank = g_blank.count(c) != 0 ||
                           (c->pixels.size() < count && g.deflated.empty() && !g.gpuValid);
        if (blank) {
            const float cap = std::min(1536.f / (float)width, 1536.f / (float)height);
            if (cap < rs) rs = cap;
        }
    }
    // SGX543/vitaGL hard texture limit is 2048x2048: ensure any oversized dynamic
    // canvas (even non-blank or noScale) fits <= 2048px while keeping logical coords.
    if (overrideTexW <= 0 && !g_decoded.count(c) && (width > 2048 || height > 2048)) {
        const float hardCap = std::min(2048.f / (float)width, 2048.f / (float)height);
        if (hardCap < rs) rs = hardCap;
    }
    const int texW = overrideTexW > 0 ? overrideTexW
                   : (rs < 1.f ? std::max(1, (int)std::ceil(width * rs)) : width);
    const int texH = overrideTexH > 0 ? overrideTexH
                   : (rs < 1.f ? std::max(1, (int)std::ceil(height * rs)) : height);
    if (reuseRetired(width, height, texW, texH, fmt, g)) {
        kept.restore(g);
        collectRetired();
        return true;
    }
    collectRetired();
    const uint64_t allocBytes = (uint64_t)texW * texH * tex16::bytesPerPixel(fmt);
    // If reuseRetired missed and VRAM headroom is getting tight, immediately
    // delete scene-pooled FBOs (already glFinish()-ed at transition) so this
    // allocation lands cleanly in VRAM instead of spilling to RAM/heap.
    if (vglMemFree(VGL_MEM_VRAM) < allocBytes + (14ull << 20)) {
        for (size_t i = 0; i < g_retiredCanvases.size();) {
            RetiredGpuCanvas &r = g_retiredCanvases[i];
            if (!r.scenePooled) { ++i; continue; }
            if (r.gpu.framebuffer) glDeleteFramebuffers(1, &r.gpu.framebuffer);
            if (r.gpu.texture) glDeleteTextures(1, &r.gpu.texture);
            g_retiredCanvases.erase(g_retiredCanvases.begin() + i);
            if (vglMemFree(VGL_MEM_VRAM) >= allocBytes + (16ull << 20)) break;
        }
    }
    keepImageTexturesInBudget(allocBytes, c);
    const size_t vramBefore = vglMemFree(VGL_MEM_VRAM), ramBefore = vglMemFree(VGL_MEM_RAM);
    const size_t slowBefore = vglMemFree(VGL_MEM_SLOW);
    const uint64_t poolBefore = (uint64_t)vramBefore + ramBefore + slowBefore;

    glGenTextures(1, &g.texture);
    if (!g.texture) {
        cbLog("[gpu-canvas] texture allocation failed for %dx%d\n",
                    width, height);
        g = {};
        kept.restore(g);
        return false;
    }
    const size_t pixelCount = (size_t)width * height;
    const size_t packedExpected = pixelCount * tex16::bytesPerPixel(fmt);
    const bool directPackedRestore =
        !g.framebuffer && texW == width && texH == height &&
        kept.image && !kept.packedBackup.empty() && kept.packedFmt == fmt &&
        kept.packedBackup.size() == packedExpected;
    const bool directInitialUpload =
        !directPackedRestore && !g.framebuffer && fmt == tex16::kRgba8 &&
        texW == width && texH == height &&
        g.cpuValid && c->pixels.size() >= pixelCount && g_blank.count(c) == 0;
    const void *initialData = directPackedRestore ? (const void *)kept.packedBackup.data()
                            : directInitialUpload ? (const void *)c->pixels.data()
                            : nullptr;

    glBindTexture(GL_TEXTURE_2D, g.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, tex16GlFormat(fmt), texW, texH, 0,
                 tex16GlFormat(fmt), tex16GlType(fmt), initialData);
    GLenum allocationError = glGetError();
    const bool skipRecovery =
        (allocationError != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D)) && oomRecoveryPointless();
    if (skipRecovery && ((++g_oomFastFails) <= 8 || (g_oomFastFails % 64) == 0))
        cbLog("[gpu-canvas] texture %dx%d: memory still full, recovery skipped (n=%llu)\n",
              width, height, (unsigned long long)g_oomFastFails);
    if (!skipRecovery &&
        (allocationError != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D)) &&
        dropIdleImageTextures(allocBytes + (8u << 20), kHardIdleFrames,
                              c, "alloc-failed")) {
        glBindTexture(GL_TEXTURE_2D, g.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, tex16GlFormat(fmt), texW, texH, 0,
                     tex16GlFormat(fmt), tex16GlType(fmt), initialData);
        allocationError = glGetError();
        cbLog("[gpu-canvas] texture retry %dx%d after dropping idle images: %s\n",
              width, height,
              allocationError == GL_NO_ERROR && vglGetTexDataPointer(GL_TEXTURE_2D) ? "ok" : "failed");
    }
    // Stage-2 emergency GPU-OOM recovery (fixes single-burst APNG / large asset loads
    // such as SaihateStation where all textures have age < kHardIdleFrames): flush
    // every retired FBO/texture and evict oldest image textures with minIdleFrames=0.
    if (!skipRecovery && (allocationError != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D))) {
        if (!g_retiredCanvases.empty()) {
            glFinish();
            for (RetiredGpuCanvas &r : g_retiredCanvases) {
                if (r.gpu.framebuffer) glDeleteFramebuffers(1, &r.gpu.framebuffer);
                if (r.gpu.texture) glDeleteTextures(1, &r.gpu.texture);
            }
            g_retiredCanvases.clear();
        }
        dropIdleImageTextures(allocBytes + (16u << 20), 0, c, "oom-emergency");
        glBindTexture(GL_TEXTURE_2D, g.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, tex16GlFormat(fmt), texW, texH, 0,
                     tex16GlFormat(fmt), tex16GlType(fmt), initialData);
        allocationError = glGetError();
        cbLog("[gpu-canvas] emergency OOM texture retry %dx%d: %s (err=0x%x)\n",
              width, height,
              allocationError == GL_NO_ERROR && vglGetTexDataPointer(GL_TEXTURE_2D) ? "ok" : "failed",
              (unsigned)allocationError);
    }
    if (allocationError != GL_NO_ERROR ||
        !vglGetTexDataPointer(GL_TEXTURE_2D)) {
        if (!skipRecovery)
            cbLog("[gpu-canvas] texture storage failed %dx%d error=0x%x free vram=%uKB ram=%uKB slow=%uKB\n",
                  width, height, (unsigned)allocationError,
                  (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10), (unsigned)(vglMemFree(VGL_MEM_RAM) >> 10),
                  (unsigned)(vglMemFree(VGL_MEM_SLOW) >> 10));
        glDeleteTextures(1, &g.texture);
        if (!skipRecovery) {
            g_oomFailFrame = vglGetFrameNumber();
            if (!g_oomFailFrame) g_oomFailFrame = 1;
        }
        g_oomFailPoolFree = poolFree();
        g = {};
        kept.restore(g);
        return false;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    {
        const size_t vramAfter = vglMemFree(VGL_MEM_VRAM);
        const size_t ramAfter = vglMemFree(VGL_MEM_RAM);
        const size_t slowAfter = vglMemFree(VGL_MEM_SLOW);
        const uint64_t poolAfter = (uint64_t)vramAfter + ramAfter + slowAfter;
        const size_t half = (size_t)(allocBytes / 2);
        g.mem = vramBefore >= vramAfter + half ? 'V'
              : ramBefore >= ramAfter + half ? 'R'
              : slowBefore >= slowAfter + half ? 'S' : 'H';
        if (allocBytes >= (256u << 10) && poolBefore < poolAfter + allocBytes / 2) {
            ++g_texturesInGameHeap;
            cbLog("[gpu-canvas] texture %dx%d went to the game heap (n=%u, pools free=%uKB)\n",
                  width, height, g_texturesInGameHeap, (unsigned)(poolAfter >> 10));
        }
    }

    g.width = width;
    g.height = height;
    g.texW = (texW != width || texH != height) ? texW : 0;
    g.texH = g.texW ? texH : 0;
    g.cpuValid = true;
    g.gpuValid = directInitialUpload || directPackedRestore;
    g.freshlyZeroed = !g.gpuValid;
    g.texFmt = fmt;
    kept.restore(g);
    if (directPackedRestore) {
        clearPackedBackup(g);
        ++g_packedBackupHits;
        if (g_packedBackupHits <= 32 || (g_packedBackupHits % 64) == 0)
            cbLog("[gpu-tex] restore-packed c=%p %dx%d fmt=%s hits=%llu\n",
                  (void *)c, width, height, tex16Name(fmt),
                  (unsigned long long)g_packedBackupHits);
    }
    if (g.texW && (++g_scaledTargets <= 24 || (g_scaledTargets % 64) == 0))
        cbLog("[gpu-scale] c=%p %dx%d stored %dx%d (x%.3f) n=%llu\n", (void *)c, width, height,
              texW, texH, (float)texW / (float)width, (unsigned long long)g_scaledTargets);
    cbLog("[gpu-canvas-life] texture-ready c=%p %dx%d tex=%u\n",
                (void *)c, width, height, (unsigned)g.texture);
    maybeLogMemoryState("allocate-texture");
    return true;
}

static bool allocateTexture(dom::Canvas *c, GpuCanvas &g) {
    return allocateTextureImpl(c, g, 0, 0);
}

// Every live FBO owns a GXM render target (driver memory taken from the small
// system pool left beside our heap) and a hidden depth/stencil surface. MV
// draws most canvases (window contents, Terrax light mask, tilemap layers)
// and then only samples them, so their FBOs sit idle. Keep at most this many
// FBOs; when a new one is needed, release the least recently used one that
// was not used this frame. Its texture stays, so the canvas keeps its pixels;
// the next draw or readback recreates the FBO through ensureTarget().
static constexpr size_t kMaxLiveFramebuffers = 16;
static uint32_t g_framebuffersReleased = 0;

static void releaseIdleFramebuffers(const dom::Canvas *keep) {
    const uint32_t now = vglGetFrameNumber();
    size_t live = 0;
    for (const auto &entry : g_canvases)
        if (entry.second.framebuffer) ++live;
    while (live >= kMaxLiveFramebuffers) {
        GpuCanvas *oldest = nullptr;
        for (auto &entry : g_canvases) {
            GpuCanvas &g = entry.second;
            if (!g.framebuffer || entry.first == keep || g.lastTargetFrame == now)
                continue;
            if (!oldest || g.lastTargetFrame < oldest->lastTargetFrame)
                oldest = &g;
        }
        if (!oldest) break;
        if (oldest->framebuffer == g_boundFb) unbindTarget();
        glDeleteFramebuffers(1, &oldest->framebuffer);
        oldest->framebuffer = 0;
        --live;
        if ((++g_framebuffersReleased % 32u) == 1u)
            cbLog("[gpu-canvas] idle fbo released %dx%d total=%u live=%u\n",
                  oldest->width, oldest->height,
                  (unsigned)g_framebuffersReleased, (unsigned)live);
    }
}

static bool allocateFramebuffer(dom::Canvas *c, GpuCanvas &g) {
    // Drawn into or read back: from now on a normal 32-bit canvas. A 16-bit
    // texture is rebuilt at full quality from the image's CPU master copy.
    g_imageFmt.erase(c);
    clearPackedBackup(g);
    if (g.texture && !g.framebuffer && g.texFmt != tex16::kRgba8) {
        const size_t count = (size_t)c->width * c->height;
        const bool pixels = g.cpuValid && c->pixels.size() >= count;
        const bool zip = g.cpuValid && !g.deflated.empty();
        if (!pixels && !zip) {
            cbLog("[gpu-tex16] promote failed c=%p %dx%d: no CPU copy\n",
                  (void *)c, c->width, c->height);
            return false;
        }
        if (!pixels) g.imageCopy = true;   // KeptCopy keeps the compressed copy
        ++g_tex16Promoted;
        cbLog("[gpu-tex16] promote c=%p %dx%d %s -> 8888 n=%llu\n", (void *)c,
              c->width, c->height, tex16Name(g.texFmt), (unsigned long long)g_tex16Promoted);
        retireTextureOnly(g);
    }
    if (!allocateTexture(c, g)) return false;
    g.lastTargetFrame = vglGetFrameNumber();
    if (g.framebuffer) return true;
    releaseIdleFramebuffers(c);

    glGenFramebuffers(1, &g.framebuffer);
    if (!g.framebuffer) {
        cbLog("[gpu-canvas] framebuffer allocation failed for %dx%d\n",
                    g.width, g.height);
        return false;
    }
    unbindTarget();
    glBindFramebuffer(GL_FRAMEBUFFER, g.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, g.texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_boundFb = 0;

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        cbLog("[gpu-canvas] incomplete FBO for %dx%d: 0x%x\n",
                    g.width, g.height, status);
        glDeleteFramebuffers(1, &g.framebuffer);
        g.framebuffer = 0;
        return false;
    }

    cbLog("[gpu-canvas-life] target-ready c=%p %dx%d tex=%u fb=%u\n",
                (void *)c, g.width, g.height,
                (unsigned)g.texture, (unsigned)g.framebuffer);
    maybeLogMemoryState("allocate-target");
    return true;
}

// Textures first made for drawing *from* (pictures, character sheets) go to
// RAM first; canvases made for drawing *into* keep vitaGL's VRAM-first order.
// An MV map loads its pictures before it makes the canvases it redraws every
// frame, so VRAM-first for everything left those canvases in slow memory.
// ux0:/data/runtime_vram_first_all.flag restores VRAM-first for everything.
static bool picturesPreferRam() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_vram_first_all.flag") ? 0 : 1;
        cbLog("[gpu-tex] pictures prefer RAM: %s\n", on ? "on" : "off");
    }
    return on == 1;
}

static bool picturesPreferRamWithHeadroom(size_t incomingBytes) {
    if (!picturesPreferRam()) return false;
    static constexpr size_t kRamHeadroom = 4u << 20;
    return vglMemFree(VGL_MEM_RAM) >= incomingBytes + kRamHeadroom;
}

static GpuCanvas *ensureTexture(dom::Canvas *c) {
    GpuCanvas &g = g_canvases[c];
    // Decoded images and preferCpu canvases (CPU-drawn window skins/UI that are
    // never FBO render targets) prefer cached VGL_MEM_RAM: CPU uploads avoid
    // uncached VRAM writes and VRAM stays free for render targets and tilesets.
    const bool isImage = g.imageCopy || g_decoded.count(c) != 0;
    const size_t estBytes = (size_t)std::max(1, c->width) * std::max(1, c->height) *
                            tex16::bytesPerPixel(desiredTexFmt(c, g));
    const bool preferRam = !g.texture && (isImage || c->preferCpu) &&
                           picturesPreferRamWithHeadroom(estBytes);
    if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
    const bool ok = allocateTexture(c, g);
    if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
    if (!ok) return nullptr;
    return &g;
}

// Tiny canvases never get a GXM render target. The pinned vitaGL's render-target
// bookkeeping overruns its pool for tiny targets and faults the GPU; that was
// worked around per-op (fillRect/clearRect/drawImage), which left fillPath,
// strokePath and drawText free to smuggle a tiny canvas into the pool -- the
// observed crash when a game opened its first map: a 9x9 target was created and
// the next draw took a data abort at a mapped-region boundary. The rule now
// lives at the single choke point every op goes through.
static const int64_t kMinGpuTargetPixels = 262144; // 512x512 of pixel area

static GpuCanvas *ensureTarget(dom::Canvas *c) {
    if (c->preferCpu) return nullptr;
    if ((int64_t)c->width * c->height < kMinGpuTargetPixels) {
        static std::set<const dom::Canvas *> logged;
        if (logged.insert(c).second)
            cbLog("[gpu-canvas] tiny target %dx%d -> software path for this canvas\n",
                  c->width, c->height);
        return nullptr;
    }
    GpuCanvas &g = g_canvases[c];
    // Corruption guard: fields holding float bit patterns (1.0f = 1065353216,
    // -1.0f = -1082130432) make every access look like a size change, causing
    // a resize/retire/realloc storm that exhausts vitaGL and faults SceGxm.
    // Log the culprit and reset the entry to break the cycle.
    if (g.width < 0 || g.height < 0 || g.width > 8192 || g.height > 8192) {
        cbLog("[gpu-canvas] CORRUPT entry c=%p w=%d h=%d tex=%u fb=%u -> reset\n",
              (void *)c, g.width, g.height,
              (unsigned)g.texture, (unsigned)g.framebuffer);
        g = {};
    }
    if (!allocateFramebuffer(c, g)) return nullptr;
    return &g;
}

static bool descaleCanvas(dom::Canvas *c, GpuCanvas &g) {
    g_noScale.insert(c);
    const bool hadFb = g.framebuffer != 0;
    const bool cpuValid = g.cpuValid;
    const bool encoded = g.deflatedIsEncoded;
    std::vector<uint8_t> zip;
    zip.swap(g.deflated);
    if (++g_descaled <= 24 || (g_descaled % 64) == 0)
        cbLog("[gpu-scale] full size again c=%p %dx%d (CPU contents) n=%llu\n", (void *)c,
              c->width, c->height, (unsigned long long)g_descaled);
    retireGpuCanvas(g);
    g.deflated.swap(zip);
    g.deflatedIsEncoded = encoded;
    g.cpuValid = cpuValid;
    g.gpuValid = false;
    return hadFb ? allocateFramebuffer(c, g) : allocateTexture(c, g);
}

static bool uploadCpu(dom::Canvas *c, GpuCanvas &g) {
    g.lastUseOp = ++g_opCounter;
    const uint32_t prevSampleFrame = g.lastSampleFrame;
    const uint32_t nowFrame = vglGetFrameNumber();
    g.lastSampleFrame = nowFrame;
    // Periodic sweep, checked before the gpuValid fast path (the old `% 256`
    // test sat after the return and most calls never reached it).
    if (g_opCounter >= g_nextSweepOp) {
        g_nextSweepOp = g_opCounter + 256;
        sweepIdleEvictions(c);
    }
    if (g.gpuValid) return true;
    const size_t count = (size_t)c->width * c->height;
    if (g.imageCopy && g.cpuValid && c->pixels.size() < count && !g.deflated.empty()) {
        // A dropped image texture: rebuild it from the compressed copy, which
        // stays as it is (no re-deflate), and let the pixels go again.
        // The texture may have been allocated at render scale (a deferred
        // image gets its texture only when first drawn). The full-size
        // pixels must never go into a smaller texture: vitaGL does not check,
        // and the overflow corrupted the game heap (Felvidek map 6, 2400x2400
        // collision map into an 1814x1814 texture -> data abort in free()).
        if ((g.texW && (g.texW != c->width || g.texH != c->height)) &&
            !descaleCanvas(c, g)) return false;
        if (!g.texture || texWidth(g) != c->width || texHeight(g) != c->height) {
            cbLog("[gpu-tex] restore-image size mismatch c=%p canvas=%dx%d tex=%dx%d: refused\n",
                  (void *)c, c->width, c->height, texWidth(g), texHeight(g));
            return false;
        }
        if (!restorePixelsFromDeflated(c, g)) return false;
        glBindTexture(GL_TEXTURE_2D, g.texture);
        if (g.texFmt != tex16::kRgba8) {
            // Pack in place: the inflated pixels are thrown away right after.
            const uint64_t t0 = tex16NowUs();
            uint8_t *raw = reinterpret_cast<uint8_t *>(c->pixels.data());
            tex16::pack(raw, raw, c->width, c->height, 0, g.texFmt);
            g_tex16LastPackUs = tex16NowUs() - t0;
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->width, c->height,
                            tex16GlFormat(g.texFmt), tex16GlType(g.texFmt), raw);
            noteTex16Upload(c, g.texFmt, tex16NowUs() - t0, "restore");
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->width, c->height,
                            GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
        }
        std::vector<dom::RGBA>().swap(c->pixels);
        if (glGetError() != GL_NO_ERROR) return false;
        g.gpuValid = true;
        ++g_imageTexturesRestored;
        if (g_imageTexturesRestored <= 32 || (g_imageTexturesRestored % 64) == 0)
            cbLog("[gpu-tex] restore-image c=%p %dx%d n=%llu\n", (void *)c,
                  c->width, c->height, (unsigned long long)g_imageTexturesRestored);
        return true;
    }
    const bool blank = g.cpuValid && c->pixels.size() < count && g.deflated.empty() &&
                       g_blank.count(c) != 0;
    if (!g.imageCopy && g.cpuValid && c->pixels.size() < count && !g.deflated.empty()) {
        if (!restorePixelsFromDeflated(c, g)) return false;
        std::vector<uint8_t>().swap(g.deflated);
        g.deflatedIsEncoded = false;
    }
    if (!g.cpuValid || (c->pixels.size() < count && !blank))
        return false;
    // Real CPU contents for a scaled texture: the canvas is full size from
    // now on, so repeated CPU edits never lose detail.
    if (g.texW && !blank && !descaleCanvas(c, g)) return false;

    if (g.framebuffer && g.framebuffer == g_boundFb) unbindTarget();
    glBindTexture(GL_TEXTURE_2D, g.texture);
    const void *previousData = vglGetTexDataPointer(GL_TEXTURE_2D);
    if (blank) {
        if (!g.freshlyZeroed && !uploadZeros(texWidth(g), texHeight(g), g.texFmt)) return false;
        g.freshlyZeroed = false;
        g_blank.erase(c);
        if (++g_blankFills <= 16 || (g_blankFills % 128) == 0)
            cbLog("[gpu-canvas] blank fill %dx%d fb=%u n=%llu\n", c->width, c->height,
                  (unsigned)g.framebuffer, (unsigned long long)g_blankFills);
    } else if (g.texFmt != tex16::kRgba8) {
        g.freshlyZeroed = false;
        const uint64_t t0 = tex16NowUs();
        if (!upload16(c, g.texFmt)) return false;
        noteTex16Upload(c, g.texFmt, tex16NowUs() - t0, "upload");
    } else if (!g.framebuffer && !g.texW &&
               ((prevSampleFrame != 0 && (nowFrame - prevSampleFrame) <= 3u) ||
                (c->preferCpu && g.mem != 'R'))) {
        // Full-texture replacement via glTexImage2D defers freeing the old
        // in-flight storage instead of _glTexSubImage2D's rename-copy out of
        // uncached VRAM, and migrates preferCpu canvases to cached VGL_MEM_RAM.
        g.freshlyZeroed = false;
        const size_t bytes = (size_t)c->width * c->height * 4u;
        const bool preferRam = (g.mem == 'R' || c->preferCpu) &&
                               picturesPreferRamWithHeadroom(bytes);
        if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c->width, c->height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
        if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
        if (glGetError() != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D))
            return false;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (preferRam) g.mem = 'R';
    } else {
        g.freshlyZeroed = false;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->width, c->height,
                        GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
        if (glGetError() != GL_NO_ERROR) return false;
    }

    // vitaGL renames recently sampled texture storage on upload. Its FBO
    // caches the old color-surface address, which is queued for GC. Refresh
    // the attachment before another draw can write into that retired block.
    if (g.framebuffer && previousData != vglGetTexDataPointer(GL_TEXTURE_2D)) {
        unbindTarget();
        glBindFramebuffer(GL_FRAMEBUFFER, g.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, g.texture, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFb = 0;
        if (glGetError() != GL_NO_ERROR) return false;
    }

    g.gpuValid = true;
    if (!blank && !g_inAsyncCmd) evictCpuBacking(c, g, "upload");
    return true;
}

// Render-target changes between draws. Each one ends a GPU scene, which
// stores the whole old target and loads the whole new one.
static unsigned g_targetSwitches = 0;
// Pixels each kind of GPU op covers (diagnostics: where GPU time goes).
// GPU skip test (diagnostics only): ops of these kinds are dropped.
// 1 = gradient fills, 2 = solid fills, 4 = image draws, 8 = clears.
static unsigned g_gpuSkipMask = 0;
static double g_areaDraw = 0, g_areaFill = 0, g_areaGrad = 0, g_areaClear = 0;
static double quadArea(const float *p, const dom::Canvas *c) {
    // p = 4 corners (x0,y0, x1,y0, x0,y1, x1,y1) after transform: a parallelogram.
    const double a = std::fabs((double)(p[2] - p[0]) * (p[5] - p[1]) -
                               (double)(p[3] - p[1]) * (p[4] - p[0]));
    return std::min(a, (double)c->width * c->height);
}
static GLuint g_lastTargetFb = 0;

static bool beginTarget(dom::Canvas *c, GpuCanvas &g, bool discardContents = false) {
    if (g.framebuffer != g_lastTargetFb) { ++g_targetSwitches; g_lastTargetFb = g.framebuffer; }
    g.lastUseOp = ++g_opCounter;
    g.isSolid = false;
    g.freshlyZeroed = false;
    if (!g_inClear) g_empty.erase(c);   // drawn into: may hold content now
    // A full clear replaces every pixel. Uploading its old CPU contents first
    // needlessly renames recently sampled texture storage in vitaGL, requiring
    // another full-size allocation while the old storage is still in flight.
    if (!discardContents && !uploadCpu(c, g)) return false;
    g.imageCopy = false;   // drawn into: the CPU copy no longer matches

    if (g_boundFb != g.framebuffer) {
        glBindFramebuffer(GL_FRAMEBUFFER, g.framebuffer);
        g_boundFb = g.framebuffer;
    }
    glViewport(0, 0, texWidth(g), texHeight(g));
    g_targetSX = c->width > 0 ? (float)texWidth(g) / c->width : 1.f;
    g_targetSY = c->height > 0 ? (float)texHeight(g) / c->height : 1.f;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    return true;
}

static void endTarget(dom::Canvas *c, GpuCanvas &g) {
    g_blank.erase(c);
    glDisable(GL_SCISSOR_TEST);
    // Keep g_boundFb open across consecutive ops on the same canvas so PowerVR
    // SGX543 keeps the render target in on-chip tile memory (1 GXM scene per
    // target per frame instead of 8-15 flush/reload cycles). Target switches,
    // readbacks, CPU uploads to this FBO, retirement, and screen presentation
    // all call unbindTarget() or bind another FBO before touching it.
    g.gpuValid = true;
    g.cpuValid = false;
    // Only the GPU contains the new draw. A pre-draw snapshot would erase it
    // on a later CPU fallback. Release stale copies and read back when needed.
    std::vector<uint8_t>().swap(g.deflated);
    g.deflatedIsEncoded = false;
    std::vector<dom::RGBA>().swap(c->pixels);
    c->dirty = true;
}

static bool applyBlend(dom::Gco gco) {
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    switch (gco) {
    case dom::Gco::SOURCE_OVER:
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        return true;
    case dom::Gco::LIGHTER:
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE);
        return true;
    default:
        return false;
    }
}

static bool applyImageBlend(dom::Gco gco, bool &premultiplyRgb, bool premultiplied = false) {
    // For source-over and additive sprites, a premultiplied texture can
    // reach the blend unit directly. Other supported image modes already
    // consume premultiplied RGB or ignore source RGB (destination-in).
    if (premultiplied && (gco == dom::Gco::SOURCE_OVER || gco == dom::Gco::LIGHTER)) {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, gco == dom::Gco::SOURCE_OVER ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE);
        premultiplyRgb = true;
        return true;
    }
    premultiplyRgb = false;
    if (applyBlend(gco)) return true;

    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    switch (gco) {
    case dom::Gco::COPY:
        premultiplyRgb = true;
        glDisable(GL_BLEND);
        return true;
    case dom::Gco::SOURCE_ATOP:
        premultiplyRgb = true;
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ZERO, GL_ONE);
        return true;
    case dom::Gco::DESTINATION_IN:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ZERO, GL_SRC_ALPHA,
                            GL_ZERO, GL_SRC_ALPHA);
        return true;
    case dom::Gco::MULTIPLY:
        // CPU reference: dst * (src * alpha + 1 - alpha).
        // Premultiply source RGB in the shader, then:
        // src*alpha*dst + dst*(1-alpha).
        premultiplyRgb = true;
        glBlendFuncSeparate(GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        return true;
    case dom::Gco::SCREEN:
        // screen(dst, src*alpha) = src*alpha + dst*(1-src*alpha).
        premultiplyRgb = true;
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        return true;
    default:
        return false;
    }
}

static bool applySolidBlend(const dom::CanvasStyle &s,
                            bool &premultiplyRgb) {
    premultiplyRgb = false;
    if (applyBlend(s.gco)) return true;

    switch (s.gco) {
    case dom::Gco::COPY:
        premultiplyRgb = true;
        glDisable(GL_BLEND);
        return true;
    case dom::Gco::SOURCE_ATOP:
        premultiplyRgb = true;
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ZERO, GL_ONE);
        return true;
    case dom::Gco::DARKEN:
        if (!s.hasGradientFill && !s.hasPatternFill &&
            s.fillA == 255 && s.globalAlpha >= 0.999f) {
            glEnable(GL_BLEND);
            glBlendEquationSeparate(GL_MIN, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            return true;
        }
        return false;
    case dom::Gco::DIFFERENCE:
        // Opaque white only (MV's ToneSprite: negative screen tones are
        // difference-white, lighter, difference-white). On premultiplied
        // pixels the CSS result is 1 - dst for any destination alpha, and
        // the alpha becomes 1: one blend, no CPU readback of the screen.
        if (!s.hasGradientFill && !s.hasPatternFill && s.fillA == 255 &&
            s.fillR == 255 && s.fillG == 255 && s.fillB == 255 &&
            s.globalAlpha >= 0.999f) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFuncSeparate(GL_ONE_MINUS_DST_COLOR, GL_ZERO, GL_ONE, GL_ZERO);
            return true;
        }
        return false;
    case dom::Gco::SUBTRACT:
        // Single-pass negative screen tone (max(0, dst.rgb - src.rgb), alpha=1).
        if (!s.hasGradientFill && !s.hasPatternFill && s.fillA == 255 &&
            s.globalAlpha >= 0.999f) {
            glEnable(GL_BLEND);
            glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE);
            return true;
        }
        return false;
    default:
        return false;
    }
}

// A canvas-space edge on a scaled target, rounded the way the GPU fills
// pixels (a pixel belongs to a rect when its centre is inside), so clears and
// clips line up exactly with what draws of the same rect cover.
static inline int scaledEdge(float v, float scale) {
    return (int)std::floor(v * scale + 0.5f);
}

static const dom::CanvasStyle *g_styleOverride = nullptr;
static inline const dom::CanvasStyle &styleOf(const dom::Canvas *c) {
    return g_styleOverride ? *g_styleOverride : c->state;
}
struct ScopedStyleOverride {
    const dom::CanvasStyle *prev;
    explicit ScopedStyleOverride(const dom::CanvasStyle *s) : prev(g_styleOverride) {
        g_styleOverride = s;
    }
    ~ScopedStyleOverride() { g_styleOverride = prev; }
};

static void applyClip(const dom::Canvas *c) {
    const dom::CanvasStyle &s = styleOf(c);
    if (!s.clipping) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }

    int x0 = std::max(0, (int)std::floor(s.clipX));
    int y0 = std::max(0, (int)std::floor(s.clipY));
    int x1 = std::min(c->width, (int)std::ceil(s.clipX + s.clipW));
    int y1 = std::min(c->height, (int)std::ceil(s.clipY + s.clipH));
    if (g_targetSX != 1.f || g_targetSY != 1.f) {
        x0 = scaledEdge(x0, g_targetSX);
        x1 = scaledEdge(x1, g_targetSX);
        y0 = scaledEdge(y0, g_targetSY);
        y1 = scaledEdge(y1, g_targetSY);
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0));
}

static void transformPoint(const dom::CanvasStyle &s, float x, float y,
                           float &outX, float &outY) {
    if (!s.hasTransform) {
        outX = x;
        outY = y;
        return;
    }
    outX = s.m00 * x + s.m10 * y + s.m02;
    outY = s.m01 * x + s.m11 * y + s.m12;
}

struct PathPoint {
    float x = 0, y = 0;
};

static float pathCross(const PathPoint &a, const PathPoint &b,
                       const PathPoint &c) {
    return (b.x - a.x) * (c.y - a.y) -
           (b.y - a.y) * (c.x - a.x);
}

static bool samePoint(const PathPoint &a, const PathPoint &b) {
    return std::fabs(a.x - b.x) < 1e-4f &&
           std::fabs(a.y - b.y) < 1e-4f;
}

static bool pointInTriangle(const PathPoint &p, const PathPoint &a,
                            const PathPoint &b, const PathPoint &c) {
    const float c1 = pathCross(a, b, p);
    const float c2 = pathCross(b, c, p);
    const float c3 = pathCross(c, a, p);
    const bool hasNeg = c1 < -1e-5f || c2 < -1e-5f || c3 < -1e-5f;
    const bool hasPos = c1 >  1e-5f || c2 >  1e-5f || c3 >  1e-5f;
    return !(hasNeg && hasPos);
}

enum class Tri { Ok, Empty, Failed };

// A fan from points[0] is exact when every fan triangle turns the same way
// (convex shapes, and pie slices drawn as moveTo(centre) + arc).
static bool fanTriangulate(const dom::CanvasStyle &s, const std::vector<PathPoint> &points,
                           std::vector<float> &outVerts) {
    int sign = 0;
    for (size_t i = 1; i + 1 < points.size(); ++i) {
        const float cr = pathCross(points[0], points[i], points[i + 1]);
        if (std::fabs(cr) < 1e-5f) continue;
        const int sg = cr > 0 ? 1 : -1;
        if (sign && sg != sign) return false;
        sign = sg;
    }
    if (!sign) return false;
    float ax, ay;
    transformPoint(s, points[0].x, points[0].y, ax, ay);
    for (size_t i = 1; i + 1 < points.size(); ++i) {
        float bx, by, cx, cy;
        transformPoint(s, points[i].x, points[i].y, bx, by);
        transformPoint(s, points[i + 1].x, points[i + 1].y, cx, cy);
        outVerts.insert(outVerts.end(), {ax, ay, bx, by, cx, cy});
    }
    return true;
}

// Triangles for sub-path points [begin, end), appended to outVerts.
static Tri triangulateSubpath(const dom::CanvasStyle &s, size_t begin, size_t end,
                              std::vector<float> &outVerts) {
    std::vector<PathPoint> points;
    points.reserve(end - begin);
    for (size_t i = begin; i < end; ++i) {
        PathPoint p{s.pathX[i], s.pathY[i]};
        if (!points.empty() && samePoint(points.back(), p)) continue;
        points.push_back(p);
    }
    if (points.size() > 2 && samePoint(points.front(), points.back()))
        points.pop_back();
    if (points.size() < 3) return Tri::Empty;
    const size_t startSize = outVerts.size();

    float area2 = 0.0f;
    for (size_t i = 0; i < points.size(); ++i) {
        const PathPoint &a = points[i];
        const PathPoint &z = points[(i + 1) % points.size()];
        area2 += a.x * z.y - z.x * a.y;
    }
    if (std::fabs(area2) < 1e-5f) return Tri::Empty;
    const bool ccw = area2 > 0.0f;

    std::vector<int> indices(points.size());
    for (size_t i = 0; i < points.size(); ++i) indices[i] = (int)i;

    outVerts.reserve(startSize + (points.size() - 2) * 6);
    int guard = 0;
    while (indices.size() > 3 && guard++ < 4096) {
        bool clipped = false;
        for (size_t i = 0; i < indices.size(); ++i) {
            const int ia = indices[(i + indices.size() - 1) % indices.size()];
            const int ib = indices[i];
            const int ic = indices[(i + 1) % indices.size()];
            const PathPoint &a = points[ia];
            const PathPoint &bb = points[ib];
            const PathPoint &cc = points[ic];

            const float cross = pathCross(a, bb, cc);
            if (ccw ? cross <= 1e-5f : cross >= -1e-5f)
                continue;

            bool contains = false;
            for (int idx : indices) {
                if (idx == ia || idx == ib || idx == ic) continue;
                if (pointInTriangle(points[idx], a, bb, cc)) {
                    contains = true;
                    break;
                }
            }
            if (contains) continue;

            float ax, ay, bx, by, cx, cy;
            transformPoint(s, a.x, a.y, ax, ay);
            transformPoint(s, bb.x, bb.y, bx, by);
            transformPoint(s, cc.x, cc.y, cx, cy);
            outVerts.insert(outVerts.end(), {ax, ay, bx, by, cx, cy});
            indices.erase(indices.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped) {
            outVerts.resize(startSize);
            return fanTriangulate(s, points, outVerts) ? Tri::Ok : Tri::Failed;
        }
    }

    if (indices.size() == 3) {
        const PathPoint &a = points[indices[0]];
        const PathPoint &bb = points[indices[1]];
        const PathPoint &cc = points[indices[2]];
        float ax, ay, bx, by, cx, cy;
        transformPoint(s, a.x, a.y, ax, ay);
        transformPoint(s, bb.x, bb.y, bx, by);
        transformPoint(s, cc.x, cc.y, cx, cy);
        outVerts.insert(outVerts.end(), {ax, ay, bx, by, cx, cy});
    }
    return outVerts.size() > startSize ? Tri::Ok : Tri::Empty;
}

// Every sub-path as triangles. Separate sub-paths are drawn as a union, which
// is right unless they overlap (holes, even-odd): those go to the CPU fill.
static bool triangulatePath(const dom::CanvasStyle &s,
                            std::vector<float> &outVerts) {
    outVerts.clear();
    const size_t count = canvas2d::subpathCount(s);
    struct Box { float x0, y0, x1, y1; };
    std::vector<Box> boxes;
    for (size_t i = 0; i < count; ++i) {
        size_t b, e;
        bool closed;
        canvas2d::subpathRange(s, i, b, e, closed);
        if (e - b < 3) continue;
        Box box{s.pathX[b], s.pathY[b], s.pathX[b], s.pathY[b]};
        for (size_t k = b + 1; k < e; ++k) {
            box.x0 = std::min(box.x0, s.pathX[k]);
            box.x1 = std::max(box.x1, s.pathX[k]);
            box.y0 = std::min(box.y0, s.pathY[k]);
            box.y1 = std::max(box.y1, s.pathY[k]);
        }
        for (const Box &o : boxes)
            if (box.x0 < o.x1 && o.x0 < box.x1 && box.y0 < o.y1 && o.y0 < box.y1)
                return false;
        boxes.push_back(box);
        if (triangulateSubpath(s, b, e, outVerts) == Tri::Failed) return false;
    }
    if (outVerts.size() > 65536u * 6u) {
        cbLog("[canvas] path fill refused: %u floats exceeds the sanity cap\n",
              (unsigned)outVerts.size());
        return false;
    }
    return !outVerts.empty();
}


// vitaGL copies client vertex arrays through bounded internal buffers, so a
// single draw call with an unbounded vertex count can overrun them. Observed on
// hardware as a data abort from inside _glDrawArrays_CustomShadersIMPL. Every
// submission is batched: the driver never sees more than kMaxVertsPerDraw
// vertices at once, whole triangles only.
static const GLsizei kMaxVertsPerDraw = 512;
static GLsizei batchOf(GLsizei remaining) {
    GLsizei b = remaining;
    if (b > kMaxVertsPerDraw) b = kMaxVertsPerDraw;
    b -= b % 3;
    return b;
}


// Small-target draw tracing: a tiny canvas dying right after its render target
// is created gives no clue which operation killed it, so every draw op on a
// small canvas is logged. Filtered to keep the log readable.
static void logSmallOp(const char *op, dom::Canvas *c, int detail) {
    if (c->width <= 64) {
        cbLog("[gpu-draw] %s canvas=%p %dx%d detail=%d\n", op, (void *)c,
              c->width, c->height, detail);
        return;
    }
    if (c->height <= 64)
        cbLog("[gpu-draw] %s canvas=%p %dx%d detail=%d\n", op, (void *)c,
              c->width, c->height, detail);
}

static void drawPositionTriangles(const Program &program,
                                  const std::vector<float> &verts) {
    if (verts.empty()) return;
    glEnableVertexAttribArray(program.pos);
    // All canvas programs share canvas_v, which also reads aUV. Solid and
    // gradient fills give no UVs, so a still-enabled aUV array would make
    // vitaGL copy count * stride bytes from the last textured draw's pointer,
    // often a small stack array that is long gone. On the render thread's
    // short stack that read ran off the top (data abort in memcpy, Trench
    // Face battle 4). The fragment shaders ignore the UV, so turn it off.
    if (program.uv >= 0) glDisableVertexAttribArray(program.uv);
    const size_t total = verts.size() / 2;
    if (total > (size_t)kMaxVertsPerDraw)
        cbLog("[gpu-canvas] batching %u vertices for a path fill\n", (unsigned)total);
    size_t done = 0;
    while (done < total) {
        GLsizei b = batchOf((GLsizei)(total - done));
        if (b <= 0) break;
        glVertexAttribPointer(program.pos, 2, GL_FLOAT, GL_FALSE,
                              2 * sizeof(float), verts.data() + done * 2);
        glDrawArrays(GL_TRIANGLES, 0, b);
        done += (size_t)b;
    }
}

static void drawVertices(const Program &program, const float *verts,
                         int strideFloats) {
    glEnableVertexAttribArray(program.pos);
    glVertexAttribPointer(program.pos, 2, GL_FLOAT, GL_FALSE,
                          strideFloats * sizeof(float), verts);
    if (program.uv >= 0) {
        glEnableVertexAttribArray(program.uv);
        glVertexAttribPointer(program.uv, 2, GL_FLOAT, GL_FALSE,
                              strideFloats * sizeof(float), verts + 2);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static GLuint ensureTextAtlas(const canvas2d::TextRun &run) {
    if (!run.atlasPixels || run.atlasWidth <= 0 || run.atlasHeight <= 0)
        return 0;

    AtlasTexture &atlas = g_textAtlases[run.atlasPixels];
    if (atlas.texture && atlas.width == run.atlasWidth &&
        atlas.height == run.atlasHeight) {
        if (atlas.version == run.atlasVersion) return atlas.texture;
        glBindTexture(GL_TEXTURE_2D, atlas.texture);
        if (run.atlasVersion == atlas.version + 1 && run.dirtyY1 > run.dirtyY0) {
            // New glyphs only: upload the rows they landed in.
            const int y0 = std::max(0, run.dirtyY0), y1 = std::min(run.atlasHeight, run.dirtyY1);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, run.atlasWidth, y1 - y0,
                            GL_ALPHA, GL_UNSIGNED_BYTE, run.atlasPixels + (size_t)y0 * run.atlasWidth);
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, run.atlasWidth, run.atlasHeight,
                            GL_ALPHA, GL_UNSIGNED_BYTE, run.atlasPixels);
        }
        atlas.version = run.atlasVersion;
        return atlas.texture;
    }

    if (atlas.texture) glDeleteTextures(1, &atlas.texture);
    atlas = {};
    glGenTextures(1, &atlas.texture);
    glBindTexture(GL_TEXTURE_2D, atlas.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA,
                 run.atlasWidth, run.atlasHeight, 0,
                 GL_ALPHA, GL_UNSIGNED_BYTE, run.atlasPixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    atlas.width = run.atlasWidth;
    atlas.height = run.atlasHeight;
    atlas.version = run.atlasVersion;
    return atlas.texture;
}

static GLuint g_radialFalloffTex = 0;

// Lazily allocated scratch FBO for in-place GPU screen desaturation / tone
// (ToneSprite with gray > 0, or globalCompositeOperation = 'saturation').
static GLuint g_toneScratchTex = 0;
static GLuint g_toneScratchFb = 0;
static int g_toneScratchW = 0;
static int g_toneScratchH = 0;
static uint32_t g_toneScratchLastFrame = 0;

static void releaseToneScratch() {
    if (g_toneScratchFb) {
        unbindTarget();
        glDeleteFramebuffers(1, &g_toneScratchFb);
        g_toneScratchFb = 0;
    }
    if (g_toneScratchTex) {
        glDeleteTextures(1, &g_toneScratchTex);
        g_toneScratchTex = 0;
    }
    g_toneScratchW = 0;
    g_toneScratchH = 0;
}

static bool ensureToneScratch(int tw, int th) {
    if (tw <= 0 || th <= 0) return false;
    if (g_toneScratchFb && g_toneScratchTex &&
        g_toneScratchW == tw && g_toneScratchH == th) {
        g_toneScratchLastFrame = vglGetFrameNumber();
        return true;
    }
    releaseToneScratch();
    glGenTextures(1, &g_toneScratchTex);
    if (!g_toneScratchTex) return false;
    glBindTexture(GL_TEXTURE_2D, g_toneScratchTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    if (glGetError() != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D)) {
        releaseToneScratch();
        return false;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &g_toneScratchFb);
    if (!g_toneScratchFb) {
        releaseToneScratch();
        return false;
    }
    unbindTarget();
    glBindFramebuffer(GL_FRAMEBUFFER, g_toneScratchFb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, g_toneScratchTex, 0);
    const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_boundFb = 0;
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        releaseToneScratch();
        return false;
    }
    g_toneScratchW = tw;
    g_toneScratchH = th;
    g_toneScratchLastFrame = vglGetFrameNumber();
    cbLog("[gpu-canvas] tone scratch FBO ready %dx%d\n", tw, th);
    return true;
}

static GLuint ensureRadialFalloffTex() {
    if (g_radialFalloffTex) return g_radialFalloffTex;
    static constexpr int kSz = 128;
    std::vector<uint8_t> px((size_t)kSz * kSz * 4);
    const float inv = 1.0f / (float)kSz;
    for (int y = 0; y < kSz; ++y) {
        const float dy = ((y + 0.5f) * inv - 0.5f) * 2.0f;
        for (int x = 0; x < kSz; ++x) {
            const float dx = ((x + 0.5f) * inv - 0.5f) * 2.0f;
            const float d = std::sqrt(dx * dx + dy * dy);
            const float v = d >= 1.0f ? 0.0f : (1.0f - d);
            const uint8_t b = (uint8_t)(v * 255.0f + 0.5f);
            const size_t off = ((size_t)y * kSz + x) * 4;
            px[off + 0] = b;
            px[off + 1] = b;
            px[off + 2] = b;
            px[off + 3] = 255;
        }
    }
    glGenTextures(1, &g_radialFalloffTex);
    if (!g_radialFalloffTex) return 0;
    glBindTexture(GL_TEXTURE_2D, g_radialFalloffTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kSz, kSz, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    if (glGetError() != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D)) {
        glDeleteTextures(1, &g_radialFalloffTex);
        g_radialFalloffTex = 0;
        return 0;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return g_radialFalloffTex;
}

static bool frameEvictEnabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_no_frame_evict.flag") ? 0 : 1;
        cbLog("[gpu-tex] frame-boundary idle image eviction: %s\n", on ? "on" : "off");
    }
    return on == 1;
}

// Safe between-frames eviction: runs after vglSwapBuffers() when g_boundFb == 0
// (no GXM render target scene is open) and uses retireTextureOnly() so deleted
// textures wait the full kTextureQuarantineFrames before glDeleteTextures().
static uint64_t g_frameEvictedCount = 0;
static uint64_t g_frameEvictedBytes = 0;
static uint64_t g_frameDemotedCount = 0;
static uint64_t g_frameDemotedBytes = 0;

// Move an idle VRAM image texture into VGL_MEM_RAM (linear memcpy of the
// already-packed 16/32-bit pixels) instead of destroying it. Keeps map
// tilesets GPU-valid across battles/menus so returning to the map never
// triggers 400-966 ms PNG re-decode stalls. Only used for width%8==0 linear
// textures where vitaGL's row stride has zero padding.
static bool demoteVramImageToRam(GpuCanvas &g, bool &finishedGpu) {
    if (!g.texture || !g.imageCopy || g.framebuffer || !g.tiles.empty() ||
        !g.gpuValid || g.mem != 'V')
        return false;
    const int tw = texWidth(g), th = texHeight(g);
    if (tw <= 0 || th <= 0 || (tw & 7) != 0) return false;
    const size_t bytes = (size_t)tw * (size_t)th * tex16::bytesPerPixel(g.texFmt);
    if (vglMemFree(VGL_MEM_RAM) < bytes + (2u << 20)) return false;

    glBindTexture(GL_TEXTURE_2D, g.texture);
    const void *srcPtr = vglGetTexDataPointer(GL_TEXTURE_2D);
    if (!srcPtr) return false;

    GLuint newTex = 0;
    glGenTextures(1, &newTex);
    if (!newTex) return false;
    const size_t ramBefore = vglMemFree(VGL_MEM_RAM);
    const size_t slowBefore = vglMemFree(VGL_MEM_SLOW);
    const size_t vramBefore = vglMemFree(VGL_MEM_VRAM);
    glBindTexture(GL_TEXTURE_2D, newTex);
    vglHrpgTexturesPreferRam(GL_TRUE);
    const GLenum glFmt = tex16GlFormat(g.texFmt);
    const GLenum glType = tex16GlType(g.texFmt);
    glTexImage2D(GL_TEXTURE_2D, 0, glFmt, tw, th, 0, glFmt, glType, nullptr);
    vglHrpgTexturesPreferRam(GL_FALSE);
    void *dstPtr = vglGetTexDataPointer(GL_TEXTURE_2D);
    const size_t half = bytes / 2;
    const size_t ramAfter = vglMemFree(VGL_MEM_RAM);
    const size_t slowAfter = vglMemFree(VGL_MEM_SLOW);
    const size_t vramAfter = vglMemFree(VGL_MEM_VRAM);
    const char dstMem = (ramBefore >= ramAfter + half) ? 'R'
                      : (slowBefore >= slowAfter + half) ? 'S'
                      : (vramBefore >= vramAfter + half) ? 'V'
                      : '?';
    if (glGetError() != GL_NO_ERROR || !dstPtr || (dstMem != 'R' && dstMem != 'S')) {
        glDeleteTextures(1, &newTex);
        return false;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    if (!finishedGpu) {
        unbindTarget();
        glFinish();
        finishedGpu = true;
    }
    std::memcpy(dstPtr, srcPtr, bytes);

    RetiredGpuCanvas retired;
    retired.gpu.texture = g.texture;
    retired.gpu.width = g.width;
    retired.gpu.height = g.height;
    retired.gpu.texW = g.texW;
    retired.gpu.texH = g.texH;
    retired.gpu.texFmt = g.texFmt;
    retired.frame = vglGetFrameNumber();
    retired.framebufferReleased = true;
    retired.noReuse = true;
    g_retiredCanvases.push_back(retired);

    g.texture = newTex;
    g.mem = dstMem;
    return true;
}
static uint64_t g_tiledEvicted = 0, g_tiledDeferred = 0, g_retiled = 0;
// Same size rule as the JS-side tiled decode (kTiledImageMinBytes in jsbridge.cpp).
static constexpr uint64_t kRetileMinBytes = 4u << 20;

static canvas2d::PendingTiles pendingTiles;

// Post-swap probe: the render thread's after-frame work (eviction check,
// VRAM moves, telemetry). Logged only when it takes 8 ms or more.
static uint64_t g_psEvictUs = 0, g_psEvictMemUs = 0, g_psMoveUs = 0,
                g_psTelMemUs = 0, g_psTelStatsUs = 0;

static void evictIdleImagesAtFrameBoundaryImpl() {
    pendingTiles.expire(vglGetFrameNumber());
    collectRetired();
    if (!frameEvictEnabled()) return;
    const uint32_t now = vglGetFrameNumber();
    // Avoid walking vitaGL mspace heaps (vglMemFree x4) on every 60 Hz frame:
    // check every 30 frames (~0.5 s) normally, or every 5 frames when textures
    // have already spilled into the 256 MB game heap so burst loads (e.g.
    // animated full-screen title/CG frames) stay bounded before OOM.
    static uint32_t s_lastCheckFrame = 0;
    if (now - s_lastCheckFrame < 30u) return;
    s_lastCheckFrame = now;
    const uint64_t tMem0 = tex16NowUs();
    const size_t vramFree = vglMemFree(VGL_MEM_VRAM);
    const uint64_t pFree = poolFree();
    g_psEvictMemUs += tex16NowUs() - tMem0;
    uint64_t imageBytes = 0;
    for (const auto &entry : g_canvases) {
        const GpuCanvas &g = entry.second;
        if ((g.imageCopy && g.texture && !g.framebuffer && g.tiles.empty()) ||
            (!g.tiles.empty() && g.gpuValid && !g.framebuffer))
            imageBytes += gpuBytes(g);   // tiled pictures too (Saihate: 55 x 2.3 MB)
    }
    static constexpr size_t kVramTargetFree = 8u << 20;
    static constexpr uint64_t kImageSoftCap = 64ull << 20;
    static constexpr uint64_t kImageHardCap = 96ull << 20;
    static constexpr uint64_t kPoolLowCap = 12ull << 20;
    const bool vramTight = vramFree < kVramTargetFree;
    const bool overCap = imageBytes > kImageSoftCap;
    const bool severeOverCap = imageBytes > kImageHardCap;
    const bool heapSpill = g_texturesInGameHeap > 0 && pFree < kPoolLowCap;
    if (!vramTight && !overCap && !heapSpill) return;

    // When only VRAM is tight (plenty of RAM free), demoting idle VRAM images
    // to VGL_MEM_RAM is ~2 ms and keeps them GPU-valid, so we can start
    // demoting after 10 s idle instead of waiting until VRAM hits 3 MB.
    // When live image textures exceed 96 MB (e.g. 80-frame animated title
    // screens), evict older frames promptly (30 frames idle) via the safe
    // frame-boundary quarantine so the 256 MB heap never exhausts.
    const bool preferDemote = vramTight && !overCap && !heapSpill &&
                              vglMemFree(VGL_MEM_RAM) >= (3u << 20);
    const uint32_t idleMin =
        severeOverCap ? 30u :
        (preferDemote ? 600u : ((vramFree < (3u << 20)) ? 600u : 5400u));
    std::vector<std::pair<uint32_t, dom::Canvas *>> order;
    for (auto &entry : g_canvases) {
        if (canDropImageTexture(entry.first, entry.second, now, idleMin) ||
            canEvictTiledImage(entry.first, entry.second, now, idleMin))
            order.emplace_back(entry.second.lastSampleFrame, entry.first);
    }
    if (order.empty()) return;
    std::sort(order.begin(), order.end(),
              [vramTight](const std::pair<uint32_t, dom::Canvas *> &a,
                          const std::pair<uint32_t, dom::Canvas *> &b) {
                  const char am = g_canvases[a.second].mem;
                  const char bm = g_canvases[b.second].mem;
                  const int ar = (am == 'H') ? 3 : (vramTight && am == 'V' ? 2 : 1);
                  const int br = (bm == 'H') ? 3 : (vramTight && bm == 'V' ? 2 : 1);
                  if (ar != br) return ar > br;
                  return a.first < b.first;
              });
    uint64_t wanted = 0;
    if (vramTight) wanted = std::max(wanted, (uint64_t)(kVramTargetFree - vramFree));
    if (overCap) wanted = std::max(wanted, imageBytes - kImageSoftCap);
    if (heapSpill) wanted = std::max(wanted, kPoolLowCap - pFree);

    uint64_t retiredBytes = 0, demotedBytes = 0;
    unsigned retiredCount = 0, demotedCount = 0;
    bool finishedGpu = false;
    const unsigned maxEvictsPerFrame = severeOverCap ? 16u : 8u;
    for (auto &item : order) {
        if ((retiredCount + demotedCount) >= maxEvictsPerFrame ||
            (retiredBytes + demotedBytes) >= wanted)
            break;
        GpuCanvas &g = g_canvases[item.second];
        const char from = g.mem;
        const uint64_t bytes = g.tiles.shared() ? 0 : gpuBytes(g);
        if (preferDemote && from == 'V') {
            if (demoteVramImageToRam(g, finishedGpu)) {
                demotedBytes += bytes;
                ++demotedCount;
                continue;
            }
            // Do not destroy a recently used tileset (e.g. 10 s into a battle)
            // merely because VGL_MEM_RAM was briefly tight while VRAM still
            // has >3 MB free — only hard-evict when VRAM is critical or truly stale.
            if (vramFree >= (3u << 20) && (now - g.lastSampleFrame) < 5400u)
                continue;
        }
        if (preferDemote && from != 'V') continue;
        if (!g.tiles.empty()) {
            retireTiledImage(g);
            ++g_tiledEvicted;
        } else {
            // Do not allocate a 16-bit packedBackup in the game heap when we
            // are specifically evicting game-heap / over-cap textures (their
            // deflated backup is ~20x smaller and already held).
            if (from != 'H' && !severeOverCap) {
                savePackedBackupBeforeEvict(g, finishedGpu);
            }
            retireTextureOnly(g);
        }
        if (from == 'H' && g_texturesInGameHeap) --g_texturesInGameHeap;
        retiredBytes += bytes;
        ++retiredCount;
    }
    if (demotedCount) {
        g_frameDemotedCount += demotedCount;
        g_frameDemotedBytes += demotedBytes;
        if (g_frameDemotedCount <= 16 || (g_frameDemotedCount % 16) == 0) {
            cbLog("[gpu-tex] frame-demote V->R n=%u bytes=%lluKB total=%llu (%lluMB) vram_free=%uKB\n",
                  demotedCount, (unsigned long long)(demotedBytes >> 10),
                  (unsigned long long)g_frameDemotedCount,
                  (unsigned long long)(g_frameDemotedBytes >> 20),
                  (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
        }
    }
    if (retiredCount) {
        g_frameEvictedCount += retiredCount;
        g_frameEvictedBytes += retiredBytes;
        if (g_frameEvictedCount <= 16 || (g_frameEvictedCount % 16) == 0) {
            cbLog("[gpu-tex] frame-evict n=%u bytes=%lluKB total=%llu (%lluMB) tiled=%llu vram_free=%uKB\n",
                  retiredCount, (unsigned long long)(retiredBytes >> 10),
                  (unsigned long long)g_frameEvictedCount,
                  (unsigned long long)(g_frameEvictedBytes >> 20),
                  (unsigned long long)g_tiledEvicted,
                  (unsigned)(vramFree >> 10));
        }
    }
}

static void setGradientStopUniforms(const dom::CanvasStyle &s) {
    dom::GradientStop stops[4];
    int count = (int)std::min<size_t>(4, s.gradientStops.size());
    if (count == 0) {
        stops[0] = {0.0f, {s.gradR0, s.gradG0, s.gradB0, s.gradA0}};
        stops[1] = {1.0f, {s.gradR1, s.gradG1, s.gradB1, s.gradA1}};
        count = 2;
    } else {
        for (int i = 0; i < count; ++i) stops[i] = s.gradientStops[i];
    }
    for (int i = count; i < 4; ++i) stops[i] = stops[count - 1];

    glUniform1f(g_gradientProgram.gradCount, (float)count);
    for (int i = 0; i < 4; ++i) {
        const dom::RGBA &col = stops[i].color;
        glUniform1f(g_gradientProgram.gradPos[i], stops[i].offset);
        glUniform4f(g_gradientProgram.gradColor[i],
                    col.r / 255.0f, col.g / 255.0f,
                    col.b / 255.0f, col.a / 255.0f);
    }
}

struct TiledBuild {
    z_stream zs{};
    std::vector<uint8_t> out;
    std::vector<uint8_t> tileRows;   // one tile's slice of a strip
    bool zOk = false;
    // Fast path: when original encoded image bytes are retained, skip raw-RGBA
    // zlib deflate/inflate completely and buffer only the active 512-row band.
    bool useEncoded = false;
    std::vector<uint8_t> encodedCopy;
    std::vector<dom::RGBA> bandRows;
    // 16-bit tiles: rows are only compressed while a band of tiles decodes;
    // at the band's end its rows come back from the compressed copy and go
    // into 16-bit tiles, so no 32-bit tile storage is ever allocated.
    bool t16 = false;
    std::vector<uint8_t> fmt;        // per tile column, this band's format so far
    size_t bandStart = 0;            // offset in `out` where this band begins
    int bandY = 0;
    uint64_t us = 0;
    unsigned byFmt[4] = {0, 0, 0, 0};
};
static std::unordered_map<dom::Canvas *, TiledBuild> g_tiledBuilds;

static bool deflateMore(TiledBuild &b, const uint8_t *in, size_t n, int flush);

// Fills one finished band of 16-bit tiles (rows bandY..yEnd) directly from
// b.bandRows (fast encoded path) or from the zlib band stream.
static bool fillTileBand16(GpuCanvas &g, TiledBuild &b, int yEnd) {
    const int w = g.width, ty = b.bandY / kTile, th = yEnd - b.bandY;
    const bool preferRam = picturesPreferRamWithHeadroom((size_t)w * th * 2u);
    if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
    for (int tx = 0; tx < g.tileCols; ++tx) {
        const int tw = std::min(kTile, w - tx * kTile);
        const uint8_t f = b.fmt[tx];
        glBindTexture(GL_TEXTURE_2D, g.tiles[(size_t)ty * g.tileCols + tx]);
        glTexImage2D(GL_TEXTURE_2D, 0, tex16GlFormat(f), tw, th, 0, tex16GlFormat(f),
                     tex16GlType(f), nullptr);
        if (glGetError() != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D)) {
            if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
            cbLog("[gpu-canvas-tile] 16-bit tile storage failed %dx%d (image %dx%d)\n",
                  tw, th, w, g.height);
            return false;
        }
        b.byFmt[f & 3]++;
    }
    if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
    static std::vector<uint8_t> packed;
    const int R = std::max(1, std::min(th, (int)((64u << 10) / ((unsigned)w * 4u))));
    packed.resize((size_t)kTile * R * 2);
    if (b.useEncoded) {
        for (int y = b.bandY; y < yEnd; y += R) {
            const int n = std::min(R, yEnd - y);
            const int localY = y - b.bandY;
            const uint8_t *bandBase = reinterpret_cast<const uint8_t *>(
                b.bandRows.data() + (size_t)localY * w);
            for (int tx = 0; tx < g.tileCols; ++tx) {
                const int x0 = tx * kTile, tw = std::min(kTile, w - x0);
                for (int r = 0; r < n; ++r)
                    tex16::pack(bandBase + ((size_t)r * w + x0) * 4,
                                packed.data() + (size_t)r * tw * 2, tw, 1, y + r, b.fmt[tx]);
                glBindTexture(GL_TEXTURE_2D, g.tiles[(size_t)ty * g.tileCols + tx]);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y % kTile, tw, n, tex16GlFormat(b.fmt[tx]),
                                tex16GlType(b.fmt[tx]), packed.data());
                if (glGetError() != GL_NO_ERROR) return false;
            }
        }
        return true;
    }
    static std::vector<uint8_t> chunk;
    chunk.resize((size_t)w * R * 4);
    z_stream is{};
    // The first band carries the zlib header; later ones start right after a
    // full flush, which raw inflate can read on its own.
    if ((b.bandStart == 0 ? inflateInit(&is) : inflateInit2(&is, -15)) != Z_OK) return false;
    is.next_in = b.out.data() + b.bandStart;
    is.avail_in = (uInt)(b.out.size() - b.bandStart);
    bool ok = true;
    for (int y = b.bandY; ok && y < yEnd; y += R) {
        const int n = std::min(R, yEnd - y);
        is.next_out = chunk.data();
        is.avail_out = (uInt)((size_t)w * n * 4);
        while (is.avail_out > 0) {
            const int rc = inflate(&is, Z_SYNC_FLUSH);
            if (rc != Z_OK && rc != Z_STREAM_END) { ok = false; break; }
            if (rc == Z_STREAM_END || (is.avail_in == 0 && is.avail_out > 0)) {
                ok = is.avail_out == 0;
                break;
            }
        }
        if (!ok) break;
        for (int tx = 0; tx < g.tileCols; ++tx) {
            const int x0 = tx * kTile, tw = std::min(kTile, w - x0);
            for (int r = 0; r < n; ++r)
                tex16::pack(chunk.data() + ((size_t)r * w + x0) * 4,
                            packed.data() + (size_t)r * tw * 2, tw, 1, y + r, b.fmt[tx]);
            glBindTexture(GL_TEXTURE_2D, g.tiles[(size_t)ty * g.tileCols + tx]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y % kTile, tw, n, tex16GlFormat(b.fmt[tx]),
                            tex16GlType(b.fmt[tx]), packed.data());
            if (glGetError() != GL_NO_ERROR) { ok = false; break; }
        }
    }
    inflateEnd(&is);
    if (!ok) cbLog("[gpu-canvas-tile] 16-bit band refill failed y=%d..%d\n", b.bandY, yEnd);
    return ok;
}

static bool deflateMore(TiledBuild &b, const uint8_t *in, size_t n, int flush) {
    b.zs.next_in = const_cast<Bytef *>(in);
    b.zs.avail_in = (uInt)n;
    uint8_t chunk[16384];
    int rc;
    do {
        b.zs.next_out = chunk;
        b.zs.avail_out = sizeof(chunk);
        rc = deflate(&b.zs, flush);
        if (rc == Z_STREAM_ERROR) return false;
        b.out.insert(b.out.end(), chunk, chunk + (sizeof(chunk) - b.zs.avail_out));
    } while (b.zs.avail_out == 0 || (flush == Z_FINISH && rc != Z_STREAM_END));
    return true;
}

// ---- Source rows from a compressed copy ----
// Small LRU of cached row bands inflated from a canvas's compressed copy, for
// CPU draws from big tiled images (e.g. IconSet.png_, tall character sheets).
// Multiple slots prevent ping-pong re-decoding when drawing two icons/frames
// from different bands of the same sheet in one frame.
struct RowCache {
    const dom::Canvas *c = nullptr;
    const uint8_t *zip = nullptr;
    size_t zipSize = 0;
    int y0 = 0, n = 0;
    uint64_t lastUse = 0;
    std::vector<dom::RGBA> rows;
};
static constexpr size_t kRowCacheSlots = 16;
static constexpr size_t kRowCacheMaxBytes = 8u << 20;
static RowCache g_rowCache[kRowCacheSlots];
static uint64_t g_rowCacheTick = 0;
static uint64_t g_rowCacheFills = 0;

static void clearRowCacheSlot(RowCache &rc) {
    rc.c = nullptr;
    rc.zip = nullptr;
    rc.zipSize = 0;
    rc.y0 = 0;
    rc.n = 0;
    rc.lastUse = 0;
    std::vector<dom::RGBA>().swap(rc.rows);
}

static size_t rowCacheBytes() {
    size_t total = 0;
    for (size_t i = 0; i < kRowCacheSlots; ++i)
        total += g_rowCache[i].rows.size() * sizeof(dom::RGBA);
    return total;
}

static SceUID g_rowCacheMu = -1;
static SceUID g_pixLookupMu = -1;
static std::atomic<int> g_rowCacheActive{0};
static std::atomic<int> g_pixLookupActive{0};

struct SceMutexGuard {
    SceUID mu;
    explicit SceMutexGuard(SceUID m) : mu(m) {
        if (mu >= 0) sceKernelLockMutex(mu, 1, nullptr);
    }
    ~SceMutexGuard() {
        if (mu >= 0) sceKernelUnlockMutex(mu, 1);
    }
};

static void dropRowCacheLocked(const dom::Canvas *c) {
    int active = 0;
    for (size_t i = 0; i < kRowCacheSlots; ++i) {
        if (!c || g_rowCache[i].c == c) clearRowCacheSlot(g_rowCache[i]);
        if (g_rowCache[i].c) ++active;
    }
    g_rowCacheActive.store(active, std::memory_order_relaxed);
}

static void dropRowCache(const dom::Canvas *c) {
    if (c && g_rowCacheActive.load(std::memory_order_relaxed) == 0) return;
    SceMutexGuard lk(g_rowCacheMu);
    dropRowCacheLocked(c);
}

static const dom::RGBA *sourceRowsCacheHit(const dom::Canvas *c, int y0, int n) {
    if (!c || g_rowCacheActive.load(std::memory_order_relaxed) == 0) return nullptr;
    const int w = c->width;
    if (w <= 0 || y0 < 0 || n <= 0 || y0 + n > c->height) return nullptr;
    SceMutexGuard lk(g_rowCacheMu);
    for (size_t i = 0; i < kRowCacheSlots; ++i) {
        RowCache &rc = g_rowCache[i];
        if (rc.c == c && y0 >= rc.y0 && y0 + n <= rc.y0 + rc.n) {
            rc.lastUse = ++g_rowCacheTick;
            return rc.rows.data() + (size_t)(y0 - rc.y0) * w;
        }
    }
    return nullptr;
}

static const dom::RGBA *sourceRowsImpl(const dom::Canvas *c, int y0, int n) {
    auto it = g_canvases.find(const_cast<dom::Canvas *>(c));
    if (it == g_canvases.end()) return nullptr;
    const GpuCanvas &g = it->second;
    if (g.deflated.empty() || (!g.gpuValid && !g.cpuValid)) return nullptr;
    const int w = c->width;
    if (w <= 0 || y0 < 0 || n <= 0 || y0 + n > c->height) return nullptr;
    SceMutexGuard lk(g_rowCacheMu);
    for (size_t i = 0; i < kRowCacheSlots; ++i) {
        RowCache &rc = g_rowCache[i];
        if (rc.c == c && rc.zip == g.deflated.data() && rc.zipSize == g.deflated.size() &&
            y0 >= rc.y0 && y0 + n <= rc.y0 + rc.n) {
            rc.lastUse = ++g_rowCacheTick;
            return rc.rows.data() + (size_t)(y0 - rc.y0) * w;
        }
    }
    auto recountActive = [&]() {
        int active = 0;
        for (size_t i = 0; i < kRowCacheSlots; ++i)
            if (g_rowCache[i].c) ++active;
        g_rowCacheActive.store(active, std::memory_order_relaxed);
    };
    struct ActiveSync {
        decltype(recountActive) &fn;
        ~ActiveSync() { fn(); }
    } activeSync{recountActive};
    const size_t fullBytes = (size_t)w * (size_t)c->height * sizeof(dom::RGBA);
    static constexpr int kBandRows = 512;
    const int numBands = (c->height + kBandRows - 1) / kBandRows;
    // When a large tiled sheet (e.g. MZ 512x2368 IconSet.png) fits within the
    // row cache budget in <= kRowCacheSlots 512-row bands, decode ALL bands in
    // one single PNG pass so subsequent drawIcon() calls hit RAM in 0.001 ms
    // instead of re-decoding the entire PNG for every 32px icon row.
    if (g.deflatedIsEncoded && fullBytes <= kRowCacheMaxBytes &&
        numBands > 0 && (size_t)numBands <= kRowCacheSlots) {
        dropRowCacheLocked(c);
        while (rowCacheBytes() + fullBytes > kRowCacheMaxBytes) {
            size_t victim = kRowCacheSlots;
            uint64_t oldest = UINT64_MAX;
            for (size_t i = 0; i < kRowCacheSlots; ++i) {
                if (g_rowCache[i].c && g_rowCache[i].lastUse < oldest) {
                    oldest = g_rowCache[i].lastUse;
                    victim = i;
                }
            }
            if (victim == kRowCacheSlots) break;
            clearRowCacheSlot(g_rowCache[victim]);
        }
        size_t bandSlots[kRowCacheSlots];
        int allocated = 0;
        bool allocOk = true;
        for (int b = 0; b < numBands; ++b) {
            size_t slot = kRowCacheSlots;
            uint64_t oldest = UINT64_MAX;
            for (size_t i = 0; i < kRowCacheSlots; ++i) {
                bool taken = false;
                for (int k = 0; k < allocated; ++k) {
                    if (bandSlots[k] == i) { taken = true; break; }
                }
                if (taken) continue;
                if (!g_rowCache[i].c) { slot = i; break; }
                if (g_rowCache[i].lastUse < oldest) { oldest = g_rowCache[i].lastUse; slot = i; }
            }
            if (slot == kRowCacheSlots) { allocOk = false; break; }
            clearRowCacheSlot(g_rowCache[slot]);
            const int by0 = b * kBandRows;
            const int bn = std::min(kBandRows, c->height - by0);
            const size_t bBytes = (size_t)w * (size_t)bn * sizeof(dom::RGBA);
            if (!vita_mem::canAlloc(bBytes)) { allocOk = false; break; }
            g_rowCache[slot].rows.resize((size_t)w * (size_t)bn);
            bandSlots[allocated++] = slot;
        }
        if (allocOk && allocated == numBands) {
            struct MultiBandCtx {
                int w, h, numBands;
                const size_t *slots;
                int copiedRows;
            };
            MultiBandCtx mc{w, c->height, numBands, bandSlots, 0};
            auto onBegin = [](void *p, int iw, int ih) -> int {
                MultiBandCtx *s = static_cast<MultiBandCtx *>(p);
                return (iw == s->w && ih == s->h) ? 1 : 0;
            };
            auto onRows = [](void *p, int sy, int sn, uint8_t *rows) -> int {
                MultiBandCtx *s = static_cast<MultiBandCtx *>(p);
                int cur = sy;
                int rem = sn;
                while (rem > 0 && cur < s->h) {
                    const int bi = cur / kBandRows;
                    if (bi < 0 || bi >= s->numBands) break;
                    const int by0 = bi * kBandRows;
                    const int take = std::min(rem, (by0 + kBandRows) - cur);
                    const dom::RGBA *src = reinterpret_cast<const dom::RGBA *>(
                        rows + (size_t)(cur - sy) * (size_t)s->w * 4u);
                    dom::RGBA *dst = g_rowCache[s->slots[bi]].rows.data() +
                                     (size_t)(cur - by0) * (size_t)s->w;
                    const size_t pxCount = (size_t)take * (size_t)s->w;
                    for (size_t i = 0; i < pxCount; ++i) {
                        dom::RGBA q = src[i];
                        const uint32_t a = q.a;
                        if (a == 0u) {
                            dst[i] = {0, 0, 0, 0};
                        } else if (a == 255u) {
                            dst[i] = q;
                        } else {
                            const uint32_t tr = (uint32_t)q.r * a + 128u;
                            const uint32_t tg = (uint32_t)q.g * a + 128u;
                            const uint32_t tb = (uint32_t)q.b * a + 128u;
                            dst[i] = {
                                (uint8_t)((tr + (tr >> 8)) >> 8),
                                (uint8_t)((tg + (tg >> 8)) >> 8),
                                (uint8_t)((tb + (tb >> 8)) >> 8),
                                q.a
                            };
                        }
                    }
                    s->copiedRows += take;
                    cur += take;
                    rem -= take;
                }
                return 1;
            };
            const int dec = host::decodePngStrips(g.deflated.data(), g.deflated.size(),
                                                  64, onBegin, onRows, &mc);
            if (dec == 1 && mc.copiedRows == c->height) {
                for (int b = 0; b < numBands; ++b) {
                    RowCache &brc = g_rowCache[bandSlots[b]];
                    brc.c = c;
                    brc.zip = g.deflated.data();
                    brc.zipSize = g.deflated.size();
                    brc.y0 = b * kBandRows;
                    brc.n = std::min(kBandRows, c->height - brc.y0);
                    brc.lastUse = ++g_rowCacheTick;
                }
                ++g_rowCacheFills;
                cbLog("[gpu-canvas] source rows full-sheet c=%p %dx%d bands=%d n=%llu\n",
                      (void *)c, c->width, c->height, numBands,
                      (unsigned long long)g_rowCacheFills);
                for (size_t i = 0; i < kRowCacheSlots; ++i) {
                    RowCache &brc = g_rowCache[i];
                    if (brc.c == c && brc.zip == g.deflated.data() && brc.zipSize == g.deflated.size() &&
                        y0 >= brc.y0 && y0 + n <= brc.y0 + brc.n) {
                        brc.lastUse = ++g_rowCacheTick;
                        return brc.rows.data() + (size_t)(y0 - brc.y0) * w;
                    }
                }
            } else {
                for (int k = 0; k < allocated; ++k) clearRowCacheSlot(g_rowCache[bandSlots[k]]);
            }
        } else {
            for (int k = 0; k < allocated; ++k) clearRowCacheSlot(g_rowCache[bandSlots[k]]);
        }
    }

    int reqY0 = y0, reqN = n;
    if (g.deflatedIsEncoded && reqN < 256) {
        const int maxBandRows = std::max(reqN, (int)std::min<size_t>(256u, (2u << 20) / std::max<size_t>(1u, (size_t)w * 4u)));
        const int alignedY0 = (y0 / maxBandRows) * maxBandRows;
        if (y0 + n <= std::min(c->height, alignedY0 + maxBandRows)) {
            reqY0 = alignedY0;
            reqN = std::min(c->height - reqY0, maxBandRows);
        }
    }
    const size_t want = (size_t)w * reqN * sizeof(dom::RGBA);
    // Evict LRU slots until there is room under the cap (or free all if huge).
    while (rowCacheBytes() + want > kRowCacheMaxBytes) {
        size_t victim = kRowCacheSlots;
        uint64_t oldest = UINT64_MAX;
        for (size_t i = 0; i < kRowCacheSlots; ++i) {
            if (g_rowCache[i].c && g_rowCache[i].lastUse < oldest) {
                oldest = g_rowCache[i].lastUse;
                victim = i;
            }
        }
        if (victim == kRowCacheSlots) break;
        clearRowCacheSlot(g_rowCache[victim]);
    }
    size_t slot = kRowCacheSlots;
    uint64_t oldest = UINT64_MAX;
    for (size_t i = 0; i < kRowCacheSlots; ++i) {
        if (!g_rowCache[i].c) { slot = i; break; }
        if (g_rowCache[i].lastUse < oldest) { oldest = g_rowCache[i].lastUse; slot = i; }
    }
    RowCache &rc = g_rowCache[slot];
    clearRowCacheSlot(rc);
    if (!vita_mem::canAlloc(want)) return nullptr;   // no exceptions on Vita
    rc.rows.resize((size_t)w * reqN);
    bool ok = false;
    if (g.deflatedIsEncoded) {
        struct SliceCtx { int w, y0, n; dom::RGBA *dst; int copied; };
        SliceCtx sc{w, reqY0, reqN, rc.rows.data(), 0};
        auto onBegin = [](void *p, int iw, int ih) -> int {
            SliceCtx *s = static_cast<SliceCtx *>(p);
            return (iw == s->w && s->y0 + s->n <= ih) ? 1 : 0;
        };
        auto onRows = [](void *p, int sy, int sn, uint8_t *rows) -> int {
            SliceCtx *s = static_cast<SliceCtx *>(p);
            const int lo = std::max(sy, s->y0);
            const int hi = std::min(sy + sn, s->y0 + s->n);
            if (hi > lo) {
                const int cnt = hi - lo;
                const dom::RGBA *src = reinterpret_cast<const dom::RGBA *>(
                    rows + (size_t)(lo - sy) * s->w * 4);
                dom::RGBA *dst = s->dst + (size_t)(lo - s->y0) * s->w;
                const size_t pxCount = (size_t)cnt * s->w;
                for (size_t i = 0; i < pxCount; ++i) {
                    dom::RGBA q = src[i];
                    const uint32_t a = q.a;
                    if (a == 0u) {
                        dst[i] = {0, 0, 0, 0};
                    } else if (a == 255u) {
                        dst[i] = q;
                    } else {
                        const uint32_t tr = (uint32_t)q.r * a + 128u;
                        const uint32_t tg = (uint32_t)q.g * a + 128u;
                        const uint32_t tb = (uint32_t)q.b * a + 128u;
                        dst[i] = {
                            (uint8_t)((tr + (tr >> 8)) >> 8),
                            (uint8_t)((tg + (tg >> 8)) >> 8),
                            (uint8_t)((tb + (tb >> 8)) >> 8),
                            q.a
                        };
                    }
                }
                s->copied += cnt;
            }
            return (sy + sn >= s->y0 + s->n) ? 0 : 1;
        };
        (void)host::decodePngStrips(g.deflated.data(), g.deflated.size(),
                                    64, onBegin, onRows, &sc);
        ok = (sc.copied == reqN);
    } else {
        z_stream zs;
        std::memset(&zs, 0, sizeof zs);
        if (inflateInit(&zs) != Z_OK) { clearRowCacheSlot(rc); return nullptr; }
        zs.next_in = const_cast<Bytef *>(g.deflated.data());
        zs.avail_in = (uInt)g.deflated.size();
        // Skip the rows above the band through a small scratch block.
        static uint8_t scratch[32u << 10];
        size_t skip = (size_t)w * reqY0 * sizeof(dom::RGBA);
        int zr = Z_OK;
        while (skip > 0 && zr == Z_OK) {
            const size_t chunk = std::min(skip, sizeof scratch);
            zs.next_out = scratch;
            zs.avail_out = (uInt)chunk;
            zr = inflate(&zs, Z_NO_FLUSH);
            skip -= chunk - zs.avail_out;
            if (zr == Z_STREAM_END && skip > 0) zr = Z_DATA_ERROR;
        }
        if (zr == Z_OK) {
            zs.next_out = reinterpret_cast<Bytef *>(rc.rows.data());
            zs.avail_out = (uInt)want;
            while (zs.avail_out > 0 && zr == Z_OK) zr = inflate(&zs, Z_NO_FLUSH);
        }
        ok = zs.avail_out == 0 && (zr == Z_OK || zr == Z_STREAM_END);
        inflateEnd(&zs);
    }
    if (!ok) { clearRowCacheSlot(rc); return nullptr; }
    rc.c = c;
    rc.zip = g.deflated.data();
    rc.zipSize = g.deflated.size();
    rc.y0 = reqY0;
    rc.n = reqN;
    rc.lastUse = ++g_rowCacheTick;
    if (++g_rowCacheFills <= 16 || (g_rowCacheFills % 64) == 0)
        cbLog("[gpu-canvas] source rows c=%p %dx%d rows=%d..%d n=%llu\n", (void *)c,
              c->width, c->height, reqY0, reqY0 + reqN, (unsigned long long)g_rowCacheFills);
    return rc.rows.data() + (size_t)(y0 - reqY0) * w;
}

// ---- Exact pixel lookups ----
// Collision-map plugins (QM+CollisionMap) read single pixels of a big image
// to decide passability. Stock code takes getImageData of the whole bitmap:
// 23 MB of ImageData for Felvidek's 2400x2400 map, plus a full GPU readback
// that is lossy when the canvas is stored render-scaled (blended colors make
// wrong walls). Such maps hold few colors, so one pass over the compressed
// copy builds a palette plus one byte per pixel (5.5 MB for 2400x2400) that
// answers each lookup exactly. More than 256 colors: no lookup, the plugin
// keeps its own path.
struct PixelLookup {
    const dom::Canvas *c = nullptr;
    const uint8_t *zip = nullptr;
    size_t zipSize = 0;
    bool failed = false;
    int w = 0, h = 0;
    int colors = 0;
    uint32_t palette[256];
    // One byte per pixel, in 1 MB chunks: a fragmented heap refused a single
    // 10 MB block with 67-76 MB free (Felvidek map 5), and the plugin's own
    // fallback then needs 42 MB in one piece.
    std::vector<uint8_t *> index;
    uint64_t lastUse = 0;
};
static constexpr size_t kPixelLookupChunkShift = 20;
static constexpr size_t kPixelLookupChunk = (size_t)1 << kPixelLookupChunkShift;
static constexpr size_t kPixelLookupSlots = 2;
static constexpr size_t kPixelLookupMinPixels = 1u << 18;
static PixelLookup g_pixLookup[kPixelLookupSlots];
static uint64_t g_pixLookupTick = 0;
static uint64_t g_pixLookupBuilds = 0;

static void freePixelLookupIndex(PixelLookup &p) {
    for (uint8_t *chunk : p.index) delete[] chunk;
    std::vector<uint8_t *>().swap(p.index);
}

static inline uint8_t &pixelLookupAt(PixelLookup &p, size_t i) {
    return p.index[i >> kPixelLookupChunkShift][i & (kPixelLookupChunk - 1)];
}

static void clearPixelLookup(PixelLookup &p) {
    p.c = nullptr; p.zip = nullptr; p.zipSize = 0; p.failed = false;
    p.w = p.h = 0; p.colors = 0; p.lastUse = 0;
    freePixelLookupIndex(p);
}

static void dropPixelLookup(const dom::Canvas *c) {
    if (c && g_pixLookupActive.load(std::memory_order_relaxed) == 0) return;
    SceMutexGuard lk(g_pixLookupMu);
    int active = 0;
    for (size_t i = 0; i < kPixelLookupSlots; ++i) {
        if (!c || g_pixLookup[i].c == c) clearPixelLookup(g_pixLookup[i]);
        if (g_pixLookup[i].c) ++active;
    }
    g_pixLookupActive.store(active, std::memory_order_relaxed);
}

static int exactPixelCacheHit(dom::Canvas *c, int x, int y, uint32_t *rgba) {
    // Returns: 1 = hit & valid, 0 = hit & failed (refused), -1 = miss.
    if (!c || g_pixLookupActive.load(std::memory_order_relaxed) == 0) return -1;
    if ((size_t)c->width * (size_t)c->height < kPixelLookupMinPixels) return 0;
    SceMutexGuard lk(g_pixLookupMu);
    for (size_t i = 0; i < kPixelLookupSlots; ++i) {
        PixelLookup &p = g_pixLookup[i];
        if (p.c == c && p.w == c->width && p.h == c->height) {
            p.lastUse = ++g_pixLookupTick;
            if (p.failed) return 0;
            if (x < 0 || y < 0 || x >= p.w || y >= p.h) { *rgba = 0; return 1; }
            *rgba = p.palette[pixelLookupAt(p, (size_t)y * p.w + x)];
            return 1;
        }
    }
    return -1;
}

struct PixelLookupFill {
    PixelLookup *p;
    size_t next;     // next pixel index to write
    uint32_t last;   // last color and its palette slot (runs are common)
    int lastSlot;
    bool ok;
    // Open-addressed hash table for O(1) palette lookup (up to 256 colors).
    uint32_t hKey[512];
    int16_t hSlot[512];
};

static inline void pixelLookupFillInit(PixelLookupFill &f, PixelLookup *p) {
    f.p = p;
    f.next = 0;
    f.last = 0xffffffffu;
    f.lastSlot = -1;
    f.ok = true;
    std::memset(f.hSlot, -1, sizeof(f.hSlot));
}

static inline bool pixelLookupPut(PixelLookupFill &f, uint32_t key) {
    PixelLookup &p = *f.p;
    int slot = -1;
    if (key == f.last && f.lastSlot >= 0) {
        slot = f.lastSlot;
    } else {
        uint32_t h = (key * 2654435761u) >> 23; // 9-bit index (0..511)
        while (true) {
            int16_t s = f.hSlot[h];
            if (s < 0) {
                if (p.colors >= 256) return false;
                slot = p.colors++;
                p.palette[slot] = key;
                f.hKey[h] = key;
                f.hSlot[h] = (int16_t)slot;
                break;
            }
            if (f.hKey[h] == key) {
                slot = s;
                break;
            }
            h = (h + 1) & 511u;
        }
        f.last = key;
        f.lastSlot = slot;
    }
    pixelLookupAt(p, f.next++) = (uint8_t)slot;
    return true;
}

static inline uint32_t straightKey(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 0) return 0;
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | a;
}

static bool buildPixelLookup(PixelLookup &p, const dom::Canvas *c, const GpuCanvas &g) {
    const size_t total = (size_t)c->width * (size_t)c->height;
    freePixelLookupIndex(p);
    const size_t chunks = (total + kPixelLookupChunk - 1) >> kPixelLookupChunkShift;
    p.index.reserve(chunks);
    for (size_t i = 0; i < chunks; ++i) {
        uint8_t *chunk = new (std::nothrow) uint8_t[kPixelLookupChunk];
        if (!chunk) { freePixelLookupIndex(p); return false; }
        p.index.push_back(chunk);
    }
    p.w = c->width;
    p.h = c->height;
    p.colors = 0;
    PixelLookupFill f;
    pixelLookupFillInit(f, &p);
    if (g.deflatedIsEncoded) {
        auto onBegin = [](void *ud, int iw, int ih) -> int {
            PixelLookupFill *f = static_cast<PixelLookupFill *>(ud);
            return (iw == f->p->w && ih == f->p->h) ? 1 : 0;
        };
        auto onRows = [](void *ud, int sy, int sn, uint8_t *rows) -> int {
            PixelLookupFill *f = static_cast<PixelLookupFill *>(ud);
            const size_t n = (size_t)sn * f->p->w;
            if ((size_t)sy * f->p->w != f->next) { f->ok = false; return 0; }
            for (size_t i = 0; i < n; ++i) {
                const uint8_t *q = rows + i * 4;   // straight RGBA from the decoder
                if (!pixelLookupPut(*f, straightKey(q[0], q[1], q[2], q[3]))) {
                    f->ok = false;
                    return 0;
                }
            }
            return 1;
        };
        (void)host::decodePngStrips(g.deflated.data(), g.deflated.size(), 64, onBegin, onRows, &f);
    } else {
        z_stream zs;
        std::memset(&zs, 0, sizeof zs);
        if (inflateInit(&zs) != Z_OK) return false;
        zs.next_in = const_cast<Bytef *>(g.deflated.data());
        zs.avail_in = (uInt)g.deflated.size();
        static uint8_t scratch[32u << 10];   // a multiple of 4: whole pixels
        int zr = Z_OK;
        while (f.ok && f.next < total && zr == Z_OK) {
            zs.next_out = scratch;
            zs.avail_out = (uInt)std::min<size_t>(sizeof scratch, (total - f.next) * 4);
            zr = inflate(&zs, Z_NO_FLUSH);
            const size_t got = (size_t)(zs.next_out - scratch) / 4;
            for (size_t i = 0; i < got && f.ok; ++i) {
                const uint8_t *q = scratch + i * 4;   // premultiplied canvas pixels
                const uint32_t a = q[3];
                uint32_t key = 0;
                if (a == 255) key = straightKey(q[0], q[1], q[2], 255);
                else if (a)
                    key = straightKey((uint8_t)std::min<uint32_t>(255, (q[0] * 255u + a / 2) / a),
                                      (uint8_t)std::min<uint32_t>(255, (q[1] * 255u + a / 2) / a),
                                      (uint8_t)std::min<uint32_t>(255, (q[2] * 255u + a / 2) / a),
                                      (uint8_t)a);
                f.ok = pixelLookupPut(f, key);
            }
        }
        inflateEnd(&zs);
    }
    return f.ok && f.next == total;
}

static bool exactPixelImpl(dom::Canvas *c, int x, int y, uint32_t *rgba) {
    if ((size_t)c->width * (size_t)c->height < kPixelLookupMinPixels) return false;
    auto it = g_canvases.find(c);
    if (it == g_canvases.end()) return false;
    const GpuCanvas &g = it->second;
    if (g.deflated.empty() || (!g.gpuValid && !g.cpuValid)) return false;
    SceMutexGuard lk(g_pixLookupMu);
    auto recountPix = [&]() {
        int active = 0;
        for (size_t i = 0; i < kPixelLookupSlots; ++i)
            if (g_pixLookup[i].c) ++active;
        g_pixLookupActive.store(active, std::memory_order_relaxed);
    };
    struct PixSync {
        decltype(recountPix) &fn;
        ~PixSync() { fn(); }
    } pixSync{recountPix};
    PixelLookup *hit = nullptr;
    for (size_t i = 0; i < kPixelLookupSlots; ++i) {
        PixelLookup &p = g_pixLookup[i];
        if (p.c == c && p.zip == g.deflated.data() && p.zipSize == g.deflated.size() &&
            p.w == c->width && p.h == c->height) { hit = &p; break; }
    }
    if (!hit) {
        PixelLookup *victim = &g_pixLookup[0];
        for (size_t i = 0; i < kPixelLookupSlots; ++i) {
            if (!g_pixLookup[i].c) { victim = &g_pixLookup[i]; break; }
            if (g_pixLookup[i].lastUse < victim->lastUse) victim = &g_pixLookup[i];
        }
        // Keep up to 2 lookup tables alive together when their combined size
        // fits inside 12 MB (so a map with both CollisionMap and RegionMap
        // doesn't thrash between them); otherwise clear older slots first.
        const size_t incomingBytes = (size_t)c->width * (size_t)c->height;
        size_t keptBytes = 0;
        for (size_t i = 0; i < kPixelLookupSlots; ++i) {
            if (&g_pixLookup[i] != victim && g_pixLookup[i].c && !g_pixLookup[i].index.empty())
                keptBytes += (size_t)g_pixLookup[i].w * (size_t)g_pixLookup[i].h;
        }
        if (keptBytes + incomingBytes > (12u << 20)) {
            for (size_t i = 0; i < kPixelLookupSlots; ++i)
                if (g_pixLookup[i].c != c) clearPixelLookup(g_pixLookup[i]);
        }
        clearPixelLookup(*victim);
        const uint64_t t0 = tex16NowUs();
        const bool ok = buildPixelLookup(*victim, c, g);
        victim->c = c;
        victim->zip = g.deflated.data();
        victim->zipSize = g.deflated.size();
        victim->w = c->width;
        victim->h = c->height;
        if (!ok) {
            victim->failed = true;
            freePixelLookupIndex(*victim);
        }
        ++g_pixLookupBuilds;
        cbLog("[gpu-canvas] pixel lookup c=%p %dx%d %s colors=%d %.0fms n=%llu\n", (void *)c,
              c->width, c->height, ok ? "built" : "refused", victim->colors,
              (tex16NowUs() - t0) / 1000.0, (unsigned long long)g_pixLookupBuilds);
        hit = victim;
    }
    hit->lastUse = ++g_pixLookupTick;
    if (hit->failed) return false;
    if (x < 0 || y < 0 || x >= hit->w || y >= hit->h) { *rgba = 0; return true; }
    *rgba = hit->palette[pixelLookupAt(*hit, (size_t)y * hit->w + x)];
    return true;
}

// ---- Moving textures into VRAM ----
// A map load briefly fills VRAM (the old map's textures wait for vitaGL's
// delayed free), so the new map's big layers can land in the game heap and
// stay there, where the GPU reads and writes them slowly, even after VRAM
// frees up. Once per frame, one such texture moves into VRAM when there is
// room. ux0:/data/runtime_no_vram_move.flag turns it off.
// A canvas the GPU reads every frame (the tilemap layers, the light mask)
// moves with less VRAM left over: in the game heap it held F&H at 40 fps
// for minutes after a transfer, since 12 MB of headroom rarely came back.
static constexpr size_t kVramMoveHeadroom = 12u << 20;
static constexpr size_t kVramMoveHotHeadroom = 4u << 20;
static constexpr uint32_t kVramMoveHotFrames = 3;
static constexpr uint32_t kVramMoveRecentFrames = 120;
static constexpr uint32_t kVramMoveCooldownFrames = 300;
static uint32_t g_vramMoveCooldownUntil = 0;
static uint64_t g_vramMoves = 0, g_vramMoveBytes = 0, g_vramMoveFails = 0;

static bool vramMoveEnabled() {
    static int on = -1;
    if (on < 0) {
        on = ux0FlagExists("ux0:/data/runtime_no_vram_move.flag") ? 0 : 1;
        cbLog("[gpu-move] move textures to VRAM: %s\n", on ? "on" : "off");
    }
    return on == 1;
}

// 8888 contents copied on the GPU into a new VRAM texture with its own FBO.
static bool moveByGpuCopy(GpuCanvas &g) {
    const int w = g.width, h = g.height;
    const int tw = texWidth(g), th = texHeight(g);
    const size_t bytes = (size_t)tw * th * 4;
    const size_t vramBefore = vglMemFree(VGL_MEM_VRAM);
    GLuint tex = 0, fb = 0;
    glGenTextures(1, &tex);
    if (!tex) return false;
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    if (glGetError() != GL_NO_ERROR || !vglGetTexDataPointer(GL_TEXTURE_2D) ||
        vramBefore - vglMemFree(VGL_MEM_VRAM) < bytes / 2) {
        glDeleteTextures(1, &tex);
        return false;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fb);
    if (!fb) { glDeleteTextures(1, &tex); return false; }
    unbindTarget();
    // Ensure any queued draws into g.texture from the just-swapped frame have
    // completed before copying it into the new VRAM surface.
    if (g.gpuValid) glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFb = 0;
        glDeleteFramebuffers(1, &fb);
        glDeleteTextures(1, &tex);
        return false;
    }
    if (g.gpuValid) {
        glViewport(0, 0, tw, th);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);   // straight copy; every draw sets its own blend
        float proj[16];
        buildCanvasProjection(w, h, proj);
        glUseProgram(g_textureProgram.handle);
        glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
        glUniform1f(g_textureProgram.alpha, 1.0f);
        if (g_textureProgram.rgbPremultiply >= 0)
            glUniform1f(g_textureProgram.rgbPremultiply, 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        const float fw = (float)w, fh = (float)h;
        const float verts[16] = {0, 0, 0, 0, fw, 0, 1, 0, 0, fh, 0, 1, fw, fh, 1, 1};
        drawVertices(g_textureProgram, verts, 4);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_boundFb = 0;
    g_lastTargetFb = 0;
    if (g.gpuValid) glFinish();
    RetiredGpuCanvas retired;
    retired.gpu.texture = g.texture;
    retired.gpu.framebuffer = g.framebuffer;
    retired.gpu.width = w;
    retired.gpu.height = h;
    retired.gpu.texW = g.texW;
    retired.gpu.texH = g.texH;
    retired.frame = vglGetFrameNumber();
    retired.noReuse = true;
    g_retiredCanvases.push_back(retired);
    g.texture = tex;
    g.framebuffer = fb;
    g.lastTargetFrame = vglGetFrameNumber();
    g.mem = 'V';
    return true;
}

static void moveTexturesToVramImpl() {
    if (!vramMoveEnabled()) return;
    const uint32_t now = vglGetFrameNumber();
    if (now < g_vramMoveCooldownUntil) return;
    // Fast check before calling vglMemFree(VGL_MEM_VRAM): when every active
    // render target is already in VRAM, avoid walking vitaGL's mspace heap.
    bool anyCandidate = false;
    for (const auto &entry : g_canvases) {
        const GpuCanvas &g = entry.second;
        if (!g.texture || !g.framebuffer || !g.tiles.empty() || g.mem == 'V' || g.mem == '?' ||
            g.imageCopy || g.texFmt != tex16::kRgba8)
            continue;
        if (gpuBytes(g) >= (256u << 10)) { anyCandidate = true; break; }
    }
    if (!anyCandidate) return;
    const size_t vramFree = vglMemFree(VGL_MEM_VRAM);
    if (vramFree < kVramMoveHotHeadroom + (1u << 20)) return;
    dom::Canvas *best = nullptr;
    int bestRank = 0;
    uint64_t bestBytes = 0;
    for (auto &entry : g_canvases) {
        GpuCanvas &g = entry.second;
        if (!g.texture || !g.tiles.empty() || g.mem == 'V' || g.mem == '?') continue;
        const uint64_t bytes = gpuBytes(g);
        if (bytes < (256u << 10)) continue;
        // Only canvases drawn into, copied on the GPU (a few ms). Rebuilding
        // images from their CPU copy took 30-440 ms each on F&H: a hitch.
        if (g.imageCopy || g.texFmt != tex16::kRgba8 || !(g.gpuValid || g.framebuffer))
            continue;
        if (!g.framebuffer) continue;
        // Drawn into or read recently: a standing player's tilemap layers
        // are only read, every frame.
        const bool drawnRecently = now - g.lastTargetFrame < kVramMoveRecentFrames;
        const bool readEveryFrame = now - g.lastSampleFrame < kVramMoveHotFrames;
        if (!drawnRecently && !readEveryFrame) continue;
        if (bytes + (readEveryFrame ? kVramMoveHotHeadroom : kVramMoveHeadroom) > vramFree) continue;
        // Game heap first, then the RAM pools; read every frame ranks higher.
        const int rank = (g.mem == 'H' ? 4 : 1) + (readEveryFrame ? 2 : 0) + 2;
        if (rank > bestRank || (rank == bestRank && bytes > bestBytes)) {
            best = entry.first;
            bestRank = rank;
            bestBytes = bytes;
        }
    }
    if (!best) return;
    GpuCanvas &g = g_canvases[best];
    const char from = g.mem;
    const uint64_t t0 = tex16NowUs();
    const char *how = "gpu-copy";
    const bool ok = moveByGpuCopy(g);
    const uint64_t us = tex16NowUs() - t0;
    if (ok) {
        ++g_vramMoves;
        g_vramMoveBytes += bestBytes;
        g_vramMoveCooldownUntil = now + 30;
        if (from == 'H' && g_texturesInGameHeap) --g_texturesInGameHeap;
        cbLog("[gpu-move] c=%p %dx%d %s %c->V %s us=%llu n=%llu moved=%lluKB vram_free=%uKB\n",
              (void *)best, g.width, g.height, tex16Name(g.texFmt), from, how,
              (unsigned long long)us, (unsigned long long)g_vramMoves,
              (unsigned long long)(g_vramMoveBytes >> 10),
              (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
    } else {
        ++g_vramMoveFails;
        g_vramMoveCooldownUntil = now + kVramMoveCooldownFrames;
        cbLog("[gpu-move] failed c=%p %dx%d %s from %c (landed %c) fails=%llu vram_free=%uKB\n",
              (void *)best, best->width, best->height, how, from, g.mem,
              (unsigned long long)g_vramMoveFails, (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
    }
}

class VitaBackend final : public canvas2d::Backend {
public:
    // A big image whose tiles were dropped (or never uploaded: deferred while
    // the pools were low) keeps only its PNG bytes. Drawing it used to go the
    // single-texture way: decode the whole image to 32-bit pixels in one block
    // (41 MB for Felvidek's 3240x3240 parallaxes) and upload one texture. On a
    // fragmented heap that block was not there (Felvidek battle start: 100 MB
    // free, largest block 15 MB). Rebuild the 16-bit tiles strip by strip
    // instead, the way the image was first loaded.
    static bool wantsRetile(const dom::Canvas *src) {
        if (!src || !tex16Enabled()) return false;
        if ((uint64_t)src->width * (uint64_t)src->height * 4u < kRetileMinBytes) return false;
        auto it = g_canvases.find(const_cast<dom::Canvas *>(src));
        if (it == g_canvases.end()) return false;
        const GpuCanvas &g = it->second;
        return g.tiles.empty() && !g.texture && !g.framebuffer && g.imageCopy &&
               g.deflatedIsEncoded && g.cpuValid && !g.deflated.empty() &&
               src->pixels.empty() && !g_tiledBuilds.count(const_cast<dom::Canvas *>(src));
    }

    bool retileFromEncoded(dom::Canvas *c) {
        if (!wantsRetile(c)) return false;
        static constexpr uint32_t kMagicPng = 0x474e5089u;   // "\x89PNG"
        GpuCanvas &g0 = g_canvases[c];
        if (g0.deflated.size() < 8 || std::memcmp(g0.deflated.data(), &kMagicPng, 4) != 0)
            return false;
        {
            auto packed = pendingTiles.take(c->width, c->height, g0.deflated, vglGetFrameNumber());
            if (!packed.empty()) {
                const int cols = (c->width + kTile - 1) / kTile;
                const int rows = (c->height + kTile - 1) / kTile;
                if (packed.size() == size_t(cols) * rows &&
                    uploadTiles(c, g0, c->width, c->height, cols, rows, packed.data())) {
                    cbLog("[gpu-canvas-tile] reused worker tiles %dx%d\n", c->width, c->height);
                    return true;
                }
                // Failed GPU allocations leave the encoded fallback intact.
            }
        }
        std::vector<uint8_t> enc;
        enc.swap(g0.deflated);
        const int w = c->width, h = c->height;
        struct Ctx { VitaBackend *self; dom::Canvas *c; int w, h; bool begun; };
        Ctx x{this, c, w, h, false};
        auto onBegin = [](void *p, int bw, int bh) -> int {
            Ctx *x = (Ctx *)p;
            return (bw == x->w && bh == x->h) ? 1 : 0;
        };
        auto onRows = [](void *p, int y, int n, uint8_t *rows) -> int {
            Ctx *x = (Ctx *)p;
            dom::RGBA *px = reinterpret_cast<dom::RGBA *>(rows);
            const size_t count = (size_t)x->w * n;
            for (size_t i = 0; i < count; ++i) {   // canvas storage is premultiplied
                px[i].r = (unsigned(px[i].r) * px[i].a + 127) / 255;
                px[i].g = (unsigned(px[i].g) * px[i].a + 127) / 255;
                px[i].b = (unsigned(px[i].b) * px[i].a + 127) / 255;
            }
            return x->self->tiledImageRows(x->c, y, n, px) ? 1 : 0;
        };
        const uint64_t t0 = tex16NowUs();
        bool ok = beginTiledImage(c, w, h, enc.data(), enc.size());
        if (ok) {
            x.begun = true;
            ok = host::decodePngStrips(enc.data(), enc.size(), 64, onBegin, onRows, &x) == 1;
            ok = endTiledImage(c, ok);
        }
        ++g_retiled;
        if (!ok) {
            // beginTiledImage/endTiledImage drop the entry on failure: put the
            // PNG copy back so the image can still be drawn the old way.
            GpuCanvas &g = g_canvases[c];
            if (!g.tiles.empty()) deleteTiles(g);
            g = {};
            g.deflated.swap(enc);
            g.deflatedIsEncoded = true;
            g.imageCopy = true;
            g.cpuValid = true;
            g.gpuValid = false;
            cbLog("[gpu-canvas-tile] retile failed c=%p %dx%d begun=%d n=%llu\n", (void *)c,
                  w, h, (int)x.begun, (unsigned long long)g_retiled);
            return false;
        }
        if (g_retiled <= 16 || (g_retiled % 16) == 0)
            cbLog("[gpu-canvas-tile] retiled c=%p %dx%d from PNG ms=%.1f n=%llu\n", (void *)c,
                  w, h, (tex16NowUs() - t0) / 1000.0, (unsigned long long)g_retiled);
        return true;
    }

    bool beginTiledImage(dom::Canvas *c, int w, int h,
                         const uint8_t *encodedData = nullptr,
                         size_t encodedSize = 0) override {
        g_empty.erase(c);
        GpuCanvas &g = g_canvases[c];
        if (g.texture || g.framebuffer || !g.tiles.empty() || w <= 0 || h <= 0)
            return false;
        const int cols = (w + kTile - 1) / kTile, rows = (h + kTile - 1) / kTile;
        bool t16 = tex16Enabled() && !tiles32Enabled();
        const bool hasEncoded = encodedData && encodedSize > 0;
        const size_t bandPx = (size_t)w * std::min(h, kTile);
        const size_t bandBytes = bandPx * sizeof(dom::RGBA);
        bool useBandBuf = false;
        if (hasEncoded && t16) {
            // 16 MB covers a 512-row band up to 8192 px wide (backed by the
            // kernel MMU large allocator so wide panoramas stay 16-bit tiled).
            if (bandBytes <= (16u << 20)) {
                if (vita_mem::canAlloc(bandBytes)) useBandBuf = true;
            }
            if (!useBandBuf) t16 = false; // wide band: upload 32-bit directly without zlib
        }
        std::vector<GLuint> tiles((size_t)cols * rows, 0);
        glGenTextures((GLsizei)tiles.size(), tiles.data());
        const bool preferRam = !t16 && picturesPreferRamWithHeadroom((size_t)w * h * 4u);
        if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
        for (int ty = 0; ty < rows; ++ty) {
            for (int tx = 0; tx < cols; ++tx) {
                const GLuint t = tiles[(size_t)ty * cols + tx];
                const int tw = std::min(kTile, w - tx * kTile);
                const int th = std::min(kTile, h - ty * kTile);
                bool ok = t != 0;
                if (ok) glBindTexture(GL_TEXTURE_2D, t);
                if (ok && !t16) {   // 16-bit tiles get storage when their band is done
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                    ok = glGetError() == GL_NO_ERROR && vglGetTexDataPointer(GL_TEXTURE_2D);
                }
                if (!ok) {
                    if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
                    cbLog("[gpu-canvas-tile] tile storage failed %dx%d (image %dx%d)\n",
                          tw, th, w, h);
                    glDeleteTextures((GLsizei)tiles.size(), tiles.data());
                    g_canvases.erase(c);
                    return false;
                }
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
        }
        if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
        TiledBuild &b = g_tiledBuilds[c];
        b.useEncoded = hasEncoded;
        if (hasEncoded) {
            b.encodedCopy.assign(encodedData, encodedData + encodedSize);
            if (t16) b.bandRows.resize(bandPx);
            b.zOk = true;
        } else {
            b.zOk = deflateInit(&b.zs, Z_BEST_SPEED) == Z_OK;
        }
        b.t16 = t16;
        b.fmt.assign((size_t)cols, tex16::k565);
        g.tiles.take(std::move(tiles));
        g.tileCols = cols;
        g.tiles16 = t16;
        g.width = w;
        g.height = h;
        g.cpuValid = false;
        g.gpuValid = false;
        cbLog("[gpu-canvas-tile] begin c=%p %dx%d tiles=%dx%d encoded=%d t16=%d\n",
              (void *)c, w, h, cols, rows, (int)hasEncoded, (int)t16);
        return true;
    }

    bool tiledImageRows(dom::Canvas *c, int y, int n, const dom::RGBA *rows) override {
        auto it = g_canvases.find(c);
        auto bt = g_tiledBuilds.find(c);
        if (it == g_canvases.end() || bt == g_tiledBuilds.end()) return false;
        GpuCanvas &g = it->second;
        TiledBuild &b = bt->second;
        if (g.tiles.empty() || n <= 0 || (y % kTile) + n > kTile) return false;
        const int ty = y / kTile;
        if (b.t16) {
            if (!b.zOk) return false;
            const uint64_t t0 = tex16NowUs();
            for (int tx = 0; tx < g.tileCols; ++tx) {
                const int x0 = tx * kTile, tw = std::min(kTile, g.width - x0);
                for (int r = 0; r < n && b.fmt[tx] != tex16::k4444; ++r) {
                    const uint8_t f = tex16::classify(
                        reinterpret_cast<const uint8_t *>(rows + (size_t)r * g.width + x0), (size_t)tw);
                    if (f > b.fmt[tx]) b.fmt[tx] = f;
                }
            }
            const bool bandEnd = (y % kTile) + n == kTile || y + n == g.height;
            if (b.useEncoded) {
                const int localY = y - b.bandY;
                std::memcpy(b.bandRows.data() + (size_t)localY * g.width,
                            rows, (size_t)g.width * n * sizeof(dom::RGBA));
            } else {
                b.zOk = deflateMore(b, (const uint8_t *)rows, (size_t)g.width * n * 4,
                                    bandEnd ? Z_FULL_FLUSH : Z_NO_FLUSH);
                if (!b.zOk) return false;
            }
            if (bandEnd) {
                if (!fillTileBand16(g, b, y + n)) return false;
                b.bandStart = b.out.size();
                b.bandY = y + n;
                b.fmt.assign((size_t)g.tileCols, tex16::k565);
            }
            b.us += tex16NowUs() - t0;
            (void)ty;
            return true;
        }
        for (int tx = 0; tx < g.tileCols; ++tx) {
            const int x0 = tx * kTile;
            const int tw = std::min(kTile, g.width - x0);
            b.tileRows.resize((size_t)tw * n * 4);
            for (int r = 0; r < n; ++r)
                memcpy(b.tileRows.data() + (size_t)r * tw * 4,
                       rows + (size_t)r * g.width + x0, (size_t)tw * 4);
            glBindTexture(GL_TEXTURE_2D, g.tiles[(size_t)ty * g.tileCols + tx]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y % kTile, tw, n,
                            GL_RGBA, GL_UNSIGNED_BYTE, b.tileRows.data());
            if (glGetError() != GL_NO_ERROR) return false;
        }
        if (!b.useEncoded && b.zOk)
            b.zOk = deflateMore(b, (const uint8_t *)rows, (size_t)g.width * n * 4, Z_NO_FLUSH);
        return true;
    }

    bool endTiledImage(dom::Canvas *c, bool ok) override {
        auto it = g_canvases.find(c);
        auto bt = g_tiledBuilds.find(c);
        bool done = ok && it != g_canvases.end() && bt != g_tiledBuilds.end();
        unsigned tbByFmt[4] = {0, 0, 0, 0};
        uint64_t tbUs = 0;
        if (bt != g_tiledBuilds.end()) {
            TiledBuild &b = bt->second;
            memcpy(tbByFmt, b.byFmt, sizeof tbByFmt);
            tbUs = b.us;
            if (b.useEncoded) {
                if (done && !b.encodedCopy.empty() && it != g_canvases.end()) {
                    it->second.deflated.swap(b.encodedCopy);
                    it->second.deflatedIsEncoded = true;
                } else {
                    done = false;
                }
            } else {
                // The compressed copy is how CPU readbacks get the pixels back;
                // without it the image cannot stay tiled.
                if (done && b.zOk) b.zOk = deflateMore(b, nullptr, 0, Z_FINISH);
                if (done && b.zOk && it != g_canvases.end()) {
                    it->second.deflated.swap(b.out);
                    it->second.deflated.shrink_to_fit();
                    it->second.deflatedIsEncoded = false;
                } else {
                    done = false;
                }
                deflateEnd(&b.zs);
            }
            g_tiledBuilds.erase(bt);
        }
        if (it == g_canvases.end()) return false;
        GpuCanvas &g = it->second;
        if (!done) {
            deleteTiles(g);
            g_canvases.erase(it);
            return false;
        }
        g.gpuValid = true;
        g.cpuValid = false;
        cbLog("[gpu-canvas-tile] ready c=%p %dx%d tiles=%u zip=%uKB\n", (void *)c,
              g.width, g.height, (unsigned)g.tiles.size(),
              (unsigned)(g.deflated.size() >> 10));
        if (g.tiles16) {
            g_tex16Saved += (uint64_t)g.width * g.height * 2u;
            cbLog("[gpu-tex16] tiles c=%p %dx%d 565=%u 5551=%u 4444=%u us=%llu saved=%lluKB\n",
                  (void *)c, g.width, g.height, tbByFmt[1], tbByFmt[2], tbByFmt[3],
                  (unsigned long long)tbUs, (unsigned long long)(g_tex16Saved >> 10));
        }
        maybeLogMemoryState("tiled-image");
        return true;
    }

    bool uploadPrepackedTiledImage(dom::Canvas *c, int w, int h,
                                   int tileSize, int cols, int rows,
                                   std::vector<canvas2d::PrepackedTile> &packed,
                                   std::vector<uint8_t> &encoded) override {
        const uint8_t *encodedData = encoded.data();
        const size_t encodedSize = encoded.size();
        if (!c || packed.size() != size_t(cols) * rows || encoded.empty() ||
            tileSize != kTile || w <= 0 || h <= 0 || cols <= 0 || rows <= 0 ||
            !tex16Enabled()) {
            return false;
        }
        g_empty.erase(c);
        GpuCanvas &g = g_canvases[c];
        if (g.texture || g.framebuffer || !g.tiles.empty()) return false;
        // Pools already low (a plugin preloading dozens of big pictures):
        // keep the encoded copy and defer GPU allocation until first draw.
        static constexpr uint64_t kDeferMargin = 12u << 20;
        const uint64_t need = (uint64_t)w * (uint64_t)h * 2u;
        // ux0:/data/runtime_defer_tiled.flag (device test): always defer, so the
        // retile-on-draw path runs without first filling the pools.
        const bool forceDefer = deferTiledEnabled();
        // Reuse a resident copy before considering deferral. Deferring a
        // duplicate would decode and upload the PNG again on the render
        // thread when the second canvas is first drawn. Do not merge by URL
        // or dimensions alone, and never reuse an in-progress tile build.
        if (!forceDefer) {
            for (const auto &entry : g_canvases) {
                const GpuCanvas &src = entry.second;
                if (src.width != w || src.height != h || !src.gpuValid ||
                    !src.tiles16 || src.tileCols != cols ||
                    src.tiles.size() != (size_t)cols * rows || !src.deflatedIsEncoded ||
                    g_tiledBuilds.count(entry.first) ||
                    !canvas2d::sameEncodedTiles(src.deflated, encodedData, encodedSize))
                    continue;
                g.tiles = src.tiles;
                g.tileCols = cols;
                g.tiles16 = true;
                g.width = w;
                g.height = h;
                g.gpuValid = true;
                g.cpuValid = false;
                g.deflated = src.deflated;
                g.deflatedIsEncoded = true;
                g.lastSampleFrame = vglGetFrameNumber();
                cbLog("[gpu-canvas-tile] shared c=%p from=%p %dx%d saved=%lluKB\n",
                      (void *)c, (void *)entry.first, w, h, (unsigned long long)(need >> 10));
                return true;
            }
        }
        if (forceDefer || poolFree() < need + kDeferMargin) {
            g.deflated.assign(encodedData, encodedData + encodedSize);
            g.deflatedIsEncoded = true;
            g.imageCopy = true;
            g.cpuValid = true;
            g.gpuValid = false;
            g.width = g.height = 0;
#ifdef VITA
            if (!forceDefer) {
                const size_t used = (unsigned)mallinfo().uordblks;
                const size_t nlRoom = _newlib_heap_size_user > used ? _newlib_heap_size_user - used : 0;
                const size_t room = nlRoom + vita_mem::kernelUserHeadroomBytes();
                if (pendingTiles.hold(w, h, packed, encoded, vglGetFrameNumber(), room))
                    cbLog("[gpu-canvas-tile] held worker tiles %dx%d room=%uKB\n", w, h, unsigned(room >> 10));
            }
#endif
            ++g_tiledDeferred;
            if (g_tiledDeferred <= 16 || (g_tiledDeferred % 16) == 0)
                cbLog("[gpu-canvas-tile] deferred upload c=%p %dx%d pools_free=%lluKB n=%llu\n",
                      (void *)c, w, h, (unsigned long long)(poolFree() >> 10),
                      (unsigned long long)g_tiledDeferred);
            return true;
        }
        g.deflated.swap(encoded);
        g.deflatedIsEncoded = true;
        if (uploadTiles(c, g, w, h, cols, rows, packed.data())) return true;
        g.deflated.swap(encoded);
        g_canvases.erase(c);
        return false;
    }

    bool uploadTiles(dom::Canvas *c, GpuCanvas &g, int w, int h, int cols, int rows,
                     const canvas2d::PrepackedTile *ptiles) {
        const size_t totalTiles = (size_t)cols * (size_t)rows;
        std::vector<GLuint> tiles(totalTiles, 0);
        glGenTextures((GLsizei)totalTiles, tiles.data());
        const bool preferRam = picturesPreferRamWithHeadroom((size_t)w * (size_t)h * 2u);
        if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
        const uint64_t t0 = tex16NowUs();
        unsigned byFmt[4] = {0, 0, 0, 0};
        for (size_t i = 0; i < totalTiles; ++i) {
            const canvas2d::PrepackedTile &pt = ptiles[i];
            const GLuint t = tiles[i];
            bool ok = (t != 0 && pt.tw > 0 && pt.th > 0 &&
                       pt.packed16.size() >= (size_t)pt.tw * (size_t)pt.th * 2u);
            if (ok) {
                glBindTexture(GL_TEXTURE_2D, t);
                glTexImage2D(GL_TEXTURE_2D, 0, tex16GlFormat(pt.texFmt), pt.tw, pt.th, 0,
                             tex16GlFormat(pt.texFmt), tex16GlType(pt.texFmt),
                             pt.packed16.data());
                ok = (glGetError() == GL_NO_ERROR && vglGetTexDataPointer(GL_TEXTURE_2D));
            }
            if (!ok) {
                if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
                cbLog("[gpu-canvas-tile] prepacked tile upload failed %dx%d (image %dx%d)\n",
                      pt.tw, pt.th, w, h);
                glDeleteTextures((GLsizei)totalTiles, tiles.data());
                return false;
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            byFmt[pt.texFmt & 3u]++;
        }
        if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
        const uint64_t upUs = tex16NowUs() - t0;
        g.tiles.take(std::move(tiles));
        g.tileCols = cols;
        g.tiles16 = true;
        g.width = w;
        g.height = h;
        g.gpuValid = true;
        g.cpuValid = false;
        g.lastSampleFrame = vglGetFrameNumber();
        g_tex16Saved += (uint64_t)w * (uint64_t)h * 2u;
        cbLog("[gpu-canvas-tile] prepacked c=%p %dx%d tiles=%dx%d 565=%u 5551=%u 4444=%u up_us=%llu zip=%uKB\n",
              (void *)c, w, h, cols, rows, byFmt[1], byFmt[2], byFmt[3],
              (unsigned long long)upUs, (unsigned)(g.deflated.size() >> 10));
        maybeLogMemoryState("tiled-image-prepacked");
        return true;
    }

    bool drawTiled(dom::Canvas *dst, const dom::Canvas *src, GpuCanvas &source,
                   int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh,
                   bool premultiplyRgb) {
        const dom::CanvasStyle &s = styleOf(dst);
        GpuCanvas *target = ensureTarget(dst);
        if (!target || !beginTarget(dst, *target)) return false;
        applyClip(dst);
        glActiveTexture(GL_TEXTURE0);
        float proj[16];
        buildCanvasProjection(dst->width, dst->height, proj);
        glUseProgram(g_textureProgram.handle);
        glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
        glUniform1f(g_textureProgram.alpha, s.globalAlpha);
        if (g_textureProgram.rgbPremultiply >= 0)
            glUniform1f(g_textureProgram.rgbPremultiply, premultiplyRgb ? 1.0f : 0.0f);
        const float kx = (float)dw / sw, ky = (float)dh / sh;
        const int tx0 = sx / kTile, tx1 = (sx + sw - 1) / kTile;
        const int ty0 = sy / kTile, ty1 = (sy + sh - 1) / kTile;
        for (int ty = ty0; ty <= ty1; ++ty) {
            for (int tx = tx0; tx <= tx1; ++tx) {
                const int ox = tx * kTile, oy = ty * kTile;
                const int tw = std::min(kTile, src->width - ox);
                const int th = std::min(kTile, src->height - oy);
                const int ix0 = std::max(sx, ox), ix1 = std::min(sx + sw, ox + tw);
                const int iy0 = std::max(sy, oy), iy1 = std::min(sy + sh, oy + th);
                if (ix0 >= ix1 || iy0 >= iy1) continue;
                // Same expression for a shared edge on both sides: no seams.
                const float fx0 = dx + (ix0 - sx) * kx, fx1 = dx + (ix1 - sx) * kx;
                const float fy0 = dy + (iy0 - sy) * ky, fy1 = dy + (iy1 - sy) * ky;
                float p[8];
                transformPoint(s, fx0, fy0, p[0], p[1]);
                transformPoint(s, fx1, fy0, p[2], p[3]);
                transformPoint(s, fx0, fy1, p[4], p[5]);
                transformPoint(s, fx1, fy1, p[6], p[7]);
                const float u0 = (float)(ix0 - ox) / tw, u1 = (float)(ix1 - ox) / tw;
                const float v0 = (float)(iy0 - oy) / th, v1 = (float)(iy1 - oy) / th;
                const float verts[16] = {
                    p[0], p[1], u0, v0,
                    p[2], p[3], u1, v0,
                    p[4], p[5], u0, v1,
                    p[6], p[7], u1, v1,
                };
                glBindTexture(GL_TEXTURE_2D, source.tiles[(size_t)ty * source.tileCols + tx]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                drawVertices(g_textureProgram, verts, 4);
            }
        }
        endTarget(dst, *target);
        return true;
    }

    void canvasCreated(dom::Canvas *c) override {
        if (layer.source == c) layer = {};
        g_lastOp = "canvasCreated"; g_lastOpCanvas = c;
        // Canvas width and height are separate JS properties. Allocating here
        // creates an intermediate Wx1 render target when Pixi resizes a new
        // canvas, then immediately destroys/recreates it for WxH. Vita3K's
        // GXM surface cache can observe the recycled backing address as two
        // distinct color surfaces. Defer allocation until the canvas is
        // actually rendered/read so the final dimensions are used directly.
        GpuCanvas &g = g_canvases[c];
        g.cpuValid = true;
        g.gpuValid = false;
        g.isSolid = false;
        if (c->pixels.empty()) g_blank.insert(c);
        else g_blank.erase(c);
        if (c->pixels.empty()) g_empty.insert(c);
        else g_empty.erase(c);
    }

    bool lazyBlankCanvases() override { return lazyBlankEnabled(); }

    void imageLoading(dom::Canvas *c) override {
        if (layer.source == c) layer = {};
        g_blank.erase(c);
        g_empty.erase(c);
        auto it = g_canvases.find(c);
        if (it != g_canvases.end()) it->second.isSolid = false;
        g_decoded.insert(c);
        if (tex16Enabled() && !c->pixels.empty())
            g_imageFmt[c] = ImageFmt{kFmtUnknown, c->width, c->height};
    }

    void imageDecoded(dom::Canvas *c, const uint8_t *encodedData = nullptr,
                      size_t encodedSize = 0) override {
        if (layer.source == c) layer = {};
        auto it = g_canvases.find(c);
        if (it != g_canvases.end()) {
            GpuCanvas &g = it->second;
            const size_t bytes = c->pixels.size() * sizeof(dom::RGBA);
            if (encodedData && encodedSize > 0 && g.gpuValid && g.cpuValid &&
                bytes >= kCpuBackingEvictBytes) {
                // Keep the original compressed image bytes instead of
                // running zlib deflate on raw RGBA: ~0.1 ms memcpy and 3-5x smaller.
                g.deflated.assign(encodedData, encodedData + encodedSize);
                g.deflatedIsEncoded = true;
                std::vector<dom::RGBA>().swap(c->pixels);
                g_cpuBytesEvicted += bytes;
                g.imageCopy = true;
                return;
            }
            evictCpuBacking(c, g, "decoded-image", true, bytes / 2);
            g.imageCopy = g.gpuValid && g.cpuValid;
        }
    }

    bool uploadPrepackedImage(dom::Canvas *c, uint8_t texFmt,
                              const uint8_t *packed16, size_t packedBytes,
                              const uint8_t *encodedData, size_t encodedSize,
                              int reqTexW = 0, int reqTexH = 0) override {
        if (!c || c->width <= 0 || c->height <= 0 || !packed16 || !tex16Enabled())
            return false;
        const int uw = (reqTexW > 0 && reqTexW <= c->width) ? reqTexW : c->width;
        const int uh = (reqTexH > 0 && reqTexH <= c->height) ? reqTexH : c->height;
        const size_t expected = (size_t)uw * (size_t)uh * 2u;
        if (packedBytes < expected || texFmt == tex16::kRgba8) return false;
        g_blank.erase(c);
        g_empty.erase(c);
        g_decoded.insert(c);
        g_imageFmt[c] = ImageFmt{texFmt, c->width, c->height};
        GpuCanvas &g = g_canvases[c];
        g.isSolid = false;
        g.cpuValid = true;
        g.gpuValid = false;
        const uint64_t t0 = tex16NowUs();
        const size_t estBytes = (size_t)uw * (size_t)uh * tex16::bytesPerPixel(texFmt);
        const bool preferRam = !g.texture && picturesPreferRamWithHeadroom(estBytes);
        if (preferRam) vglHrpgTexturesPreferRam(GL_TRUE);
        const bool allocOk = allocateTextureImpl(c, g, uw, uh);
        if (preferRam) vglHrpgTexturesPreferRam(GL_FALSE);
        if (!allocOk || !g.texture || g.texFmt != texFmt ||
            texWidth(g) != uw || texHeight(g) != uh) {
            g_imageFmt.erase(c);
            return false;
        }
        glBindTexture(GL_TEXTURE_2D, g.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, uw, uh,
                        tex16GlFormat(texFmt), tex16GlType(texFmt), packed16);
        if (glGetError() != GL_NO_ERROR) {
            retireTextureOnly(g);
            return false;
        }
        g.gpuValid = true;
        g.lastUseOp = ++g_opCounter;
        g.lastSampleFrame = vglGetFrameNumber();
        if (encodedData && encodedSize > 0) {
            g.deflated.assign(encodedData, encodedData + encodedSize);
            g.deflatedIsEncoded = true;
            g.imageCopy = true;
            std::vector<dom::RGBA>().swap(c->pixels);
        }
        g_tex16LastScanUs = 0;
        g_tex16LastPackUs = 0;
        noteTex16Upload(c, texFmt, tex16NowUs() - t0, "prepack");
        return true;
    }

    // APNG/GIF frame players (Saihate's PixiApngAndGif) build every frame as
    // its own full-size canvas with putImageData. Kept as CPU pixels until
    // first drawn, dozens of 816x624 frames (2 MB each) ran the heap out.
    // Such a canvas is an image from here on: 16-bit texture now, compressed
    // master copy, and frame-boundary eviction may drop the texture later.
    void fullPutDone(dom::Canvas *c) override {
        if (!c || (size_t)c->width * (size_t)c->height * 4u < (1u << 20)) return;
        auto it = g_canvases.find(c);
        if (it != g_canvases.end() && (it->second.framebuffer || !it->second.tiles.empty()))
            return;
        imageLoading(c);
        if (!nativeTexture(c)) return;
        // Skip synchronous zlib deflate (~1 s per 816x624 frame) while plenty
        // of newlib heap is free and resident CPU pixel buffers are modest;
        // sweepIdleEvictions / scene-trim will compress later if RAM tightens.
        uint64_t cpuResident = 0;
        for (const auto &entry : g_canvases) {
            const dom::Canvas *oc = entry.first;
            if (oc && !oc->pixels.empty())
                cpuResident += (uint64_t)oc->pixels.size() * sizeof(dom::RGBA);
        }
        if (cachedNewlibHeapRoom() >= (48u << 20) && cpuResident < (24ull << 20)) {
            g_canvases[c].imageCopy = true;
            return;
        }
        imageDecoded(c);
        static unsigned n = 0;
        if (++n <= 8 || (n % 32) == 0)
            cbLog("[gpu-canvas] full put -> image c=%p %dx%d zip=%uKB n=%u\n", (void *)c,
                  c->width, c->height, (unsigned)(g_canvases[c].deflated.size() >> 10), n);
    }

    void canvasFreed(dom::Canvas *c) override {
        if (layer.source == c) dropLayer();
        dropRowCache(c);
        dropPixelLookup(c);
        g_lastOp = "canvasFreed"; g_lastOpCanvas = c;
        g_imageFmt.erase(c);
        g_blank.erase(c);
        g_empty.erase(c);
        g_decoded.erase(c);
        g_noScale.erase(c);
        auto it = g_canvases.find(c);
        if (it == g_canvases.end()) return;
        if (it->second.keepCpuCopy) {
            if (g_pinnedCpuBytes >= it->second.pinnedCpuBytes)
                g_pinnedCpuBytes -= it->second.pinnedCpuBytes;
            it->second.keepCpuCopy = false;
            it->second.pinnedCpuBytes = 0;
        }
        retireGpuCanvas(it->second);
        g_canvases.erase(it);
        collectRetired();
    }

    bool syncToCpu(dom::Canvas *c) override {
        g_lastOp = "syncToCpu"; g_lastOpCanvas = c;
        const size_t count = (size_t)c->width * c->height;
        auto it = g_canvases.find(c);
        if (it == g_canvases.end()) return false;
        GpuCanvas *probe = &it->second;
        // CPU pixels of a tiled image: back to a plain canvas, so CPU edits
        // never leave stale tiles behind.
        if (!probe->tiles.empty()) return untileCanvas(c, *probe);
        if (probe->cpuValid && c->pixels.size() >= count) return false;
        GpuCanvas *g = probe;
        if (!g->deflated.empty()) {
            if (restorePixelsFromDeflated(c, *g)) {
                g->cpuValid = true;
                std::vector<uint8_t>().swap(g->deflated);
                g->deflatedIsEncoded = false;
                const size_t outLen = count * sizeof(dom::RGBA);
                pinCpuCopyIfImage(c, *g, outLen);
                g_cpuBytesRestored += outLen;
                cbLog("[gpu-canvas-mem] restore-inflate c=%p %dx%d bytes=%u total=%lluKB\n",
                            (void *)c, c->width, c->height, (unsigned)outLen,
                            (unsigned long long)(g_cpuBytesRestored / 1024u));
                return true;
            }
            g->deflated.clear();
            g->deflatedIsEncoded = false;
            std::vector<dom::RGBA>().swap(c->pixels);
        }
        if (!g->gpuValid) return false;
        g = ensureTarget(c);
        if (!g) return false;

        if (g->texW) {
            // Scaled texture: read it, then stretch back to canvas size.
            // Read into the end of the pixel buffer and stretch in place: no
            // second big block (heap fragmentation).
            const int tw = texWidth(*g), th = texHeight(*g);
            if (!vita_mem::canAlloc(count * sizeof(dom::RGBA))) return false;
            c->pixels.resize(count);
            uint8_t *buf = reinterpret_cast<uint8_t *>(c->pixels.data());
            unbindTarget();
            glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer);
            glReadPixels(0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE,
                         buf + (count - (size_t)tw * th) * sizeof(dom::RGBA));
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_boundFb = 0;
            if (glGetError() != GL_NO_ERROR) return false;
            upscaleInPlace(buf, tw, th, c->width, c->height);
        } else {
        c->pixels.resize(count);
        unbindTarget();
        glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer);
        glReadPixels(0, 0, c->width, c->height,
                     GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFb = 0;
        if (glGetError() != GL_NO_ERROR) return false;
        }
        g->cpuValid = true;
        const uint64_t bytes = (uint64_t)count * sizeof(dom::RGBA);
        pinCpuCopyIfImage(c, *g, (size_t)bytes);
        g_cpuBytesRestored += bytes;
        cbLog("[gpu-canvas-mem] restore c=%p %dx%d bytes=%llu total=%lluKB\n",
                    (void *)c, c->width, c->height,
                    (unsigned long long)bytes,
                    (unsigned long long)(g_cpuBytesRestored / 1024u));
        return true;
    }

    bool readPixels(dom::Canvas *c, int x, int y, int w, int h,
                    uint8_t *out) override {
        if (!out || w <= 0 || h <= 0) return false;
        GpuCanvas *g = ensureTarget(c);
        if (!g || !uploadCpu(c, *g)) return false;

        std::memset(out, 0, (size_t)w * h * 4);
        const int x0 = std::max(0, x);
        const int y0 = std::max(0, y);
        const int x1 = std::min(c->width, x + w);
        const int y1 = std::min(c->height, y + h);
        if (x1 <= x0 || y1 <= y0) return true;

        const int rw = x1 - x0, rh = y1 - y0;
        if (g->texW) {
            // Read only the stored rows the bilinear samples of y0..y1-1
            // touch (sampleBilinear's v mapping), not the whole texture: a
            // full read of a 2400x2400 map stored at 0.756 was a 13 MB
            // buffer that the heap could not give (Felvidek collision map).
            const int tw = texWidth(*g), th = texHeight(*g);
            auto rowOf = [&](int cy) {
                float v = (cy + 0.5f) * th / c->height - 0.5f;
                if (v < 0) v = 0;
                return std::min((int)v, th - 1);
            };
            const int sy0 = rowOf(y0);
            const int sy1 = std::min(rowOf(y1 - 1) + 1, th - 1);
            const int sn = sy1 - sy0 + 1;
            const size_t bandBytes = (size_t)tw * sn * 4;
            if (!vita_mem::canAlloc(bandBytes)) return false;
            std::vector<uint8_t> band(bandBytes);
            unbindTarget();
            glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer);
            // Same partial-read y convention as the unscaled path below.
            glReadPixels(0, th - (sy0 + sn), tw, sn, GL_RGBA, GL_UNSIGNED_BYTE, band.data());
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_boundFb = 0;
            if (glGetError() != GL_NO_ERROR) return false;
            // sampleBilinear over the band: rows above sy0 are never read, so
            // point the source sy0 rows earlier and keep the full height.
            const uint8_t *base = band.data() - (ptrdiff_t)sy0 * tw * 4;
            for (int row = 0; row < rh; ++row)
                for (int col = 0; col < rw; ++col)
                    sampleBilinear(base, tw, th, x0 + col, y0 + row, c->width, c->height,
                                   out + ((size_t)(y0 - y + row) * w + (x0 - x + col)) * 4);
            return true;
        }
        std::vector<uint8_t> tmp((size_t)rw * rh * 4);
        unbindTarget();
        glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer);
        // Pinned vitaGL maps a partial FBO read's y to height-(y+rh),
        // but returns rows in texture order. Convert Canvas top-left y here.
        // Without this, Window.getPixel(102,150) samples row 41 (dark green).
        glReadPixels(x0, c->height - y1, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_boundFb = 0;
        if (glGetError() != GL_NO_ERROR) return false;

        const int dstX = x0 - x;
        const int dstY = y0 - y;
        for (int row = 0; row < rh; ++row) {
            std::memcpy(out + ((size_t)(dstY + row) * w + dstX) * 4,
                        tmp.data() + (size_t)row * rw * 4,
                        (size_t)rw * 4);
        }
        return true;
    }

    const dom::RGBA *sourceRows(const dom::Canvas *c, int y0, int n) override {
        return sourceRowsImpl(c, y0, n);
    }

    bool exactPixel(dom::Canvas *c, int x, int y, uint32_t *rgba) override {
        return exactPixelImpl(c, x, y, rgba);
    }

    void cpuModified(dom::Canvas *c) override {
        if (layer.source == c) layer = {};
        dropRowCache(c);
        dropPixelLookup(c);
        {
            // Keep the live CPU-backing counter meaningful: it is what the
            // sweep's budget is compared against.
            const uint64_t bytes = (uint64_t)c->pixels.size() * sizeof(dom::RGBA);
            g_cpuBytesLive = (g_cpuBytesLive >= bytes) ? (g_cpuBytesLive - bytes) : 0;
            g_cpuBytesLive += bytes;
        }
        g_lastOp = "cpuModified"; g_lastOpCanvas = c;
        g_imageFmt.erase(c);   // edited on the CPU: no longer a plain decoded image
        g_blank.erase(c);
        g_empty.erase(c);
        std::vector<uint8_t>().swap(g_canvases[c].deflated);
        g_canvases[c].deflatedIsEncoded = false;
        // A CPU fallback must invalidate an existing GPU copy, but it should
        // not allocate a texture/FBO merely because CPU pixels changed. Keep
        // allocation lazy until the canvas is actually rendered or sampled.
        GpuCanvas &g = g_canvases[c];
        g.cpuValid = true;
        g.gpuValid = false;
        g.isSolid = false;
        // The compressed copy was just dropped: the CPU pixels are now the
        // only master, so the texture must not be treated as a droppable
        // decoded image (imageDecoded sets this again for real decodes).
        g.imageCopy = false;
    }

    bool fillRect(dom::Canvas *c, int x, int y, int w, int h) override {
        // [vita] tiny surfaces are cheaper on the CPU than one GXM render
        // target from the shared finite pool (canvas-mode MV allocates RTs
        // for every canvas, including 1x1 scraps).
        if ((int64_t)c->width * c->height < 262144) return false;
        logSmallOp("fillRect", c, w * 1000 + h);
        // [vita] tiny surfaces and write-once window canvases stay CPU-drawn
        // so they never trigger a 40-58 ms sceGxmCreateRenderTarget stall.
        if (c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        const dom::CanvasStyle &s = styleOf(c);
        if (w == 0 || h == 0) return true;
        if (w < 0 || h < 0) return false;
        // Full-canvas white saturation fill (MV ToneSprite gray > 0 or plugin
        // screen desaturation) -> single-pass GPU tint shader, zero readback.
        if (s.gco == dom::Gco::SATURATION && !s.hasPatternFill && !s.hasGradientFill &&
            !s.clipping && s.fillA == 255 && s.fillR == 255 && s.fillG == 255 && s.fillB == 255 &&
            std::fabs(s.m01) < 1e-6f && std::fabs(s.m10) < 1e-6f && g_tintProgram.handle) {
            float ax, ay, bx, by;
            transformPoint(s, (float)x, (float)y, ax, ay);
            transformPoint(s, (float)(x + w), (float)(y + h), bx, by);
            const float x0 = std::min(ax, bx), x1 = std::max(ax, bx);
            const float y0 = std::min(ay, by), y1 = std::max(ay, by);
            if (x0 <= 0.001f && y0 <= 0.001f &&
                x1 >= (float)c->width - 0.001f && y1 >= (float)c->height - 0.001f) {
                const int gray = std::max(0, std::min(255, (int)std::lround(s.globalAlpha * 255.0f)));
                if (gray <= 0) return true;
                return tintBlit(c, c, 0, 0, c->width, c->height, 0, 0, 0, 0, 0, 0, 0, gray);
            }
        }
        if (s.hasGradientFill) {
            if (s.gradientStops.size() > 4) return false;
            if (s.hasTransform) {
                if (std::fabs(s.m01) > 1e-6f || std::fabs(s.m10) > 1e-6f)
                    return false;
                if (s.isRadial && std::fabs(std::fabs(s.m00) - std::fabs(s.m11)) > 1e-5f)
                    return false;
            }
        }

        // Full-canvas opaque solid fill -> hardware glClear (discards old
        // surface contents on TBDR), and skip if the canvas already holds
        // this exact solid color (e.g. _blackScreen right after clearBeforeRender).
        if (!s.hasPatternFill && !s.hasGradientFill && !s.clipping &&
            s.gco == dom::Gco::SOURCE_OVER && s.fillA == 255 &&
            s.globalAlpha >= 0.999f &&
            std::fabs(s.m01) < 1e-6f && std::fabs(s.m10) < 1e-6f) {
            float ax, ay, bx, by;
            transformPoint(s, (float)x, (float)y, ax, ay);
            transformPoint(s, (float)(x + w), (float)(y + h), bx, by);
            const float x0 = std::min(ax, bx), x1 = std::max(ax, bx);
            const float y0 = std::min(ay, by), y1 = std::max(ay, by);
            if (x0 <= 0.001f && y0 <= 0.001f &&
                x1 >= (float)c->width - 0.001f && y1 >= (float)c->height - 0.001f) {
                const uint32_t rgba = (uint32_t)s.fillR | ((uint32_t)s.fillG << 8) |
                                      ((uint32_t)s.fillB << 16) | (255u << 24);
                auto it = g_canvases.find(c);
                if (it != g_canvases.end() && it->second.gpuValid &&
                    it->second.isSolid && it->second.solidRgba == rgba &&
                    it->second.width == c->width && it->second.height == c->height) {
                    return true;
                }
                if (g_gpuSkipMask & 2u) return true;
                GpuCanvas *g = ensureTarget(c);
                g_inClear = true;
                const bool begun = g && beginTarget(c, *g, /*discardContents=*/true);
                g_inClear = false;
                if (!begun) return false;
                glDisable(GL_SCISSOR_TEST);
                glClearColor(s.fillR / 255.0f, s.fillG / 255.0f, s.fillB / 255.0f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
                glClearColor(0.f, 0.f, 0.f, 1.f);
                g_empty.erase(c);
                endTarget(c, *g);
                g->isSolid = true;
                g->solidRgba = rgba;
                return true;
            }
        }

        bool patternPremultiply = false;
        bool solidPremultiply = false;
        GpuCanvas *patternSource = nullptr;
        if (s.hasPatternFill) {
            if (!s.patternCanvas || s.patternCanvas == c ||
                !s.patternRepeatX || !s.patternRepeatY)
                return false;
            if (!applyImageBlend(s.gco, patternPremultiply)) return false;
            patternSource = ensureTexture(s.patternCanvas);
            if (!patternSource || !patternSource->tiles.empty() ||
                !uploadCpu(s.patternCanvas, *patternSource))
                return false;
            patternSource->lastUseOp = ++g_opCounter;
            patternSource->lastSampleFrame = vglGetFrameNumber();
        } else if (!applySolidBlend(s, solidPremultiply)) {
            return false;
        }
        if (s.hasGradientFill && solidPremultiply)
            return false;
        if (g_gpuSkipMask & (s.hasGradientFill ? 1u : 2u)) return true;

        float p[8];
        transformPoint(s, (float)x,     (float)y,     p[0], p[1]);
        transformPoint(s, (float)x + w, (float)y,     p[2], p[3]);
        transformPoint(s, (float)x,     (float)y + h, p[4], p[5]);
        transformPoint(s, (float)x + w, (float)y + h, p[6], p[7]);
        const float minX = std::min(std::min(p[0], p[2]), std::min(p[4], p[6]));
        const float maxX = std::max(std::max(p[0], p[2]), std::max(p[4], p[6]));
        const float minY = std::min(std::min(p[1], p[3]), std::min(p[5], p[7]));
        const float maxY = std::max(std::max(p[1], p[3]), std::max(p[5], p[7]));
        if (maxX <= 0.0f || maxY <= 0.0f || minX >= (float)c->width || minY >= (float)c->height)
            return true;

        GpuCanvas *g = ensureTarget(c);
        if (!g || !beginTarget(c, *g)) return false;
        applyClip(c);

        const float verts[16] = {
            p[0], p[1], 0.f, 0.f,
            p[2], p[3], 0.f, 0.f,
            p[4], p[5], 0.f, 0.f,
            p[6], p[7], 0.f, 0.f,
        };
        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        if (s.hasPatternFill && patternSource) {
            const int pw = s.patternCanvas->width;
            const int ph = s.patternCanvas->height;
            const bool canHwRepeat = !patternSource->texW && isPow2(pw) && isPow2(ph);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, patternSource->texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

            glUseProgram(g_textureProgram.handle);
            glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
            glUniform1f(g_textureProgram.alpha, s.globalAlpha);
            if (g_textureProgram.rgbPremultiply >= 0)
                glUniform1f(g_textureProgram.rgbPremultiply,
                            patternPremultiply ? 1.0f : 0.0f);

            if (canHwRepeat) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
                const float u0 = (float)x / pw;
                const float v0 = (float)y / ph;
                const float u1 = (float)(x + w) / pw;
                const float v1 = (float)(y + h) / ph;
                const float patternVerts[16] = {
                    p[0], p[1], u0, v0,
                    p[2], p[3], u1, v0,
                    p[4], p[5], u0, v1,
                    p[6], p[7], u1, v1,
                };
                drawVertices(g_textureProgram, patternVerts, 4);
                glBindTexture(GL_TEXTURE_2D, patternSource->texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            } else {
                // PowerVR SGX543 / SceGxm GL_REPEAT on NPOT or scaled textures produces
                // dark wrap seams. Tile explicitly with GL_CLAMP_TO_EDGE quads instead.
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                const int tx0 = (int)std::floor((float)x / pw);
                const int tx1 = (int)std::ceil((float)(x + w) / pw) - 1;
                const int ty0 = (int)std::floor((float)y / ph);
                const int ty1 = (int)std::ceil((float)(y + h) / ph) - 1;
                const int64_t tileCount = (int64_t)(tx1 - tx0 + 1) * (int64_t)(ty1 - ty0 + 1);
                if (tileCount <= 0 || tileCount > 256) {
                    endTarget(c, *g);
                    return false;
                }
                static std::vector<float> pverts;
                pverts.clear();
                pverts.reserve((size_t)tileCount * 24);
                for (int ty = ty0; ty <= ty1; ++ty) {
                    const float oy = (float)ty * ph;
                    const float ry0 = std::max((float)y, oy);
                    const float ry1 = std::min((float)(y + h), oy + ph);
                    if (ry1 <= ry0) continue;
                    const float v0 = (ry0 - oy) / ph;
                    const float v1 = (ry1 - oy) / ph;
                    for (int tx = tx0; tx <= tx1; ++tx) {
                        const float ox = (float)tx * pw;
                        const float rx0 = std::max((float)x, ox);
                        const float rx1 = std::min((float)(x + w), ox + pw);
                        if (rx1 <= rx0) continue;
                        const float u0 = (rx0 - ox) / pw;
                        const float u1 = (rx1 - ox) / pw;
                        float q[8];
                        transformPoint(s, rx0, ry0, q[0], q[1]);
                        transformPoint(s, rx1, ry0, q[2], q[3]);
                        transformPoint(s, rx0, ry1, q[4], q[5]);
                        transformPoint(s, rx1, ry1, q[6], q[7]);
                        const float tri[24] = {
                            q[0], q[1], u0, v0,  q[2], q[3], u1, v0,  q[4], q[5], u0, v1,
                            q[4], q[5], u0, v1,  q[2], q[3], u1, v0,  q[6], q[7], u1, v1,
                        };
                        pverts.insert(pverts.end(), tri, tri + 24);
                    }
                }
                if (!pverts.empty()) {
                    glEnableVertexAttribArray(g_textureProgram.pos);
                    if (g_textureProgram.uv >= 0)
                        glEnableVertexAttribArray(g_textureProgram.uv);
                    const size_t totalV = pverts.size() / 4;
                    size_t doneV = 0;
                    while (doneV < totalV) {
                        GLsizei b = batchOf((GLsizei)(totalV - doneV));
                        if (b <= 0) break;
                        glVertexAttribPointer(g_textureProgram.pos, 2, GL_FLOAT, GL_FALSE,
                                              4 * sizeof(float), pverts.data() + doneV * 4);
                        if (g_textureProgram.uv >= 0)
                            glVertexAttribPointer(g_textureProgram.uv, 2, GL_FLOAT, GL_FALSE,
                                                  4 * sizeof(float), pverts.data() + doneV * 4 + 2);
                        glDrawArrays(GL_TRIANGLES, 0, b);
                        doneV += (size_t)b;
                    }
                }
            }
        } else if (s.hasGradientFill) {
            float gx0 = s.gx0, gy0 = s.gy0, gx1 = s.gx1, gy1 = s.gy1;
            float r0 = s.gradRadius0, r1 = s.gradRadius1;
            if (s.hasTransform) {
                transformPoint(s, s.gx0, s.gy0, gx0, gy0);
                transformPoint(s, s.gx1, s.gy1, gx1, gy1);
                const float rScale = std::fabs(s.m00);
                r0 *= rScale;
                r1 *= rScale;
            }
            glUseProgram(g_gradientProgram.handle);
            glUniformMatrix4fv(g_gradientProgram.wvp, 1, GL_FALSE, proj);
            glUniform1f(g_gradientProgram.alpha, s.globalAlpha);
            glUniform2f(g_gradientProgram.gradP0, gx0 * g_targetSX, gy0 * g_targetSY);
            glUniform2f(g_gradientProgram.gradP1, gx1 * g_targetSX, gy1 * g_targetSY);
            glUniform1f(g_gradientProgram.gradRadius0, r0 * g_targetSX);
            glUniform1f(g_gradientProgram.gradRadius1, r1 * g_targetSX);
            glUniform1f(g_gradientProgram.gradMode,
                        s.isRadial ? 2.0f : (s.gradientVertical ? 1.0f : 0.0f));
            setGradientStopUniforms(s);
            drawVertices(g_gradientProgram, verts, 4);
            g_areaGrad += quadArea(p, c);
        } else {
            glUseProgram(g_solidProgram.handle);
            glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
            glUniform4f(g_solidProgram.color,
                        s.fillR / 255.0f, s.fillG / 255.0f,
                        s.fillB / 255.0f,
                        (s.fillA / 255.0f) * s.globalAlpha);
            if (g_solidProgram.rgbPremultiply >= 0)
                glUniform1f(g_solidProgram.rgbPremultiply,
                            solidPremultiply ? 1.0f : 0.0f);
            drawVertices(g_solidProgram, verts, 4);
            g_areaFill += quadArea(p, c);
        }
        endTarget(c, *g);
        return true;
    }

    bool drawRadialLightBatch(dom::Canvas *c, float bgR, float bgG, float bgB,
                              const canvas2d::RadialLightItem *items, size_t n) override {
        if ((int64_t)c->width * c->height < kMinGpuTargetPixels) return false;
        if (g_gpuSkipMask & 1u) return true;
        GpuCanvas *g = ensureTarget(c);
        // The plugin already calculated every light, including flicker
        // and its random draws. Avoid submitting a redundant white mask.
        if (g && !g->texW && !g->texH &&
            canvas2d::radialMaskSaturates(c->width, c->height, items, n)) {
            if (g->gpuValid && g->isSolid && g->solidRgba == 0xffffffffu) return true;
            bgR = bgG = bgB = 1.f;
            n = 0;
        }
        g_inClear = true;
        const bool begun = g && beginTarget(c, *g, /*discardContents=*/true);
        g_inClear = false;
        if (!begun) return false;

        glDisable(GL_SCISSOR_TEST);
        glClearColor(bgR, bgG, bgB, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        g_empty.erase(c);

        if (n == 0) {
            endTarget(c, *g);
            g->isSolid = true;
            g->solidRgba = (uint32_t)(bgR * 255.0f + 0.5f) |
                           ((uint32_t)(bgG * 255.0f + 0.5f) << 8) |
                           ((uint32_t)(bgB * 255.0f + 0.5f) << 16) |
                           (255u << 24);
            return true;
        }

        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE);

        // Pass 1: fast pre-baked radial texture path for simple grayscale
        // 2-stop lights (r == g == b, r0 <= 0.5, brightness <= 0.001).
        // Group same-intensity quads into one glDrawArrays(GL_TRIANGLES) call.
        const GLuint falloffTex = ensureRadialFalloffTex();
        static std::vector<float> texVerts;
        bool texBound = false;
        float curAlpha = -1.0f;
        texVerts.clear();

        auto flushTexVerts = [&]() {
            if (texVerts.empty()) return;
            if (!texBound) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, falloffTex);
                glUseProgram(g_textureProgram.handle);
                glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
                if (g_textureProgram.rgbPremultiply >= 0)
                    glUniform1f(g_textureProgram.rgbPremultiply, 1.0f);
                glEnableVertexAttribArray(g_textureProgram.pos);
                if (g_textureProgram.uv >= 0)
                    glEnableVertexAttribArray(g_textureProgram.uv);
                texBound = true;
            }
            glUniform1f(g_textureProgram.alpha, curAlpha);
            const size_t totalV = texVerts.size() / 4;
            size_t doneV = 0;
            while (doneV < totalV) {
                GLsizei b = batchOf((GLsizei)(totalV - doneV));
                if (b <= 0) break;
                glVertexAttribPointer(g_textureProgram.pos, 2, GL_FLOAT, GL_FALSE,
                                      4 * sizeof(float), texVerts.data() + doneV * 4);
                if (g_textureProgram.uv >= 0)
                    glVertexAttribPointer(g_textureProgram.uv, 2, GL_FLOAT, GL_FALSE,
                                          4 * sizeof(float), texVerts.data() + doneV * 4 + 2);
                glDrawArrays(GL_TRIANGLES, 0, b);
                doneV += (size_t)b;
            }
            texVerts.clear();
        };

        bool gradBound = false;
        for (size_t i = 0; i < n; ++i) {
            const canvas2d::RadialLightItem &it = items[i];
            if (it.r1 <= 0.5f || it.x1 <= it.x0 || it.y1 <= it.y0) continue;
            const bool canTex = falloffTex != 0 &&
                it.r0 <= 0.5f && it.brightness <= 0.001f &&
                std::fabs(it.r - it.g) < 0.002f && std::fabs(it.r - it.b) < 0.002f;
            if (canTex) {
                gradBound = false;
                if (curAlpha >= 0.0f && std::fabs(it.r - curAlpha) > 0.002f)
                    flushTexVerts();
                curAlpha = it.r;
                const float invDiam = 1.0f / (2.0f * it.r1);
                const float u0 = (it.x0 - (it.cx - it.r1)) * invDiam;
                const float u1 = (it.x1 - (it.cx - it.r1)) * invDiam;
                const float v0 = (it.y0 - (it.cy - it.r1)) * invDiam;
                const float v1 = (it.y1 - (it.cy - it.r1)) * invDiam;
                const float tri[24] = {
                    it.x0, it.y0, u0, v0,  it.x1, it.y0, u1, v0,  it.x0, it.y1, u0, v1,
                    it.x0, it.y1, u0, v1,  it.x1, it.y0, u1, v0,  it.x1, it.y1, u1, v1,
                };
                texVerts.insert(texVerts.end(), tri, tri + 24);
                g_areaGrad += (double)(it.x1 - it.x0) * (double)(it.y1 - it.y0);
            } else {
                flushTexVerts();
                texBound = false;
                if (!gradBound) {
                    glUseProgram(g_gradientProgram.handle);
                    glUniformMatrix4fv(g_gradientProgram.wvp, 1, GL_FALSE, proj);
                    glUniform1f(g_gradientProgram.alpha, 1.0f);
                    glUniform1f(g_gradientProgram.gradMode, 2.0f);
                    gradBound = true;
                }
                glUniform2f(g_gradientProgram.gradP0, it.cx * g_targetSX, it.cy * g_targetSY);
                glUniform2f(g_gradientProgram.gradP1, it.cx * g_targetSX, it.cy * g_targetSY);
                glUniform1f(g_gradientProgram.gradRadius0, it.r0 * g_targetSX);
                glUniform1f(g_gradientProgram.gradRadius1, it.r1 * g_targetSX);
                if (it.brightness <= 0.001f) {
                    glUniform1f(g_gradientProgram.gradCount, 2.0f);
                    glUniform1f(g_gradientProgram.gradPos[0], 0.0f);
                    glUniform4f(g_gradientProgram.gradColor[0], it.r, it.g, it.b, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[1], 1.0f);
                    glUniform4f(g_gradientProgram.gradColor[1], 0.0f, 0.0f, 0.0f, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[2], 1.0f);
                    glUniform4f(g_gradientProgram.gradColor[2], 0.0f, 0.0f, 0.0f, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[3], 1.0f);
                    glUniform4f(g_gradientProgram.gradColor[3], 0.0f, 0.0f, 0.0f, 1.0f);
                } else {
                    glUniform1f(g_gradientProgram.gradCount, 3.0f);
                    glUniform1f(g_gradientProgram.gradPos[0], 0.0f);
                    glUniform4f(g_gradientProgram.gradColor[0], 1.0f, 1.0f, 1.0f, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[1], it.brightness);
                    glUniform4f(g_gradientProgram.gradColor[1], it.r, it.g, it.b, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[2], 1.0f);
                    glUniform4f(g_gradientProgram.gradColor[2], 0.0f, 0.0f, 0.0f, 1.0f);
                    glUniform1f(g_gradientProgram.gradPos[3], 1.0f);
                    glUniform4f(g_gradientProgram.gradColor[3], 0.0f, 0.0f, 0.0f, 1.0f);
                }
                const float verts[16] = {
                    it.x0, it.y0, 0.f, 0.f,
                    it.x1, it.y0, 0.f, 0.f,
                    it.x0, it.y1, 0.f, 0.f,
                    it.x1, it.y1, 0.f, 0.f,
                };
                drawVertices(g_gradientProgram, verts, 4);
                g_areaGrad += (double)(it.x1 - it.x0) * (double)(it.y1 - it.y0);
            }
        }
        flushTexVerts();
        endTarget(c, *g);
        return true;
    }

    bool clearRect(dom::Canvas *c, int x, int y, int w, int h) override {
        // [vita] tiny surfaces are cheaper on the CPU than one GXM render
        // target from the shared finite pool (canvas-mode MV allocates RTs
        // for every canvas, including 1x1 scraps).
        if ((int64_t)c->width * c->height < 262144) return false;
        logSmallOp("clearRect", c, w * 1000 + h);
        // [vita] tiny surfaces and write-once window canvases stay CPU-drawn.
        if (c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        if (w == 0 || h == 0) return true;

        const dom::CanvasStyle &s = styleOf(c);

        // glScissor can represent translated/scaled rectangles exactly enough
        // for MV's Canvas usage, but not a rotated or sheared clear. Let the
        // CPU affine fallback handle those cases.
        if (std::fabs(s.m01) > 1e-6f || std::fabs(s.m10) > 1e-6f)
            return false;

        float ax, ay, bx, by;
        transformPoint(s, (float)x, (float)y, ax, ay);
        transformPoint(s, (float)(x + w), (float)(y + h), bx, by);

        int x0 = std::max(0, (int)std::floor(std::min(ax, bx)));
        int y0 = std::max(0, (int)std::floor(std::min(ay, by)));
        int x1 = std::min(c->width, (int)std::ceil(std::max(ax, bx)));
        int y1 = std::min(c->height, (int)std::ceil(std::max(ay, by)));

        // clip() is frozen in device coordinates. Intersect it with the clear
        // rectangle before issuing glClear so WindowLayer/nested Pixi masks
        // cannot erase pixels outside their clipping region.
        if (s.clipping) {
            const int clipX0 = std::max(0, (int)std::floor(s.clipX));
            const int clipY0 = std::max(0, (int)std::floor(s.clipY));
            const int clipX1 = std::min(c->width,
                (int)std::ceil(s.clipX + s.clipW));
            const int clipY1 = std::min(c->height,
                (int)std::ceil(s.clipY + s.clipH));
            x0 = std::max(x0, clipX0);
            y0 = std::max(y0, clipY0);
            x1 = std::min(x1, clipX1);
            y1 = std::min(y1, clipY1);
        }

        // An empty effective clip changes neither pixels nor their authority.
        if (x1 <= x0 || y1 <= y0) return true;
        // An already-empty canvas (brand new or just cleared) needs no FBO or clear.
        if (g_empty.count(c) != 0) return true;
        const bool fullClear = x0 == 0 && y0 == 0 &&
                               x1 == c->width && y1 == c->height;
        if (g_gpuSkipMask & 8u) return true;
        GpuCanvas *g = ensureTarget(c);
        g_inClear = true;
        const bool begun = g && beginTarget(c, *g, fullClear);
        g_inClear = false;
        if (!begun) return false;

        if (x1 > x0 && y1 > y0) {
            glEnable(GL_SCISSOR_TEST);
            // Same pixels a draw of this rect covers (pixel centres inside).
            // Rounding outward cleared a strip of the neighbouring tile that
            // the next tile draw did not cover again: grid lines on
            // scaled tilemap layers.
            const int sx0 = scaledEdge(x0, g_targetSX), sx1 = scaledEdge(x1, g_targetSX);
            const int sy0 = scaledEdge(y0, g_targetSY), sy1 = scaledEdge(y1, g_targetSY);
            glScissor(sx0, sy0, sx1 - sx0, sy1 - sy0);
            glClearColor(0.f, 0.f, 0.f, 0.f);
            glClear(GL_COLOR_BUFFER_BIT);
            glClearColor(0.f, 0.f, 0.f, 1.f);
            g_areaClear += (double)(x1 - x0) * (y1 - y0);
        }
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) {
            glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_boundFb = 0;
            cbLog("[gpu-canvas] clear failed %dx%d full=%d error=0x%x\n",
                  c->width, c->height, (int)fullClear, (unsigned)error);
            return false;
        }
        if (fullClear) {
            static uint64_t fullClears = 0;
            ++fullClears;
            if (fullClears <= 3 || fullClears % 300 == 0)
                cbLog("[gpu-canvas-clear] discard-upload count=%llu size=%dx%d\n",
                      (unsigned long long)fullClears, c->width, c->height);
        }
        endTarget(c, *g);
        if (fullClear) {
            g_empty.insert(c);
            g->isSolid = true;
            g->solidRgba = 0u;
        }
        return true;
    }

    bool drawImage(dom::Canvas *dst, const dom::Canvas *src,
                   int sx, int sy, int sw, int sh,
                   int dx, int dy, int dw, int dh) override {
        // [vita] see fillRect: keep tiny canvases off the GXM RT pool.
        if ((int64_t)dst->width * dst->height < 262144) return false;
        const uint64_t t0 = tex16NowUs();
        const bool ok = drawImageGpu(dst, src, sx, sy, sw, sh, dx, dy, dw, dh);
        const uint64_t us = tex16NowUs() - t0;
        if (us >= 25000u) {
            static unsigned slowN = 0;
            if (++slowN <= 32u)
                cbLog("[gpu-slow-draw] ms=%.1f ok=%d dst=%dx%d src=%dx%d sw=%d sh=%d gco=%d why=%s n=%u\n",
                      us / 1000.0, (int)ok, dst->width, dst->height, src->width, src->height,
                      sw, sh, (int)styleOf(dst).gco, ok ? "ok" : g_refuseWhy, slowN);
        }
        // Big canvases on the CPU path need full-size pixel blocks: say why.
        if (!ok && (int64_t)dst->width * dst->height >= 1000000) {
            static unsigned n = 0;
            if (++n <= 40 || (n % 100) == 0)
                cbLog("[gpu-refuse] drawImage dst=%dx%d src=%dx%d gco=%d why=%s n=%u\n",
                      dst->width, dst->height, src->width, src->height, (int)styleOf(dst).gco,
                      g_refuseWhy, n);
        }
        return ok;
    }

    bool drawImageGpu(dom::Canvas *dst, const dom::Canvas *src,
                      int sx, int sy, int sw, int sh,
                      int dx, int dy, int dw, int dh) {
        g_refuseWhy = "?";
        // [vita] see fillRect: keep tiny and write-once window canvases off the GXM RT pool.
        if (dst->preferCpu || (int64_t)dst->width * dst->height < 262144) return false;
        const dom::CanvasStyle &s = styleOf(dst);
        if (sw == 0 || sh == 0 || dw == 0 || dh == 0) return true;
        if (src == dst || sw < 0 || sh < 0 || dw < 0 || dh < 0) {
            g_refuseWhy = src == dst ? "self" : "empty";
            return false;
        }
        float fsx = (float)sx, fsy = (float)sy, fsw = (float)sw, fsh = (float)sh;
        float fdx = (float)dx, fdy = (float)dy, fdw = (float)dw, fdh = (float)dh;
        const bool outOfBounds = (sx < 0 || sy < 0 || sx + sw > src->width || sy + sh > src->height);
        if (outOfBounds) {
            if (s.gco != dom::Gco::SOURCE_OVER && s.gco != dom::Gco::LIGHTER) {
                g_refuseWhy = "source-rect";
                return false;
            }
            if (fsx < 0.0f) {
                const float cut = -fsx;
                if (cut >= fsw) return true;
                const float ratio = cut / fsw;
                fdx += fdw * ratio; fdw -= fdw * ratio;
                fsx = 0.0f; fsw -= cut;
            }
            if (fsy < 0.0f) {
                const float cut = -fsy;
                if (cut >= fsh) return true;
                const float ratio = cut / fsh;
                fdy += fdh * ratio; fdh -= fdh * ratio;
                fsy = 0.0f; fsh -= cut;
            }
            if (fsx + fsw > (float)src->width) {
                const float cut = (fsx + fsw) - (float)src->width;
                if (cut >= fsw) return true;
                const float ratio = cut / fsw;
                fdw -= fdw * ratio;
                fsw -= cut;
            }
            if (fsy + fsh > (float)src->height) {
                const float cut = (fsy + fsh) - (float)src->height;
                if (cut >= fsh) return true;
                const float ratio = cut / fsh;
                fdh -= fdh * ratio;
                fsh -= cut;
            }
            if (fsw <= 0.0f || fsh <= 0.0f || fdw <= 0.0f || fdh <= 0.0f) return true;
        }
        bool premultiplyRgb = false;
        if (!applyImageBlend(s.gco, premultiplyRgb)) { g_refuseWhy = "blend"; return false; }
        if (g_gpuSkipMask & 4u) return true;
        if (skipEmptySource(src, s.gco)) {
            ++g_emptySkips;
            g_areaEmptySkip += (double)fdw * fdh * std::fabs(s.m00 * s.m11 - s.m10 * s.m01);
            return true;
        }

        if (wantsRetile(src)) retileFromEncoded(const_cast<dom::Canvas *>(src));
        auto tiled = g_canvases.find(const_cast<dom::Canvas *>(src));
        if (tiled != g_canvases.end() && !tiled->second.tiles.empty() &&
            tiled->second.gpuValid) {
            tiled->second.lastUseOp = ++g_opCounter;
            tiled->second.lastSampleFrame = vglGetFrameNumber();
            g_refuseWhy = "tiled-target";
            return drawTiled(dst, src, tiled->second,
                             (int)std::floor(fsx + 0.5f), (int)std::floor(fsy + 0.5f),
                             std::max(1, (int)std::floor(fsw + 0.5f)),
                             std::max(1, (int)std::floor(fsh + 0.5f)),
                             (int)std::floor(fdx + 0.5f), (int)std::floor(fdy + 0.5f),
                             std::max(1, (int)std::floor(fdw + 0.5f)),
                             std::max(1, (int)std::floor(fdh + 0.5f)),
                             premultiplyRgb);
        }

        GpuCanvas *source = ensureTexture(const_cast<dom::Canvas *>(src));
        GpuCanvas *target = ensureTarget(dst);
        if (!source || !target || !uploadCpu(const_cast<dom::Canvas *>(src), *source)) {
            g_refuseWhy = !source ? "source-texture" : !target ? "target" : "source-upload";
            return false;
        }
        if (!beginTarget(dst, *target)) { g_refuseWhy = "target-upload"; return false; }

        applyClip(dst);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source->texture);
        // A scaled source is sampled between its texels.
        const GLint filter = source->texW ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);

        float p[8];
        transformPoint(s, fdx,       fdy,       p[0], p[1]);
        transformPoint(s, fdx + fdw, fdy,       p[2], p[3]);
        transformPoint(s, fdx,       fdy + fdh, p[4], p[5]);
        transformPoint(s, fdx + fdw, fdy + fdh, p[6], p[7]);

        const float u0 = fsx / src->width;
        const float v0 = fsy / src->height;
        const float u1 = (fsx + fsw) / src->width;
        const float v1 = (fsy + fsh) / src->height;
        const float verts[16] = {
            p[0], p[1], u0, v0,
            p[2], p[3], u1, v0,
            p[4], p[5], u0, v1,
            p[6], p[7], u1, v1,
        };

        float proj[16];
        buildCanvasProjection(dst->width, dst->height, proj);
        glUseProgram(g_textureProgram.handle);
        glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
        glUniform1f(g_textureProgram.alpha, s.globalAlpha);
        if (g_textureProgram.rgbPremultiply >= 0)
            glUniform1f(g_textureProgram.rgbPremultiply, premultiplyRgb ? 1.0f : 0.0f);
        drawVertices(g_textureProgram, verts, 4);
        g_areaDraw += quadArea(p, dst);
        endTarget(dst, *target);
        return true;
    }

    canvas2d::AdditiveLayer layer;
    dom::Canvas layerImage;
    uint32_t layerRetry = 0;

    void dropLayer() {
        layer = {};
        layerRetry = 0;
        if (layerImage.width) {
            canvasFreed(&layerImage);
            layerImage = {};
        }
    }

    bool prepareLayer(dom::Canvas *dst, const canvas2d::DrawItem *items, size_t n,
                      size_t &first, size_t &count) {
        if (!dst->attachedToDOM || n < 3 || n > 256 || styleOf(dst).clipping ||
            !g_spriteProgram.handle || g_gpuSkipMask || (int64_t)dst->width * dst->height > 524288)
            return false;
        const uint32_t frame = vglGetFrameNumber();
        if (!layer.observe(items, n, dst->width, dst->height, frame, first, count) ||
            layer.source == dst || !g_decoded.count(layer.source)) return false;
        const auto target = g_canvases.find(dst);
        if (target == g_canvases.end() || target->second.texW) return false;
        if (layer.valid) {
            const auto cached = g_canvases.find(&layerImage);
            if (cached != g_canvases.end() && cached->second.gpuValid) return true;
            layer.valid = false;
        }
        if (frame < layerRetry) return false;
        layerRetry = frame + 120;
        // Every build starts from a new, zero-filled image. Clearing the old
        // one in place left its last tile column and row behind on the Vita,
        // so each rebuild added the fog there again (F&H: white edge strips).
        {
            if (layerImage.width) canvasFreed(&layerImage);
            layerImage = {};
            // At most one 2 MiB cache. Do not displace active textures.
            if (vglMemFree(VGL_MEM_VRAM) < (12u << 20)) return false;
            layerImage.width = dst->width;
            layerImage.height = dst->height;
            canvasCreated(&layerImage);
        }
        // GL_ONE, GL_ONE adds premultiplied pixels. Starting at transparent
        // black and adding the result once preserves draw order and saturation.
        if (!clearRect(&layerImage, 0, 0, dst->width, dst->height)) return false;
        if (drawRun(&layerImage, items + first, count) != count) return false;
        const auto cached = g_canvases.find(&layerImage);
        if (cached == g_canvases.end() || !cached->second.gpuValid || cached->second.texW)
            return false;
        layer.valid = true;
        cbLog("[gpu-canvas] cached additive layer %dx%d (%u quads)\n",
              dst->width, dst->height, (unsigned)count);
        return true;
    }

    size_t drawImageRun(dom::Canvas *dst, const canvas2d::DrawItem *items, size_t n) override {
        if (dst->preferCpu || (int64_t)dst->width * dst->height < 262144) return 0;
        size_t first = 0, count = 0;
        if (!prepareLayer(dst, items, n, first, count)) return drawRun(dst, items, n);
        if (first) {
            size_t done = drawRun(dst, items, first);
            if (done != first) return done;
        }
        canvas2d::DrawItem cached;
        cached.src = &layerImage;
        cached.sw = cached.dw = dst->width;
        cached.sh = cached.dh = dst->height;
        cached.gco = dom::Gco::LIGHTER;
        if (drawRun(dst, &cached, 1)) return first + count;
        return first + drawRun(dst, items + first, count);
    }

    // A run of queued sprite draws into one target: the target is bound once
    // and consecutive quads with the same texture, filter, alpha and blend go
    // out as one triangle list. Each item covers the same pixels as
    // drawImageGpu would (same corners, uvs, blend and clip); the run stops at
    // the first item drawImageGpu would refuse or send down the tiled path,
    // which then takes the ordinary per-item route.
    size_t drawRun(dom::Canvas *dst, const canvas2d::DrawItem *items, size_t n) {
        if (dst->preferCpu || (int64_t)dst->width * dst->height < 262144) return 0;
        const bool premultiplied = g_spriteProgram.handle != 0;
        const Program &program = premultiplied ? g_spriteProgram : g_textureProgram;
        const uint64_t tRun0 = tex16NowUs();
        uint64_t ensureUs = 0;
        uint64_t uploadUs = 0;
        uint64_t targetUs = 0;
        uint64_t retileUs = 0;
        uint64_t flushUs = 0;
        unsigned uploadCount = 0;
        unsigned allocCount = 0;
        GpuCanvas *target = nullptr;
        size_t done = 0;
        bool begun = false;
        static std::vector<float> verts;
        verts.clear();
        const size_t wantCap = std::min<size_t>(n, 4096u) * 24u;
        if (verts.capacity() < wantCap) verts.reserve(wantCap);
        GLuint curTex = 0; GLint curFilter = -1; float curAlpha = -1.f;
        dom::Gco curGco = dom::Gco::OTHER; bool curPremul = false; bool stateSet = false;
        const dom::Canvas *lastSrc = nullptr;
        GpuCanvas *lastSource = nullptr;
        dom::Gco lastEmptyGco = dom::Gco::OTHER;
        bool lastEmpty = false;
        float lastInvW = 0.f, lastInvH = 0.f;
        const double maxDstArea = (double)dst->width * (double)dst->height;
        float proj[16];
        auto flush = [&]() {
            if (verts.empty()) return;
            const uint64_t tFl0 = tex16NowUs();
            const int count = (int)(verts.size() / 4);
            glEnableVertexAttribArray(program.pos);
            glVertexAttribPointer(program.pos, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts.data());
            if (program.uv >= 0) {
                glEnableVertexAttribArray(program.uv);
                glVertexAttribPointer(program.uv, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts.data() + 2);
            }
            glDrawArrays(GL_TRIANGLES, 0, count);
            canvas2d::noteBatchGlDraw();
            verts.clear();
            flushUs += tex16NowUs() - tFl0;
        };
        for (; done < n; ++done) {
            const canvas2d::DrawItem &it = items[done];
            const dom::Canvas *src = it.src;
            // Empty rects, self draws and missing sources take the ordinary path.
            if (!src || src == dst || it.sw <= 0 || it.sh <= 0 || it.dw <= 0 || it.dh <= 0) break;
            if (it.sx < 0 || it.sy < 0 || it.sx + it.sw > src->width || it.sy + it.sh > src->height) break;

            GpuCanvas *source = nullptr;
            if (src == lastSrc && (!lastEmpty || it.gco == lastEmptyGco)) {
                if (lastEmpty) {
                    ++g_emptySkips;
                    g_areaEmptySkip += (double)it.dw * it.dh * std::fabs(it.m[0] * it.m[3] - it.m[1] * it.m[2]);
                    continue;
                }
                source = lastSource;
            } else {
                if (skipEmptySource(src, it.gco)) {
                    lastSrc = src;
                    lastSource = nullptr;
                    lastEmpty = true;
                    lastEmptyGco = it.gco;
                    ++g_emptySkips;
                    g_areaEmptySkip += (double)it.dw * it.dh * std::fabs(it.m[0] * it.m[3] - it.m[1] * it.m[2]);
                    continue;
                }
                if (wantsRetile(src)) {
                    flush();   // GL binds below would clobber queued quads
                    const uint64_t tRt0 = tex16NowUs();
                    retileFromEncoded(const_cast<dom::Canvas *>(src));
                    retileUs += tex16NowUs() - tRt0;
                }
                auto tiled = g_canvases.find(const_cast<dom::Canvas *>(src));
                if (tiled != g_canvases.end() && !tiled->second.tiles.empty() && tiled->second.gpuValid) break;
                const bool needEnsure = (tiled == g_canvases.end() || !tiled->second.texture ||
                                         tiled->second.width != src->width || tiled->second.height != src->height);
                // ensureTexture() calls glGenTextures/glBindTexture (and may demote VRAM
                // textures), which would clobber the active texture binding for already-queued quads.
                if (needEnsure) flush();
                const uint64_t tEn0 = needEnsure ? tex16NowUs() : 0;
                source = ensureTexture(const_cast<dom::Canvas *>(src));
                if (needEnsure) {
                    ensureUs += tex16NowUs() - tEn0;
                    ++allocCount;
                    curTex = 0;
                    curFilter = -1;
                }
                if (!source) break;
                const bool needUpload = !source->gpuValid;
                if (needUpload) flush();   // an upload must not change quads already queued
                const uint64_t tUp0 = needUpload ? tex16NowUs() : 0;
                if (!uploadCpu(const_cast<dom::Canvas *>(src), *source)) break;
                if (needUpload) {
                    uploadUs += tex16NowUs() - tUp0;
                    ++uploadCount;
                    curTex = 0;
                    curFilter = -1;
                }
                lastSrc = src;
                lastSource = source;
                lastEmpty = false;
                lastInvW = 1.0f / (float)src->width;
                lastInvH = 1.0f / (float)src->height;
            }
            if (!begun) {
                const uint64_t tTg0 = tex16NowUs();
                target = ensureTarget(dst);
                if (!target || !beginTarget(dst, *target)) break;
                targetUs += tex16NowUs() - tTg0;
                begun = true;
                applyClip(dst);
                buildCanvasProjection(dst->width, dst->height, proj);
                glUseProgram(program.handle);
                glUniformMatrix4fv(program.wvp, 1, GL_FALSE, proj);
            } else if (g_boundFb != target->framebuffer) {
                // uploadCpu() may unbind g_boundFb if vitaGL renames a source FBO attachment.
                const uint64_t tTg0 = tex16NowUs();
                if (!beginTarget(dst, *target)) break;
                targetUs += tex16NowUs() - tTg0;
                applyClip(dst);
                glUseProgram(program.handle);
                glUniformMatrix4fv(program.wvp, 1, GL_FALSE, proj);
                stateSet = false;
            }
            const GLint filter = source->texW ? GL_LINEAR : GL_NEAREST;
            if (!stateSet || it.gco != curGco) {
                bool premul = false;
                flush();
                if (!applyImageBlend(it.gco, premul, premultiplied)) break;
                curGco = it.gco;
                if (!stateSet || premul != curPremul) {
                    curPremul = premul;
                    if (program.rgbPremultiply >= 0)
                        glUniform1f(program.rgbPremultiply, premul ? 1.0f : 0.0f);
                }
            }
            if (!stateSet || source->texture != curTex || filter != curFilter) {
                flush();
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, source->texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                curTex = source->texture; curFilter = filter;
            }
            if (!stateSet || it.alpha != curAlpha) {
                flush();
                glUniform1f(program.alpha, it.alpha);
                curAlpha = it.alpha;
            }
            stateSet = true;
            if (g_gpuSkipMask & 4u) continue;
            const float u0 = (float)it.sx * lastInvW;
            const float v0 = (float)it.sy * lastInvH;
            const float u1 = (float)(it.sx + it.sw) * lastInvW;
            const float v1 = (float)(it.sy + it.sh) * lastInvH;
            const float m0 = it.m[0], m1 = it.m[1], m2 = it.m[2], m3 = it.m[3], m4 = it.m[4], m5 = it.m[5];
            const float dx0 = (float)it.dx, dy0 = (float)it.dy;
            const float dx1 = dx0 + (float)it.dw, dy1 = dy0 + (float)it.dh;
            const size_t base = verts.size();
            verts.resize(base + 24u);
            float *out = verts.data() + base;
            if (m1 == 0.f && m2 == 0.f) {
                const float x0 = m0 * dx0 + m4;
                const float x1 = m0 * dx1 + m4;
                const float y0 = m3 * dy0 + m5;
                const float y1 = m3 * dy1 + m5;
                out[0]  = x0; out[1]  = y0; out[2]  = u0; out[3]  = v0;
                out[4]  = x1; out[5]  = y0; out[6]  = u1; out[7]  = v0;
                out[8]  = x0; out[9]  = y1; out[10] = u0; out[11] = v1;
                out[12] = x0; out[13] = y1; out[14] = u0; out[15] = v1;
                out[16] = x1; out[17] = y0; out[18] = u1; out[19] = v0;
                out[20] = x1; out[21] = y1; out[22] = u1; out[23] = v1;
                const double a = std::fabs((double)(x1 - x0) * (double)(y1 - y0));
                g_areaDraw += (a < maxDstArea) ? a : maxDstArea;
            } else {
                const float p0 = m0 * dx0 + m2 * dy0 + m4, p1 = m1 * dx0 + m3 * dy0 + m5;
                const float p2 = m0 * dx1 + m2 * dy0 + m4, p3 = m1 * dx1 + m3 * dy0 + m5;
                const float p4 = m0 * dx0 + m2 * dy1 + m4, p5 = m1 * dx0 + m3 * dy1 + m5;
                const float p6 = m0 * dx1 + m2 * dy1 + m4, p7 = m1 * dx1 + m3 * dy1 + m5;
                out[0]  = p0; out[1]  = p1; out[2]  = u0; out[3]  = v0;
                out[4]  = p2; out[5]  = p3; out[6]  = u1; out[7]  = v0;
                out[8]  = p4; out[9]  = p5; out[10] = u0; out[11] = v1;
                out[12] = p4; out[13] = p5; out[14] = u0; out[15] = v1;
                out[16] = p2; out[17] = p3; out[18] = u1; out[19] = v0;
                out[20] = p6; out[21] = p7; out[22] = u1; out[23] = v1;
                const double a = std::fabs((double)(p2 - p0) * (double)(p5 - p1) -
                                           (double)(p3 - p1) * (double)(p4 - p0));
                g_areaDraw += (a < maxDstArea) ? a : maxDstArea;
            }
        }
        flush();
        if (begun) endTarget(dst, *target);
        const uint64_t totalUs = tex16NowUs() - tRun0;
        if (totalUs >= 25000u) {
            static unsigned s_slowRuns = 0;
            if (++s_slowRuns <= 16u) {
                cbLog("[gpu-slow-run] total=%.1fms n=%u/%u dst=%dx%d ens=%.1fms(%u) up=%.1fms(%u) tgt=%.1fms rt=%.1fms fl=%.1fms\n",
                      totalUs / 1000.0, (unsigned)done, (unsigned)n,
                      dst->width, dst->height, ensureUs / 1000.0, allocCount,
                      uploadUs / 1000.0, uploadCount,
                      targetUs / 1000.0, retileUs / 1000.0, flushUs / 1000.0);
            }
        }
        return done;
    }

    // Clear dirty axis-aligned rectangles and draw a run of tile/sprite quads
    // inside ONE single GXM render-target pass (never exceeding 1 FBO scene per
    // layer per frame, avoiding vitaGL's MAX_SCENES_PER_FRAME=8 FBO drop).
    bool clearAndDrawImageRun(dom::Canvas *dst,
                              const canvas2d::ClearRect *clears, size_t clearCount,
                              const canvas2d::DrawItem *items, size_t n,
                              size_t &drawnOut) override {
        drawnOut = 0;
        if (dst->preferCpu || (int64_t)dst->width * dst->height < 262144) return false;
        const dom::CanvasStyle &dstState = styleOf(dst);
        if (std::fabs(dstState.m01) > 1e-6f || std::fabs(dstState.m10) > 1e-6f)
            return false;

        // Build clipped clear triangles and detect full-canvas clear.
        bool fullClear = false;
        static std::vector<float> clearVerts;
        clearVerts.clear();
        double clearArea = 0.0;
        const bool alreadyEmpty = (g_empty.count(dst) != 0);
        if (!alreadyEmpty && clears && clearCount > 0) {
            clearVerts.reserve(clearCount * 12);
            for (size_t ci = 0; ci < clearCount; ++ci) {
                const canvas2d::ClearRect &r = clears[ci];
                if (r.w <= 0 || r.h <= 0) continue;
                int x0 = std::max(0, r.x);
                int y0 = std::max(0, r.y);
                int x1 = std::min(dst->width, r.x + r.w);
                int y1 = std::min(dst->height, r.y + r.h);
                if (dstState.clipping) {
                    x0 = std::max(x0, (int)std::floor(dstState.clipX));
                    y0 = std::max(y0, (int)std::floor(dstState.clipY));
                    x1 = std::min(x1, (int)std::ceil(dstState.clipX + dstState.clipW));
                    y1 = std::min(y1, (int)std::ceil(dstState.clipY + dstState.clipH));
                }
                if (x1 <= x0 || y1 <= y0) continue;
                if (x0 == 0 && y0 == 0 && x1 == dst->width && y1 == dst->height) {
                    fullClear = true;
                    clearVerts.clear();
                    clearArea = (double)dst->width * (double)dst->height;
                    break;
                }
                const float fx0 = (float)x0, fy0 = (float)y0;
                const float fx1 = (float)x1, fy1 = (float)y1;
                const float q[12] = {
                    fx0, fy0,  fx1, fy0,  fx0, fy1,
                    fx0, fy1,  fx1, fy0,  fx1, fy1,
                };
                clearVerts.insert(clearVerts.end(), q, q + 12);
                clearArea += (double)(x1 - x0) * (double)(y1 - y0);
            }
        }

        // Pre-ensure and upload all contiguous GPU-eligible draw sources BEFORE
        // opening the target pass so no texture upload interrupts the scene.
        static std::vector<GpuCanvas *> resolvedSources;
        resolvedSources.clear();
        size_t runLimit = 0;
        if (items && n > 0) {
            resolvedSources.reserve(n);
            for (; runLimit < n; ++runLimit) {
                const canvas2d::DrawItem &it = items[runLimit];
                const dom::Canvas *src = it.src;
                if (!src || src == dst || it.sw <= 0 || it.sh <= 0 || it.dw <= 0 || it.dh <= 0) break;
                if (it.sx < 0 || it.sy < 0 || it.sx + it.sw > src->width || it.sy + it.sh > src->height) break;
                if (skipEmptySource(src, it.gco)) {
                    resolvedSources.push_back(nullptr);
                    continue;
                }
                if (wantsRetile(src)) retileFromEncoded(const_cast<dom::Canvas *>(src));
                auto tiled = g_canvases.find(const_cast<dom::Canvas *>(src));
                if (tiled != g_canvases.end() && !tiled->second.tiles.empty() && tiled->second.gpuValid) break;
                GpuCanvas *source = ensureTexture(const_cast<dom::Canvas *>(src));
                if (!source || !uploadCpu(const_cast<dom::Canvas *>(src), *source)) break;
                resolvedSources.push_back(source);
            }
        }

        if (!fullClear && clearVerts.empty() && runLimit == 0) {
            drawnOut = 0;
            return true;
        }

        GpuCanvas *target = ensureTarget(dst);
        g_inClear = fullClear;
        const bool begun = target && beginTarget(dst, *target, fullClear);
        g_inClear = false;
        if (!begun) return false;

        applyClip(dst);
        float proj[16];
        buildCanvasProjection(dst->width, dst->height, proj);

        if (!(g_gpuSkipMask & 8u)) {
            if (fullClear) {
                glClearColor(0.f, 0.f, 0.f, 0.f);
                glClear(GL_COLOR_BUFFER_BIT);
                glClearColor(0.f, 0.f, 0.f, 1.f);
                g_areaClear += clearArea;
            } else if (!clearVerts.empty()) {
                glDisable(GL_BLEND);
                glUseProgram(g_solidProgram.handle);
                glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
                glUniform4f(g_solidProgram.color, 0.f, 0.f, 0.f, 0.f);
                if (g_solidProgram.rgbPremultiply >= 0)
                    glUniform1f(g_solidProgram.rgbPremultiply, 0.0f);
                drawPositionTriangles(g_solidProgram, clearVerts);
                glEnable(GL_BLEND);
                g_areaClear += clearArea;
            }
        }

        size_t done = 0;
        if (runLimit > 0) {
            static std::vector<float> verts;
            verts.clear();
            GLuint curTex = 0; GLint curFilter = -1; float curAlpha = -1.f;
            dom::Gco curGco = dom::Gco::OTHER; bool curPremul = false; bool stateSet = false;
            glUseProgram(g_textureProgram.handle);
            glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
            auto flush = [&]() {
                if (verts.empty()) return;
                const int count = (int)(verts.size() / 4);
                glEnableVertexAttribArray(g_textureProgram.pos);
                glVertexAttribPointer(g_textureProgram.pos, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts.data());
                if (g_textureProgram.uv >= 0) {
                    glEnableVertexAttribArray(g_textureProgram.uv);
                    glVertexAttribPointer(g_textureProgram.uv, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts.data() + 2);
                }
                glDrawArrays(GL_TRIANGLES, 0, count);
                canvas2d::noteBatchGlDraw();
                verts.clear();
            };
            for (; done < runLimit; ++done) {
                const canvas2d::DrawItem &it = items[done];
                GpuCanvas *source = resolvedSources[done];
                if (!source) {
                    ++g_emptySkips;
                    g_areaEmptySkip += (double)it.dw * it.dh * std::fabs(it.m[0] * it.m[3] - it.m[1] * it.m[2]);
                    continue;
                }
                const dom::Canvas *src = it.src;
                const GLint filter = source->texW ? GL_LINEAR : GL_NEAREST;
                if (!stateSet || it.gco != curGco) {
                    bool premul = false;
                    flush();
                    if (!applyImageBlend(it.gco, premul)) break;
                    curGco = it.gco;
                    if (!stateSet || premul != curPremul) {
                        curPremul = premul;
                        if (g_textureProgram.rgbPremultiply >= 0)
                            glUniform1f(g_textureProgram.rgbPremultiply, premul ? 1.0f : 0.0f);
                    }
                }
                if (!stateSet || source->texture != curTex || filter != curFilter) {
                    flush();
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, source->texture);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                    curTex = source->texture; curFilter = filter;
                }
                if (!stateSet || it.alpha != curAlpha) {
                    flush();
                    glUniform1f(g_textureProgram.alpha, it.alpha);
                    curAlpha = it.alpha;
                }
                stateSet = true;
                if (g_gpuSkipMask & 4u) continue;
                dom::CanvasStyle st;
                st.m00 = it.m[0]; st.m01 = it.m[1];
                st.m10 = it.m[2]; st.m11 = it.m[3];
                st.m02 = it.m[4]; st.m12 = it.m[5];
                st.hasTransform = (it.m[0] != 1.f || it.m[1] != 0.f || it.m[2] != 0.f ||
                                   it.m[3] != 1.f || it.m[4] != 0.f || it.m[5] != 0.f);
                float p[8];
                transformPoint(st, (float)it.dx,         (float)it.dy,         p[0], p[1]);
                transformPoint(st, (float)it.dx + it.dw, (float)it.dy,         p[2], p[3]);
                transformPoint(st, (float)it.dx,         (float)it.dy + it.dh, p[4], p[5]);
                transformPoint(st, (float)it.dx + it.dw, (float)it.dy + it.dh, p[6], p[7]);
                const float u0 = (float)it.sx / src->width;
                const float v0 = (float)it.sy / src->height;
                const float u1 = (float)(it.sx + it.sw) / src->width;
                const float v1 = (float)(it.sy + it.sh) / src->height;
                const float q[24] = {
                    p[0], p[1], u0, v0,  p[2], p[3], u1, v0,  p[4], p[5], u0, v1,
                    p[4], p[5], u0, v1,  p[2], p[3], u1, v0,  p[6], p[7], u1, v1,
                };
                verts.insert(verts.end(), q, q + 24);
                g_areaDraw += quadArea(p, dst);
            }
            flush();
        }
        endTarget(dst, *target);
        if (fullClear && done == 0) {
            g_empty.insert(dst);
            target->isSolid = true;
            target->solidRgba = 0u;
        }
        drawnOut = done;
        return true;
    }

    bool putImageData(dom::Canvas *, const uint8_t *,
                      int, int, int, int) override {
        // The CPU boundary converts straight ImageData to premultiplied pixels.
        // Its next upload also refreshes an attachment if vitaGL renames storage.
        return false;
    }

    bool fillPath(dom::Canvas *c) override {
        logSmallOp("fillPath", c, (int)c->state.pathX.size());
        const dom::CanvasStyle &s = c->state;
        if (s.pathX.size() < 3 || s.pathY.size() < 3) return true;
        if (s.hasGradientFill && s.gradientStops.size() > 4) return false;
        bool solidPremultiply = false;
        if (!applySolidBlend(s, solidPremultiply)) return false;
        if (s.hasGradientFill && solidPremultiply) return false;

        std::vector<float> verts;
        if (!triangulatePath(s, verts)) {
            // An empty or zero-area path draws nothing; anything else the
            // GPU cannot triangulate goes to the CPU fill.
            bool any = false;
            for (size_t i = 0, n = canvas2d::subpathCount(s); i < n && !any; ++i) {
                size_t b, e;
                bool closed;
                canvas2d::subpathRange(s, i, b, e, closed);
                any = e - b >= 3;
            }
            if (!any) return true;
            return false;
        }

        GpuCanvas *target = ensureTarget(c);
        if (!target || !beginTarget(c, *target)) return false;
        applyClip(c);

        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        if (s.hasGradientFill) {
            glUseProgram(g_gradientProgram.handle);
            glUniformMatrix4fv(g_gradientProgram.wvp, 1, GL_FALSE, proj);
            glUniform1f(g_gradientProgram.alpha, s.globalAlpha);
            glUniform2f(g_gradientProgram.gradP0, s.gx0 * g_targetSX, s.gy0 * g_targetSY);
            glUniform2f(g_gradientProgram.gradP1, s.gx1 * g_targetSX, s.gy1 * g_targetSY);
            glUniform1f(g_gradientProgram.gradRadius0, s.gradRadius0 * g_targetSX);
            glUniform1f(g_gradientProgram.gradRadius1, s.gradRadius1 * g_targetSX);
            glUniform1f(g_gradientProgram.gradMode,
                        s.isRadial ? 2.0f : (s.gradientVertical ? 1.0f : 0.0f));
            setGradientStopUniforms(s);
            drawPositionTriangles(g_gradientProgram, verts);
        } else {
            glUseProgram(g_solidProgram.handle);
            glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
            glUniform4f(g_solidProgram.color,
                        s.fillR / 255.0f, s.fillG / 255.0f,
                        s.fillB / 255.0f,
                        (s.fillA / 255.0f) * s.globalAlpha);
            if (g_solidProgram.rgbPremultiply >= 0)
                glUniform1f(g_solidProgram.rgbPremultiply,
                            solidPremultiply ? 1.0f : 0.0f);
            drawPositionTriangles(g_solidProgram, verts);
        }

        endTarget(c, *target);
        return true;
    }

    bool strokePath(dom::Canvas *c) override {
        logSmallOp("strokePath", c, (int)c->state.pathX.size());
        const dom::CanvasStyle &s = c->state;
        const size_t count = std::min(s.pathX.size(), s.pathY.size());
        if (count < 1 || s.lineWidth <= 0) return true;

        dom::CanvasStyle strokeStyle = s;
        strokeStyle.hasGradientFill = false;
        strokeStyle.hasPatternFill = false;
        strokeStyle.fillR = s.strokeR;
        strokeStyle.fillG = s.strokeG;
        strokeStyle.fillB = s.strokeB;
        strokeStyle.fillA = s.strokeA;

        bool premultiplyRgb = false;
        if (!applySolidBlend(strokeStyle, premultiplyRgb)) return false;

        // Segments, joins, caps and dashes in canvas pixels (shared with the
        // CPU stroke).
        std::vector<float> verts;
        canvas2d::buildStrokeTriangles(s, verts);
        if (verts.empty()) return true;

        GpuCanvas *target = ensureTarget(c);
        if (!target || !beginTarget(c, *target)) return false;
        applyClip(c);

        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        glUseProgram(g_solidProgram.handle);
        glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
        glUniform4f(g_solidProgram.color,
                    s.strokeR / 255.0f, s.strokeG / 255.0f,
                    s.strokeB / 255.0f,
                    (s.strokeA / 255.0f) * s.globalAlpha);
        if (g_solidProgram.rgbPremultiply >= 0)
            glUniform1f(g_solidProgram.rgbPremultiply,
                        premultiplyRgb ? 1.0f : 0.0f);
        drawPositionTriangles(g_solidProgram, verts);
        endTarget(c, *target);
        return true;
    }

    bool drawText(dom::Canvas *c, const canvas2d::TextRun &run) override {
        logSmallOp("drawText", c, (int)run.glyphs.size());
        if (run.glyphs.empty()) return true;
        if (!applyBlend(c->state.gco)) return false;

        const GLuint atlas = ensureTextAtlas(run);
        GpuCanvas *target = ensureTarget(c);
        if (!atlas || !target || !beginTarget(c, *target)) return false;

        applyClip(c);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, atlas);

        std::vector<float> verts;
        verts.reserve(run.glyphs.size() * 6 * 4);
        auto emit = [&verts](float x, float y, float u, float v) {
            verts.push_back(x); verts.push_back(y);
            verts.push_back(u); verts.push_back(v);
        };
        for (const canvas2d::TextGlyph &g : run.glyphs) {
            emit(g.x0, g.y0, g.u0, g.v0);
            emit(g.x1, g.y0, g.u1, g.v0);
            emit(g.x0, g.y1, g.u0, g.v1);

            emit(g.x1, g.y0, g.u1, g.v0);
            emit(g.x1, g.y1, g.u1, g.v1);
            emit(g.x0, g.y1, g.u0, g.v1);
        }

        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        glUseProgram(g_textProgram.handle);
        glUniformMatrix4fv(g_textProgram.wvp, 1, GL_FALSE, proj);
        glUniform4f(g_textProgram.color,
                    run.color.r / 255.0f, run.color.g / 255.0f,
                    run.color.b / 255.0f, run.color.a / 255.0f);
        glEnableVertexAttribArray(g_textProgram.pos);
        glEnableVertexAttribArray(g_textProgram.uv);
        const size_t totalTextVerts = run.glyphs.size() * 6;
        if (totalTextVerts > (size_t)kMaxVertsPerDraw)
            cbLog("[gpu-canvas] batching %u text vertices\n", (unsigned)totalTextVerts);
        size_t textDone = 0;
        while (textDone < totalTextVerts) {
            GLsizei b = batchOf((GLsizei)(totalTextVerts - textDone));
            if (b <= 0) break;
            glVertexAttribPointer(g_textProgram.pos, 2, GL_FLOAT, GL_FALSE,
                                  4 * sizeof(float), verts.data() + textDone * 4);
            glVertexAttribPointer(g_textProgram.uv, 2, GL_FLOAT, GL_FALSE,
                                  4 * sizeof(float), verts.data() + textDone * 4 + 2);
            glDrawArrays(GL_TRIANGLES, 0, b);
            textDone += (size_t)b;
        }
        endTarget(c, *target);
        return true;
    }

    bool adjustTone(dom::Canvas *c, double r, double g, double b) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < kMinGpuTargetPixels) return false;
        auto it = g_canvases.find(c);
        // Only accelerate canvases whose authoritative pixels are already on the GPU.
        if (it == g_canvases.end() || !it->second.gpuValid || it->second.cpuValid)
            return false;
        if (r == 0.0 && g == 0.0 && b == 0.0) return true;
        GpuCanvas *target = ensureTarget(c);
        if (!target || !beginTarget(c, *target)) return false;

        glDisable(GL_SCISSOR_TEST);
        float proj[16];
        buildCanvasProjection(c->width, c->height, proj);
        const float fw = (float)c->width, fh = (float)c->height;
        const float verts[16] = {
            0.f, 0.f, 0.f, 0.f,
            fw,  0.f, 0.f, 0.f,
            0.f, fh,  0.f, 0.f,
            fw,  fh,  0.f, 0.f,
        };
        glUseProgram(g_solidProgram.handle);
        glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
        if (g_solidProgram.rgbPremultiply >= 0)
            glUniform1f(g_solidProgram.rgbPremultiply, 0.0f);
        glEnable(GL_BLEND);

        // Premultiplied straight-RGB tone shift:
        //   P'_rgb = clamp(P_rgb + (T_rgb / 255) * A, 0, A), A' = A.
        // Negative components: REVERSE_SUBTRACT with (DST_ALPHA, ONE; ZERO, ONE).
        // Positive components: ADD with (DST_ALPHA, ONE; ZERO, ONE).
        auto clamp01 = [](double v) -> float {
            if (v <= 0.0) return 0.0f;
            if (v >= 255.0) return 1.0f;
            return (float)(v / 255.0);
        };
        const float negR = clamp01(-r), negG = clamp01(-g), negB = clamp01(-b);
        if (negR > 0.f || negG > 0.f || negB > 0.f) {
            glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
            glUniform4f(g_solidProgram.color, negR, negG, negB, 0.0f);
            drawVertices(g_solidProgram, verts, 4);
        }
        const float posR = clamp01(r), posG = clamp01(g), posB = clamp01(b);
        if (posR > 0.f || posG > 0.f || posB > 0.f) {
            glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
            glUniform4f(g_solidProgram.color, posR, posG, posB, 0.0f);
            drawVertices(g_solidProgram, verts, 4);
        }
        glBlendEquation(GL_FUNC_ADD);
        endTarget(c, *target);
        return true;
    }

    bool tintBlit(dom::Canvas *dst, const dom::Canvas *src,
                  int sx, int sy, int sw, int sh,
                  int br, int bg, int bb, int ba,
                  int tr, int tg, int tb, int tgray) override {
        if (!dst || !src || sw <= 0 || sh <= 0) return false;
        if (tgray > 0 && !g_tintProgram.handle) return false;
        if (dst->preferCpu || (int64_t)dst->width * dst->height < kMinGpuTargetPixels) return false;
        if (sx < 0 || sy < 0 || sx + sw > src->width || sy + sh > src->height) return false;
        if (sw > dst->width || sh > dst->height) return false;

        auto clamp01 = [](int v) -> float {
            if (v <= 0) return 0.0f;
            if (v >= 255) return 1.0f;
            return (float)v / 255.0f;
        };
        auto clampTone = [](int v) -> float {
            if (v <= -255) return -1.0f;
            if (v >= 255) return 1.0f;
            return (float)v / 255.0f;
        };

        // In-place full-canvas tone/desaturation (e.g. MV ToneSprite gray > 0):
        // copy dst -> scratch FBO, then apply tint_f.gxp back into dst in 1 pass.
        if (dst == src) {
            if (!g_tintProgram.handle || sx != 0 || sy != 0 ||
                sw != dst->width || sh != dst->height)
                return false;
            GpuCanvas *target = ensureTarget(dst);
            if (!target || !uploadCpu(dst, *target)) return false;
            const int tw = texWidth(*target), th = texHeight(*target);
            if (!ensureToneScratch(tw, th)) return false;

            // Pass 1: copy target->texture -> g_toneScratchFb at native texW x texH.
            unbindTarget();
            glBindFramebuffer(GL_FRAMEBUFFER, g_toneScratchFb);
            g_boundFb = g_toneScratchFb;
            glViewport(0, 0, tw, th);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            float scratchProj[16];
            buildCanvasProjection(tw, th, scratchProj);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, target->texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glUseProgram(g_textureProgram.handle);
            glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, scratchProj);
            glUniform1f(g_textureProgram.alpha, 1.0f);
            if (g_textureProgram.rgbPremultiply >= 0)
                glUniform1f(g_textureProgram.rgbPremultiply, 0.0f);
            const float copyVerts[16] = {
                0.f, 0.f, 0.f, 0.f,
                (float)tw, 0.f, 1.f, 0.f,
                0.f, (float)th, 0.f, 1.f,
                (float)tw, (float)th, 1.f, 1.f,
            };
            drawVertices(g_textureProgram, copyVerts, 4);
            unbindTarget();

            // Pass 2: tint g_toneScratchTex -> target->framebuffer in one pass.
            if (!beginTarget(dst, *target, /*discardContents=*/true)) return false;
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            float proj[16];
            buildCanvasProjection(dst->width, dst->height, proj);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, g_toneScratchTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glUseProgram(g_tintProgram.handle);
            glUniformMatrix4fv(g_tintProgram.wvp, 1, GL_FALSE, proj);
            glUniform4f(g_tintProgram.tone,
                        clampTone(tr), clampTone(tg), clampTone(tb),
                        clamp01(tgray));
            glUniform4f(g_tintProgram.blend,
                        clamp01(br), clamp01(bg), clamp01(bb),
                        clamp01(ba));
            const float dstVerts[16] = {
                0.f, 0.f, 0.f, 0.f,
                (float)dst->width, 0.f, 1.f, 0.f,
                0.f, (float)dst->height, 0.f, 1.f,
                (float)dst->width, (float)dst->height, 1.f, 1.f,
            };
            drawVertices(g_tintProgram, dstVerts, 4);
            g_empty.erase(dst);
            endTarget(dst, *target);
            return true;
        }

        // Large decoded images stored as 512x512 tiles: draw intersecting tiles
        // directly through tint_f.gxp without untiling or CPU readbacks.
        if (wantsRetile(src)) retileFromEncoded(const_cast<dom::Canvas *>(src));
        auto tiled = g_canvases.find(const_cast<dom::Canvas *>(src));
        if (tiled != g_canvases.end() && !tiled->second.tiles.empty() && tiled->second.gpuValid) {
            if (!g_tintProgram.handle) return false;
            GpuCanvas &srcG = tiled->second;
            GpuCanvas *target = ensureTarget(dst);
            if (!target || !beginTarget(dst, *target, /*discardContents=*/true))
                return false;
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            if (sw < dst->width || sh < dst->height) {
                glClearColor(0.f, 0.f, 0.f, 0.f);
                glClear(GL_COLOR_BUFFER_BIT);
                glClearColor(0.f, 0.f, 0.f, 1.f);
            }
            float proj[16];
            buildCanvasProjection(dst->width, dst->height, proj);
            glUseProgram(g_tintProgram.handle);
            glUniformMatrix4fv(g_tintProgram.wvp, 1, GL_FALSE, proj);
            glUniform4f(g_tintProgram.tone,
                        clampTone(tr), clampTone(tg), clampTone(tb),
                        clamp01(tgray));
            glUniform4f(g_tintProgram.blend,
                        clamp01(br), clamp01(bg), clamp01(bb),
                        clamp01(ba));
            glActiveTexture(GL_TEXTURE0);
            const int cols = srcG.tileCols;
            const int rows = cols > 0 ? (int)srcG.tiles.size() / cols : 0;
            const int tx0 = std::max(0, sx / kTile);
            const int tx1 = std::min(cols - 1, (sx + sw - 1) / kTile);
            const int ty0 = std::max(0, sy / kTile);
            const int ty1 = std::min(rows - 1, (sy + sh - 1) / kTile);
            for (int ty = ty0; ty <= ty1; ++ty) {
                const int tileY = ty * kTile;
                const int tileH = std::min(kTile, src->height - tileY);
                const int cy0 = std::max(sy, tileY);
                const int cy1 = std::min(sy + sh, tileY + tileH);
                if (cy1 <= cy0) continue;
                const float v0 = (float)(cy0 - tileY) / (float)tileH;
                const float v1 = (float)(cy1 - tileY) / (float)tileH;
                const float dy0 = (float)(cy0 - sy);
                const float dy1 = (float)(cy1 - sy);
                for (int tx = tx0; tx <= tx1; ++tx) {
                    const GLuint ttex = srcG.tiles[(size_t)ty * cols + tx];
                    if (!ttex) continue;
                    const int tileX = tx * kTile;
                    const int tileW = std::min(kTile, src->width - tileX);
                    const int cx0 = std::max(sx, tileX);
                    const int cx1 = std::min(sx + sw, tileX + tileW);
                    if (cx1 <= cx0) continue;
                    const float u0 = (float)(cx0 - tileX) / (float)tileW;
                    const float u1 = (float)(cx1 - tileX) / (float)tileW;
                    const float dx0 = (float)(cx0 - sx);
                    const float dx1 = (float)(cx1 - sx);
                    glBindTexture(GL_TEXTURE_2D, ttex);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    const float tv[16] = {
                        dx0, dy0, u0, v0,
                        dx1, dy0, u1, v0,
                        dx0, dy1, u0, v1,
                        dx1, dy1, u1, v1,
                    };
                    drawVertices(g_tintProgram, tv, 4);
                }
            }
            srcG.lastUseOp = ++g_opCounter;
            srcG.lastSampleFrame = vglGetFrameNumber();
            g_empty.erase(dst);
            endTarget(dst, *target);
            return true;
        }

        GpuCanvas *source = ensureTexture(const_cast<dom::Canvas *>(src));
        GpuCanvas *target = ensureTarget(dst);
        if (!source || !target || !uploadCpu(const_cast<dom::Canvas *>(src), *source))
            return false;
        if (!beginTarget(dst, *target, /*discardContents=*/true)) return false;

        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        if (sw < dst->width || sh < dst->height) {
            glClearColor(0.f, 0.f, 0.f, 0.f);
            glClear(GL_COLOR_BUFFER_BIT);
            glClearColor(0.f, 0.f, 0.f, 1.f);
        }
        float proj[16];
        buildCanvasProjection(dst->width, dst->height, proj);
        const float fw = (float)sw, fh = (float)sh;

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, source->texture);
        const GLint filter = source->texW ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        const float u0 = (float)sx / (float)src->width;
        const float v0 = (float)sy / (float)src->height;
        const float u1 = (float)(sx + sw) / (float)src->width;
        const float v1 = (float)(sy + sh) / (float)src->height;
        const float texVerts[16] = {
            0.f, 0.f, u0, v0,
            fw,  0.f, u1, v0,
            0.f, fh,  u0, v1,
            fw,  fh,  u1, v1,
        };

        // Single-pass GPU tint (copy + grayscale + RGB tone + source-atop blend).
        if (g_tintProgram.handle) {
            glUseProgram(g_tintProgram.handle);
            glUniformMatrix4fv(g_tintProgram.wvp, 1, GL_FALSE, proj);
            glUniform4f(g_tintProgram.tone,
                        clampTone(tr), clampTone(tg), clampTone(tb),
                        clamp01(tgray));
            glUniform4f(g_tintProgram.blend,
                        clamp01(br), clamp01(bg), clamp01(bb),
                        clamp01(ba));
            drawVertices(g_tintProgram, texVerts, 4);
            g_empty.erase(dst);
            endTarget(dst, *target);
            return true;
        }

        // Legacy multi-pass fallback when tint_f.gxp is absent (tgray == 0 only).
        glUseProgram(g_textureProgram.handle);
        glUniformMatrix4fv(g_textureProgram.wvp, 1, GL_FALSE, proj);
        glUniform1f(g_textureProgram.alpha, 1.0f);
        if (g_textureProgram.rgbPremultiply >= 0)
            glUniform1f(g_textureProgram.rgbPremultiply, 1.0f);
        drawVertices(g_textureProgram, texVerts, 4);

        const float solidVerts[16] = {
            0.f, 0.f, 0.f, 0.f,
            fw,  0.f, 0.f, 0.f,
            0.f, fh,  0.f, 0.f,
            fw,  fh,  0.f, 0.f,
        };
        const bool anyTone = (tr != 0 || tg != 0 || tb != 0);
        const int baClamped = std::max(0, std::min(255, ba));
        if (anyTone || baClamped > 0) {
            glUseProgram(g_solidProgram.handle);
            glUniformMatrix4fv(g_solidProgram.wvp, 1, GL_FALSE, proj);
            if (g_solidProgram.rgbPremultiply >= 0)
                glUniform1f(g_solidProgram.rgbPremultiply, 0.0f);
            glEnable(GL_BLEND);

            const float negR = clamp01(-tr), negG = clamp01(-tg), negB = clamp01(-tb);
            if (negR > 0.f || negG > 0.f || negB > 0.f) {
                glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
                glUniform4f(g_solidProgram.color, negR, negG, negB, 0.0f);
                drawVertices(g_solidProgram, solidVerts, 4);
            }
            const float posR = clamp01(tr), posG = clamp01(tg), posB = clamp01(tb);
            if (posR > 0.f || posG > 0.f || posB > 0.f) {
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
                glUniform4f(g_solidProgram.color, posR, posG, posB, 0.0f);
                drawVertices(g_solidProgram, solidVerts, 4);
            }
            if (baClamped > 0) {
                const float a = (float)baClamped / 255.0f;
                glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
                glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                glUniform4f(g_solidProgram.color,
                            clamp01(br) * a, clamp01(bg) * a, clamp01(bb) * a, a);
                drawVertices(g_solidProgram, solidVerts, 4);
            }
            glBlendEquation(GL_FUNC_ADD);
        }
        g_empty.erase(dst);
        endTarget(dst, *target);
        return true;
    }

    float textRasterScale(dom::Canvas *c) override {
        // Same preconditions as drawText(), so a canvas that will take the
        // CPU path is not given a GPU target here.
        if (!applyBlend(c->state.gco)) return 1.f;
        GpuCanvas *g = ensureTarget(c);
        if (!g || !g->texW || g->width <= 0) return 1.f;
        return (float)g->texW / (float)g->width;
    }

    float textureScale(dom::Canvas *c) override {
        auto it = g_canvases.find(c);
        if (it == g_canvases.end() || !it->second.texW || it->second.width <= 0) return 1.f;
        return (float)it->second.texW / (float)it->second.width;
    }

    uint32_t nativeTexture(dom::Canvas *c) override {
        GpuCanvas *g = ensureTexture(c);
        if (!g) return 0;
        if (g->framebuffer && g->framebuffer == g_boundFb) unbindTarget();
        if (!uploadCpu(c, *g)) return 0;
        // syncToCpu() may have restored a large CPU bitmap for a diagnostic or
        // rare fallback. Presentation is a safe point to drop that duplicate
        // again when the GPU copy is already authoritative.
        /* [v26] present-evict removed: re-upload blinks the frame */
        c->dirty = false;
        return g->texture;
    }
};

static VitaBackend g_backend;

// ---- Dedicated Core 1 Render Thread Proxy Backend ----
static inline bool isAsyncImageGco(dom::Gco gco) {
    switch (gco) {
    case dom::Gco::SOURCE_OVER:
    case dom::Gco::LIGHTER:
    case dom::Gco::COPY:
    case dom::Gco::SOURCE_ATOP:
    case dom::Gco::DESTINATION_IN:
    case dom::Gco::MULTIPLY:
    case dom::Gco::SCREEN:
        return true;
    default:
        return false;
    }
}

static inline bool isAsyncSolidGco(const dom::CanvasStyle &s) {
    if (s.gco == dom::Gco::SOURCE_OVER || s.gco == dom::Gco::LIGHTER)
        return true;
    if (s.hasGradientFill) return false;
    if (s.gco == dom::Gco::COPY || s.gco == dom::Gco::SOURCE_ATOP)
        return true;
    if (s.gco == dom::Gco::DARKEN && s.fillA == 255 && s.globalAlpha >= 0.999f)
        return true;
    if (s.gco == dom::Gco::DIFFERENCE && s.fillA == 255 && s.globalAlpha >= 0.999f &&
        s.fillR == 255 && s.fillG == 255 && s.fillB == 255)
        return true;
    if (s.gco == dom::Gco::SUBTRACT && s.fillA == 255 && s.globalAlpha >= 0.999f)
        return true;
    return false;
}

// Copy only the POD style fields read by GPU draw/fill/clear paths (avoids
// copying CanvasStyle's std::strings and path vectors on every command).
static inline void snapshotGpuStyle(dom::CanvasStyle &dst, const dom::CanvasStyle &src,
                                    bool includeGradient) {
    dst.gco = src.gco;
    dst.globalAlpha = src.globalAlpha;
    dst.fillR = src.fillR; dst.fillG = src.fillG; dst.fillB = src.fillB; dst.fillA = src.fillA;
    dst.hasPatternFill = src.hasPatternFill;
    dst.patternCanvas = src.hasPatternFill ? src.patternCanvas : nullptr;
    dst.patternRepeatX = src.patternRepeatX;
    dst.patternRepeatY = src.patternRepeatY;
    dst.hasGradientFill = includeGradient && src.hasGradientFill;
    dst.imageSmoothingEnabled = src.imageSmoothingEnabled;
    dst.hasTransform = src.hasTransform;
    dst.m00 = src.m00; dst.m01 = src.m01; dst.m02 = src.m02;
    dst.m10 = src.m10; dst.m11 = src.m11; dst.m12 = src.m12;
    dst.clipping = src.clipping;
    dst.clipX = src.clipX; dst.clipY = src.clipY;
    dst.clipW = src.clipW; dst.clipH = src.clipH;
    if (dst.hasGradientFill) {
        dst.isRadial = src.isRadial;
        dst.gradientVertical = src.gradientVertical;
        dst.gx0 = src.gx0; dst.gy0 = src.gy0;
        dst.gx1 = src.gx1; dst.gy1 = src.gy1;
        dst.gradRadius0 = src.gradRadius0; dst.gradRadius1 = src.gradRadius1;
        dst.gradR0 = src.gradR0; dst.gradG0 = src.gradG0; dst.gradB0 = src.gradB0; dst.gradA0 = src.gradA0;
        dst.gradR1 = src.gradR1; dst.gradG1 = src.gradG1; dst.gradB1 = src.gradB1; dst.gradA1 = src.gradA1;
        dst.gradientStops = src.gradientStops;
    } else {
        dst.gradientStops.clear();
    }
}

struct AsyncSlot {
    dom::Canvas *dst = nullptr;
    dom::CanvasStyle style;
    int x = 0, y = 0, w = 0, h = 0;
    float bgR = 0, bgG = 0, bgB = 0;
    std::vector<canvas2d::DrawItem> items;
    std::vector<canvas2d::ClearRect> clears;
    std::vector<canvas2d::RadialLightItem> lights;
};

static constexpr int kAsyncSlotCount = 64;
static AsyncSlot g_asyncSlots[kAsyncSlotCount];
static SceUID g_asyncSlotSema = -1;
static uint32_t g_asyncSlotCursor = 0;

static inline AsyncSlot *acquireAsyncSlot() {
    if (g_asyncSlotSema >= 0) sceKernelWaitSema(g_asyncSlotSema, 1, nullptr);
    return &g_asyncSlots[(g_asyncSlotCursor++) & (kAsyncSlotCount - 1)];
}

static inline void releaseAsyncSlot() {
    if (g_asyncSlotSema >= 0) sceKernelSignalSema(g_asyncSlotSema, 1);
}

static void execAsyncDrawRun(void *raw) {
    AsyncSlot *slot = static_cast<AsyncSlot *>(raw);
    {
        ScopedAsyncCmd ac;
        ScopedStyleOverride ov(&slot->style);
        size_t idx = 0;
        const size_t total = slot->items.size();
        while (idx < total) {
            const size_t k = g_backend.drawImageRun(slot->dst, slot->items.data() + idx,
                                                    total - idx);
            if (k > 0) { idx += k; continue; }
            const canvas2d::DrawItem &it = slot->items[idx];
            dom::CanvasStyle itemStyle = slot->style;
            itemStyle.m00 = it.m[0]; itemStyle.m01 = it.m[1];
            itemStyle.m10 = it.m[2]; itemStyle.m11 = it.m[3];
            itemStyle.m02 = it.m[4]; itemStyle.m12 = it.m[5];
            itemStyle.hasTransform = (it.m[0] != 1.f || it.m[1] != 0.f || it.m[2] != 0.f ||
                                      it.m[3] != 1.f || it.m[4] != 0.f || it.m[5] != 0.f);
            itemStyle.globalAlpha = it.alpha;
            itemStyle.gco = it.gco;
            ScopedStyleOverride itemOv(&itemStyle);
            g_backend.drawImage(slot->dst, it.src, it.sx, it.sy, it.sw, it.sh,
                                it.dx, it.dy, it.dw, it.dh);
            ++idx;
        }
    }
    releaseAsyncSlot();
}

static void execAsyncClearAndDrawRun(void *raw) {
    AsyncSlot *slot = static_cast<AsyncSlot *>(raw);
    {
        ScopedAsyncCmd ac;
        ScopedStyleOverride ov(&slot->style);
        size_t drawn = 0;
        g_backend.clearAndDrawImageRun(slot->dst,
                                       slot->clears.data(), slot->clears.size(),
                                       slot->items.data(), slot->items.size(),
                                       drawn);
        size_t idx = drawn;
        const size_t total = slot->items.size();
        while (idx < total) {
            const size_t k = g_backend.drawImageRun(slot->dst, slot->items.data() + idx,
                                                    total - idx);
            if (k > 0) { idx += k; continue; }
            const canvas2d::DrawItem &it = slot->items[idx];
            dom::CanvasStyle itemStyle = slot->style;
            itemStyle.m00 = it.m[0]; itemStyle.m01 = it.m[1];
            itemStyle.m10 = it.m[2]; itemStyle.m11 = it.m[3];
            itemStyle.m02 = it.m[4]; itemStyle.m12 = it.m[5];
            itemStyle.hasTransform = (it.m[0] != 1.f || it.m[1] != 0.f || it.m[2] != 0.f ||
                                      it.m[3] != 1.f || it.m[4] != 0.f || it.m[5] != 0.f);
            itemStyle.globalAlpha = it.alpha;
            itemStyle.gco = it.gco;
            ScopedStyleOverride itemOv(&itemStyle);
            g_backend.drawImage(slot->dst, it.src, it.sx, it.sy, it.sw, it.sh,
                                it.dx, it.dy, it.dw, it.dh);
            ++idx;
        }
    }
    releaseAsyncSlot();
}

static void execAsyncRadialLightBatch(void *raw) {
    AsyncSlot *slot = static_cast<AsyncSlot *>(raw);
    {
        ScopedAsyncCmd ac;
        g_backend.drawRadialLightBatch(slot->dst, slot->bgR, slot->bgG, slot->bgB,
                                       slot->lights.data(), slot->lights.size());
    }
    releaseAsyncSlot();
}

static void execAsyncFillRect(void *raw) {
    AsyncSlot *slot = static_cast<AsyncSlot *>(raw);
    {
        ScopedAsyncCmd ac;
        ScopedStyleOverride ov(&slot->style);
        g_backend.fillRect(slot->dst, slot->x, slot->y, slot->w, slot->h);
    }
    releaseAsyncSlot();
}

static void execAsyncCpuModified(void *raw) {
    ScopedAsyncCmd ac;
    g_backend.cpuModified(static_cast<dom::Canvas *>(raw));
}

static void execAsyncClearRect(void *raw) {
    AsyncSlot *slot = static_cast<AsyncSlot *>(raw);
    {
        ScopedAsyncCmd ac;
        ScopedStyleOverride ov(&slot->style);
        g_backend.clearRect(slot->dst, slot->x, slot->y, slot->w, slot->h);
    }
    releaseAsyncSlot();
}

// Atomic telemetry cache refreshed on Core 1 at end-of-frame and after scene
// transitions so Core 0 never stalls waiting on Core 1 just to read VRAM/stats.
static std::atomic<unsigned> g_cachedVramFreeKB{0};
static std::atomic<unsigned> g_cachedTexturesInGameHeap{0};
static std::atomic<float> g_renderScaleAtomic{1.0f};
static MemoryStats g_cachedMemStats{};
static SceUID g_statsMu = -1;

static MemoryStats computeMemoryStatsOnRenderThread() {
    MemoryStats out;
    out.activeCanvases = (uint32_t)g_canvases.size();
    out.retiredCanvases = (uint32_t)g_retiredCanvases.size();
    for (const auto &entry : g_canvases) {
        const dom::Canvas *c = entry.first;
        const GpuCanvas &g = entry.second;
        out.activeTextureBytes += gpuBytes(g);
        if (g.framebuffer) out.activeFramebuffers++;
        if (c)
            out.cpuBackingBytes +=
                (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA);
        out.compressedBackingBytes +=
            (uint64_t)g.deflated.capacity() * sizeof(uint8_t);
    }
    for (const auto &retired : g_retiredCanvases) {
        const GpuCanvas &g = retired.gpu;
        out.retiredTextureBytes += gpuBytes(g);
        if (g.framebuffer) out.retiredFramebuffers++;
        out.compressedBackingBytes +=
            (uint64_t)g.deflated.capacity() * sizeof(uint8_t);
    }
    return out;
}

static void refreshTelemetryCacheOnRenderThread() {
    const uint64_t t0 = tex16NowUs();
    g_cachedVramFreeKB.store((unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10),
                             std::memory_order_relaxed);
    const uint64_t t1 = tex16NowUs();
    g_cachedTexturesInGameHeap.store(g_texturesInGameHeap, std::memory_order_relaxed);
    const MemoryStats st = computeMemoryStatsOnRenderThread();
    g_psTelMemUs += t1 - t0;
    g_psTelStatsUs += tex16NowUs() - t1;
    if (g_statsMu >= 0) {
        sceKernelLockMutex(g_statsMu, 1, nullptr);
        g_cachedMemStats = st;
        sceKernelUnlockMutex(g_statsMu, 1);
    } else {
        g_cachedMemStats = st;
    }
}

class ThreadedVitaBackend final : public canvas2d::Backend {
public:
    void canvasCreated(dom::Canvas *c) override {
        if (!c) return;
        // Small blank canvases don't need an eager GPU entry on creation.
        if (c->preferCpu || (int64_t)c->width * c->height < 262144) return;
        c->hasGpuEntry = 1;
        vita_render_thread::runSync([&] { g_backend.canvasCreated(c); });
    }
    void imageLoading(dom::Canvas *c) override {
        if (!c) return;
        c->hasGpuEntry = 1;
        vita_render_thread::runSync([&] { g_backend.imageLoading(c); });
    }
    bool lazyBlankCanvases() override { return g_backend.lazyBlankCanvases(); }
    void imageDecoded(dom::Canvas *c, const uint8_t *encodedData = nullptr,
                      size_t encodedSize = 0) override {
        if (!c) return;
        c->hasGpuEntry = 1;
        vita_render_thread::runSync([&] {
            g_backend.imageDecoded(c, encodedData, encodedSize);
        });
    }
    bool uploadPrepackedImage(dom::Canvas *c, uint8_t texFmt,
                              const uint8_t *packed16, size_t packedBytes,
                              const uint8_t *encodedData, size_t encodedSize,
                              int texW = 0, int texH = 0) override {
        bool ok = false;
        vita_render_thread::runSync([&] {
            ok = g_backend.uploadPrepackedImage(c, texFmt, packed16, packedBytes,
                                                encodedData, encodedSize, texW, texH);
        });
        if (ok && c) c->hasGpuEntry = 1;
        return ok;
    }
    bool uploadPrepackedTiledImage(dom::Canvas *c, int w, int h,
                                   int tileSize, int cols, int rows,
                                   std::vector<canvas2d::PrepackedTile> &tiles,
                                   std::vector<uint8_t> &encoded) override {
        bool ok = false;
        vita_render_thread::runSync([&] {
            ok = g_backend.uploadPrepackedTiledImage(c, w, h, tileSize, cols, rows,
                                                     tiles, encoded);
        });
        if (ok && c) { c->hasGpuEntry = 1; c->isTiledGpu = 1; }
        return ok;
    }
    bool beginTiledImage(dom::Canvas *c, int w, int h,
                         const uint8_t *encodedData = nullptr,
                         size_t encodedSize = 0) override {
        bool ok = false;
        vita_render_thread::runSync([&] {
            ok = g_backend.beginTiledImage(c, w, h, encodedData, encodedSize);
        });
        if (ok && c) { c->hasGpuEntry = 1; c->isTiledGpu = 1; }
        return ok;
    }
    bool tiledImageRows(dom::Canvas *c, int y, int n,
                        const dom::RGBA *rows) override {
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.tiledImageRows(c, y, n, rows); });
        return ok;
    }
    bool endTiledImage(dom::Canvas *c, bool okIn) override {
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.endTiledImage(c, okIn); });
        return ok;
    }
    bool adjustTone(dom::Canvas *c, double r, double g, double b) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.adjustTone(c, r, g, b); });
        if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
        return ok;
    }
    bool tintBlit(dom::Canvas *dst, const dom::Canvas *src,
                  int sx, int sy, int sw, int sh,
                  int br, int bg, int bb, int ba,
                  int tr, int tg, int tb, int tgray) override {
        bool ok = false;
        vita_render_thread::runSync([&] {
            ok = g_backend.tintBlit(dst, src, sx, sy, sw, sh, br, bg, bb, ba, tr, tg, tb, tgray);
        });
        if (ok && dst) { dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1; }
        if (ok && src) const_cast<dom::Canvas *>(src)->hasGpuEntry = 1;
        return ok;
    }
    void fullPutDone(dom::Canvas *c) override {
        if (!c) return;
        dropRowCache(c);
        dropPixelLookup(c);
        c->hasGpuEntry = 1;
        c->gpuTargetDirty = 0;
        vita_render_thread::runSync([&] { g_backend.fullPutDone(c); });
    }
    void canvasFreed(dom::Canvas *c) override {
        if (!c) return;
        dropRowCache(c);
        dropPixelLookup(c);
        if (!c->hasGpuEntry && c->queuedFrame <= vita_render_thread::completedFrame())
            return;
        vita_render_thread::runSync([&] { g_backend.canvasFreed(c); });
        c->hasGpuEntry = 0;
        c->isTiledGpu = 0;
        c->gpuTargetDirty = 0;
    }
    bool syncToCpu(dom::Canvas *c) override {
        if (!c || !c->hasGpuEntry) return false;
        const size_t count = (size_t)std::max(0, c->width) * (size_t)std::max(0, c->height);
        if (!c->isTiledGpu && !c->gpuTargetDirty && c->pixels.size() >= count)
            return false;
        bool rb = false;
        vita_render_thread::runSync([&] { rb = g_backend.syncToCpu(c); });
        c->gpuTargetDirty = 0;
        c->isTiledGpu = 0;
        return rb;
    }
    bool readPixels(dom::Canvas *c, int x, int y, int w, int h, uint8_t *out) override {
        if (!c || !c->hasGpuEntry) return false;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.readPixels(c, x, y, w, h, out); });
        return ok;
    }
    void cpuModified(dom::Canvas *c) override {
        if (!c) return;
        dropRowCache(c);
        dropPixelLookup(c);
        c->gpuTargetDirty = 0;
        if (!c->hasGpuEntry) return;
        vita_render_thread::postAsync(execAsyncCpuModified, c);
    }
    const dom::RGBA *sourceRows(const dom::Canvas *c, int y0, int n) override {
        if (!c || !c->hasGpuEntry) return nullptr;
        if (const dom::RGBA *hit = sourceRowsCacheHit(c, y0, n)) return hit;
        const dom::RGBA *ptr = nullptr;
        vita_render_thread::runSync([&] { ptr = g_backend.sourceRows(c, y0, n); });
        return ptr;
    }
    bool exactPixel(dom::Canvas *c, int x, int y, uint32_t *rgba) override {
        if (!c || !c->hasGpuEntry) return false;
        const int hit = exactPixelCacheHit(c, x, y, rgba);
        if (hit >= 0) return hit != 0;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.exactPixel(c, x, y, rgba); });
        return ok;
    }

    bool fillRect(dom::Canvas *c, int x, int y, int w, int h) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        if (w == 0 || h == 0) return true;
        if (w < 0 || h < 0) return false;
        const dom::CanvasStyle &s = c->state;
        bool asyncPat = false;
        if (s.hasPatternFill) {
            if (!s.patternCanvas || s.patternCanvas == c ||
                !s.patternRepeatX || !s.patternRepeatY ||
                s.patternCanvas->width <= 0 || s.patternCanvas->height <= 0)
                return false;
            if (!isAsyncImageGco(s.gco)) return false;
            const int pw = s.patternCanvas->width;
            const int ph = s.patternCanvas->height;
            bool tileOk = isPow2(pw) && isPow2(ph);
            if (!tileOk) {
                const int tx0 = (int)std::floor((float)x / pw);
                const int tx1 = (int)std::ceil((float)(x + w) / pw) - 1;
                const int ty0 = (int)std::floor((float)y / ph);
                const int ty1 = (int)std::ceil((float)(y + h) / ph) - 1;
                const int64_t tc = (int64_t)(tx1 - tx0 + 1) * (int64_t)(ty1 - ty0 + 1);
                tileOk = (tc > 0 && tc <= 256);
            }
            if (!s.patternCanvas->isTiledGpu && tileOk) {
                asyncPat = true;
            } else {
                bool ok = false;
                vita_render_thread::runSync([&] { ok = g_backend.fillRect(c, x, y, w, h); });
            if (ok) {
                c->hasGpuEntry = 1;
                c->gpuTargetDirty = 1;
                s.patternCanvas->hasGpuEntry = 1;
            }
            return ok;
        }
        }
        bool asyncSat = false;
        if (!asyncPat && s.gco == dom::Gco::SATURATION) {
            if (!s.hasGradientFill && !s.clipping &&
                s.fillA == 255 && s.fillR == 255 && s.fillG == 255 && s.fillB == 255 &&
                std::fabs(s.m01) < 1e-6f && std::fabs(s.m10) < 1e-6f &&
                g_tintProgram.handle) {
                float ax, ay, bx, by;
                transformPoint(s, (float)x, (float)y, ax, ay);
                transformPoint(s, (float)(x + w), (float)(y + h), bx, by);
                const float x0 = std::min(ax, bx), x1 = std::max(ax, bx);
                const float y0 = std::min(ay, by), y1 = std::max(ay, by);
                if (x0 <= 0.001f && y0 <= 0.001f &&
                    x1 >= (float)c->width - 0.001f && y1 >= (float)c->height - 0.001f) {
                    asyncSat = true;
                }
            }
            if (!asyncSat) {
                bool ok = false;
                vita_render_thread::runSync([&] { ok = g_backend.fillRect(c, x, y, w, h); });
                if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
                return ok;
            }
        }
        if (!asyncPat && s.hasGradientFill) {
            if (s.gradientStops.size() > 4) return false;
            if (s.hasTransform) {
                if (std::fabs(s.m01) > 1e-6f || std::fabs(s.m10) > 1e-6f) return false;
                if (s.isRadial && std::fabs(std::fabs(s.m00) - std::fabs(s.m11)) > 1e-5f)
                    return false;
            }
        }
        if (!asyncPat && !asyncSat && !isAsyncSolidGco(s)) return false;

        if (!vita_render_thread::active() || vita_render_thread::isRenderThread()) {
            const bool ok = g_backend.fillRect(c, x, y, w, h);
            if (ok) {
                c->hasGpuEntry = 1;
                c->gpuTargetDirty = 1;
                if (asyncPat) s.patternCanvas->hasGpuEntry = 1;
            }
            return ok;
        }
        AsyncSlot *slot = acquireAsyncSlot();
        slot->dst = c;
        slot->x = x; slot->y = y; slot->w = w; slot->h = h;
        snapshotGpuStyle(slot->style, s, !asyncPat);
        const uint32_t sf = vita_render_thread::currentSubmitFrame();
        c->queuedFrame = sf;
        c->hasGpuEntry = 1;
        c->gpuTargetDirty = 1;
        if (asyncPat) {
            s.patternCanvas->queuedFrame = sf;
            s.patternCanvas->hasGpuEntry = 1;
        }
        vita_render_thread::postAsync(execAsyncFillRect, slot);
        return true;
    }

    bool clearRect(dom::Canvas *c, int x, int y, int w, int h) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        if (w == 0 || h == 0) return true;
        const dom::CanvasStyle &s = c->state;
        if (std::fabs(s.m01) > 1e-6f || std::fabs(s.m10) > 1e-6f) return false;

        if (!vita_render_thread::active() || vita_render_thread::isRenderThread()) {
            const bool ok = g_backend.clearRect(c, x, y, w, h);
            if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
            return ok;
        }
        AsyncSlot *slot = acquireAsyncSlot();
        slot->dst = c;
        slot->x = x; slot->y = y; slot->w = w; slot->h = h;
        snapshotGpuStyle(slot->style, s, false);
        c->queuedFrame = vita_render_thread::currentSubmitFrame();
        c->hasGpuEntry = 1;
        c->gpuTargetDirty = 1;
        vita_render_thread::postAsync(execAsyncClearRect, slot);
        return true;
    }

    bool drawImage(dom::Canvas *dst, const dom::Canvas *src,
                   int sx, int sy, int sw, int sh,
                   int dx, int dy, int dw, int dh) override {
        if (!dst || dst->preferCpu || (int64_t)dst->width * dst->height < 262144) return false;
        if (sw == 0 || sh == 0 || dw == 0 || dh == 0) return true;
        if (!src || src == dst || sw < 0 || sh < 0 || dw < 0 || dh < 0) return false;
        const dom::CanvasStyle &s = dst->state;
        const bool outOfBounds = (sx < 0 || sy < 0 || sx + sw > src->width || sy + sh > src->height);
        if (!outOfBounds && isAsyncImageGco(s.gco) &&
            vita_render_thread::active() && !vita_render_thread::isRenderThread()) {
            AsyncSlot *slot = acquireAsyncSlot();
            slot->dst = dst;
            snapshotGpuStyle(slot->style, s, false);
            slot->items.resize(1);
            canvas2d::DrawItem &it = slot->items[0];
            it.src = src;
            it.sx = sx; it.sy = sy; it.sw = sw; it.sh = sh;
            it.dx = dx; it.dy = dy; it.dw = dw; it.dh = dh;
            it.m[0] = s.m00; it.m[1] = s.m01; it.m[2] = s.m10;
            it.m[3] = s.m11; it.m[4] = s.m02; it.m[5] = s.m12;
            it.alpha = s.globalAlpha;
            it.gco = s.gco;
            const uint32_t sf = vita_render_thread::currentSubmitFrame();
            dst->queuedFrame = sf; dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1;
            const_cast<dom::Canvas *>(src)->queuedFrame = sf;
            const_cast<dom::Canvas *>(src)->hasGpuEntry = 1;
            vita_render_thread::postAsync(execAsyncDrawRun, slot);
            return true;
        }
        bool ok = false;
        vita_render_thread::runSync([&] {
            ok = g_backend.drawImage(dst, src, sx, sy, sw, sh, dx, dy, dw, dh);
        });
        if (ok) {
            dst->hasGpuEntry = 1;
            dst->gpuTargetDirty = 1;
            const_cast<dom::Canvas *>(src)->hasGpuEntry = 1;
        }
        return ok;
    }

    bool putImageData(dom::Canvas *, const uint8_t *, int, int, int, int) override {
        return false;
    }

    bool drawText(dom::Canvas *c, const canvas2d::TextRun &run) override {
        if (!c || run.glyphs.empty()) return true;
        if (c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        if (c->state.gco != dom::Gco::SOURCE_OVER && c->state.gco != dom::Gco::LIGHTER)
            return false;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.drawText(c, run); });
        if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
        return ok;
    }

    bool fillPath(dom::Canvas *c) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.fillPath(c); });
        if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
        return ok;
    }

    bool strokePath(dom::Canvas *c) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return false;
        bool ok = false;
        vita_render_thread::runSync([&] { ok = g_backend.strokePath(c); });
        if (ok) { c->hasGpuEntry = 1; c->gpuTargetDirty = 1; }
        return ok;
    }

    uint32_t nativeTexture(dom::Canvas *c) override {
        uint32_t tex = 0;
        vita_render_thread::runSync([&] { tex = g_backend.nativeTexture(c); });
        if (tex && c) c->hasGpuEntry = 1;
        return tex;
    }

    float textRasterScale(dom::Canvas *c) override {
        if (!c || c->preferCpu || (int64_t)c->width * c->height < 262144) return 1.f;
        if (c->state.gco != dom::Gco::SOURCE_OVER && c->state.gco != dom::Gco::LIGHTER)
            return 1.f;
        float sc = 1.f;
        vita_render_thread::runSync([&] { sc = g_backend.textRasterScale(c); });
        return sc;
    }

    float textureScale(dom::Canvas *c) override {
        if (!c || !c->hasGpuEntry) return 1.f;
        float sc = 1.f;
        vita_render_thread::runSync([&] { sc = g_backend.textureScale(c); });
        return sc;
    }

    size_t drawImageRun(dom::Canvas *dst, const canvas2d::DrawItem *items, size_t n) override {
        if (!dst || !items || n == 0 || dst->preferCpu ||
            (int64_t)dst->width * dst->height < 262144)
            return 0;
        if (!vita_render_thread::active() || vita_render_thread::isRenderThread()) {
            const size_t k = g_backend.drawImageRun(dst, items, n);
            if (k > 0) { dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1; }
            return k;
        }
        // Find longest prefix of GPU-eligible items we can submit asynchronously.
        size_t take = 0;
        for (; take < n; ++take) {
            const canvas2d::DrawItem &it = items[take];
            const dom::Canvas *src = it.src;
            if (!src || src == dst || it.sw <= 0 || it.sh <= 0 || it.dw <= 0 || it.dh <= 0)
                break;
            if (it.sx < 0 || it.sy < 0 || it.sx + it.sw > src->width || it.sy + it.sh > src->height)
                break;
            if (!isAsyncImageGco(it.gco))
                break;
        }
        if (take == 0) {
            size_t k = 0;
            vita_render_thread::runSync([&] { k = g_backend.drawImageRun(dst, items, n); });
            if (k > 0) { dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1; }
            return k;
        }
        AsyncSlot *slot = acquireAsyncSlot();
        slot->dst = dst;
        snapshotGpuStyle(slot->style, dst->state, false);
        slot->items.assign(items, items + take);
        const uint32_t sf = vita_render_thread::currentSubmitFrame();
        dst->queuedFrame = sf;
        dst->hasGpuEntry = 1;
        dst->gpuTargetDirty = 1;
        for (size_t i = 0; i < take; ++i) {
            dom::Canvas *sc = const_cast<dom::Canvas *>(items[i].src);
            sc->queuedFrame = sf;
            sc->hasGpuEntry = 1;
        }
        vita_render_thread::postAsync(execAsyncDrawRun, slot);
        return take;
    }

    bool clearAndDrawImageRun(dom::Canvas *dst,
                              const canvas2d::ClearRect *clears, size_t clearCount,
                              const canvas2d::DrawItem *items, size_t n,
                              size_t &drawnOut) override {
        drawnOut = 0;
        if (!dst || dst->preferCpu || (int64_t)dst->width * dst->height < 262144)
            return false;
        const dom::CanvasStyle &s = dst->state;
        if (std::fabs(s.m01) > 1e-6f || std::fabs(s.m10) > 1e-6f) return false;
        if (!vita_render_thread::active() || vita_render_thread::isRenderThread()) {
            const bool ok = g_backend.clearAndDrawImageRun(dst, clears, clearCount, items, n, drawnOut);
            if (ok) { dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1; }
            return ok;
        }
        size_t take = 0;
        if (items && n > 0) {
            for (; take < n; ++take) {
                const canvas2d::DrawItem &it = items[take];
                const dom::Canvas *src = it.src;
                if (!src || src == dst || it.sw <= 0 || it.sh <= 0 || it.dw <= 0 || it.dh <= 0)
                    break;
                if (it.sx < 0 || it.sy < 0 || it.sx + it.sw > src->width || it.sy + it.sh > src->height)
                    break;
                if (!isAsyncImageGco(it.gco))
                    break;
            }
        }
        AsyncSlot *slot = acquireAsyncSlot();
        slot->dst = dst;
        snapshotGpuStyle(slot->style, s, false);
        if (clears && clearCount > 0) slot->clears.assign(clears, clears + clearCount);
        else slot->clears.clear();
        if (take > 0) slot->items.assign(items, items + take);
        else slot->items.clear();
        const uint32_t sf = vita_render_thread::currentSubmitFrame();
        dst->queuedFrame = sf;
        dst->hasGpuEntry = 1;
        dst->gpuTargetDirty = 1;
        for (size_t i = 0; i < take; ++i) {
            dom::Canvas *sc = const_cast<dom::Canvas *>(items[i].src);
            sc->queuedFrame = sf;
            sc->hasGpuEntry = 1;
        }
        vita_render_thread::postAsync(execAsyncClearAndDrawRun, slot);
        drawnOut = take;
        return true;
    }

    bool drawRadialLightBatch(dom::Canvas *dst, float bgR, float bgG, float bgB,
                              const canvas2d::RadialLightItem *items, size_t n) override {
        if (!dst || dst->preferCpu || (int64_t)dst->width * dst->height < 262144)
            return false;
        if (!vita_render_thread::active() || vita_render_thread::isRenderThread()) {
            const bool ok = g_backend.drawRadialLightBatch(dst, bgR, bgG, bgB, items, n);
            if (ok) { dst->hasGpuEntry = 1; dst->gpuTargetDirty = 1; }
            return ok;
        }
        AsyncSlot *slot = acquireAsyncSlot();
        slot->dst = dst;
        slot->bgR = bgR; slot->bgG = bgG; slot->bgB = bgB;
        if (items && n > 0) slot->lights.assign(items, items + n);
        else slot->lights.clear();
        dst->queuedFrame = vita_render_thread::currentSubmitFrame();
        dst->hasGpuEntry = 1;
        dst->gpuTargetDirty = 1;
        vita_render_thread::postAsync(execAsyncRadialLightBatch, slot);
        return true;
    }
};

static ThreadedVitaBackend g_threadedBackend;

} // namespace

unsigned vramFreeKB() {
    if (vita_render_thread::active() && !vita_render_thread::isRenderThread())
        return g_cachedVramFreeKB.load(std::memory_order_relaxed);
    return (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10);
}

unsigned texturesInGameHeap() {
    if (vita_render_thread::active() && !vita_render_thread::isRenderThread())
        return g_cachedTexturesInGameHeap.load(std::memory_order_relaxed);
    return g_texturesInGameHeap;
}
void moveTexturesToVram() {
    vita_render_thread::runSync([] {
        const uint64_t t0 = tex16NowUs();
        moveTexturesToVramImpl();
        g_psMoveUs += tex16NowUs() - t0;
        refreshTelemetryCacheOnRenderThread();
        const uint64_t total = g_psEvictUs + g_psMoveUs + g_psTelMemUs + g_psTelStatsUs;
        if (total >= 8000) {
            static unsigned s_logged = 0;
            if (++s_logged <= 40 || (s_logged % 50) == 0)
                cbLog("[post-swap] frame=%u total=%.1fms evict=%.1f(memfree=%.1f) move=%.1f "
                      "tel_memfree=%.1f tel_stats=%.1f canvases=%u retired=%u n=%u\n",
                      (unsigned)vglGetFrameNumber(), total / 1000.0, g_psEvictUs / 1000.0,
                      g_psEvictMemUs / 1000.0, g_psMoveUs / 1000.0, g_psTelMemUs / 1000.0,
                      g_psTelStatsUs / 1000.0, (unsigned)g_canvases.size(),
                      (unsigned)g_retiredCanvases.size(), s_logged);
        }
        g_psEvictUs = g_psEvictMemUs = g_psMoveUs = g_psTelMemUs = g_psTelStatsUs = 0;
    });
}
void evictIdleImagesAtFrameBoundary() {
    vita_render_thread::runSync([] {
        const uint64_t t0 = tex16NowUs();
        evictIdleImagesAtFrameBoundaryImpl();
        g_psEvictUs += tex16NowUs() - t0;
    });
}
void setRenderScale(float scale) {
    if (scale > 1.f) scale = 1.f;
    if (scale == g_renderScaleAtomic.load(std::memory_order_relaxed)) return;
    vita_render_thread::runSync([scale] {
        if (scale != g_renderScale) {
            cbLog("[gpu-scale] render scale %.3f -> %.3f (%s)\n", g_renderScale, scale,
                  renderScaleAllowed() ? "on" : "off by flag");
            g_renderScale = scale;
            g_renderScaleAtomic.store(scale, std::memory_order_relaxed);
        }
    });
}
float renderScale() {
    return renderScaleAllowed() ? g_renderScaleAtomic.load(std::memory_order_relaxed) : 1.0f;
}
void logBiggestCpuCopies(const char *why) {
    struct Top { const dom::Canvas *c; const GpuCanvas *g; uint64_t bytes; };
    Top top[8] = {};
    uint64_t total = 0, pixelsTotal = 0, zipTotal = 0;
    unsigned holders = 0;
    for (const auto &entry : g_canvases) {
        const dom::Canvas *c = entry.first;
        const GpuCanvas &g = entry.second;
        const uint64_t px = c ? (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA) : 0;
        const uint64_t zip = g.deflated.capacity();
        if (!px && !zip) continue;
        ++holders;
        pixelsTotal += px;
        zipTotal += zip;
        total += px + zip;
        Top t{c, &g, px + zip};
        for (int i = 0; i < 8; ++i)
            if (t.bytes > top[i].bytes) { Top x = top[i]; top[i] = t; t = x; }
    }
    cbLog("[cpu-copies] %s holders=%u pixels=%lluKB zip=%lluKB\n", why, holders,
          (unsigned long long)(pixelsTotal >> 10), (unsigned long long)(zipTotal >> 10));
    for (int i = 0; i < 8 && top[i].c; ++i) {
        const GpuCanvas &g = *top[i].g;
        cbLog("[cpu-copies]  c=%p %dx%d pixels=%lluKB zip=%lluKB tex=%u fb=%u fmt=%s "
              "cpuValid=%d gpuValid=%d image=%d idle_frames=%u\n",
              (void *)top[i].c, top[i].c->width, top[i].c->height,
              (unsigned long long)(((uint64_t)top[i].c->pixels.capacity() * sizeof(dom::RGBA)) >> 10),
              (unsigned long long)(g.deflated.capacity() >> 10), (unsigned)g.texture,
              (unsigned)g.framebuffer, tex16Name(g.texFmt), (int)g.cpuValid, (int)g.gpuValid,
              (int)g.imageCopy, (unsigned)(vglGetFrameNumber() - g.lastSampleFrame));
    }
}
uint64_t releaseImagesForMemory(uint64_t wanted) {
    uint64_t res = 0;
    vita_render_thread::runSync([&] {
        dropRowCache(nullptr);
        uint64_t packedFreed = 0;
        if (g_packedBackupBytes > 0) {
            for (auto &entry : g_canvases) {
                GpuCanvas &g = entry.second;
                if (!g.packedBackup.empty()) {
                    packedFreed += g.packedBackup.size();
                    clearPackedBackup(g);
                }
            }
            if (packedFreed > 0) {
                cbLog("[gpu-canvas-mem] heap-emergency freed packedBackup=%lluKB\n",
                      (unsigned long long)(packedFreed / 1024u));
            }
        }
        res = packedFreed + dropIdleImageTextures(wanted, 2, nullptr, "heap-emergency");
        refreshTelemetryCacheOnRenderThread();
    });
    return res;
}
unsigned takeTargetSwitches() {
    unsigned n = 0;
    vita_render_thread::runSync([&] { n = g_targetSwitches; g_targetSwitches = 0; });
    return n;
}
void noteScreenTarget() {
    vita_render_thread::runSync([] { unbindTarget(); g_lastTargetFb = 0; });
}
void setGpuSkipMask(unsigned mask) {
    vita_render_thread::runSync([mask] { g_gpuSkipMask = mask; });
}

bool beginExternalDraw(dom::Canvas *c, int vx, int vy, int vw, int vh) {
    bool ok = false;
    vita_render_thread::runSync([&] {
        (void)vx; (void)vy;
        if (!c || vw <= 0 || vh <= 0) return;
        GpuCanvas *g = ensureTarget(c);
        if (!g || !beginTarget(c, *g)) return;
        const int tw = texWidth(*g), th = texHeight(*g);
        glViewport(0, 0, tw, th);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, tw, th);
        ok = true;
    });
    return ok;
}

void endExternalDraw(dom::Canvas *c) {
    vita_render_thread::runSync([&] {
        if (!c) return;
        auto it = g_canvases.find(c);
        if (it == g_canvases.end()) return;
        glBlendEquation(GL_FUNC_ADD);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        endTarget(c, it->second);
        unbindTarget();
    });
}

void logGpuPlacement() {
    vita_render_thread::runSync([] {
        if (g_emptySkips) {
            cbLog("[gpu-empty-skip] draws=%.1f area_mpx=%.2f known_empty=%u (per frame over 120)\n",
                  g_emptySkips / 120.0, g_areaEmptySkip / 120e6, (unsigned)g_empty.size());
            g_emptySkips = 0; g_areaEmptySkip = 0;
        }
        // Canvases drawn into in the last 2 frames, by memory, and VRAM use by kind.
        const uint32_t now = vglGetFrameNumber();
        unsigned targets[4] = {0, 0, 0, 0};
        double targetMb[4] = {0, 0, 0, 0}, vramTargetsMb = 0, vramPicturesMb = 0;
        const char kinds[4] = {'V', 'R', 'S', 'H'};
        double allTargetsMb = 0, images16Mb = 0, images32Mb = 0;
        for (auto &kv : g_canvases) {
            const GpuCanvas &g = kv.second;
            if (!g.texture) continue;
            const double mb = (double)gpuBytes(g) / (1024.0 * 1024.0);
            if (g.framebuffer) allTargetsMb += mb;
            else (g.texFmt != tex16::kRgba8 ? images16Mb : images32Mb) += mb;
            if (g.mem == 'V') (g.framebuffer ? vramTargetsMb : vramPicturesMb) += mb;
            if (!g.framebuffer || now - g.lastTargetFrame > 2) continue;
            for (int i = 0; i < 4; ++i)
                if (g.mem == kinds[i]) { targets[i]++; targetMb[i] += mb; }
        }
        cbLog("[gpu-tex] drawn-into canvases: vram=%u (%.1fMB) ram=%u (%.1fMB) slow=%u (%.1fMB) heap=%u (%.1fMB); "
              "vram holds targets=%.1fMB pictures=%.1fMB\n",
              targets[0], targetMb[0], targets[1], targetMb[1], targets[2], targetMb[2],
              targets[3], targetMb[3], vramTargetsMb, vramPicturesMb);
        cbLog("[gpu-tex16] textures: targets=%.1fMB images16=%.1fMB images32=%.1fMB; "
              "16-bit uploads=%llu (565=%llu 5551=%llu 4444=%llu) saved=%lluKB promoted=%llu convert_ms=%.1f\n",
              allTargetsMb, images16Mb, images32Mb, (unsigned long long)g_tex16Images,
              (unsigned long long)g_tex16ByFmt[1], (unsigned long long)g_tex16ByFmt[2],
              (unsigned long long)g_tex16ByFmt[3], (unsigned long long)(g_tex16Saved >> 10),
              (unsigned long long)g_tex16Promoted, (double)g_tex16Us / 1000.0);
    });
}
void takeGpuArea(double &draw, double &fill, double &grad, double &clear) {
    vita_render_thread::runSync([&] {
        draw = g_areaDraw; fill = g_areaFill; grad = g_areaGrad; clear = g_areaClear;
        g_areaDraw = g_areaFill = g_areaGrad = g_areaClear = 0;
    });
}

uint64_t trimCpuBackingForMovie() {
    uint64_t released = 0;
    vita_render_thread::runSync([&] {
        uint32_t canvases = 0;
        for (auto &entry : g_canvases) {
            dom::Canvas *c = entry.first;
            GpuCanvas &g = entry.second;
            if (!c || c->pixels.empty()) continue;
            const uint64_t before =
                (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA);
            if (evictCpuBacking(c, g, "movie-trim", true)) {
                const uint64_t after =
                    (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA);
                if (before > after) released += before - after;
                ++canvases;
            }
        }
        cbLog("[gpu-canvas-mem] movie-trim released=%lluKB canvases=%u\n",
              (unsigned long long)(released / 1024u), (unsigned)canvases);
        logMemoryState("movie-trim-done");
        refreshTelemetryCacheOnRenderThread();
    });
    return released;
}

static uint64_t drainRetiredList(bool allowPool, bool &finishedGpu,
                                 unsigned &deletedOut, unsigned &pooledOut,
                                 uint64_t &pooledBytesOut) {
    if (g_retiredCanvases.empty()) return 0;
    if (!finishedGpu) {
        unbindTarget();
        glFinish();
        finishedGpu = true;
    }
    const uint32_t now = vglGetFrameNumber();
    const size_t vramFreeNow = vglMemFree(VGL_MEM_VRAM);
    const uint64_t maxScenePoolBytes = !allowPool ? 0ull
        : vramFreeNow >= (12ull << 20) ? (10ull << 20)
        : vramFreeNow >= (8ull << 20)  ? (6ull << 20)  : 0ull;
    uint64_t released = 0;
    uint64_t pooledBytes = 0;
    unsigned pooledCount = 0;
    unsigned deletedCount = 0;
    std::vector<RetiredGpuCanvas> keptPool;
    keptPool.reserve(g_retiredCanvases.size());
    for (RetiredGpuCanvas &retired : g_retiredCanvases) {
        const uint64_t b = gpuBytes(retired.gpu);
        const bool poolable = allowPool && !retired.framebufferReleased && !retired.noReuse &&
            retired.gpu.framebuffer != 0 && retired.gpu.texture != 0 &&
            retired.gpu.mem == 'V' && retired.gpu.texFmt == tex16::kRgba8 &&
            (int64_t)retired.gpu.width * retired.gpu.height >= kMinGpuTargetPixels &&
            (pooledBytes + b <= maxScenePoolBytes);
        bool keep = false;
        if (poolable) {
            unsigned sameDim = 0;
            for (const RetiredGpuCanvas &k : keptPool) {
                if (k.gpu.width == retired.gpu.width && k.gpu.height == retired.gpu.height &&
                    texWidth(k.gpu) == texWidth(retired.gpu) &&
                    texHeight(k.gpu) == texHeight(retired.gpu))
                    ++sameDim;
            }
            if (sameDim < 2u) keep = true;
        }
        if (keep) {
            retired.frame = now;
            retired.scenePooled = true;
            pooledBytes += b;
            ++pooledCount;
            keptPool.push_back(retired);
        } else {
            released += b;
            ++deletedCount;
            if (retired.gpu.framebuffer)
                glDeleteFramebuffers(1, &retired.gpu.framebuffer);
            if (retired.gpu.texture)
                glDeleteTextures(1, &retired.gpu.texture);
        }
    }
    g_retiredCanvases.swap(keptPool);
    deletedOut += deletedCount;
    pooledOut = pooledCount;
    pooledBytesOut = pooledBytes;
    return released;
}

static uint64_t flushRetiredForSceneTransitionImpl() {
    g_backend.dropLayer();
    bool finishedGpu = false;
    unsigned deletedCount = 0;
    unsigned pooledCount = 0;
    uint64_t pooledBytes = 0;
    // Step 1: release already-retired canvases FIRST so dead FBOs/textures
    // restore VRAM headroom before deciding whether live images need eviction.
    uint64_t released = drainRetiredList(true, finishedGpu, deletedCount, pooledCount, pooledBytes);
    // Step 2: if VRAM is still < 16 MB, retire stale image textures (>= 10 s
    // unused) to make room for the incoming scene's render targets. Cap
    // uncached VRAM readbacks for packed backups to 4 MB per transition so a
    // single scene change never stalls for hundreds of ms.
    if (frameEvictEnabled()) {
        const size_t vramFree = vglMemFree(VGL_MEM_VRAM);
        static constexpr size_t kSceneVramTrigger = 16u << 20;
        static constexpr size_t kSceneVramTarget = 20u << 20;
        static constexpr uint64_t kMaxPackedReadbackPerFlush = 4ull << 20;
        if (vramFree < kSceneVramTrigger) {
            const uint32_t now = vglGetFrameNumber();
            std::vector<std::pair<uint32_t, dom::Canvas *>> order;
            for (auto &entry : g_canvases) {
                const char m = entry.second.mem;
                if ((m == 'V' || m == 'H') &&
                    canDropImageTexture(entry.first, entry.second, now, 600u))
                    order.emplace_back(entry.second.lastSampleFrame, entry.first);
            }
            std::sort(order.begin(), order.end(),
                      [](const std::pair<uint32_t, dom::Canvas *> &a,
                         const std::pair<uint32_t, dom::Canvas *> &b) {
                          const bool ah = g_canvases[a.second].mem == 'H';
                          const bool bh = g_canvases[b.second].mem == 'H';
                          if (ah != bh) return ah;
                          return a.first < b.first;
                      });
            const uint64_t wanted = (uint64_t)(kSceneVramTarget - vramFree);
            uint64_t evBytes = 0;
            uint64_t packedCopied = 0;
            for (auto &item : order) {
                if (evBytes >= wanted) break;
                GpuCanvas &g = g_canvases[item.second];
                const char from = g.mem;
                const uint64_t bytes = gpuBytes(g);
                if (from == 'V' && demoteVramImageToRam(g, finishedGpu)) {
                    evBytes += bytes;
                    continue;
                }
                if (packedCopied + bytes <= kMaxPackedReadbackPerFlush) {
                    const size_t beforePb = g_packedBackupBytes;
                    savePackedBackupBeforeEvict(g, finishedGpu);
                    if (g_packedBackupBytes > beforePb)
                        packedCopied += g_packedBackupBytes - beforePb;
                }
                retireTextureOnly(g);
                if (from == 'H' && g_texturesInGameHeap) --g_texturesInGameHeap;
                evBytes += bytes;
            }
            // If VRAM is still below 6 MB (e.g. rapid map -> menu -> item/skill
            // transitions where map sheets are < 10 s old), non-destructively
            // demote recently idle VRAM images (>= 30 frames) into VGL_MEM_RAM
            // until VRAM reaches 8 MB.
            static constexpr size_t kLowVramRescueTrigger = 6u << 20;
            static constexpr size_t kLowVramRescueTarget = 8u << 20;
            const size_t vramAfterStale = vglMemFree(VGL_MEM_VRAM);
            if (vramAfterStale < kLowVramRescueTrigger) {
                std::vector<std::pair<uint32_t, dom::Canvas *>> recent;
                for (auto &entry : g_canvases) {
                    const GpuCanvas &g = entry.second;
                    if (g.mem == 'V' && g.texture && g.imageCopy && !g.framebuffer &&
                        g.tiles.empty() && g.gpuValid && (texWidth(g) & 7) == 0 &&
                        now - g.lastSampleFrame >= 30u) {
                        recent.emplace_back(g.lastSampleFrame, entry.first);
                    }
                }
                std::sort(recent.begin(), recent.end(),
                          [](const std::pair<uint32_t, dom::Canvas *> &a,
                             const std::pair<uint32_t, dom::Canvas *> &b) {
                              return a.first < b.first;
                          });
                uint64_t demotedBytes = 0;
                const uint64_t need = (uint64_t)(kLowVramRescueTarget - vramAfterStale);
                for (auto &item : recent) {
                    if (demotedBytes >= need) break;
                    GpuCanvas &g = g_canvases[item.second];
                    const uint64_t bytes = gpuBytes(g);
                    if (demoteVramImageToRam(g, finishedGpu)) {
                        demotedBytes += bytes;
                    }
                }
                if (demotedBytes > 0) {
                    cbLog("[gpu-canvas] scene vram-rescue demoted=%lluKB vram=%uKB\n",
                          (unsigned long long)(demotedBytes >> 10),
                          (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
                }
            }
        }
    }
    // Step 3: immediately delete any textures retired in Step 2.
    if (!g_retiredCanvases.empty()) {
        released += drainRetiredList(true, finishedGpu, deletedCount, pooledCount, pooledBytes);
    }
    if (deletedCount > 0 || pooledCount > 0) {
        cbLog("[gpu-canvas] scene flush deleted=%u/%lluKB pooled=%u/%lluKB\n",
              deletedCount, (unsigned long long)(released / 1024u),
              pooledCount, (unsigned long long)(pooledBytes / 1024u));
    }
    refreshTelemetryCacheOnRenderThread();
    return released;
}

static uint64_t flushRetiredForPressureImpl() {
    bool finishedGpu = false;
    unsigned deletedCount = 0;
    unsigned pooledCount = 0;
    uint64_t pooledBytes = 0;
    // Mid-frame pressure: drop ALL already-retired canvases first (no scene
    // pooling, no uncached VRAM readback) so dead surfaces return to vitaGL
    // in ~1-2 ms.
    uint64_t released = drainRetiredList(false, finishedGpu, deletedCount, pooledCount, pooledBytes);
    // Only if VRAM is still < 6 MB after dropping retired surfaces, release a
    // small bounded slice (up to 8 MB free) of stale images without copying
    // uncached VRAM back to RAM (they already have encoded/deflated copies).
    static constexpr size_t kPressureVramTrigger = 6u << 20;
    static constexpr size_t kPressureVramTarget = 8u << 20;
    const size_t vramFree = vglMemFree(VGL_MEM_VRAM);
    if (frameEvictEnabled() && vramFree < kPressureVramTrigger) {
        const uint32_t now = vglGetFrameNumber();
        std::vector<std::pair<uint32_t, dom::Canvas *>> order;
        for (auto &entry : g_canvases) {
            const char m = entry.second.mem;
            if ((m == 'V' || m == 'H') &&
                canDropImageTexture(entry.first, entry.second, now, 600u))
                order.emplace_back(entry.second.lastSampleFrame, entry.first);
        }
        std::sort(order.begin(), order.end(),
                  [](const std::pair<uint32_t, dom::Canvas *> &a,
                     const std::pair<uint32_t, dom::Canvas *> &b) {
                      const bool ah = g_canvases[a.second].mem == 'H';
                      const bool bh = g_canvases[b.second].mem == 'H';
                      if (ah != bh) return ah;
                      return a.first < b.first;
                  });
        const uint64_t wanted = (uint64_t)(kPressureVramTarget - vramFree);
        uint64_t evBytes = 0;
        for (auto &item : order) {
            if (evBytes >= wanted) break;
            GpuCanvas &g = g_canvases[item.second];
            const char from = g.mem;
            const uint64_t bytes = gpuBytes(g);
            retireTextureOnly(g);
            if (from == 'H' && g_texturesInGameHeap) --g_texturesInGameHeap;
            evBytes += bytes;
        }
        if (!g_retiredCanvases.empty())
            released += drainRetiredList(false, finishedGpu, deletedCount, pooledCount, pooledBytes);
    }
    if (deletedCount > 0) {
        cbLog("[gpu-canvas] pressure flush deleted=%u/%lluKB vram=%uKB\n",
              deletedCount, (unsigned long long)(released / 1024u),
              (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
    }
    refreshTelemetryCacheOnRenderThread();
    return released;
}

uint64_t flushRetiredForSceneTransition() {
    uint64_t res = 0;
    vita_render_thread::runSync([&] {
        res = flushRetiredForSceneTransitionImpl();
        refreshTelemetryCacheOnRenderThread();
    });
    return res;
}

uint64_t flushRetiredForPressure() {
    uint64_t res = 0;
    vita_render_thread::runSync([&] {
        res = flushRetiredForPressureImpl();
    });
    return res;
}

static uint64_t trimRedundantMirrorsForSceneTransitionImpl() {
    uint64_t released = 0;
    uint64_t cpuReleased = 0;
    uint64_t zipReleased = 0;
    uint32_t canvases = 0;

    // A framebuffer-backed, GPU-valid canvas has a complete authoritative copy
    // that syncToCpu() can read directly later. Keeping either a stale/plain
    // RGBA vector or its deflated duplicate at a scene boundary only consumes
    // newlib heap and worsens fragmentation before the next Scene_Map builds
    // its window/tilemap surfaces.
    //
    // Do NOT trim texture-only image canvases here. Those have no existing FBO;
    // retaining their CPU/deflated mirror avoids having to allocate a fresh GXM
    // render target merely to service a future CPU readback.
    for (auto &entry : g_canvases) {
        dom::Canvas *c = entry.first;
        GpuCanvas &g = entry.second;
        if (!c || !g.gpuValid || !g.texture || !g.framebuffer || g.keepCpuCopy) continue;

        const uint64_t cpuBefore =
            (uint64_t)c->pixels.capacity() * sizeof(dom::RGBA);
        const uint64_t zipBefore =
            (uint64_t)g.deflated.capacity() * sizeof(uint8_t);
        if (cpuBefore == 0 && zipBefore == 0) continue;

        if (cpuBefore > 0) {
            std::vector<dom::RGBA>().swap(c->pixels);
            if (g_cpuBytesLive >= cpuBefore)
                g_cpuBytesLive -= cpuBefore;
            else
                g_cpuBytesLive = 0;
            cpuReleased += cpuBefore;
        }
        if (zipBefore > 0) {
            std::vector<uint8_t>().swap(g.deflated);
            g.deflatedIsEncoded = false;
            zipReleased += zipBefore;
        }

        // With both CPU representations intentionally gone, the GPU/FBO pair
        // becomes the sole authoritative copy until a CPU fallback requests a
        // readback.
        g.cpuValid = false;
        released += cpuBefore + zipBefore;
        ++canvases;
    }

    uint64_t packedReleased = 0;
    if (g_packedBackupBytes > 0 && cachedNewlibHeapRoom() < (52u << 20)) {
        for (auto &entry : g_canvases) {
            GpuCanvas &g = entry.second;
            if (!g.packedBackup.empty()) {
                packedReleased += g.packedBackup.size();
                clearPackedBackup(g);
            }
        }
        released += packedReleased;
    }

    // Compress large idle CPU-only canvases (e.g. offscreen preferCpu window
    // surfaces kept across scenes with no GPU backing) when heap headroom is
    // tightening; syncToCpu() and uploadCpu() inflate them on demand.
    uint64_t idleCpuCompressed = 0;
    if (cachedNewlibHeapRoom() < (96u << 20)) {
        const uint32_t nowFrame = vglGetFrameNumber();
        for (auto &entry : g_canvases) {
            dom::Canvas *c = entry.first;
            GpuCanvas &g = entry.second;
            if (!c || g.gpuValid || !g.cpuValid || g.keepCpuCopy ||
                g.texture || !g.tiles.empty() || !g.deflated.empty()) continue;
            if (nowFrame <= g.lastSampleFrame + 600u) continue;
            const size_t count = (size_t)c->width * c->height;
            if (count < 65536u || c->pixels.size() < count) continue;
            const size_t bytes = count * sizeof(dom::RGBA);
            std::vector<uint8_t> compressed;
            if (canvas_backing::compress(reinterpret_cast<const uint8_t *>(c->pixels.data()),
                                         bytes, bytes / 2, compressed)) {
                const size_t outLen = compressed.size();
                g.deflated.swap(compressed);
                g.deflatedIsEncoded = false;
                std::vector<dom::RGBA>().swap(c->pixels);
                if (g_cpuBytesLive >= bytes) g_cpuBytesLive -= bytes;
                else g_cpuBytesLive = 0;
                idleCpuCompressed += (bytes > outLen ? bytes - outLen : 0);
            }
        }
        released += idleCpuCompressed;
    }

    cbLog("[gpu-canvas-mem] scene-trim released=%lluKB cpu=%lluKB zip=%lluKB packed=%lluKB idleCpu=%lluKB canvases=%u\n",
          (unsigned long long)(released / 1024u),
          (unsigned long long)(cpuReleased / 1024u),
          (unsigned long long)(zipReleased / 1024u),
          (unsigned long long)(packedReleased / 1024u),
          (unsigned long long)(idleCpuCompressed / 1024u),
          (unsigned)canvases);
    logMemoryState("scene-trim-done");
    refreshTelemetryCacheOnRenderThread();
    return released;
}

uint64_t trimRedundantMirrorsForSceneTransition() {
    uint64_t res = 0;
    vita_render_thread::runSync([&] { res = trimRedundantMirrorsForSceneTransitionImpl(); });
    return res;
}

MemoryStats memoryStats() {
    if (vita_render_thread::active() && !vita_render_thread::isRenderThread()) {
        MemoryStats out{};
        if (g_statsMu >= 0) {
            sceKernelLockMutex(g_statsMu, 1, nullptr);
            out = g_cachedMemStats;
            sceKernelUnlockMutex(g_statsMu, 1);
        } else {
            out = g_cachedMemStats;
        }
        return out;
    }
    return computeMemoryStatsOnRenderThread();
}

size_t trimTransientCaches(size_t wantBytes) {
    size_t freed = 0;
    if (g_pixLookupMu >= 0 && g_pixLookupActive.load(std::memory_order_relaxed) != 0 &&
        sceKernelTryLockMutex(g_pixLookupMu, 1) >= 0) {
        for (size_t i = 0; i < kPixelLookupSlots; ++i) {
            if (g_pixLookup[i].c) {
                freed += g_pixLookup[i].index.size() * kPixelLookupChunk;
                clearPixelLookup(g_pixLookup[i]);
            }
        }
        g_pixLookupActive.store(0, std::memory_order_relaxed);
        sceKernelUnlockMutex(g_pixLookupMu, 1);
    }
    if (freed < wantBytes && g_rowCacheMu >= 0 &&
        g_rowCacheActive.load(std::memory_order_relaxed) != 0 &&
        sceKernelTryLockMutex(g_rowCacheMu, 1) >= 0) {
        for (size_t i = 0; i < kRowCacheSlots; ++i) {
            if (g_rowCache[i].c) {
                freed += g_rowCache[i].rows.size() * sizeof(dom::RGBA);
                clearRowCacheSlot(g_rowCache[i]);
            }
        }
        g_rowCacheActive.store(0, std::memory_order_relaxed);
        sceKernelUnlockMutex(g_rowCacheMu, 1);
    }
    return freed;
}

void install() {
    // Pre-probe every ux0:/data/runtime_*.flag once at startup before async I/O
    // threads start, so Core 1 never blocks on VitaOS's global ux0: lock mid-game.
    (void)emptySkipEnabled();
    (void)renderScaleAllowed();
    (void)lazyBlankEnabled();
    (void)tex16Enabled();
    (void)tiles32Enabled();
    (void)deferTiledEnabled();
    (void)dropIdleImagesEnabled();
    (void)picturesPreferRam();
    (void)frameEvictEnabled();
    (void)vramMoveEnabled();
    if (g_asyncSlotSema < 0)
        g_asyncSlotSema = sceKernelCreateSema("rth_slot", 0, kAsyncSlotCount, kAsyncSlotCount, nullptr);
    if (g_statsMu < 0)
        g_statsMu = sceKernelCreateMutex("rth_stat", 0, 0, nullptr);
    if (g_rowCacheMu < 0)
        g_rowCacheMu = sceKernelCreateMutex("rth_rowc", 0, 0, nullptr);
    if (g_pixLookupMu < 0)
        g_pixLookupMu = sceKernelCreateMutex("rth_pixl", 0, 0, nullptr);
    bool ok = false;
    vita_render_thread::runSync([&] {
        g_traceCanvas = ux0FlagExists("ux0:/data/gpu_canvas_trace.flag");
        if (!buildProgram(g_solidProgram, "app0:/shaders/solid_f.gxp", false) ||
            !buildProgram(g_textureProgram, "app0:/shaders/texture_f.gxp", true) ||
            !buildProgram(g_gradientProgram, "app0:/shaders/gradient_f.gxp", false, true) ||
            !buildProgram(g_textProgram, "app0:/shaders/text_f.gxp", true)) {
            cbLog("[gpu-canvas] shader setup failed; keeping CPU rendering\n");
            destroyProgram(g_solidProgram);
            destroyProgram(g_textureProgram);
            destroyProgram(g_gradientProgram);
            destroyProgram(g_textProgram);
            return;
        }
        if (buildProgram(g_spriteProgram, "app0:/shaders/sprite_f.gxp", true) &&
            g_spriteProgram.wvp >= 0 && g_spriteProgram.pos >= 0 &&
            g_spriteProgram.uv >= 0 && g_spriteProgram.alpha >= 0) {
            cbLog("[gpu-canvas] premultiplied sprite batches ready\n");
        } else {
            destroyProgram(g_spriteProgram);
            cbLog("[gpu-canvas] sprite_f.gxp unavailable; using texture shader\n");
        }
        if (buildProgram(g_tintProgram, "app0:/shaders/tint_f.gxp", false, false, true)) {
            cbLog("[gpu-canvas] single-pass GPU tint shader ready\n");
        } else {
            cbLog("[gpu-canvas] tint_f.gxp unavailable; using multi-pass tint fallback\n");
        }
        refreshTelemetryCacheOnRenderThread();
        ok = true;
    });
    if (!ok) return;
    canvas2d::setBackend(vita_render_thread::active()
                             ? static_cast<canvas2d::Backend *>(&g_threadedBackend)
                             : static_cast<canvas2d::Backend *>(&g_backend));
    cbLog("[gpu-canvas] backend installed (%s)\n",
          vita_render_thread::active() ? "core1-pipelined" : "inline");
}

void shutdown() {
    canvas2d::setBackend(nullptr);
    vita_render_thread::runSync([] {
        g_backend.dropLayer();
        for (auto &entry : g_canvases)
            destroyGpuCanvas(entry.second);
        g_canvases.clear();
        for (auto &retired : g_retiredCanvases)
            destroyGpuCanvas(retired.gpu);
        g_retiredCanvases.clear();
        destroyProgram(g_solidProgram);
        destroyProgram(g_textureProgram);
        destroyProgram(g_gradientProgram);
        destroyProgram(g_textProgram);
        destroyProgram(g_tintProgram);
        destroyProgram(g_spriteProgram);
        if (g_radialFalloffTex) {
            glDeleteTextures(1, &g_radialFalloffTex);
            g_radialFalloffTex = 0;
        }
        releaseToneScratch();
        for (auto &entry : g_textAtlases) {
            if (entry.second.texture) glDeleteTextures(1, &entry.second.texture);
        }
        g_textAtlases.clear();
    });
}

} // namespace vita_canvas_backend
