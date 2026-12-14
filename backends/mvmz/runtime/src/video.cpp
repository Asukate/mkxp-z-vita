// video.cpp - native HTML <video> backend for the PS Vita runtime.
//
// SceAvPlayer owns MP4 demuxing and H.264/AAC decode. Video frames stay in
// AVPlayer/GXM memory: we point a rotating set of vitaGL textures directly at
// the returned semi-planar YUV frames, avoiding a 720p CPU colorspace
// conversion and an extra full-frame upload. Decoded AAC PCM is copied on
// demand by the existing BGM mixer thread; that keeps all audible output on
// the same Vita audio port already verified clean on physical hardware.

#include "video.h"
#include "vita_render_thread.h"
#include "host_iface.h"
#include "mp4_audio.h"
#include "mp4_video.h"
#ifdef HARDRPG_WEBM
#include "webm_movie.h"
#endif

#ifdef VITA

#include <vitasdk.h>
#include <vitaGL.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <mutex>
#include <pthread.h>

extern "C" void vita_log(const char *msg);

namespace vita_video {
namespace {

constexpr int kVideoBuffers = 5;
constexpr uint32_t kPhycontAlign = 1024u * 1024u;

static bool g_moduleLoaded = false;
static bool g_glTexturesReady = false;
static SceAvPlayerHandle g_handle = 0;
static std::atomic<State> g_state{State::Idle};
static std::mutex g_playerMutex;

static std::string g_path;
static int g_width = 0;
static int g_height = 0;
static uint64_t g_durationMs = 0;
static int g_audioChannels = 0;
static int g_audioSampleRate = 0;
static bool g_loop = false;
static std::atomic<float> g_volume{1.0f};
static uint64_t g_decodedFrames = 0;
static uint64_t g_frameGeneration = 0;
static int g_lastError = 0;
static bool g_seenActive = false;

// Movie clock. SceAvPlayer hands out a new frame on every second vsync
// (30 fps) whatever the movie's rate, so a 24 fps movie played 25% fast.
// The runtime keeps its own real-time clock, anchored at the first frame,
// shows each frame only when its timestamp is due, and drives the movie
// audio from the same clock.
static std::atomic<uint64_t> g_clockStartUs{0};   // 0 = no frame yet
static uint64_t g_pauseStartUs = 0;
static bool g_havePending = false;
static SceAvPlayerFrameInfo g_pendingFrame;

static uint64_t movieClockMs() {
    const uint64_t start = g_clockStartUs.load();
    if (!start) return 0;
    const uint64_t now = sceKernelGetProcessTimeWide();
    return now > start ? (now - start) / 1000u : 0;
}
static uint64_t g_playPumpCount = 0;
static uint64_t g_loadingPumpCount = 0;

static GLuint g_frameTextures[kVideoBuffers] = {};
static SceGxmTexture *g_frameGxm[kVideoBuffers] = {};
static int g_frameIndex = 0;
static bool g_firstFrameDecoded = false;

// VitaSDK types this as int and documents "< 0 on error", but physical Vita
// AVPlayer returns an opaque pointer-shaped 32-bit handle. Real Run 1 returned
// 0x81c6cb00 / 0x81d80200 / ...; those are normal user-space addresses, not
// AVPlayer error codes. Vita3K's HLE source likewise notes that Sony defines the
// result as a void*. Accept small positive UIDs (Vita3K) and the real Vita
// user-pointer range; reject zero plus the documented init errors.
static bool plausiblePlayerHandle(SceAvPlayerHandle handle) {
    const uint32_t raw = (uint32_t)handle;
    if (handle > 0) return true; // emulator/SceUID-style handle
    if (raw >= 0x81000000u && raw < 0xA0000000u) return true;
    return false;
}

static bool documentedInitError(SceAvPlayerHandle handle) {
    const uint32_t raw = (uint32_t)handle;
    return raw == (uint32_t)SCE_AVPLAYER_ERROR_INVALID_PARAM ||
           raw == (uint32_t)SCE_AVPLAYER_ERROR_OUT_OF_MEMORY;
}

static void vlogf(const char *fmt, ...);
static bool ownIsActive();   // own H.264 decoder in use (defined below)

static std::atomic<uint64_t> g_avCpuLiveBytes{0};
static std::atomic<uint64_t> g_avCpuPeakBytes{0};
static std::atomic<uint64_t> g_avGpuLiveBytes{0};
static std::atomic<uint64_t> g_avGpuPeakBytes{0};
static std::atomic<uint32_t> g_avCpuAllocCalls{0};
static std::atomic<uint32_t> g_avGpuAllocCalls{0};

static void updatePeak(std::atomic<uint64_t> &peak, uint64_t value) {
    uint64_t old = peak.load();
    while (value > old && !peak.compare_exchange_weak(old, value)) {}
}

struct CpuAllocHeader {
    void *base;
    uint32_t requested;
    uint32_t magic;
};
static constexpr uint32_t kCpuAllocMagic = 0x41565043u; // "AVPC"

enum class GpuAllocSource : uint8_t {
    None = 0,
    VitaGLSlow = 1,
    DirectPhycont = 2,
};

struct GpuAllocRecord {
    void *ptr = nullptr;
    uint32_t bytes = 0;
    GpuAllocSource source = GpuAllocSource::None;
    SceUID block = -1;
};
static std::mutex g_avAllocMutex;
static GpuAllocRecord g_avGpuAllocs[32];

static void trackGpuAlloc(void *ptr, uint32_t bytes,
                          GpuAllocSource source, SceUID block = -1) {
    if (!ptr) return;
    std::lock_guard<std::mutex> lock(g_avAllocMutex);
    for (auto &rec : g_avGpuAllocs) {
        if (!rec.ptr) {
            rec.ptr = ptr;
            rec.bytes = bytes;
            rec.source = source;
            rec.block = block;
            return;
        }
    }
    vlogf("[video-mem] WARNING gpu allocation table full ptr=%p bytes=%u src=%d\n",
          ptr, bytes, (int)source);
}

static GpuAllocRecord untrackGpuAlloc(void *ptr) {
    std::lock_guard<std::mutex> lock(g_avAllocMutex);
    for (auto &rec : g_avGpuAllocs) {
        if (rec.ptr == ptr) {
            const GpuAllocRecord out = rec;
            rec = {};
            return out;
        }
    }
    return {};
}

static void logAvMemory(const char *tag) {
    const struct mallinfo mi = mallinfo();
    vlogf("[video-mem] %s heap_used=%.1fMB heap_free=%.1fMB "
          "av_cpu=%.2f/%.2fMB calls=%u av_gpu=%.2f/%.2fMB calls=%u\n",
          tag,
          mi.uordblks / (1024.0 * 1024.0),
          mi.fordblks / (1024.0 * 1024.0),
          g_avCpuLiveBytes.load() / (1024.0 * 1024.0),
          g_avCpuPeakBytes.load() / (1024.0 * 1024.0),
          (unsigned)g_avCpuAllocCalls.load(),
          g_avGpuLiveBytes.load() / (1024.0 * 1024.0),
          g_avGpuPeakBytes.load() / (1024.0 * 1024.0),
          (unsigned)g_avGpuAllocCalls.load());
}

static void vlogf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

static uint32_t alignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static void *avAllocCpu(void *, uint32_t alignment, uint32_t size) {
    size_t a = alignment ? alignment : 16;
    if (a < sizeof(void *)) a = sizeof(void *);
    // Sony asks for power-of-two alignment in practice. Be defensive rather
    // than handing memalign an invalid value from a bad caller.
    if ((a & (a - 1)) != 0) {
        size_t p2 = sizeof(void *);
        while (p2 < a) p2 <<= 1;
        a = p2;
    }

    const size_t total = (size_t)size + a - 1 + sizeof(CpuAllocHeader);
    void *base = malloc(total ? total : 1);
    if (!base) {
        vlogf("[video-mem] cpu+ FAILED req=%u align=%u\n",
              (unsigned)size, (unsigned)alignment);
        return nullptr;
    }

    uintptr_t p = (uintptr_t)base + sizeof(CpuAllocHeader);
    uintptr_t aligned = (p + a - 1) & ~(uintptr_t)(a - 1);
    auto *hdr = reinterpret_cast<CpuAllocHeader *>(aligned) - 1;
    hdr->base = base;
    hdr->requested = size;
    hdr->magic = kCpuAllocMagic;

    const uint64_t live = g_avCpuLiveBytes.fetch_add(size) + size;
    updatePeak(g_avCpuPeakBytes, live);
    const uint32_t call = g_avCpuAllocCalls.fetch_add(1) + 1;
    if (call <= 12 || size >= 64u * 1024u) {
        vlogf("[video-mem] cpu+ #%u req=%u align=%u ptr=%p live=%lluKB\n",
              call, (unsigned)size, (unsigned)alignment, (void *)aligned,
              (unsigned long long)(live / 1024u));
    }
    return (void *)aligned;
}

static void avFreeCpu(void *, void *ptr) {
    if (!ptr) return;
    auto *hdr = reinterpret_cast<CpuAllocHeader *>(ptr) - 1;
    if (hdr->magic != kCpuAllocMagic) {
        vlogf("[video-mem] cpu- BAD HEADER ptr=%p magic=0x%08x\n",
              ptr, (unsigned)hdr->magic);
        return;
    }
    const uint32_t bytes = hdr->requested;
    void *base = hdr->base;
    hdr->magic = 0;
    const uint64_t live = g_avCpuLiveBytes.fetch_sub(bytes) - bytes;
    vlogf("[video-mem] cpu- bytes=%u ptr=%p live=%lluKB\n",
          (unsigned)bytes, ptr, (unsigned long long)(live / 1024u));
    free(base);
}

// SceAvPlayer video frame backing must be suitable for GXM sampling. This is
// the same PHYCONT + sceGxmMapMemory strategy used by current native Vita video
// ports; a plain malloc buffer is not a safe replacement for texture frames.
static void *avAllocGpu(void *, uint32_t alignment, uint32_t size) {
    // Important: vglInitExtended() pre-allocates the device's physically
    // contiguous pages into vitaGL's VGL_MEM_SLOW pool. Directly asking the
    // kernel for another PHYCONT block later can therefore return
    // SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE even when the slow pool itself
    // still has plenty of room. YoYo Loader/Deltarune's proven AVPlayer path
    // allocates movie frames from VGL_MEM_SLOW for exactly this reason.
    uint32_t avAlign = alignment;
    if (avAlign < 0x40000u) avAlign = 0x40000u; // proven AVPlayer FB minimum
    // Align request size to the callback alignment. It is normally exactly
    // 4 MiB for F&H's 816x624 H.264 frames.
    const uint32_t slowSize = alignUp(size ? size : 1u, avAlign);

    const size_t slowFreeBefore = vglMemFree(VGL_MEM_SLOW);
    const size_t slowTotal = vglMemTotal(VGL_MEM_SLOW);
    const size_t ramFree = vglMemFree(VGL_MEM_RAM);
    vlogf("[video-mem] gpu request req=%u align=%u slow_aligned=%u "
          "vgl_slow=%llu/%lluKB vgl_ram_free=%lluKB\n",
          (unsigned)size, (unsigned)alignment, (unsigned)slowSize,
          (unsigned long long)(slowFreeBefore / 1024u),
          (unsigned long long)(slowTotal / 1024u),
          (unsigned long long)(ramFree / 1024u));

    void *slow = vglAlloc(slowSize, VGL_MEM_SLOW);
    if (slow) {
        trackGpuAlloc(slow, slowSize, GpuAllocSource::VitaGLSlow);
        const uint64_t live = g_avGpuLiveBytes.fetch_add(slowSize) + slowSize;
        updatePeak(g_avGpuPeakBytes, live);
        const uint32_t call = g_avGpuAllocCalls.fetch_add(1) + 1;
        vlogf("[video-mem] gpu+ #%u src=vgl-slow req=%u bytes=%u ptr=%p "
              "slow_after=%lluKB live=%lluKB\n",
              call, (unsigned)size, (unsigned)slowSize, slow,
              (unsigned long long)(vglMemFree(VGL_MEM_SLOW) / 1024u),
              (unsigned long long)(live / 1024u));
        return slow;
    }

    // Fallback for builds that leave physical pages outside vitaGL's pool
    // (e.g. vitaGL's standalone video sample). This was our original path.
    const uint32_t mappedSize = alignUp(size ? size : 1u, kPhycontAlign);
    SceKernelFreeMemorySizeInfo freeInfo;
    memset(&freeInfo, 0, sizeof(freeInfo));
    freeInfo.size = sizeof(freeInfo);
    const int freeRc = sceKernelGetFreeMemorySize(&freeInfo);

    const SceUID block = sceKernelAllocMemBlock(
        "fh_avplayer_frame",
        SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
        mappedSize, nullptr);
    if (block < 0) {
        vlogf("[video] frame alloc FAILED req=%u slow=%u "
              "vgl_slow_free=%lluKB kernel_phycont=%lluKB free_rc=0x%08x "
              "kernel_rc=0x%08x\n",
              (unsigned)size, (unsigned)slowSize,
              (unsigned long long)(vglMemFree(VGL_MEM_SLOW) / 1024u),
              (unsigned long long)(freeInfo.size_phycont / 1024u),
              (unsigned)freeRc, (unsigned)block);
        return nullptr;
    }

    void *base = nullptr;
    const int baseRc = sceKernelGetMemBlockBase(block, &base);
    if (baseRc < 0 || !base) {
        vlogf("[video] frame base failed block=%d rc=0x%08x\n",
              block, (unsigned)baseRc);
        sceKernelFreeMemBlock(block);
        return nullptr;
    }

    const int mapRc = sceGxmMapMemory(base, mappedSize, SCE_GXM_MEMORY_ATTRIB_RW);
    if (mapRc < 0) {
        vlogf("[video] frame map failed base=%p size=%u rc=0x%08x\n",
              base, mappedSize, (unsigned)mapRc);
        sceKernelFreeMemBlock(block);
        return nullptr;
    }

    trackGpuAlloc(base, mappedSize, GpuAllocSource::DirectPhycont, block);
    const uint64_t live = g_avGpuLiveBytes.fetch_add(mappedSize) + mappedSize;
    updatePeak(g_avGpuPeakBytes, live);
    const uint32_t call = g_avGpuAllocCalls.fetch_add(1) + 1;
    vlogf("[video-mem] gpu+ #%u src=kernel-phycont req=%u mapped=%u ptr=%p "
          "block=%d live=%lluKB\n",
          call, (unsigned)size, (unsigned)mappedSize, base, block,
          (unsigned long long)(live / 1024u));
    return base;
}

static void avFreeGpu(void *, void *ptr) {
    if (!ptr) return;
    // AVPlayer can release frame buffers while the last one is still referenced
    // by a submitted draw. Finish before returning GPU-visible storage.
    glFinish();

    const GpuAllocRecord rec = untrackGpuAlloc(ptr);
    if (!rec.ptr) {
        vlogf("[video-mem] gpu- untracked ptr=%p; refusing raw memblock free\n",
              ptr);
        return;
    }

    if (rec.source == GpuAllocSource::VitaGLSlow) {
        vglFree(ptr);
        const uint64_t live = g_avGpuLiveBytes.fetch_sub(rec.bytes) - rec.bytes;
        vlogf("[video-mem] gpu- src=vgl-slow bytes=%u ptr=%p "
              "slow_after=%lluKB live=%lluKB\n",
              (unsigned)rec.bytes, ptr,
              (unsigned long long)(vglMemFree(VGL_MEM_SLOW) / 1024u),
              (unsigned long long)(live / 1024u));
        return;
    }

    if (rec.source == GpuAllocSource::DirectPhycont) {
        sceGxmUnmapMemory(ptr);
        if (rec.block >= 0) sceKernelFreeMemBlock(rec.block);
        const uint64_t live = g_avGpuLiveBytes.fetch_sub(rec.bytes) - rec.bytes;
        vlogf("[video-mem] gpu- src=kernel-phycont bytes=%u ptr=%p block=%d "
              "live=%lluKB\n",
              (unsigned)rec.bytes, ptr, rec.block,
              (unsigned long long)(live / 1024u));
        return;
    }

    vlogf("[video-mem] gpu- unknown source ptr=%p bytes=%u\n",
          ptr, (unsigned)rec.bytes);
}

static bool initFrameTextures() {
    if (g_glTexturesReady) return true;

    glGenTextures(kVideoBuffers, g_frameTextures);
    for (int i = 0; i < kVideoBuffers; ++i) {
        glBindTexture(GL_TEXTURE_2D, g_frameTextures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        g_frameGxm[i] = vglGetGxmTexture(GL_TEXTURE_2D);
        if (!g_frameGxm[i]) {
            vlogf("[video] vglGetGxmTexture failed slot=%d tex=%u\n",
                  i, (unsigned)g_frameTextures[i]);
            return false;
        }

        // The placeholder allocation belongs to vitaGL. AVPlayer supplies the
        // real mapped frame pointer later, so free only that placeholder data.
        void *placeholder = vglGetTexDataPointer(GL_TEXTURE_2D);
        if (placeholder) vglFree(placeholder);
    }

    g_frameIndex = 0;
    g_glTexturesReady = true;
    vlogf("[video] prepared %d direct-YUV texture slots\n", kVideoBuffers);
    return true;
}

static void destroyFrameTextures() {
    if (!g_glTexturesReady) return;
    glFinish();
    glDeleteTextures(kVideoBuffers, g_frameTextures);
    memset(g_frameTextures, 0, sizeof(g_frameTextures));
    memset(g_frameGxm, 0, sizeof(g_frameGxm));
    g_glTexturesReady = false;
    g_frameIndex = 0;
    g_firstFrameDecoded = false;
}

static void resetPlaybackState() {
    g_path.clear();
    g_width = 0;
    g_height = 0;
    g_durationMs = 0;
    g_audioChannels = 0;
    g_audioSampleRate = 0;
    g_loop = false;
    g_decodedFrames = 0;
    g_frameGeneration = 0;
    g_lastError = 0;
    g_seenActive = false;
    g_playPumpCount = 0;
    g_loadingPumpCount = 0;
    g_clockStartUs.store(0);
    g_pauseStartUs = 0;
    g_havePending = false;
    g_frameIndex = 0;
    g_firstFrameDecoded = false;
}

// ---- Movie audio decoded by the runtime --------------------------------
// SceAvPlayer's audio returned nothing for the first movie of a session and
// noise for files with two audio tracks (Felvidek's Opening.mp4). The first
// AAC-LC sound track is read from the MP4 (mp4_audio) and decoded here with
// the hardware AAC decoder; SceAvPlayer still decodes the video and its own
// audio output is drained and dropped. Kept in step with the video clock.
struct MovieAudio {
    int rate = 0;
    int channels = 0;
    mp4_audio::Track track;
    SceUID fd = -1;
    // Read cache: one run of contiguous access units (one MP4 chunk), read
    // with a single pread while playing, so loading costs nothing.
    std::vector<uint8_t> cache;
    uint64_t cacheOff = 0;
    size_t next = 0;
    uint64_t lastVideoMs = 0;
    bool decoderOpen = false;
    SceAudiodecCtrl ctrl;
    SceAudiodecInfo info;
    uint8_t *esBuf = nullptr;
    int16_t *pcmBuf = nullptr;
    unsigned long decoded = 0, skipped = 0, errors = 0;
    uint64_t wallStart = 0, wallLast = 0;    // first/last video clock reading
    unsigned long avDrained = 0;             // SceAvPlayer audio frames dropped
    uint64_t avLastTs = 0;
};
static MovieAudio g_ma;   // owned by the feeder thread while it runs
static bool g_audiodecLibReady = false;
static constexpr uint32_t kAacEsMax = SCE_AUDIODEC_ROUND_UP(SCE_AUDIODEC_AAC_MAX_ES_SIZE);
static constexpr uint32_t kAacPcmMax =
    SCE_AUDIODEC_ROUND_UP(SCE_AUDIODEC_AAC_MAX_SAMPLES * 2 * sizeof(int16_t));

// The feeder thread reads and decodes ahead into this ring; the audio mixer
// only takes chunks out of it, so it never waits on file reads, the decoder
// or the player lock (waiting there left gaps: the audio ran at ~80% speed).
// Output format: the game's own (44.1 kHz stereo, 1024 frames). The BGM port
// accepts a 48 kHz config but keeps playing at 44.1 kHz on hardware, so the
// feeder resamples instead of reconfiguring the port.
static constexpr int kOutRate = 44100;
static constexpr int kOutFrames = 1024;
struct MovieChunk {
    uint64_t endMs = 0;          // movie time at the end of this chunk
    std::vector<int16_t> pcm;    // kOutFrames stereo frames
};
static constexpr size_t kRingChunks = 12;   // ~280 ms
static std::mutex g_ringMutex;
static std::vector<MovieChunk> g_ring;      // FIFO, front = oldest
static std::atomic<bool> g_maActive{false};
static std::atomic<bool> g_maDone{false};   // track finished, no loop
static std::atomic<bool> g_maHold{false};   // audio ahead of the picture
static std::atomic<uint64_t> g_maPlayedMs{0};   // movie time handed to the port
static std::atomic<unsigned long> g_maSilent{0};
static std::atomic<bool> g_feederStop{false};
static pthread_t g_feeder{};
static bool g_feederRunning = false;
#ifdef HARDRPG_WEBM
static webm_movie::Stream *g_webmAudio = nullptr;   // sound of a WebM movie (feeder thread)
#endif

static void ringClear() {
    std::lock_guard<std::mutex> lk(g_ringMutex);
    g_ring.clear();
}

static size_t ringSize() {
    std::lock_guard<std::mutex> lk(g_ringMutex);
    return g_ring.size();
}

// Decodes access unit `i` into `out`. Returns false on a read/decode error.
static bool decodeMovieFrame(size_t i, std::vector<int16_t> &out) {
    const mp4_audio::Track &t = g_ma.track;
    const size_t frames = t.sizes.size();
    const uint32_t payload = t.sizes[i];
    const uint64_t off = t.offsets[i];
    if (payload + 7 > kAacEsMax) { ++g_ma.errors; return false; }
    if (off < g_ma.cacheOff || off + payload > g_ma.cacheOff + g_ma.cache.size()) {
        // Read the whole run of contiguous access units from here (max 64 KB).
        uint64_t end = off + payload;
        for (size_t j = i + 1; j < frames && t.offsets[j] == end && end - off < (64u << 10); ++j)
            end += t.sizes[j];
        g_ma.cache.resize((size_t)(end - off));
        const int got = sceIoPread(g_ma.fd, g_ma.cache.data(), (SceSize)g_ma.cache.size(),
                                   (SceOff)off);
        if (got != (int)g_ma.cache.size()) {
            if (++g_ma.errors <= 5)
                vlogf("[movie-audio] read at %llu want %u got 0x%08x\n",
                      (unsigned long long)off, (unsigned)g_ma.cache.size(), (unsigned)got);
            g_ma.cache.clear();
            return false;
        }
        g_ma.cacheOff = off;
    }
    mp4_audio::adtsHeader(t, payload, g_ma.esBuf);
    memcpy(g_ma.esBuf + 7, g_ma.cache.data() + (off - g_ma.cacheOff), payload);
    g_ma.ctrl.inputEsSize = 0;
    g_ma.ctrl.outputPcmSize = 0;
    const int rc = sceAudiodecDecode(&g_ma.ctrl);
    if (rc < 0 || g_ma.ctrl.outputPcmSize == 0) {
        if (++g_ma.errors <= 5)
            vlogf("[movie-audio] decode frame %u rc=0x%08x out=%u\n", (unsigned)i,
                  (unsigned)rc, (unsigned)g_ma.ctrl.outputPcmSize);
        return false;
    }
    out.assign(g_ma.pcmBuf, g_ma.pcmBuf + g_ma.ctrl.outputPcmSize / sizeof(int16_t));
    if (++g_ma.decoded == 1)
        vlogf("[movie-audio] first frame pcm=%u ch=%d\n", (unsigned)g_ma.ctrl.outputPcmSize,
              g_ma.channels);
    return true;
}

static void *movieFeederEntry(void *) {
    const size_t frames = g_ma.track.sizes.size();
    const uint64_t rate = (uint64_t)g_ma.rate;
    const int ch = g_ma.channels;
    const double step = (double)rate / kOutRate;
    std::vector<int16_t> pcm, src;   // src: decoded, not yet resampled
    uint64_t srcBase = 0;            // source frame index of src[0]
    double pos = 0;                  // resampler position inside src
    std::vector<int16_t> out;
    out.reserve(kOutFrames * 2);
    auto restartAt = [&](size_t frame) {
        ringClear();
        g_ma.next = frame;
        src.clear();
        srcBase = (uint64_t)frame * 1024u;
        pos = 0;
        out.clear();
        g_maPlayedMs.store(srcBase * 1000u / rate);
    };
    auto pushChunk = [&]() {
        out.resize(kOutFrames * 2, 0);
        const uint64_t endMs = (uint64_t)((srcBase + pos) * 1000.0 / (double)rate);
        std::lock_guard<std::mutex> lk(g_ringMutex);
        g_ring.push_back(MovieChunk{endMs, out});
        out.clear();
    };
    while (!g_feederStop.load()) {
        // Video clock and AVPlayer's own (dropped) audio need the player
        // lock. try_lock: closeHandleLocked() holds it while it stops us.
        bool clock = false;
        uint64_t videoMs = 0;
        if (g_state.load() == State::Playing && g_playerMutex.try_lock()) {
            if (ownIsActive()) {
                clock = g_clockStartUs.load() != 0;
                videoMs = movieClockMs();
                const uint64_t now = sceKernelGetProcessTimeWide();
                if (!g_ma.wallStart && videoMs > 0) g_ma.wallStart = now - videoMs * 1000u;
                g_ma.wallLast = now;
            } else if (g_handle != 0) {
                // Drop SceAvPlayer's own audio no faster than real time: its
                // clock follows the audio taken, and draining it at once ran
                // that clock to the end (High profile movies stopped at once).
                const uint64_t due = movieClockMs() + 200;
                for (int i = 0; i < 4 && g_ma.avLastTs <= due; ++i) {
                    SceAvPlayerFrameInfo junk;
                    memset(&junk, 0, sizeof(junk));
                    if (sceAvPlayerGetAudioData(g_handle, &junk) != SCE_TRUE) break;
                    ++g_ma.avDrained;
                    g_ma.avLastTs = junk.timeStamp;
                }
                clock = g_clockStartUs.load() != 0;
                videoMs = movieClockMs();
                const uint64_t now = sceKernelGetProcessTimeWide();
                if (!g_ma.wallStart && videoMs > 0) g_ma.wallStart = now - videoMs * 1000u;
                g_ma.wallLast = now;
            }
            g_playerMutex.unlock();
        }
        if (clock) {
            if (videoMs + 500 < g_ma.lastVideoMs) {
                // A looping movie restarted: start the audio again too.
                restartAt(0);
                g_maDone.store(false);
            }
            g_ma.lastVideoMs = videoMs;
            const uint64_t audioMs = g_maPlayedMs.load();
            if (audioMs + 300 < videoMs) {
                // Fell behind (a long stall): jump to the video position.
                const size_t target = (size_t)(videoMs * rate / 1024000u);
                if (target > g_ma.next && target < frames) {
                    vlogf("[movie-audio] behind: audio=%llums video=%llums, skip to frame %u\n",
                          (unsigned long long)audioMs, (unsigned long long)videoMs,
                          (unsigned)target);
                    g_ma.skipped += target - g_ma.next;
                    restartAt(target);
                }
            }
            g_maHold.store(audioMs > videoMs + 300);
        } else {
            g_maHold.store(true);   // no picture yet: wait for the first frame
        }
        if (ringSize() >= kRingChunks) {
            sceKernelDelayThread(4000);
            continue;
        }
        if (g_ma.next >= frames) {
            if (!out.empty()) pushChunk();     // last partial chunk, padded
            if (!g_loop) g_maDone.store(true);
            sceKernelDelayThread(5000);
            continue;
        }
        const size_t i = g_ma.next++;
        if (!decodeMovieFrame(i, pcm)) pcm.assign((size_t)1024 * ch, 0);
        src.insert(src.end(), pcm.begin(), pcm.end());
        // Linear resample to kOutRate stereo.
        const size_t have = src.size() / ch;
        while (pos + 1 < (double)have) {
            const size_t k = (size_t)pos;
            const double f = pos - (double)k;
            for (int c = 0; c < 2; ++c) {
                const int sc = ch == 2 ? c : 0;
                const double v = src[k * ch + sc] * (1 - f) + src[(k + 1) * ch + sc] * f;
                out.push_back((int16_t)v);
            }
            pos += step;
            if (out.size() >= (size_t)kOutFrames * 2) pushChunk();
        }
        const size_t drop = (size_t)pos;
        if (drop) {
            src.erase(src.begin(), src.begin() + (ptrdiff_t)(drop * ch));
            srcBase += drop;
            pos -= (double)drop;
        }
    }
    return nullptr;
}

// Called with the player lock held.
static void closeMovieAudioLocked() {
    g_maActive.store(false);
    if (g_feederRunning) {
        g_feederStop.store(true);
        pthread_join(g_feeder, nullptr);
        g_feederRunning = false;
    }
#ifdef HARDRPG_WEBM
    if (g_webmAudio) {
        webm_movie::close(g_webmAudio);
        g_webmAudio = nullptr;
    }
#endif
    ringClear();
    if (g_ma.decoded || g_ma.errors)
        vlogf("[movie-audio] close decoded=%lu silent=%lu skipped=%lu errors=%lu "
              "wall=%llums video=%llums played=%llums av_drained=%lu av_ts=%llu\n",
              g_ma.decoded, g_maSilent.load(), g_ma.skipped, g_ma.errors,
              (unsigned long long)(g_ma.wallStart ? (g_ma.wallLast - g_ma.wallStart) / 1000u : 0),
              (unsigned long long)g_ma.lastVideoMs, (unsigned long long)g_maPlayedMs.load(),
              g_ma.avDrained, (unsigned long long)g_ma.avLastTs);
    if (g_ma.decoderOpen) sceAudiodecDeleteDecoder(&g_ma.ctrl);
    if (g_ma.fd >= 0) sceIoClose(g_ma.fd);
    uint8_t *esBuf = g_ma.esBuf;
    int16_t *pcmBuf = g_ma.pcmBuf;
    g_ma = MovieAudio{};
    // Keep the aligned buffers for the next movie.
    g_ma.esBuf = esBuf;
    g_ma.pcmBuf = pcmBuf;
}

static void openMovieAudioLocked(const std::string &path) {
    closeMovieAudioLocked();
    if (host::fileExists("ux0:/data/movie_audio_avplayer.flag")) {
        vlogf("[movie-audio] off by flag: SceAvPlayer audio\n");
        return;
    }
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    mp4_audio::Track &track = g_ma.track;
    std::string why;
    if (!mp4_audio::parse(path, track, why)) {
        vlogf("[movie-audio] no runtime audio for %s: %s\n", path.c_str(), why.c_str());
        track = mp4_audio::Track{};
        return;
    }
    g_ma.fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (g_ma.fd < 0) {
        vlogf("[movie-audio] open failed rc=0x%08x\n", (unsigned)g_ma.fd);
        track = mp4_audio::Track{};
        return;
    }
    if (!g_audiodecLibReady) {
        SceAudiodecInitParam init;
        memset(&init, 0, sizeof(init));
        init.size = sizeof(init.aac);
        init.aac.totalStreams = 1;
        const int rc = sceAudiodecInitLibrary(SCE_AUDIODEC_TYPE_AAC, &init);
        g_audiodecLibReady = rc >= 0 || (uint32_t)rc == SCE_AUDIODEC_ERROR_ALREADY_INITIALIZED;
        vlogf("[movie-audio] audiodec AAC init rc=0x%08x\n", (unsigned)rc);
        if (!g_audiodecLibReady) return;
    }
    if (!g_ma.esBuf) g_ma.esBuf = (uint8_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE, kAacEsMax);
    if (!g_ma.pcmBuf) g_ma.pcmBuf = (int16_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE, kAacPcmMax);
    if (!g_ma.esBuf || !g_ma.pcmBuf) { vlogf("[movie-audio] buffer alloc failed\n"); return; }

    memset(&g_ma.ctrl, 0, sizeof(g_ma.ctrl));
    memset(&g_ma.info, 0, sizeof(g_ma.info));
    g_ma.info.aac.size = sizeof(g_ma.info.aac);
    g_ma.info.aac.isAdts = 1;
    g_ma.info.aac.ch = (SceUInt32)track.channelConfig;
    g_ma.info.aac.samplingRate = (SceUInt32)track.sampleRate;
    g_ma.info.aac.isSbr = 0;
    g_ma.ctrl.size = sizeof(g_ma.ctrl);
    g_ma.ctrl.pEs = g_ma.esBuf;
    g_ma.ctrl.maxEsSize = kAacEsMax;
    g_ma.ctrl.pPcm = g_ma.pcmBuf;
    g_ma.ctrl.maxPcmSize = kAacPcmMax;
    g_ma.ctrl.wordLength = SCE_AUDIODEC_WORD_LENGTH_16BITS;
    g_ma.ctrl.pInfo = &g_ma.info;
    const int rc = sceAudiodecCreateDecoder(&g_ma.ctrl, SCE_AUDIODEC_TYPE_AAC);
    if (rc < 0) {
        vlogf("[movie-audio] create decoder rc=0x%08x\n", (unsigned)rc);
        return;
    }
    g_ma.decoderOpen = true;
    g_ma.rate = track.sampleRate;
    g_ma.channels = track.channelConfig;
    g_maPlayedMs.store(0);
    g_maSilent.store(0);
    g_maDone.store(false);
    g_maHold.store(false);
    g_feederStop.store(false);
    if (pthread_create(&g_feeder, nullptr, movieFeederEntry, nullptr) != 0) {
        vlogf("[movie-audio] feeder thread failed\n");
        return;
    }
    g_feederRunning = true;
    g_maActive.store(true);
    vlogf("[movie-audio] ready %s rate=%d ch=%d frames=%u ms=%.1f\n", path.c_str(),
          g_ma.rate, g_ma.channels, (unsigned)track.sizes.size(),
          (sceKernelGetProcessTimeWide() - t0) / 1000.0);
}

// One output chunk for the mixer. Never blocks on the player: silence when
// the feeder has nothing ready yet, so the output port keeps its timing.
static bool movieAudioFrame(std::vector<int16_t> &pcm, int &sampleRate, int &channels) {
    sampleRate = kOutRate;
    channels = 2;
    if (!g_maHold.load()) {
        std::lock_guard<std::mutex> lk(g_ringMutex);
        if (!g_ring.empty()) {
            pcm.swap(g_ring.front().pcm);
            g_maPlayedMs.store(g_ring.front().endMs);
            g_ring.erase(g_ring.begin());
            return true;
        }
    }
    if (g_maDone.load() && ringSize() == 0) return false;
    pcm.assign((size_t)kOutFrames * 2, 0);
    g_maSilent.fetch_add(1);
    return true;
}


// ---- Own H.264 decode (sceAvcdec) ---------------------------------------
// SceAvPlayer plays a few frames of an H.264 High profile movie and then
// reports the end (all of Felvidek's High profile movies, which use pyramid
// B-frames). For those the runtime demuxes the MP4 itself (mp4_video) and
// feeds the hardware AVC decoder on its own thread. Decoded NV12 frames land
// in GXM-mapped slots from vitaGL's slow pool; the main thread points the
// same rotating YUV textures at the slot that is due on the movie clock, so
// presentation, the movie clock and the runtime's AAC audio are unchanged.
extern "C" int sceAvcdecDecodeStop(const SceAvcdecCtrl *decoder,
                                   SceAvcdecArrayPicture *array_picture);

constexpr int kOwnSlots = 6;   // 2 queued + 3 shown + 1 decoding
enum OwnSlotState : uint8_t { kSlotFree = 0, kSlotQueued = 1, kSlotShown = 2 };
struct OwnSlot {
    void *mem = nullptr;
    bool vram = false;             // from VGL_MEM_VRAM (free with vglFree)
    int64_t ptsMs = 0;
    uint32_t gen = 0;
    uint8_t state = kSlotFree;
};
struct OwnDecoder {
    bool active = false;
    mp4_video::Track track;
    SceUID fd = -1;
    bool moduleLoaded = false, libInit = false, ctrlOpen = false;
    SceAvcdecCtrl ctrl;
    void *frameMem = nullptr;
    bool frameMemVram = false;
    uint32_t frameMemBytes = 0, slotBytes = 0;
    unsigned long ptsGuesses = 0, orderLogs = 0;
    int fw = 0, fh = 0, refFrames = 0;
    OwnSlot slots[kOwnSlots];
    std::mutex mu;                 // slots + queue
    std::vector<int> queue;        // decoded slots in display order
    int shown[3] = {-1, -1, -1};   // newest first; GPU may still sample them
    uint32_t showGen = 0;
    pthread_t thread{};
    bool threadRunning = false;
    unsigned long decoded = 0, outputs = 0, errors = 0, dropped = 0, readErrors = 0;
    uint64_t openUs = 0, firstOutUs = 0;
#ifdef HARDRPG_WEBM
    webm_movie::Stream *webm = nullptr;   // WebM movie: CPU decode instead of sceAvcdec
    uint64_t decodeUs = 0, decodeMaxUs = 0;
#endif
};
static OwnDecoder g_own;
static bool ownIsActive() { return g_own.active; }
static std::atomic<bool> g_ownStop{false};
static std::atomic<bool> g_ownEof{false};

static int ownMaxDpbFrames(int level, int fw, int fh) {
    const int mbs = (fw / 16) * (fh / 16);
    int maxDpbMbs = 32768;
    switch (level) {
        case 9: case 10: maxDpbMbs = 396; break;
        case 11: maxDpbMbs = 900; break;
        case 12: case 13: case 20: maxDpbMbs = 2376; break;
        case 21: maxDpbMbs = 4752; break;
        case 22: case 30: maxDpbMbs = 8100; break;
        case 31: maxDpbMbs = 18000; break;
        case 32: maxDpbMbs = 20480; break;
        case 40: case 41: maxDpbMbs = 32768; break;
        case 42: maxDpbMbs = 34816; break;
        default: maxDpbMbs = 32768; break;
    }
    int n = mbs > 0 ? maxDpbMbs / mbs : 4;
    if (n < 2) n = 2;
    if (n > 16) n = 16;
    return n;
}

// Decoder memory and frame slots: the movie pool first (VGL_MEM_SLOW, then
// a physically contiguous block), then video RAM. A 960x720 High profile
// movie needs 13 MB of decoder memory plus 6 MB of slots; after a first movie
// the contiguous pages ran out at the fifth slot (Felvidek's pitwa.mp4).
static void *ownAllocGpu(uint32_t size, bool *vram) {
    *vram = false;
    void *p = avAllocGpu(nullptr, 0x40000u, size);
    if (p) return p;
    p = vglAlloc(alignUp(size, 0x40000u), VGL_MEM_VRAM);
    if (p) {
        *vram = true;
        vlogf("[own-video] %uKB in video RAM (vram_free=%lluKB)\n", (unsigned)(size / 1024u),
              (unsigned long long)(vglMemFree(VGL_MEM_VRAM) / 1024u));
    }
    return p;
}

static void ownFreeGpu(void *p, bool vram) {
    if (!p) return;
    if (vram) vglFree(p);
    else avFreeGpu(nullptr, p);
}

static bool ownCreateDecoder() {
    SceAvcdecQueryDecoderInfo q;
    memset(&q, 0, sizeof(q));
    q.horizontal = (uint32_t)g_own.fw;
    q.vertical = (uint32_t)g_own.fh;
    q.numOfRefFrames = (uint32_t)g_own.refFrames;
    SceAvcdecDecoderInfo info;
    memset(&info, 0, sizeof(info));
    int rc = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &q, &info);
    if (rc < 0) { vlogf("[own-video] query mem rc=0x%08x\n", (unsigned)rc); return false; }
    if (!g_own.frameMem || g_own.frameMemBytes < info.frameMemSize) {
        if (g_own.frameMem) { ownFreeGpu(g_own.frameMem, g_own.frameMemVram); g_own.frameMem = nullptr; }
        g_own.frameMem = ownAllocGpu(info.frameMemSize, &g_own.frameMemVram);
        if (!g_own.frameMem) { vlogf("[own-video] decoder memory %u failed\n", (unsigned)info.frameMemSize); return false; }
        g_own.frameMemBytes = alignUp(info.frameMemSize, 0x40000u);
    }
    memset(&g_own.ctrl, 0, sizeof(g_own.ctrl));
    g_own.ctrl.frameBuf.pBuf = g_own.frameMem;
    g_own.ctrl.frameBuf.size = info.frameMemSize;
    rc = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &g_own.ctrl, &q);
    if (rc < 0) { vlogf("[own-video] create decoder rc=0x%08x\n", (unsigned)rc); return false; }
    g_own.ctrlOpen = true;
    vlogf("[own-video] decoder %dx%d refs=%d frame_mem=%uKB\n", g_own.fw, g_own.fh,
          g_own.refFrames, (unsigned)(info.frameMemSize / 1024u));
    return true;
}

static void ownDeleteDecoder() {
    if (g_own.ctrlOpen) {
        sceAvcdecDeleteDecoder(&g_own.ctrl);
        g_own.ctrlOpen = false;
    }
}

// A free slot for the decoder's next output, or -1. Keeps two slots spare so
// the main thread always has a due frame ahead.
static int ownFreeSlot() {
    std::lock_guard<std::mutex> lk(g_own.mu);
    if ((int)g_own.queue.size() >= kOwnSlots - 4) return -1;
    for (int i = 0; i < kOwnSlots; ++i)
        if (g_own.slots[i].state == kSlotFree) return i;
    return -1;
}

static void ownPushOutput(int slot, int64_t ptsMs, uint32_t gen) {
    std::lock_guard<std::mutex> lk(g_own.mu);
    OwnSlot &s = g_own.slots[slot];
    s.ptsMs = ptsMs;
    s.gen = gen;
    s.state = kSlotQueued;
    // Keep the queue in display order (same generation), whatever order the
    // decoder returns pictures in.
    auto at = g_own.queue.end();
    while (at != g_own.queue.begin()) {
        const OwnSlot &prev = g_own.slots[*(at - 1)];
        if (prev.gen != gen || prev.ptsMs <= ptsMs) break;
        --at;
    }
    const bool reordered = at != g_own.queue.end();
    g_own.queue.insert(at, slot);
    if (++g_own.outputs == 1) g_own.firstOutUs = sceKernelGetProcessTimeWide();
    if (g_own.outputs <= 12 || reordered)
        if (++g_own.orderLogs <= 40)
            vlogf("[own-video] out #%lu pts=%lldms%s\n", g_own.outputs, (long long)ptsMs,
                  reordered ? " (reordered in queue)" : "");
}

static void ownSetupPicture(SceAvcdecPicture &pic, int slot) {
    memset(&pic, 0, sizeof(pic));
    pic.size = sizeof(pic);
    pic.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER;
    pic.frame.framePitch = (uint32_t)g_own.fw;
    pic.frame.frameWidth = (uint32_t)g_own.fw;
    pic.frame.frameHeight = (uint32_t)g_own.fh;
    pic.frame.pPicture[0] = g_own.slots[slot].mem;
    pic.frame.pPicture[1] = (uint8_t *)g_own.slots[slot].mem + (size_t)g_own.fw * g_own.fh;
}

static void *ownDecodeEntry(void *) {
    const mp4_video::Track &t = g_own.track;
    const size_t n = t.sizes.size();
    std::vector<uint8_t> raw, es;
    std::vector<int64_t> pending;   // display times sent, not yet output (sorted)
    size_t i = 0;
    uint32_t gen = 0;
    bool params = true;
    // The decoder hands back each picture's own pts (the one sent with its
    // access unit). Guessing "smallest pending pts" put frames in the wrong
    // order when the output order differed (Felvidek's Opening went back and
    // forth). The guess stays only for a picture that carries no pts.
    auto popPts = [&](const SceAvcdecPicture &p) -> int64_t {
        const uint32_t lo = p.info.pts.lower, up = p.info.pts.upper;
        if (up == 0 && lo != 0xFFFFFFFFu) {
            auto it = std::lower_bound(pending.begin(), pending.end(), (int64_t)lo);
            if (it != pending.end() && *it == (int64_t)lo) {
                pending.erase(it);
                return (int64_t)lo;
            }
        }
        if (++g_own.ptsGuesses <= 5)
            vlogf("[own-video] picture pts %08x:%08x not sent; guessing\n", (unsigned)up, (unsigned)lo);
        if (pending.empty()) return 0;
        const int64_t v = pending.front();
        pending.erase(pending.begin());
        return v;
    };
    while (!g_ownStop.load()) {
        const int slot = ownFreeSlot();
        if (slot < 0) { sceKernelDelayThread(2000); continue; }
        SceAvcdecPicture pic;
        SceAvcdecPicture *picList[1] = {&pic};
        SceAvcdecArrayPicture arr;
        memset(&arr, 0, sizeof(arr));
        arr.numOfElm = 1;
        arr.pPicture = picList;
        ownSetupPicture(pic, slot);
        if (i >= n) {
            const int rc = sceAvcdecDecodeStop(&g_own.ctrl, &arr);
            if (rc >= 0 && arr.numOfOutput > 0) { ownPushOutput(slot, popPts(pic), gen); continue; }
            if (g_loop) {
                // Start over with a fresh decoder (the stream was stopped).
                ownDeleteDecoder();
                if (!ownCreateDecoder()) { g_ownEof.store(true); break; }
                i = 0; ++gen; params = true; pending.clear();
                vlogf("[own-video] loop restart gen=%u\n", (unsigned)gen);
                continue;
            }
            g_ownEof.store(true);
            break;
        }
        const uint32_t size = t.sizes[i];
        raw.resize(size);
        const int got = sceIoPread(g_own.fd, raw.data(), (SceSize)size, (SceOff)t.offsets[i]);
        if (got != (int)size || !mp4_video::toAnnexB(t, raw.data(), size, params, es)) {
            if (++g_own.readErrors <= 5)
                vlogf("[own-video] bad sample %u size=%u got=0x%08x\n", (unsigned)i,
                      (unsigned)size, (unsigned)got);
            ++i;
            continue;
        }
        params = false;
        SceAvcdecAu au;
        memset(&au, 0, sizeof(au));
        au.pts.upper = 0;
        au.pts.lower = (uint32_t)t.ptsMs[i];
        au.dts.upper = 0xFFFFFFFFu;
        au.dts.lower = 0xFFFFFFFFu;
        au.es.pBuf = es.data();
        au.es.size = (uint32_t)es.size();
        pending.insert(std::upper_bound(pending.begin(), pending.end(), t.ptsMs[i]), t.ptsMs[i]);
        const int rc = sceAvcdecDecode(&g_own.ctrl, &au, &arr);
        ++i;
        if (rc < 0) {
            // That sample makes no picture: forget its display time.
            auto it = std::lower_bound(pending.begin(), pending.end(), t.ptsMs[i - 1]);
            if (it != pending.end() && *it == t.ptsMs[i - 1]) pending.erase(it);
            if (++g_own.errors <= 5)
                vlogf("[own-video] decode sample %u rc=0x%08x\n", (unsigned)(i - 1), (unsigned)rc);
            continue;
        }
        ++g_own.decoded;
        if (arr.numOfOutput > 0) ownPushOutput(slot, popPts(pic), gen);
    }
    return nullptr;
}

// Called with the player lock held.
static void ownCloseLocked() {
    if (!g_own.active && !g_own.threadRunning && g_own.fd < 0 && !g_own.libInit) return;
    if (g_own.threadRunning) {
        g_ownStop.store(true);
        pthread_join(g_own.thread, nullptr);
        g_own.threadRunning = false;
    }
    if (g_own.active)
        vlogf("[own-video] close decoded=%lu outputs=%lu shown=%llu dropped=%lu errors=%lu read_errors=%lu first_out_ms=%.1f\n",
              g_own.decoded, g_own.outputs, (unsigned long long)g_decodedFrames, g_own.dropped,
              g_own.errors, g_own.readErrors,
              g_own.firstOutUs ? (g_own.firstOutUs - g_own.openUs) / 1000.0 : -1.0);
#ifdef HARDRPG_WEBM
    if (g_own.webm) {
        if (g_own.decoded)
            vlogf("[webm-video] decode avg=%.1fms max=%.1fms over %lu pictures\n",
                  g_own.decodeUs / 1000.0 / g_own.decoded, g_own.decodeMaxUs / 1000.0, g_own.decoded);
        webm_movie::close(g_own.webm);
        g_own.webm = nullptr;
        g_own.decodeUs = g_own.decodeMaxUs = 0;
    }
#endif
    ownDeleteDecoder();
    glFinish();   // the last frames may still be sampled by a submitted draw
    for (int k = 0; k < kOwnSlots; ++k) {
        ownFreeGpu(g_own.slots[k].mem, g_own.slots[k].vram);
        g_own.slots[k] = OwnSlot{};
    }
    ownFreeGpu(g_own.frameMem, g_own.frameMemVram);
    g_own.frameMemVram = false;
    g_own.frameMem = nullptr;
    g_own.frameMemBytes = 0;
    if (g_own.libInit) {
        sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        g_own.libInit = false;
    }
    if (g_own.fd >= 0) sceIoClose(g_own.fd);
    g_own.fd = -1;
    g_own.queue.clear();
    g_own.shown[0] = g_own.shown[1] = g_own.shown[2] = -1;
    g_own.track = mp4_video::Track{};
    g_own.active = false;
    g_own.decoded = g_own.outputs = g_own.errors = g_own.dropped = g_own.readErrors = 0;
    g_own.ptsGuesses = 0; g_own.orderLogs = 0;
    g_own.firstOutUs = 0;
    g_own.showGen = 0;
}

// Opens `path` on the own decoder: every H.264 movie it can take (High
// profile ones SceAvPlayer stops on, and Main ones too: Felvidek's
// "Pali na strome.mp4" never starts in SceAvPlayer).
// ux0:/data/movie_own_high_only.flag limits it to High profile. Called with
// the player lock held. False: use SceAvPlayer.
static bool ownOpenLocked(const std::string &path) {
    if (host::fileExists("ux0:/data/movie_avplayer_only.flag")) return false;
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    mp4_video::Track t;
    std::string why;
    if (!mp4_video::parse(path, t, why)) {
        vlogf("[own-video] not used for %s: %s\n", path.c_str(), why.c_str());
        return false;
    }
    if (t.profile < 100 && host::fileExists("ux0:/data/movie_own_high_only.flag")) return false;
    if (t.width <= 0 || t.height <= 0 || (t.width & 15) || (t.height & 15) ||
        t.width > 1920 || t.height > 1088) {
        vlogf("[own-video] not used: %dx%d is not 16-aligned or too big\n", t.width, t.height);
        return false;
    }
    g_ownStop.store(false);
    g_ownEof.store(false);
    g_own.openUs = t0;
    g_own.fw = t.width;
    g_own.fh = t.height;
    g_own.refFrames = ownMaxDpbFrames(t.level, t.width, t.height);
    g_own.track = std::move(t);
    g_own.active = true;   // from here ownCloseLocked() cleans up
    auto fail = [&](const char *what, int rc) {
        vlogf("[own-video] %s rc=0x%08x; falling back to SceAvPlayer\n", what, (unsigned)rc);
        ownCloseLocked();
        return false;
    };
    if (!g_own.moduleLoaded) {
        // Launched from the HardRPG launcher this returns 0x805a1000 although
        // the decoder library is usable (the loader links it): only a failing
        // sceVideodecInitLibrary below means no own decoder.
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AVCDEC);
        if (rc < 0 && rc != (int)0x80540101)
            vlogf("[own-video] AVCDEC module load rc=0x%08x; trying the decoder anyway\n", (unsigned)rc);
        g_own.moduleLoaded = true;
    }
    SceVideodecQueryInitInfoHwAvcdec init;
    memset(&init, 0, sizeof(init));
    init.size = sizeof(init);
    init.horizontal = (uint32_t)g_own.fw;
    init.vertical = (uint32_t)g_own.fh;
    init.numOfRefFrames = (uint32_t)g_own.refFrames;
    init.numOfStreams = 1;
    const int irc = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    if (irc < 0) return fail("videodec init", irc);
    g_own.libInit = true;
    if (!ownCreateDecoder()) return fail("create decoder", 0);
    g_own.slotBytes = alignUp((uint32_t)g_own.fw * (uint32_t)g_own.fh * 3u / 2u, 0x40000u);
    for (int k = 0; k < kOwnSlots; ++k) {
        g_own.slots[k].mem = ownAllocGpu(g_own.slotBytes, &g_own.slots[k].vram);
        if (!g_own.slots[k].mem) return fail("frame slot alloc", k);
    }
    g_own.fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (g_own.fd < 0) return fail("open file", g_own.fd);
    if (pthread_create(&g_own.thread, nullptr, ownDecodeEntry, nullptr) != 0)
        return fail("decode thread", -1);
    g_own.threadRunning = true;
    g_width = g_own.fw;
    g_height = g_own.fh;
    g_durationMs = g_own.track.durationMs;
    vlogf("[own-video] ready %s %dx%d profile=%d level=%d samples=%u duration=%llums ms=%.1f\n",
          path.c_str(), g_own.fw, g_own.fh, g_own.track.profile, g_own.track.level,
          (unsigned)g_own.track.sizes.size(), (unsigned long long)g_durationMs,
          (sceKernelGetProcessTimeWide() - t0) / 1000.0);
    return true;
}

// Main thread, player lock held, state Playing: show the frame that is due.
static void ownPumpLocked() {
    ++g_playPumpCount;
    int showSlot = -1;
    int64_t showPts = 0;
    {
        std::lock_guard<std::mutex> lk(g_own.mu);
        while (!g_own.queue.empty()) {
            const int slot = g_own.queue.front();
            OwnSlot &s = g_own.slots[slot];
            if (s.gen != g_own.showGen) {   // looped: restart the clock
                g_own.showGen = s.gen;
                g_clockStartUs.store(0);
            }
            if (!g_clockStartUs.load())
                g_clockStartUs.store(sceKernelGetProcessTimeWide() - (uint64_t)s.ptsMs * 1000u);
            if ((int64_t)movieClockMs() + 8 < s.ptsMs) break;
            if (showSlot >= 0) { g_own.slots[showSlot].state = kSlotFree; ++g_own.dropped; }
            showSlot = slot;
            showPts = s.ptsMs;
            g_own.queue.erase(g_own.queue.begin());
        }
        if (showSlot >= 0) {
            g_own.slots[showSlot].state = kSlotShown;
            const int old = g_own.shown[2];
            g_own.shown[2] = g_own.shown[1];
            g_own.shown[1] = g_own.shown[0];
            g_own.shown[0] = showSlot;
            if (old >= 0) g_own.slots[old].state = kSlotFree;
        }
    }
    if (showSlot >= 0) {
        g_frameIndex = (g_frameIndex + 1) % kVideoBuffers;
        const int texRc = sceGxmTextureInitLinear(
            g_frameGxm[g_frameIndex], g_own.slots[showSlot].mem,
            SCE_GXM_TEXTURE_FORMAT_YVU420P2_CSC1, (unsigned)g_own.fw, (unsigned)g_own.fh, 0);
        if (texRc < 0) {
            g_lastError = texRc;
            g_state.store(State::Error);
            vlogf("[own-video] GXM YUV texture init failed rc=0x%08x\n", (unsigned)texRc);
            return;
        }
        sceGxmTextureSetMinFilter(g_frameGxm[g_frameIndex], SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(g_frameGxm[g_frameIndex], SCE_GXM_TEXTURE_FILTER_LINEAR);
        g_firstFrameDecoded = true;
        g_seenActive = true;
        ++g_decodedFrames;
        ++g_frameGeneration;
        if (g_decodedFrames <= 3 || (g_decodedFrames % 120) == 0)
            vlogf("[own-video] frame #%llu ts=%lldms clock=%llums queued=%u\n",
                  (unsigned long long)g_decodedFrames, (long long)showPts,
                  (unsigned long long)movieClockMs(), (unsigned)g_own.queue.size());
    }
    if (!g_firstFrameDecoded && g_playPumpCount >= 600) {
        g_lastError = -2;
        g_state.store(State::Error);
        vlogf("[own-video] startup timeout decoded=%lu outputs=%lu errors=%lu\n",
              g_own.decoded, g_own.outputs, g_own.errors);
        return;
    }
    bool empty;
    {
        std::lock_guard<std::mutex> lk(g_own.mu);
        empty = g_own.queue.empty();
    }
    if (g_ownEof.load() && empty) {
        g_state.store(State::Ended);
        vlogf("[own-video] ended frames=%llu clock=%llums duration=%llums\n",
              (unsigned long long)g_decodedFrames, (unsigned long long)movieClockMs(),
              (unsigned long long)g_durationMs);
    }
}

#ifdef HARDRPG_WEBM
// ---- WebM movies (VP8/VP9 + Opus/Vorbis, CPU decode) ---------------------
// RPG Maker MV exports movies as .webm and some games ship only those
// (Escaped Chasm, issue 64). The pictures go through the own-decoder slots,
// queue and movie clock above; FFmpeg (webm_movie) decodes them on the CPU
// straight into a slot as NV12. The sound is decoded on the audio feeder
// thread from a second reader of the same file into the movie audio ring.

static bool hasSuffix(const std::string &path, const char *suffix) {
    const size_t n = strlen(suffix);
    if (path.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = path[path.size() - n + i];
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (c != suffix[i]) return false;
    }
    return true;
}

// Picture decode threads (FFmpeg frame threading); the game itself waits
// while a movie plays, so its cores are free.
constexpr int kWebmThreads = 2;

static bool startThread(pthread_t &thread, void *(*entry)(void *), size_t stack) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    const bool ok = pthread_create(&thread, &attr, entry, nullptr) == 0;
    pthread_attr_destroy(&attr);
    return ok;
}

static void *webmDecodeEntry(void *) {
    uint32_t gen = 0;
    bool fast = false;
    unsigned long fastSwitches = 0;
    while (!g_ownStop.load()) {
        const int slot = ownFreeSlot();
        if (slot < 0) { sceKernelDelayThread(2000); continue; }
        int64_t ptsMs = 0;
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        const int rc = webm_movie::nextVideo(g_own.webm, static_cast<uint8_t *>(g_own.slots[slot].mem),
                                             g_own.fw, g_own.fh, ptsMs);
        const uint64_t us = sceKernelGetProcessTimeWide() - t0;
        if (rc == 1) {
            ++g_own.decoded;
            g_own.decodeUs += us;
            if (us > g_own.decodeMaxUs) g_own.decodeMaxUs = us;
            ownPushOutput(slot, ptsMs, gen);
            // Running late: skip the deblocking filter until the pictures are
            // comfortably ahead of the movie clock again.
            if (g_clockStartUs.load() && g_state.load() == State::Playing) {
                const int64_t clock = (int64_t)movieClockMs();
                const bool late = ptsMs + 60 < clock, ahead = ptsMs > clock + 150;
                if ((late && !fast) || (ahead && fast)) {
                    fast = !fast;
                    webm_movie::setFastDecode(g_own.webm, fast);
                    if (++fastSwitches <= 20)
                        vlogf("[webm-video] %s deblocking at pts=%lldms clock=%lldms\n",
                              fast ? "skip" : "restore", (long long)ptsMs, (long long)clock);
                }
            }
            continue;
        }
        if (rc == 0) {
            if (g_loop && webm_movie::rewind(g_own.webm)) {
                ++gen;
                vlogf("[webm-video] loop restart gen=%u\n", (unsigned)gen);
                continue;
            }
            g_ownEof.store(true);
            break;
        }
        if (++g_own.errors <= 5) vlogf("[webm-video] decode error #%lu\n", g_own.errors);
        if (g_own.errors > 30) { g_ownEof.store(true); break; }
    }
    return nullptr;
}

// Called with the player lock held. False: the movie cannot be played.
static bool webmOpenLocked(const std::string &path) {
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    webm_movie::Info info;
    std::string why;
    // Test override: ux0:/data/webm_threads.txt = picture decode threads.
    int threads = kWebmThreads;
    if (FILE *f = fopen("ux0:/data/webm_threads.txt", "r")) {
        int n = 0;
        if (fscanf(f, "%d", &n) == 1 && n >= 1 && n <= 4) threads = n;
        fclose(f);
    }
    webm_movie::Stream *s = webm_movie::open(path, webm_movie::Kind::Video, info, why, threads);
    if (!s) {
        vlogf("[webm-video] %s: %s\n", path.c_str(), why.c_str());
        return false;
    }
    if (info.width > 1920 || info.height > 1088) {
        vlogf("[webm-video] %dx%d is too big\n", info.width, info.height);
        webm_movie::close(s);
        return false;
    }
    g_ownStop.store(false);
    g_ownEof.store(false);
    g_own.openUs = t0;
    // Slots keep the hardware decoder's alignment; the extra edge repeats
    // the last column/row of the picture.
    g_own.fw = (info.width + 15) & ~15;
    g_own.fh = (info.height + 1) & ~1;
    g_own.webm = s;
    g_own.active = true;   // from here ownCloseLocked() cleans up
    auto fail = [&](const char *what) {
        vlogf("[webm-video] %s failed\n", what);
        ownCloseLocked();
        return false;
    };
    g_own.slotBytes = alignUp((uint32_t)g_own.fw * (uint32_t)g_own.fh * 3u / 2u, 0x40000u);
    for (int k = 0; k < kOwnSlots; ++k) {
        g_own.slots[k].mem = ownAllocGpu(g_own.slotBytes, &g_own.slots[k].vram);
        if (!g_own.slots[k].mem) return fail("frame slot alloc");
    }
    if (!startThread(g_own.thread, webmDecodeEntry, 256 * 1024)) return fail("decode thread");
    g_own.threadRunning = true;
    g_width = info.width;
    g_height = info.height;
    g_durationMs = info.durationMs;
    vlogf("[webm-video] ready %s %s %dx%d threads=%d duration=%llums ms=%.1f\n", path.c_str(),
          info.codec.c_str(), info.width, info.height, threads, (unsigned long long)g_durationMs,
          (sceKernelGetProcessTimeWide() - t0) / 1000.0);
    return true;
}

// The sound of a WebM movie into the movie audio ring (same pacing as the
// MP4 feeder: held until the first picture, skips ahead after a stall,
// restarts when a looping movie does).
static void *webmFeederEntry(void *) {
    int rate = g_ma.rate, ch = g_ma.channels;
    std::vector<int16_t> pcm, src, out;
    out.reserve(kOutFrames * 2);
    uint64_t srcBase = 0;   // source frames before src[0]
    double pos = 0;         // resampler position inside src
    bool eof = false;
    auto restart = [&]() {
        ringClear();
        src.clear();
        out.clear();
        pos = 0;
        srcBase = 0;
        eof = !webm_movie::rewind(g_webmAudio);
        g_maPlayedMs.store(0);
    };
    auto pushChunk = [&]() {
        out.resize(kOutFrames * 2, 0);
        const uint64_t endMs = (uint64_t)((srcBase + pos) * 1000.0 / (double)rate);
        std::lock_guard<std::mutex> lk(g_ringMutex);
        g_ring.push_back(MovieChunk{endMs, out});
        out.clear();
    };
    while (!g_feederStop.load()) {
        bool clock = false;
        uint64_t videoMs = 0;
        if (g_state.load() == State::Playing && g_playerMutex.try_lock()) {
            clock = g_clockStartUs.load() != 0;
            videoMs = movieClockMs();
            const uint64_t now = sceKernelGetProcessTimeWide();
            if (!g_ma.wallStart && videoMs > 0) g_ma.wallStart = now - videoMs * 1000u;
            g_ma.wallLast = now;
            g_playerMutex.unlock();
        }
        if (clock) {
            if (videoMs + 500 < g_ma.lastVideoMs) {   // the movie looped
                restart();
                g_maDone.store(false);
            }
            g_ma.lastVideoMs = videoMs;
            const uint64_t audioMs = g_maPlayedMs.load();
            if (audioMs + 300 < videoMs && !eof) {
                // Fell behind (a long stall): drop sound up to the picture.
                ringClear();
                src.clear();
                out.clear();
                pos = 0;
                for (;;) {
                    int r = 0, c = 0;
                    int64_t pts = 0;
                    const int rc = webm_movie::nextAudio(g_webmAudio, pcm, r, c, pts);
                    if (rc == 0) { eof = true; break; }
                    if (rc < 0) { ++g_ma.errors; continue; }
                    if (r == rate && c == ch && (uint64_t)pts + pcm.size() / ch * 1000u / rate >= videoMs) {
                        srcBase = (uint64_t)pts * rate / 1000u;
                        src = pcm;
                        break;
                    }
                    ++g_ma.skipped;
                }
                g_maPlayedMs.store(srcBase * 1000u / rate);
                vlogf("[webm-audio] behind: audio=%llums video=%llums, now at %llums\n",
                      (unsigned long long)audioMs, (unsigned long long)videoMs,
                      (unsigned long long)g_maPlayedMs.load());
            }
            g_maHold.store(g_maPlayedMs.load() > videoMs + 300);
        } else {
            g_maHold.store(true);   // no picture yet: wait for the first frame
        }
        if (ringSize() >= kRingChunks) {
            sceKernelDelayThread(4000);
            continue;
        }
        if (eof) {
            if (!out.empty()) pushChunk();   // last partial chunk, padded
            if (!g_loop) g_maDone.store(true);
            sceKernelDelayThread(5000);
            continue;
        }
        int r = 0, c = 0;
        int64_t pts = 0;
        const int rc = webm_movie::nextAudio(g_webmAudio, pcm, r, c, pts);
        if (rc == 0) { eof = true; continue; }
        if (rc < 0 || r != rate || c != ch) {
            if (++g_ma.errors <= 5)
                vlogf("[webm-audio] block rc=%d rate=%d ch=%d (want %d/%d)\n", rc, r, c, rate, ch);
            if (g_ma.errors > 50) eof = true;
            continue;
        }
        if (++g_ma.decoded == 1) vlogf("[webm-audio] first block %u samples\n", (unsigned)pcm.size());
        src.insert(src.end(), pcm.begin(), pcm.end());
        // Linear resample to kOutRate stereo.
        const double step = (double)rate / kOutRate;
        const size_t have = src.size() / ch;
        while (pos + 1 < (double)have) {
            const size_t k = (size_t)pos;
            const double f = pos - (double)k;
            for (int cc = 0; cc < 2; ++cc) {
                const int sc = ch == 2 ? cc : 0;
                const double v = src[k * ch + sc] * (1 - f) + src[(k + 1) * ch + sc] * f;
                out.push_back((int16_t)v);
            }
            pos += step;
            if (out.size() >= (size_t)kOutFrames * 2) pushChunk();
        }
        const size_t drop = (size_t)pos;
        if (drop) {
            src.erase(src.begin(), src.begin() + (ptrdiff_t)(drop * ch));
            srcBase += drop;
            pos -= (double)drop;
        }
    }
    return nullptr;
}

// Called with the player lock held, after webmOpenLocked().
static void openWebmAudioLocked(const std::string &path) {
    closeMovieAudioLocked();
    webm_movie::Info info;
    std::string why;
    g_webmAudio = webm_movie::open(path, webm_movie::Kind::Audio, info, why);
    if (!g_webmAudio) {
        vlogf("[webm-audio] no sound for %s: %s\n", path.c_str(), why.c_str());
        return;
    }
    g_ma.rate = info.rate;
    g_ma.channels = info.channels;
    g_audioChannels = info.channels;
    g_audioSampleRate = info.rate;
    g_maPlayedMs.store(0);
    g_maSilent.store(0);
    g_maDone.store(false);
    g_maHold.store(false);
    g_feederStop.store(false);
    if (!startThread(g_feeder, webmFeederEntry, 256 * 1024)) {
        vlogf("[webm-audio] feeder thread failed\n");
        webm_movie::close(g_webmAudio);
        g_webmAudio = nullptr;
        return;
    }
    g_feederRunning = true;
    g_maActive.store(true);
    vlogf("[webm-audio] ready %s rate=%d ch=%d\n", info.codec.c_str(), info.rate, info.channels);
}
#endif // HARDRPG_WEBM

static void closeHandleLocked() {
    closeMovieAudioLocked();
    ownCloseLocked();
    if (g_handle != 0) {
        const int stopRc = sceAvPlayerStop(g_handle);
        const int closeRc = sceAvPlayerClose(g_handle);
        vlogf("[video] close handle=0x%08x stop=0x%08x close=0x%08x\n",
              (unsigned)(uint32_t)g_handle, (unsigned)stopRc, (unsigned)closeRc);
        g_handle = 0;
        logAvMemory("after-close");
    }
}

static void probeStreamsLocked() {
    if (g_handle == 0) return;

    for (uint32_t i = 0; i < 8; ++i) {
        SceAvPlayerStreamInfo info;
        memset(&info, 0, sizeof(info));
        const int rc = sceAvPlayerGetStreamInfo(g_handle, i, &info);
        if (rc < 0) break;

        if (info.type == SCE_AVPLAYER_VIDEO &&
            info.details.video.width > 0 &&
            info.details.video.height > 0) {
            const int nw = (int)info.details.video.width;
            const int nh = (int)info.details.video.height;
            if (nw != g_width || nh != g_height || g_durationMs == 0) {
                g_width = nw;
                g_height = nh;
                if (info.duration > g_durationMs) g_durationMs = info.duration;
                vlogf("[video] stream video id=%u %dx%d aspect=%.4f duration=%llums\n",
                      (unsigned)i, g_width, g_height,
                      (double)info.details.video.aspectRatio,
                      (unsigned long long)info.duration);
            }
        } else if (info.type == SCE_AVPLAYER_AUDIO) {
            const int ch = (int)info.details.audio.channelCount;
            const int rate = (int)info.details.audio.sampleRate;
            if (ch != g_audioChannels || rate != g_audioSampleRate) {
                g_audioChannels = ch;
                g_audioSampleRate = rate;
                vlogf("[video] stream audio id=%u ch=%d rate=%d bytes=%u duration=%llums\n",
                      (unsigned)i, ch, rate,
                      (unsigned)info.details.audio.size,
                      (unsigned long long)info.duration);
            }
            if (info.duration > g_durationMs) g_durationMs = info.duration;
        }
    }
}

} // namespace

bool init() {
    if (!g_moduleLoaded) {
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
        // 0x80540101 is the usual "already loaded" result seen in Vita apps.
        if (rc < 0 && rc != (int)0x80540101) {
            g_lastError = rc;
            vlogf("[video] sceSysmoduleLoadModule(AVPLAYER) failed rc=0x%08x\n",
                  (unsigned)rc);
            return false;
        }
        g_moduleLoaded = true;
        vlogf("[video] AVPlayer sysmodule ready rc=0x%08x\n", (unsigned)rc);
    }

    if (!initFrameTextures()) {
        g_lastError = -1;
        return false;
    }
    return true;
}

void shutdown() {
    stop();
    vita_render_thread::runSync([] { destroyFrameTextures(); });
    if (g_moduleLoaded) {
        const int rc = sceSysmoduleUnloadModule(SCE_SYSMODULE_AVPLAYER);
        vlogf("[video] AVPlayer sysmodule unload rc=0x%08x\n", (unsigned)rc);
        g_moduleLoaded = false;
    }
}

bool load(const std::string &path, bool loop) {
    stop();
    if (!init()) {
        g_state.store(State::Error);
        return false;
    }

    std::string resolved = host::resolvePath(path);
#ifdef HARDRPG_WEBM
    // The runtime tells MV it cannot play WebM, so MV asks for the .mp4 its
    // editor exports alongside. A game that ships only the .webm plays that.
    if (hasSuffix(resolved, ".mp4") && !host::fileExists(resolved)) {
        const std::string webm = resolved.substr(0, resolved.size() - 4) + ".webm";
        if (host::fileExists(webm)) {
            vlogf("[video] no %s; playing %s\n", resolved.c_str(), webm.c_str());
            resolved = webm;
        }
    }
#endif
    FILE *probe = fopen(resolved.c_str(), "rb");
    if (!probe) {
        g_lastError = -1;
        g_state.store(State::Error);
        vlogf("[video] source missing path=%s requested=%s\n",
              resolved.c_str(), path.c_str());
        return false;
    }
    fclose(probe);

    std::lock_guard<std::mutex> lock(g_playerMutex);
    resetPlaybackState();
    g_path = resolved;
    g_loop = loop;

#ifdef HARDRPG_WEBM
    if (hasSuffix(resolved, ".webm")) {
        if (!webmOpenLocked(resolved)) {
            g_lastError = -4;
            g_state.store(State::Error);
            return false;
        }
        openWebmAudioLocked(resolved);
        g_state.store(State::Loading);
        return true;
    }
#endif
    if (ownOpenLocked(resolved)) {
        openMovieAudioLocked(resolved);
        g_state.store(State::Loading);
        return true;
    }

    SceAvPlayerInitData data;
    memset(&data, 0, sizeof(data));
    data.memoryReplacement.allocate = avAllocCpu;
    data.memoryReplacement.deallocate = avFreeCpu;
    data.memoryReplacement.allocateTexture = avAllocGpu;
    data.memoryReplacement.deallocateTexture = avFreeGpu;
    data.basePriority = 0xA0;
    data.numOutputVideoFrameBuffers = kVideoBuffers;

    // Do not let AVPlayer advance while the RPG Maker frame that issued
    // <video>.load() is still finishing. The DOM bridge dispatches loadeddata
    // on the next native iteration; Graphics._onVideoLoad() then calls play(),
    // which explicitly invokes sceAvPlayerStart().
    data.autoStart = SCE_FALSE;

    logAvMemory("before-init");
    const SceAvPlayerHandle rawHandle = sceAvPlayerInit(&data);
    vlogf("[video] sceAvPlayerInit raw=0x%08x signed=%d documented_error=%d plausible=%d\n",
          (unsigned)(uint32_t)rawHandle, (int)rawHandle,
          documentedInitError(rawHandle) ? 1 : 0,
          plausiblePlayerHandle(rawHandle) ? 1 : 0);
    logAvMemory("after-init");

    if (!plausiblePlayerHandle(rawHandle) || documentedInitError(rawHandle)) {
        g_lastError = rawHandle;
        g_handle = 0;
        g_state.store(State::Error);
        vlogf("[video] sceAvPlayerInit rejected raw=0x%08x\n",
              (unsigned)(uint32_t)rawHandle);
        return false;
    }

    // On physical Vita this is commonly a pointer-shaped 0x81xxxxxx value.
    // Preserve all 32 bits; signedness is not a validity test.
    g_handle = rawHandle;
    vlogf("[video] sceAvPlayerInit accepted handle=0x%08x\n",
          (unsigned)(uint32_t)g_handle);

    const int loopRc =
        sceAvPlayerSetLooping(g_handle, loop ? SCE_TRUE : SCE_FALSE);
    const int addRc = sceAvPlayerAddSource(g_handle, g_path.c_str());
    vlogf("[video] load handle=0x%08x source=%s loop=%d setLoop=0x%08x add=0x%08x\n",
          (unsigned)(uint32_t)g_handle, g_path.c_str(), loop ? 1 : 0,
          (unsigned)loopRc, (unsigned)addRc);
    logAvMemory("after-add-source");
    if (addRc < 0) {
        g_lastError = addRc;
        closeHandleLocked();
        g_state.store(State::Error);
        return false;
    }

    openMovieAudioLocked(resolved);
    g_state.store(State::Loading);
    return true;
}

bool play() {
    std::lock_guard<std::mutex> lock(g_playerMutex);
    if (g_own.active) {
        const State before = g_state.load();
        if (before == State::Playing) return true;
        if (before == State::Paused && g_pauseStartUs && g_clockStartUs.load())
            g_clockStartUs.fetch_add(sceKernelGetProcessTimeWide() - g_pauseStartUs);
        g_pauseStartUs = 0;
        g_playPumpCount = 0;
        g_state.store(State::Playing);
        vlogf("[own-video] play from=%d\n", (int)before);
        return true;
    }
    if (g_handle == 0) return false;

    const State before = g_state.load();
    if (before == State::Playing) return true;

    int rc = 0;
    if (before == State::Paused) {
        rc = sceAvPlayerResume(g_handle);
        if (rc >= 0 && g_pauseStartUs && g_clockStartUs.load())
            g_clockStartUs.fetch_add(sceKernelGetProcessTimeWide() - g_pauseStartUs);
        g_pauseStartUs = 0;
    }
    else
        rc = sceAvPlayerStart(g_handle);

    if (rc < 0) {
        g_lastError = rc;
        g_state.store(State::Error);
        vlogf("[video] play failed state=%d rc=0x%08x\n",
              (int)before, (unsigned)rc);
        return false;
    }

    g_seenActive = false;
    g_playPumpCount = 0;
    g_state.store(State::Playing);
    vlogf("[video] play handle=0x%08x from=%d rc=0x%08x\n",
          (unsigned)(uint32_t)g_handle, (int)before, (unsigned)rc);
    return true;
}

bool pause() {
    std::lock_guard<std::mutex> lock(g_playerMutex);
    if (g_own.active) {
        if (g_state.load() != State::Playing) return false;
        g_pauseStartUs = sceKernelGetProcessTimeWide();
        g_state.store(State::Paused);
        vlogf("[own-video] pause\n");
        return true;
    }
    if (g_handle == 0 || g_state.load() != State::Playing) return false;
    const int rc = sceAvPlayerPause(g_handle);
    if (rc < 0) {
        g_lastError = rc;
        vlogf("[video] pause failed rc=0x%08x\n", (unsigned)rc);
        return false;
    }
    g_pauseStartUs = sceKernelGetProcessTimeWide();
    g_state.store(State::Paused);
    vlogf("[video] pause handle=0x%08x\n", (unsigned)(uint32_t)g_handle);
    return true;
}

void stop() {
    // Publish non-playing before waiting for the player mutex. The BGM mixer
    // then stops requesting new AVPlayer audio while teardown waits for any
    // in-flight copyAudioFrame() call to finish.
    g_state.store(State::Idle);
    std::lock_guard<std::mutex> lock(g_playerMutex);
    closeHandleLocked();
    resetPlaybackState();
}

void setLooping(bool loop) {
    std::lock_guard<std::mutex> lock(g_playerMutex);
    g_loop = loop;
    if (g_handle != 0 && !g_own.active)
        sceAvPlayerSetLooping(g_handle, loop ? SCE_TRUE : SCE_FALSE);
}

void setVolume(float volume) {
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    const float prev = g_volume.exchange(volume);
    if (prev != volume) vlogf("[video] volume %.2f -> %.2f\n", prev, volume);
}

static void pumpOnRenderThread();
void pump() {
    const State state = g_state.load();
    if (state == State::Idle || state == State::Ended ||
        state == State::Error || (g_handle == 0 && !g_own.active))
        return;
    vita_render_thread::runSync([] { pumpOnRenderThread(); });
}

static void pumpOnRenderThread() {
    const State state = g_state.load();
    if (state == State::Idle || state == State::Ended ||
        state == State::Error || (g_handle == 0 && !g_own.active))
        return;

    std::lock_guard<std::mutex> lock(g_playerMutex);
    if (g_own.active) {
        if (state == State::Playing) ownPumpLocked();
        return;
    }
    if (g_handle == 0) return;

    if (state == State::Loading || state == State::Ready) {
        ++g_loadingPumpCount;
        probeStreamsLocked();
        if (g_loadingPumpCount <= 3 || (g_loadingPumpCount % 60) == 0) {
            vlogf("[video] loading pump=%llu active=%d time=%llums\n",
                  (unsigned long long)g_loadingPumpCount,
                  sceAvPlayerIsActive(g_handle) == SCE_TRUE ? 1 : 0,
                  (unsigned long long)sceAvPlayerCurrentTime(g_handle));
        }
        // A loaded movie may wait for the game's play() as long as it likes;
        // only a source whose streams never appeared is treated as failed.
        if (g_loadingPumpCount >= 600 && (g_width <= 0 || g_height <= 0)) {
            g_lastError = -3;
            g_state.store(State::Error);
            vlogf("[video] load-to-play timeout pumps=%llu\n",
                  (unsigned long long)g_loadingPumpCount);
        }
        return;
    }

    if (state != State::Playing) return;

    ++g_playPumpCount;
    const bool active = sceAvPlayerIsActive(g_handle) == SCE_TRUE;
    if (active) g_seenActive = true;

    // Stream metadata can become available only after Start() on some players.
    if (g_width <= 0 || g_height <= 0 || g_audioSampleRate <= 0)
        probeStreamsLocked();

    SceAvPlayerFrameInfo frame;
    memset(&frame, 0, sizeof(frame));
    if (!g_havePending) {
        memset(&g_pendingFrame, 0, sizeof(g_pendingFrame));
        if (sceAvPlayerGetVideoData(g_handle, &g_pendingFrame) == SCE_TRUE &&
            g_pendingFrame.pData) {
            g_havePending = true;
            if (!g_clockStartUs.load())
                g_clockStartUs.store(sceKernelGetProcessTimeWide() -
                                     g_pendingFrame.timeStamp * 1000u);
        }
    }
    // Show the held frame once it is due (half a vsync early is fine).
    if (g_havePending && movieClockMs() + 8 >= g_pendingFrame.timeStamp) {
        frame = g_pendingFrame;
        g_havePending = false;
        int w = (int)frame.details.video.width;
        int h = (int)frame.details.video.height;
        if (w <= 0 || h <= 0) {
            w = g_width;
            h = g_height;
        }

        if (w > 0 && h > 0 && w <= 1920 && h <= 1080) {
            g_width = w;
            g_height = h;
            g_frameIndex = (g_frameIndex + 1) % kVideoBuffers;

            // SceAvPlayer's decoded surface is the native two-plane 4:2:0 form
            // expected by this GXM texture format. Sampling/conversion happens
            // in hardware; no CPU YUV->RGB pass or glTexSubImage2D is needed.
            const int texRc = sceGxmTextureInitLinear(
                g_frameGxm[g_frameIndex],
                frame.pData,
                SCE_GXM_TEXTURE_FORMAT_YVU420P2_CSC1,
                (unsigned)w, (unsigned)h, 0);
            if (texRc < 0) {
                g_lastError = texRc;
                g_state.store(State::Error);
                vlogf("[video] GXM YUV texture init failed rc=0x%08x "
                      "frame=%llu %dx%d\n",
                      (unsigned)texRc,
                      (unsigned long long)(g_decodedFrames + 1),
                      w, h);
                return;
            }
            sceGxmTextureSetMinFilter(
                g_frameGxm[g_frameIndex], SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetMagFilter(
                g_frameGxm[g_frameIndex], SCE_GXM_TEXTURE_FILTER_LINEAR);

            g_firstFrameDecoded = true;
            g_seenActive = true;
            ++g_decodedFrames;
            ++g_frameGeneration;

            if (g_decodedFrames <= 3 || (g_decodedFrames % 120) == 0) {
                vlogf("[video] frame #%llu ts=%llums %dx%d tex=%u time=%llums clock=%llums\n",
                      (unsigned long long)g_decodedFrames,
                      (unsigned long long)frame.timeStamp,
                      w, h,
                      (unsigned)g_frameTextures[g_frameIndex],
                      (unsigned long long)sceAvPlayerCurrentTime(g_handle),
                      (unsigned long long)movieClockMs());
            }
        } else {
            vlogf("[video] reject frame geometry %dx%d ptr=%p\n",
                  w, h, frame.pData);
        }
    }

    // Fail cleanly instead of trapping RPG Maker forever if AVPlayer accepted
    // the source but never becomes active/produces a frame (bad codec/container
    // or a platform decoder failure). With the movie-only native loop this is
    // roughly a 10-second budget at 60 swaps.
    if (!g_firstFrameDecoded && g_playPumpCount >= 600) {
        g_lastError = -2;
        g_state.store(State::Error);
        vlogf("[video] startup timeout pumps=%llu active=%d time=%llums\n",
              (unsigned long long)g_playPumpCount, active ? 1 : 0,
              (unsigned long long)sceAvPlayerCurrentTime(g_handle));
        return;
    }

    // AVPlayer can be inactive briefly after Start(). Only treat inactivity as
    // EOF after we observed actual playback/a decoded frame.
    if (!active && g_seenActive && !g_havePending) {
        if (g_loop) {
            const int rc = sceAvPlayerStart(g_handle);
            vlogf("[video] loop restart rc=0x%08x\n", (unsigned)rc);
            if (rc < 0) {
                g_lastError = rc;
                g_state.store(State::Error);
            } else {
                g_seenActive = false;
                g_playPumpCount = 0;
                g_clockStartUs.store(0);
            }
        } else {
            g_state.store(State::Ended);
            vlogf("[video] ended frames=%llu time=%llums clock=%llums pumps=%llu\n",
                  (unsigned long long)g_decodedFrames,
                  (unsigned long long)sceAvPlayerCurrentTime(g_handle),
                  (unsigned long long)movieClockMs(),
                  (unsigned long long)g_playPumpCount);
        }
    } else if (!active &&
               (g_playPumpCount <= 3 || (g_playPumpCount % 60) == 0)) {
        vlogf("[video] start pending pump=%llu frames=%llu time=%llums\n",
              (unsigned long long)g_playPumpCount,
              (unsigned long long)g_decodedFrames,
              (unsigned long long)sceAvPlayerCurrentTime(g_handle));
    }
}

bool copyAudioFrame(std::vector<int16_t> &pcm,
                    int &sampleRate, int &channels) {
    pcm.clear();
    sampleRate = 0;
    channels = 0;

    if (g_state.load() != State::Playing) return false;

    if (g_maActive.load()) {
        if (!movieAudioFrame(pcm, sampleRate, channels)) return false;
        const float vol = g_volume.load();
        if (vol < 0.999f)
            for (int16_t &sample : pcm) sample = (int16_t)(sample * vol);
        return true;
    }

    std::lock_guard<std::mutex> lock(g_playerMutex);
    if (g_handle == 0 || g_state.load() != State::Playing) return false;

    SceAvPlayerFrameInfo frame;
    memset(&frame, 0, sizeof(frame));
    const int gotAudio = sceAvPlayerGetAudioData(g_handle, &frame);
    if (gotAudio != SCE_TRUE || !frame.pData)
        return false;

    channels = (int)frame.details.audio.channelCount;
    sampleRate = (int)frame.details.audio.sampleRate;
    const uint32_t bytes = frame.details.audio.size;
    if ((channels != 1 && channels != 2) ||
        sampleRate <= 0 || bytes < sizeof(int16_t) ||
        (bytes & 1u) != 0) {
        vlogf("[video-audio] reject ch=%d rate=%d bytes=%u\n",
              channels, sampleRate, (unsigned)bytes);
        return false;
    }

    const size_t samples = bytes / sizeof(int16_t);
    const int16_t *src = reinterpret_cast<const int16_t *>(frame.pData);
    pcm.assign(src, src + samples);

    const float volume = g_volume.load();
    if (volume < 0.999f) {
        for (int16_t &sample : pcm) {
            int v = (int)(sample * volume);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            sample = (int16_t)v;
        }
    }

    if (g_audioChannels <= 0) g_audioChannels = channels;
    if (g_audioSampleRate <= 0) g_audioSampleRate = sampleRate;
    return true;
}

Status status() {
    Status s;
    s.state = g_state.load();

    std::lock_guard<std::mutex> lock(g_playerMutex);
    s.width = g_width;
    s.height = g_height;
    s.durationMs = g_durationMs;
    s.currentTimeMs = g_own.active ? movieClockMs()
        : g_handle != 0 ? sceAvPlayerCurrentTime(g_handle) : 0;
    s.audioChannels = g_audioChannels;
    s.audioSampleRate = g_audioSampleRate;
    s.loop = g_loop;
    s.decodedFrames = g_decodedFrames;
    s.frameGeneration = g_frameGeneration;
    s.lastError = g_lastError;
    return s;
}

bool isPlaying() {
    return g_state.load() == State::Playing;
}

bool isBlocking() {
    // Only a started movie freezes the game. Stock MV calls play() from the
    // loadeddata handler, which runs in the native pump before the JS frame,
    // so it never sees a loading frame anyway. Plugins that preload and play
    // later from an event (YSP_VideoPlayer) need JS frames while loading;
    // blocking them deadlocked until the load-to-play timeout.
    const State state = g_state.load();
    return state == State::Playing ||
           state == State::Paused;
}

bool isPresenting() {
    const State state = g_state.load();
    return (state == State::Playing || state == State::Paused) &&
           g_firstFrameDecoded;
}

bool hasFrame() {
    return g_firstFrameDecoded;
}

uint32_t textureId() {
    if (!g_firstFrameDecoded) return 0;
    return (uint32_t)g_frameTextures[g_frameIndex];
}

int frameWidth() { return g_width; }
int frameHeight() { return g_height; }
uint64_t frameGeneration() { return g_frameGeneration; }

} // namespace vita_video

#else

namespace vita_video {
bool init() { return false; }
void shutdown() {}
bool load(const std::string &, bool) { return false; }
bool play() { return false; }
bool pause() { return false; }
void stop() {}
void setLooping(bool) {}
void setVolume(float) {}
void pump() {}
bool copyAudioFrame(std::vector<int16_t> &, int &, int &) { return false; }
Status status() { return {}; }
bool isPlaying() { return false; }
bool isBlocking() { return false; }
bool isPresenting() { return false; }
bool hasFrame() { return false; }
uint32_t textureId() { return 0; }
int frameWidth() { return 0; }
int frameHeight() { return 0; }
uint64_t frameGeneration() { return 0; }
} // namespace vita_video

#endif
