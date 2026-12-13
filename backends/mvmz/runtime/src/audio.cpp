// audio.cpp - ogg/vorbis playback for the QuickJS MV runtime.
//
// See audio.h for the design notes. Output is the BGM SceAudioOut port; the
// MAIN port distorts on real hardware.

#include "audio.h"
#include "video.h"
#include "host_iface.h"

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <pthread.h>
#include <atomic>
#include <string>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <limits>

#include <psp2/audioout.h>
#include <psp2/kernel/processmgr.h>   // sceKernelGetProcessTimeWide
#include <psp2/kernel/threadmgr.h>    // sceKernelChangeThreadPriority

// stb_vorbis.c is header + implementation in one file, and host_fs.cpp already
// compiles the implementation -- including it here too is a multiple-definition
// link error. Header-only here; the implementation comes from host_fs.o.
#define STB_VORBIS_HEADER_ONLY
#include "../third_party/stb/stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

static void alogf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

extern "C" void vita_log(const char *msg);

namespace vita_audio {
namespace {

constexpr int kSampleRate = 44100;
constexpr int kChannels = 2;
constexpr int kGrainSamples = 1024;          // frames per output call
constexpr int kMaxVoices = 32;
constexpr uint64_t kPcmBudget = 48ull * 1024 * 1024;
constexpr size_t kStreamRingFrames = 32768;  // power of 2 (~743 ms @ 44.1 kHz per active stream)
constexpr size_t kStreamRingMask = kStreamRingFrames - 1;
constexpr size_t kStreamPrefillFrames = 8192; // ~186 ms prefill on play/seek
constexpr size_t kStreamMemoryMaxBytes = 1536u * 1024u; // 1.5 MB: decode short tracks straight from RAM
constexpr size_t kSeStreamThresholdBytes = 128u * 1024u; // > 128 KB SEs stream from compressed RAM instead of full PCM

struct PcmStore {
    std::vector<int16_t> samples;            // interleaved stereo @ kSampleRate (small SEs)
    std::vector<uint8_t> compressed;         // compressed Ogg/MP3 for >64 KB streamed SEs
    float streamDurationSec = 0.0f;          // probed duration for streamed SEs
    int refs = 0;                            // playing or paused voices
    int owners = 0;                          // native-backed AudioBuffers
    int handle = 0;                          // never reused after release
    uint64_t lastUse = 0;
    // Compressed Ogg fingerprint: decoding the same immutable asset twice must
    // reuse PCM, not consume another 1-10 MB on each RPG Maker map transfer.
    uint64_t sourceHash = 0;
    size_t sourceBytes = 0;
};

struct Voice {
    int handle = 0;                          // monotonic handle; never aliases reused slot
    int store = 0;                           // index into g_stores, 0 = free
    size_t pos = 0;                          // in frames
    uint64_t startSeq = 0;                   // monotonic order for oldest-SE voice stealing
    bool loop = false;
    bool playing = false;
    float volume = 1.0f;
};

// Control/decoder-owned stream state. Never touched by the real-time mixer
// thread; `decMu` guards stb_vorbis calls for that individual slot so closing
// one stream never blocks decoding another, and `g_streamCtrlMutex` is never
// held across stb_vorbis I/O or nested with `decMu`.
// Zero-kernel-UID atomic mutex for per-stream audio locks (avoids burning 24
// Vita SceKernelSema UIDs in pthread-embedded for g_streams[24].decMu).
struct VitaAtomicMutex {
    uint32_t state = 0;
    void lock() {
        while (__atomic_exchange_n(&state, 1u, __ATOMIC_ACQUIRE) != 0u) {
            sceKernelDelayThread(100);
        }
    }
    bool try_lock() {
        return __atomic_exchange_n(&state, 1u, __ATOMIC_ACQUIRE) == 0u;
    }
    void unlock() {
        __atomic_store_n(&state, 0u, __ATOMIC_RELEASE);
    }
};

struct StreamStore {
    int handle = 0;
    stb_vorbis *decoder = nullptr;
    drmp3 *mp3Decoder = nullptr;
    bool autoReclaim = false;                // one-shot SE stream: auto-reclaim after EOF
    VitaAtomicMutex decMu;
    std::string sourcePath;
    std::string preparedPath;
    std::vector<uint8_t> memory;             // compressed Ogg/MP3 for memory streams
    int sampleRate = 0;
    int channels = 0;
    uint64_t totalFrames = 0;
    uint64_t decoderFrame = 0;               // next source frame stb will decode
    uint64_t loopStartFrame = 0;
    uint64_t loopEndFrame = 0;               // exclusive, 0 = totalFrames
    bool active = false;                     // decoder should keep ring filled
    bool closing = false;                    // closeStream draining decMu
    bool seekPending = false;
    uint64_t seekFrame = 0;
    uint32_t seekEpoch = 0;
    uint64_t lastUse = 0;
};

// Lock-free SPSC ring + atomic control block shared between decoder/JS threads
// and the real-time mixer thread. `pcm` is allocated lazily on first use of a
// slot and kept for process lifetime so mixCallback can never dereference freed
// memory even across concurrent closeStream().
static constexpr size_t kMaxStreamSlots = 24;
struct StreamRing {
    int16_t *pcm = nullptr;                  // kStreamRingFrames * kChannels stereo int16
    std::atomic<int> handle{0};
    std::atomic<int> sampleRate{0};
    std::atomic<uint32_t> totalFrames{0};
    std::atomic<uint32_t> loopStartFrame{0};
    std::atomic<uint32_t> loopEndFrame{0};
    std::atomic<uint32_t> writePos{0};       // monotonic source frames written by decoder
    std::atomic<uint32_t> readPos{0};        // monotonic source frames consumed by mixer
    std::atomic<uint32_t> generation{0};     // bumped on seek/play so mixer resets phase
    std::atomic<uint32_t> seekOriginFrame{0};
    std::atomic<uint32_t> playbackFrame{0};
    std::atomic<uint32_t> eof{0};            // decoder finished non-looping stream
    std::atomic<uint32_t> playing{0};        // 1 = ring is prefilled and mixer reads it
    std::atomic<uint32_t> wantPlaying{0};    // 1 = logical play state (even during seek prefill)
    std::atomic<uint32_t> mixerFinished{0};  // 1 = mixer drained to eof
    std::atomic<uint32_t> loop{0};
    std::atomic<float> volume{1.0f};
    std::atomic<float> rate{1.0f};
};

// Mixer-thread-private per-slot resampler state (only touched by mixCallback).
struct MixerStreamState {
    uint32_t generation = 0;
    double frac = 0.0;
    double playbackFrame = 0.0;
};

struct VitaLwMutex {
    SceUID id = -1;
    void ensure(const char *name) {
        if (id < 0) {
            id = sceKernelCreateMutex(name, 0, 0, nullptr);
        }
    }
    void lock() {
        if (id >= 0) sceKernelLockMutex(id, 1, nullptr);
    }
    void unlock() {
        if (id >= 0) sceKernelUnlockMutex(id, 1);
    }
};

std::mutex g_mutex;                          // guards SE PCM stores & voices only (no I/O)
VitaLwMutex g_streamCtrlMutex;               // guards StreamStore control flags (no I/O)
static SceUID g_streamWakeSema = -1;
static void wakeStreamDecoder() {
    if (g_streamWakeSema >= 0) sceKernelSignalSema(g_streamWakeSema, 1);
}
static uint64_t g_opSeq = 0;                 // LRU / voice-steal stamp source
std::vector<PcmStore> g_stores;              // index 0 unused
int g_nextBufferHandle = 1;
uint64_t g_pendingPcmBytes = 0;
std::vector<Voice> g_voices;                 // index 0 unused
int g_nextVoiceHandle = 1;
StreamStore g_streams[kMaxStreamSlots];      // index 0 unused
StreamRing g_streamRings[kMaxStreamSlots];   // index 0 unused
MixerStreamState g_mixerStreams[kMaxStreamSlots];
static StreamRing *findStreamRing(int handle) {
    if (handle <= 0) return nullptr;
    for (size_t i = 1; i < kMaxStreamSlots; ++i) {
        if (g_streamRings[i].handle.load(std::memory_order_acquire) == handle)
            return &g_streamRings[i];
    }
    return nullptr;
}
int g_nextStreamHandle = 1;
int g_port = -1;
pthread_t g_mixerThread{};
pthread_t g_streamDecodeThread{};
bool g_mixerStarted = false;
bool g_streamDecodeStarted = false;
std::atomic<bool> g_running{false};
std::atomic<bool> g_paused{false};
std::atomic<float> g_masterGain{1.0f};
std::atomic<unsigned long> g_mixCount{0};
std::atomic<unsigned long> g_peakUs{0};
std::atomic<unsigned long> g_mixPeakUs{0};
std::atomic<unsigned long> g_winMixPeakUs{0};
std::atomic<unsigned long> g_streamUnderruns{0};
std::atomic<unsigned long> g_outputErrors{0};
std::atomic<int> g_lastPeakSample{0};
std::atomic<int> g_lastOutputResult{0};

void logf(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

bool g_traceMixer = false;
void mixerTraceLogf(const char *fmt, ...) {
    if (!g_traceMixer) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

static bool startsWithNoCase(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (!*s) return false;
        if (std::toupper((unsigned char)*s) !=
            std::toupper((unsigned char)*prefix))
            return false;
        ++s;
        ++prefix;
    }
    return true;
}

static uint64_t parseLoopComment(const char *comment, const char *key) {
    if (!comment || !startsWithNoCase(comment, key)) return 0;
    const char *p = comment + strlen(key);
    if (*p == '=') ++p;
    uint64_t value = 0;
    bool any = false;
    while (*p >= '0' && *p <= '9') {
        value = value * 10u + (uint64_t)(*p - '0');
        any = true;
        ++p;
    }
    return any ? value : 0;
}

static inline bool hasStreamDecoder(const StreamStore &st) {
    return st.decoder != nullptr || st.mp3Decoder != nullptr;
}

static bool seekStreamDecoder(StreamStore &st, uint64_t frame) {
    if (st.decoder) return stb_vorbis_seek(st.decoder, (unsigned)frame) != 0;
    if (st.mp3Decoder) return drmp3_seek_to_pcm_frame(st.mp3Decoder, (drmp3_uint64)frame) == DRMP3_TRUE;
    return false;
}

static int readStreamDecoder(StreamStore &st, int16_t *scratch, uint32_t req) {
    if (st.decoder) {
        return stb_vorbis_get_samples_short_interleaved(
            st.decoder, kChannels, scratch, (int)(req * kChannels));
    }
    if (st.mp3Decoder) {
        const drmp3_uint64 got = drmp3_read_pcm_frames_s16(st.mp3Decoder, (drmp3_uint64)req, scratch);
        if (got == 0) return 0;
        if (st.channels == 1) {
            // Upmix mono in-place from back to front into interleaved stereo.
            for (int64_t i = (int64_t)got - 1; i >= 0; --i) {
                const int16_t s = scratch[i];
                scratch[i * 2] = s;
                scratch[i * 2 + 1] = s;
            }
        }
        return (int)got;
    }
    return 0;
}

static void closeStreamDecoder(StreamStore &st) {
    if (st.decoder) {
        stb_vorbis_close(st.decoder);
        st.decoder = nullptr;
    }
    if (st.mp3Decoder) {
        drmp3_uninit(st.mp3Decoder);
        delete st.mp3Decoder;
        st.mp3Decoder = nullptr;
    }
}

static size_t pickStreamSlotLocked() {
    for (size_t i = 1; i < kMaxStreamSlots; ++i)
        if (!hasStreamDecoder(g_streams[i]) && !g_streams[i].closing && g_streams[i].handle == 0)
            return i;
    return 0;
}

static size_t streamSlotLocked(int handle) {
    if (handle <= 0) return 0;
    for (size_t i = 1; i < kMaxStreamSlots; ++i)
        if (hasStreamDecoder(g_streams[i]) && !g_streams[i].closing && g_streams[i].handle == handle)
            return i;
    return 0;
}


size_t bufferSlotLocked(int handle) {
    if (handle <= 0) return 0;
    for (size_t i = 1; i < g_stores.size(); ++i)
        if (g_stores[i].handle == handle) return i;
    return 0;
}

uint64_t pcmBytesLocked() {
    uint64_t bytes = 0;
    for (const auto &store : g_stores)
        bytes += store.samples.size() * sizeof(int16_t);
    return bytes;
}

static constexpr uint64_t kUnownedPcmCacheBudget = 6ull << 20;
static constexpr uint64_t kMaxCacheableSeBytes = 1ull << 20;

uint64_t unownedPcmBytesLocked() {
    uint64_t bytes = 0;
    for (size_t i = 1; i < g_stores.size(); ++i) {
        const PcmStore &s = g_stores[i];
        const uint64_t b = s.samples.size() * sizeof(int16_t) + s.compressed.size();
        if (!s.owners && !s.refs && b > 0)
            bytes += b;
    }
    return bytes;
}

bool evictOldestUnownedLocked() {
    size_t victim = 0;
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    for (size_t i = 1; i < g_stores.size(); ++i) {
        const PcmStore &s = g_stores[i];
        const uint64_t b = s.samples.size() * sizeof(int16_t) + s.compressed.size();
        if (!s.owners && !s.refs && b > 0 && s.lastUse < oldest) {
            oldest = s.lastUse;
            victim = i;
        }
    }
    if (!victim) return false;
    g_stores[victim] = PcmStore{};
    return true;
}

void releaseUnusedStoreLocked(PcmStore &store) {
    if (store.owners || store.refs) return;
    const uint64_t bytes = store.samples.size() * sizeof(int16_t) + store.compressed.size();
    if (!store.sourceHash || bytes == 0 || bytes > kMaxCacheableSeBytes) {
        store = PcmStore{};
        return;
    }
    store.lastUse = ++g_opSeq;
    while (unownedPcmBytesLocked() > kUnownedPcmCacheBudget) {
        if (!evictOldestUnownedLocked()) break;
    }
}

// Empty slots can be reused, but external handles cannot alias a later buffer.
int admitBufferLocked(PcmStore &&store) {
    if (g_nextBufferHandle == std::numeric_limits<int>::max()) return 0;
    if (g_stores.empty()) g_stores.resize(1);
    size_t slot = 1;
    for (; slot < g_stores.size(); ++slot)
        if (!g_stores[slot].handle) break;
    if (slot == g_stores.size()) g_stores.emplace_back();
    store.handle = g_nextBufferHandle++;
    store.owners = 1;
    store.lastUse = ++g_opSeq;
    g_stores[slot] = std::move(store);
    return g_stores[slot].handle;
}

// Reservations cover output being decoded outside the mixer mutex.
struct PcmReservation {
    uint64_t bytes = 0;
    bool acquire(uint64_t requested) {
        std::lock_guard<std::mutex> lock(g_mutex);
        while (requested > kPcmBudget - (pcmBytesLocked() + g_pendingPcmBytes)) {
            if (!evictOldestUnownedLocked()) return false;
        }
        bytes = requested;
        g_pendingPcmBytes += bytes;
        return true;
    }
    void consumeLocked() {
        g_pendingPcmBytes -= bytes;
        bytes = 0;
    }
    ~PcmReservation() {
        if (bytes) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_pendingPcmBytes -= bytes;
        }
    }
};

// Decode with fixed staging; check the output before allocating whole-track PCM.
bool decodeOgg(const uint8_t *data, size_t size, PcmStore &out,
               PcmReservation &reservation) {
    if (size > (size_t)std::numeric_limits<int>::max()) return false;
    int error = 0;
    std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> decoder(
        stb_vorbis_open_memory(data, (int)size, &error, nullptr), stb_vorbis_close);
    if (!decoder) return false;
    const auto info = stb_vorbis_get_info(decoder.get());
    const uint64_t frames = stb_vorbis_stream_length_in_samples(decoder.get());
    if (!frames || !info.sample_rate || info.channels < 1 || info.channels > 8)
        return false;
    const uint64_t outFrames = (frames * kSampleRate + info.sample_rate - 1) /
                              info.sample_rate;
    if (!reservation.acquire(outFrames * kChannels * sizeof(int16_t))) {
        alogf("[audio] PCM budget exceeded: requested=%llu\n",
              (unsigned long long)(outFrames * kChannels * sizeof(int16_t)));
        return false;
    }
    if (!stb_vorbis_seek_start(decoder.get())) return false;
    out.samples.resize((size_t)outFrames * kChannels);
    short staging[1024 * kChannels];
    int cursor = 0, count = 0;
    auto nextFrame = [&](short *frame) {
        if (cursor == count) {
            count = stb_vorbis_get_samples_short_interleaved(
                decoder.get(), kChannels, staging, 1024 * kChannels);
            cursor = 0;
            if (count <= 0) return false;
        }
        frame[0] = staging[cursor * kChannels];
        frame[1] = staging[cursor * kChannels + 1];
        ++cursor;
        return true;
    };
    short current[2], next[2];
    if (!nextFrame(current)) return false;
    if (frames > 1) { if (!nextFrame(next)) return false; }
    else { next[0] = current[0]; next[1] = current[1]; }
    uint64_t sourceIndex = 0;
    for (uint64_t i = 0; i < outFrames; ++i) {
        const uint64_t source = i * info.sample_rate;
        const uint64_t index = source / kSampleRate;
        while (sourceIndex < index) {
            current[0] = next[0]; current[1] = next[1];
            ++sourceIndex;
            if (sourceIndex + 1 < frames) {
                if (!nextFrame(next)) return false;
            } else { next[0] = current[0]; next[1] = current[1]; }
        }
        const double fraction = (double)(source % kSampleRate) / kSampleRate;
        for (int ch = 0; ch < kChannels; ++ch)
            out.samples[(size_t)i * kChannels + ch] =
                (int16_t)(current[ch] + (next[ch] - current[ch]) * fraction);
    }
    logf("[audio] decoded %u frames @%uHz %dch -> %u frames @%dHz\n",
         (unsigned)frames, info.sample_rate, info.channels,
         (unsigned)outFrames, kSampleRate);
    return true;
}

bool decodeMp3(const uint8_t *data, size_t size, PcmStore &out,
               PcmReservation &reservation) {
    // Heap-allocate drmp3 (~25 KB) so worker pthreads never blow their stack.
    std::unique_ptr<drmp3> mp3(new (std::nothrow) drmp3{});
    if (!mp3 || !drmp3_init_memory(mp3.get(), data, size, nullptr)) return false;
    struct Mp3Guard { drmp3 *m; ~Mp3Guard() { drmp3_uninit(m); } } guard{mp3.get()};

    const uint32_t sr = mp3->sampleRate;
    const uint32_t ch = mp3->channels;
    const uint64_t frames = (uint64_t)drmp3_get_pcm_frame_count(mp3.get());
    if (!frames || !sr || ch < 1 || ch > 2) return false;
    const uint64_t outFrames = (frames * kSampleRate + sr - 1) / sr;
    if (!reservation.acquire(outFrames * kChannels * sizeof(int16_t))) {
        alogf("[audio] MP3 PCM budget exceeded: requested=%llu\n",
              (unsigned long long)(outFrames * kChannels * sizeof(int16_t)));
        return false;
    }
    if (!drmp3_seek_to_pcm_frame(mp3.get(), 0)) return false;
    out.samples.resize((size_t)outFrames * kChannels);
    int16_t staging[1024 * kChannels];
    int cursor = 0, count = 0;
    auto nextFrame = [&](int16_t *frame) {
        if (cursor == count) {
            const drmp3_uint64 got = drmp3_read_pcm_frames_s16(mp3.get(), 1024, staging);
            count = (int)got;
            cursor = 0;
            if (count <= 0) return false;
        }
        if (ch == 1) {
            frame[0] = frame[1] = staging[cursor];
        } else {
            frame[0] = staging[cursor * 2];
            frame[1] = staging[cursor * 2 + 1];
        }
        ++cursor;
        return true;
    };
    int16_t current[2], next[2];
    if (!nextFrame(current)) return false;
    if (frames > 1) { if (!nextFrame(next)) { next[0] = current[0]; next[1] = current[1]; } }
    else { next[0] = current[0]; next[1] = current[1]; }
    uint64_t sourceIndex = 0;
    for (uint64_t i = 0; i < outFrames; ++i) {
        const uint64_t source = i * sr;
        const uint64_t index = source / kSampleRate;
        while (sourceIndex < index) {
            current[0] = next[0]; current[1] = next[1];
            ++sourceIndex;
            if (sourceIndex + 1 < frames) {
                if (!nextFrame(next)) { next[0] = current[0]; next[1] = current[1]; }
            } else { next[0] = current[0]; next[1] = current[1]; }
        }
        const double fraction = (double)(source % kSampleRate) / kSampleRate;
        for (int c = 0; c < kChannels; ++c)
            out.samples[(size_t)i * kChannels + c] =
                (int16_t)(current[c] + (next[c] - current[c]) * fraction);
    }
    logf("[audio] decoded MP3 %u frames @%uHz %uch -> %u frames @%dHz\n",
         (unsigned)frames, sr, ch, (unsigned)outFrames, kSampleRate);
    return true;
}

bool probeCompressedAudio(const uint8_t *data, size_t size, float &outDurationSec) {
    outDurationSec = 0.0f;
    if (!data || !size) return false;
    if (size <= (size_t)std::numeric_limits<int>::max()) {
        int err = 0;
        if (stb_vorbis *v = stb_vorbis_open_memory(data, (int)size, &err, nullptr)) {
            const stb_vorbis_info info = stb_vorbis_get_info(v);
            const uint64_t frames = stb_vorbis_stream_length_in_samples(v);
            stb_vorbis_close(v);
            if (frames > 0 && info.sample_rate > 0) {
                outDurationSec = (float)((double)frames / (double)info.sample_rate);
                return true;
            }
        }
    }
    std::unique_ptr<drmp3> mp3(new (std::nothrow) drmp3{});
    if (mp3 && drmp3_init_memory(mp3.get(), data, size, nullptr)) {
        const uint32_t sr = mp3->sampleRate;
        const uint64_t frames = (uint64_t)drmp3_get_pcm_frame_count(mp3.get());
        drmp3_uninit(mp3.get());
        if (frames > 0 && sr > 0) {
            outDurationSec = (float)((double)frames / (double)sr);
            return true;
        }
    }
    return false;
}


// Voices retain samples independently of the JavaScript AudioBuffer owner.
size_t voiceSlotLocked(int handle) {
    if (handle <= 0) return 0;
    for (size_t i = 1; i < g_voices.size(); ++i) {
        if (g_voices[i].store > 0 && g_voices[i].handle == handle) return i;
    }
    return 0;
}

void releaseVoiceSlotLocked(size_t slot) {
    if (slot == 0 || slot >= g_voices.size()) return;
    Voice &v = g_voices[slot];
    if (v.store > 0 && v.store < (int)g_stores.size()) {
        PcmStore &store = g_stores[v.store];
        if (store.refs > 0) --store.refs;
        releaseUnusedStoreLocked(store);
    }
    v = Voice{};
}

void releaseVoiceLocked(int handle) {
    const size_t slot = voiceSlotLocked(handle);
    if (slot) releaseVoiceSlotLocked(slot);
}

void mixCallback(int16_t *out, int frames) {
    std::memset(out, 0, sizeof(int16_t) * frames * kChannels);
    if (g_paused.load(std::memory_order_relaxed))
        return;

    // 1. Short effects / predecoded PCM voices (brief g_mutex, zero I/O).
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (size_t vi = 1; vi < g_voices.size(); vi++) {
            Voice &v = g_voices[vi];
            if (!v.playing || v.store <= 0) continue;
            if (v.store >= (int)g_stores.size()) continue;
            PcmStore &store = g_stores[v.store];
            const size_t total = store.samples.size() / kChannels;
            if (total == 0) continue;

            for (int i = 0; i < frames; i++) {
                if (v.pos >= total) {
                    if (!v.loop) {
                        releaseVoiceSlotLocked(vi);
                        break;
                    }
                    v.pos = 0;
                }
                const int16_t *src = &store.samples[v.pos * kChannels];
                int32_t l = out[i * kChannels] + (int32_t)(src[0] * v.volume);
                int32_t r = out[i * kChannels + 1] + (int32_t)(src[1] * v.volume);
                if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
                if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
                out[i * kChannels] = (int16_t)l;
                out[i * kChannels + 1] = (int16_t)r;
                v.pos++;
            }
        }
    }

    // 2. Long-form BGM/BGS/ME streams: completely lock-free read from the
    // per-slot SPSC ring buffers filled by streamDecodeThread(). Zero mutexes,
    // zero SD card I/O, zero stb_vorbis calls on the real-time audio thread.
    for (size_t si = 1; si < kMaxStreamSlots; ++si) {
        StreamRing &r = g_streamRings[si];
        if (!r.playing.load(std::memory_order_acquire)) continue;
        const int16_t *pcm = r.pcm;
        const int sr = r.sampleRate.load(std::memory_order_relaxed);
        if (!pcm || sr <= 0) continue;

        MixerStreamState &ms = g_mixerStreams[si];
        const uint32_t gen = r.generation.load(std::memory_order_acquire);
        if (gen != ms.generation) {
            ms.generation = gen;
            ms.frac = 0.0;
            ms.playbackFrame = (double)r.seekOriginFrame.load(std::memory_order_relaxed);
        }

        const float vol = r.volume.load(std::memory_order_relaxed);
        const bool loop = r.loop.load(std::memory_order_relaxed) != 0;
        const float rateF = r.rate.load(std::memory_order_relaxed);
        const double rate = (rateF > 0.1f && rateF < 4.0f) ? (double)rateF : 1.0;
        const double step = (double)sr * rate / (double)kSampleRate;
        const uint32_t totalF = r.totalFrames.load(std::memory_order_relaxed);
        const uint32_t loopStart = r.loopStartFrame.load(std::memory_order_relaxed);
        const uint32_t loopEnd = r.loopEndFrame.load(std::memory_order_relaxed);
        const uint64_t logicalEnd = loopEnd ? (uint64_t)loopEnd : (uint64_t)totalF;

        uint32_t rd = r.readPos.load(std::memory_order_relaxed);
        const uint32_t wr = r.writePos.load(std::memory_order_acquire);
        const bool eof = r.eof.load(std::memory_order_acquire) != 0;
        // Re-check generation after reading writePos in case a concurrent seek
        // reset the ring mid-snapshot.
        if (r.generation.load(std::memory_order_acquire) != gen) continue;

        int produced = 0;
        while (produced < frames) {
            const uint32_t avail = wr - rd;
            if (avail == 0) break;
            if (avail == 1 && !eof) break;

            const size_t idx0 = (size_t)(rd & kStreamRingMask) * kChannels;
            const size_t idx1 = (avail > 1)
                ? (size_t)((rd + 1u) & kStreamRingMask) * kChannels
                : idx0;
            const double frac = ms.frac;
            const int16_t l0 = pcm[idx0];
            const int16_t r0 = pcm[idx0 + 1];
            const int16_t l1 = pcm[idx1];
            const int16_t r1 = pcm[idx1 + 1];
            const double sl = l0 + (l1 - l0) * frac;
            const double srSample = r0 + (r1 - r0) * frac;

            int32_t l = out[produced * kChannels] + (int32_t)(sl * vol);
            int32_t rOut = out[produced * kChannels + 1] + (int32_t)(srSample * vol);
            if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
            if (rOut > 32767) rOut = 32767; else if (rOut < -32768) rOut = -32768;
            out[produced * kChannels] = (int16_t)l;
            out[produced * kChannels + 1] = (int16_t)rOut;

            ++produced;
            ms.frac += step;
            ms.playbackFrame += step;
            if (ms.frac >= 1.0) {
                const uint32_t adv = (uint32_t)ms.frac;
                rd += adv;
                ms.frac -= (double)adv;
                if (rd > wr) rd = wr;
            }
            if (logicalEnd > 0 && ms.playbackFrame >= (double)logicalEnd) {
                if (loop) {
                    const double over = ms.playbackFrame - (double)logicalEnd;
                    ms.playbackFrame = (double)loopStart + over;
                } else {
                    ms.playbackFrame = (double)logicalEnd;
                }
            }
        }

        // Only commit readPos if no concurrent seek bumped generation.
        if (r.generation.load(std::memory_order_acquire) == gen) {
            r.readPos.store(rd, std::memory_order_release);
            r.playbackFrame.store(
                (uint32_t)(ms.playbackFrame > 0.0 ? ms.playbackFrame : 0.0),
                std::memory_order_relaxed);
            if (produced < frames) {
                if (eof && (wr - rd) == 0) {
                    r.playing.store(0u, std::memory_order_relaxed);
                    r.mixerFinished.store(1u, std::memory_order_release);
                } else if (!eof) {
                    g_streamUnderruns.fetch_add(1u, std::memory_order_relaxed);
                }
            }
        }
    }

    const float gain = g_masterGain.load(std::memory_order_relaxed);
    if (gain > 1.001f || gain < 0.999f) {
        const size_t totalSamples = (size_t)frames * kChannels;
        for (size_t i = 0; i < totalSamples; ++i) {
            int32_t v = (int32_t)(out[i] * gain);
            if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
            out[i] = (int16_t)v;
        }
    }
}

// Decode up to `maxFrames` from `st` into `ring`, handling loop wraparound.
// Caller must hold `st.decMu`.
static uint32_t decodeStreamChunk(StreamStore &st, StreamRing &ring,
                                  int16_t *scratch, uint32_t maxFrames) {
    if (!hasStreamDecoder(st) || !ring.pcm || maxFrames == 0) return 0;
    uint32_t wr = ring.writePos.load(std::memory_order_relaxed);
    const uint32_t rd = ring.readPos.load(std::memory_order_acquire);
    const uint32_t used = wr - rd;
    if (used >= kStreamRingFrames) return 0;
    uint32_t room = (uint32_t)(kStreamRingFrames - used);
    if (room > maxFrames) room = maxFrames;

    const bool loop = ring.loop.load(std::memory_order_relaxed) != 0;
    const uint64_t endFrame = st.loopEndFrame ? st.loopEndFrame : st.totalFrames;
    uint32_t pushed = 0;

    while (pushed < room) {
        if (st.closing) break;
        if (endFrame > 0 && st.decoderFrame >= endFrame) {
            if (loop) {
                const uint64_t seekTo =
                    st.loopStartFrame < st.totalFrames ? st.loopStartFrame : 0;
                if (!seekStreamDecoder(st, seekTo)) {
                    logf("[audio-stream] loop seek failed handle=%d frame=%llu\n",
                         st.handle, (unsigned long long)seekTo);
                    ring.eof.store(1u, std::memory_order_release);
                    break;
                }
                st.decoderFrame = seekTo;
            } else {
                ring.eof.store(1u, std::memory_order_release);
                break;
            }
        }

        uint32_t req = room - pushed;
        if (req > 2048u) req = 2048u;
        if (endFrame > st.decoderFrame) {
            const uint64_t untilEnd = endFrame - st.decoderFrame;
            if (untilEnd < (uint64_t)req) req = (uint32_t)untilEnd;
        }
        if (req == 0) continue;

        const int got = readStreamDecoder(st, scratch, req);
        if (got <= 0) {
            if (loop) {
                const uint64_t seekTo =
                    st.loopStartFrame < st.totalFrames ? st.loopStartFrame : 0;
                if (seekStreamDecoder(st, seekTo)) {
                    st.decoderFrame = seekTo;
                    continue;
                }
            }
            ring.eof.store(1u, std::memory_order_release);
            break;
        }

        // Write `got` stereo frames into circular `ring.pcm` in 1 or 2 memcpys.
        const uint32_t pos = wr & (uint32_t)kStreamRingMask;
        const uint32_t first = std::min<uint32_t>((uint32_t)got,
                                                  (uint32_t)kStreamRingFrames - pos);
        std::memcpy(ring.pcm + (size_t)pos * kChannels,
                    scratch, (size_t)first * kChannels * sizeof(int16_t));
        const uint32_t second = (uint32_t)got - first;
        if (second > 0) {
            std::memcpy(ring.pcm,
                        scratch + (size_t)first * kChannels,
                        (size_t)second * kChannels * sizeof(int16_t));
        }
        wr += (uint32_t)got;
        pushed += (uint32_t)got;
        st.decoderFrame += (uint64_t)got;
        ring.writePos.store(wr, std::memory_order_release);
    }
    return pushed;
}

static void streamDecodeThread() {
    // Pin to Core 2 so high-priority OGG streaming never preempts Core 0's V8
    // game frame. Priority 140 stays below real-time mixer (120) on Core 2.
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 140);
    std::vector<int16_t> scratch(2048 * kChannels);
    logf("[audio-stream] background decoder thread up (ring=%u frames)\n",
         (unsigned)kStreamRingFrames);

    while (g_running.load(std::memory_order_acquire)) {
        bool didWork = false;
        bool anyActive = false;

        for (size_t si = 1; si < kMaxStreamSlots; ++si) {
            bool doSeek = false;
            bool isActive = false;
            uint64_t seekFrame = 0;
            uint32_t seekEpoch = 0;
            {
                std::lock_guard<VitaLwMutex> lk(g_streamCtrlMutex);
                StreamStore &st = g_streams[si];
                if (!hasStreamDecoder(st) || st.closing) continue;
                isActive = st.active;
                if (isActive) anyActive = true;
                if (st.seekPending) {
                    doSeek = true;
                    seekFrame = st.seekFrame;
                    seekEpoch = st.seekEpoch;
                    st.seekPending = false;
                }
            }
            if (!doSeek && !isActive) continue;

            StreamStore &st = g_streams[si];
            StreamRing &ring = g_streamRings[si];
            std::unique_lock<VitaAtomicMutex> dlk(st.decMu);
            if (st.closing || !hasStreamDecoder(st)) continue;

            if (doSeek) {
                ring.playing.store(0u, std::memory_order_release);
                if (!seekStreamDecoder(st, seekFrame)) {
                    seekStreamDecoder(st, 0);
                    seekFrame = 0;
                }
                st.decoderFrame = seekFrame;
                ring.readPos.store(0u, std::memory_order_relaxed);
                ring.writePos.store(0u, std::memory_order_relaxed);
                ring.eof.store(0u, std::memory_order_relaxed);
                ring.mixerFinished.store(0u, std::memory_order_relaxed);
                ring.seekOriginFrame.store((uint32_t)seekFrame, std::memory_order_relaxed);
                ring.playbackFrame.store((uint32_t)seekFrame, std::memory_order_relaxed);
                ring.generation.fetch_add(1u, std::memory_order_release);

                bool stillActive = false;
                {
                    std::lock_guard<VitaLwMutex> lk(g_streamCtrlMutex);
                    stillActive = !st.closing && st.active && st.seekEpoch == seekEpoch;
                }
                if (stillActive) {
                    decodeStreamChunk(st, ring, scratch.data(),
                                      (uint32_t)kStreamPrefillFrames);
                    std::lock_guard<VitaLwMutex> lk(g_streamCtrlMutex);
                    if (!st.closing && st.active && st.seekEpoch == seekEpoch) {
                        ring.playing.store(1u, std::memory_order_release);
                    }
                }
                didWork = true;
                continue;
            }

            if (ring.eof.load(std::memory_order_relaxed)) continue;
            const uint32_t wr = ring.writePos.load(std::memory_order_relaxed);
            const uint32_t rd = ring.readPos.load(std::memory_order_acquire);
            const uint32_t used = wr - rd;
            const uint32_t room = (uint32_t)kStreamRingFrames - used;
            if (room >= 2048u || (used < 8192u && room >= 512u)) {
                const uint32_t chunk = (used < 8192u) ? 4096u : 2048u;
                if (decodeStreamChunk(st, ring, scratch.data(), chunk) > 0)
                    didWork = true;
                // Re-enable playback if resumed after pause without pending seek.
                if (!ring.playing.load(std::memory_order_relaxed)) {
                    std::lock_guard<VitaLwMutex> lk(g_streamCtrlMutex);
                    if (!st.closing && st.active && !st.seekPending)
                        ring.playing.store(1u, std::memory_order_release);
                }
            }
        }

        if (!didWork) {
            if (!g_running.load(std::memory_order_acquire)) break;
            if (g_streamWakeSema < 0) {
                sceKernelDelayThread(8000);
            } else if (anyActive) {
                SceUInt timeoutUs = 8000;
                sceKernelWaitSema(g_streamWakeSema, 1, &timeoutUs);
            } else {
                sceKernelWaitSema(g_streamWakeSema, 1, nullptr);
            }
        }
    }
}

static void *streamDecodeThreadEntry(void *) {
    streamDecodeThread();
    return nullptr;
}

void mixerThread() {
    // Pin real-time audio mixer to Core 2 at priority 120 so it never starves
    // sceAudioOutOutput() AND never preempts Core 0's V8 game thread.
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(0, 120);
    std::vector<int16_t> buffer(kGrainSamples * kChannels);
    std::vector<int16_t> moviePcm;
    bool movieMode = false;
    int configuredRate = kSampleRate;
    int configuredChannels = kChannels;
    int configuredFrames = kGrainSamples;
    unsigned long movieChunks = 0;

    mixerTraceLogf("[audio] mixer thread up (BGM port %d, %dHz, grain %d)\n",
         g_port, kSampleRate, kGrainSamples);

    while (g_running.load()) {
        const uint64_t t0 = sceKernelGetProcessTimeWide();

        // SceAvPlayer decodes AAC but does not push it to our application's
        // output port. Drain its PCM here so movie audio uses the same BGM port
        // already proven clean on physical hardware. While a movie is active,
        // normal WebAudio voices are frozen along with the RPG Maker scene.
        if (vita_video::isPlaying()) {
            int movieRate = 0;
            int movieChannels = 0;
            if (vita_video::copyAudioFrame(moviePcm, movieRate, movieChannels)) {
                const int movieFrames =
                    movieChannels > 0 ? (int)(moviePcm.size() / movieChannels) : 0;
                if (movieFrames > 0 &&
                    (movieChannels == 1 || movieChannels == 2) &&
                    movieRate > 0) {
                    if (!movieMode ||
                        configuredRate != movieRate ||
                        configuredChannels != movieChannels ||
                        configuredFrames != movieFrames) {
                        if (movieFrames < SCE_AUDIO_MIN_LEN ||
                            movieFrames > SCE_AUDIO_MAX_LEN ||
                            (movieFrames % 64) != 0) {
                            mixerTraceLogf("[video-audio] reject output grain frames=%d "
                                 "rate=%d ch=%d samples=%u\n",
                                 movieFrames, movieRate, movieChannels,
                                 (unsigned)moviePcm.size());
                            sceKernelDelayThread(1000);
                            continue;
                        }
                        const SceAudioOutMode mode = movieChannels == 1
                            ? SCE_AUDIO_OUT_MODE_MONO
                            : SCE_AUDIO_OUT_MODE_STEREO;
                        const int cfgRc = sceAudioOutSetConfig(
                            g_port, (SceSize)movieFrames, movieRate, mode);
                        mixerTraceLogf("[video-audio] config frames=%d rate=%d ch=%d rc=%d\n",
                             movieFrames, movieRate, movieChannels, cfgRc);
                        if (cfgRc >= 0) {
                            configuredRate = movieRate;
                            configuredChannels = movieChannels;
                            configuredFrames = movieFrames;
                            movieMode = true;
                        } else {
                            g_outputErrors.fetch_add(1);
                        }
                    }

                    if (movieMode) {
                        int peakSample = 0;
                        for (int16_t sample : moviePcm) {
                            const int v = sample < 0 ? -(int)sample : (int)sample;
                            if (v > peakSample) peakSample = v;
                        }
                        g_lastPeakSample.store(peakSample);
                        const int outRc =
                            sceAudioOutOutput(g_port, moviePcm.data());
                        g_lastOutputResult.store(outRc);
                        if (outRc < 0) g_outputErrors.fetch_add(1);

                        ++movieChunks;
                        if (movieChunks <= 3 || (movieChunks % 128u) == 0u) {
                            mixerTraceLogf("[video-audio] chunk=%lu frames=%d rate=%d ch=%d "
                                 "peak=%d out_rc=%d\n",
                                 movieChunks, movieFrames, movieRate,
                                 movieChannels, peakSample, outRc);
                        }

                        const uint64_t us =
                            sceKernelGetProcessTimeWide() - t0;
                        const unsigned long peak = g_peakUs.load();
                        if (us > peak) g_peakUs.store((unsigned long)us);
                        g_mixCount.fetch_add(1);
                        continue;
                    }
                }
            }

            // AAC frames are delivered asynchronously. Do not mix the game's
            // BGM into a movie gap; wait briefly and ask AVPlayer again.
            sceKernelDelayThread(1000);
            continue;
        }

        if (movieMode) {
            const int cfgRc = sceAudioOutSetConfig(
                g_port, kGrainSamples, kSampleRate, SCE_AUDIO_OUT_MODE_STEREO);
            mixerTraceLogf("[video-audio] restore game config frames=%d rate=%d ch=2 rc=%d chunks=%lu\n",
                 kGrainSamples, kSampleRate, cfgRc, movieChunks);
            configuredRate = kSampleRate;
            configuredChannels = kChannels;
            configuredFrames = kGrainSamples;
            movieMode = false;
            movieChunks = 0;
            if (cfgRc < 0) g_outputErrors.fetch_add(1);
        }

        const uint64_t mixT0 = sceKernelGetProcessTimeWide();
        mixCallback(buffer.data(), kGrainSamples);
        const unsigned long mixUs = (unsigned long)(sceKernelGetProcessTimeWide() - mixT0);
        if (mixUs > g_mixPeakUs.load(std::memory_order_relaxed))
            g_mixPeakUs.store(mixUs, std::memory_order_relaxed);
        if (mixUs > g_winMixPeakUs.load(std::memory_order_relaxed))
            g_winMixPeakUs.store(mixUs, std::memory_order_relaxed);

        int peakSample = 0;
        for (size_t i = 0; i < buffer.size(); ++i) {
            const int v = buffer[i] < 0 ? -(int)buffer[i] : (int)buffer[i];
            if (v > peakSample) peakSample = v;
        }
        g_lastPeakSample.store(peakSample);

        const int outRc = sceAudioOutOutput(g_port, buffer.data()); // blocking
        g_lastOutputResult.store(outRc);
        if (outRc < 0) g_outputErrors.fetch_add(1);

        const uint64_t us = sceKernelGetProcessTimeWide() - t0;
        const unsigned long peak = g_peakUs.load();
        if (us > peak) g_peakUs.store((unsigned long)us);
        g_mixCount.fetch_add(1);
        const unsigned long mc = g_mixCount.load();
        if (g_traceMixer && (mc % 256u) == 0u) {   // mixer stats every ~6s
            const Diagnostics d = diagnostics();
            g_winMixPeakUs.store(0u, std::memory_order_relaxed);
            mixerTraceLogf("[audio] mixer stats mixes=%lu peak_us=%lu mix_peak_us=%lu "
                 "win_mix_us=%lu underruns=%lu active=%u pcm=%.1fMB streams=%u "
                 "sample_peak=%d out_rc=%d errors=%lu rest=%d adopt=%d\n",
                 d.mixCount, d.peakUs, d.mixPeakUs, d.winMixPeakUs,
                 d.streamUnderruns, d.activeVoices,
                 d.pcmBytes / (1024.0 * 1024.0), d.activeStreams, d.lastPeakSample,
                 d.lastOutputResult, d.outputErrors, d.restSamples, d.bgmAdopt);
        }
    }
}

void *mixerThreadEntry(void *) {
    mixerThread();
    return nullptr;
}

int newVoiceLocked() {
    if (g_voices.size() <= 1) g_voices.resize(kMaxVoices);
    for (size_t i = 1; i < g_voices.size(); i++) {
        if (g_voices[i].store == 0) return (int)i;
    }
    // Voice stealing: evict the oldest non-looping active SE voice so rapid
    // sound-effect bursts never silently drop new sounds.
    size_t victim = 0;
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    for (size_t i = 1; i < g_voices.size(); i++) {
        if (!g_voices[i].loop && g_voices[i].startSeq < oldest) {
            oldest = g_voices[i].startSeq;
            victim = i;
        }
    }
    if (victim) {
        releaseVoiceSlotLocked(victim);
        return (int)victim;
    }
    return 0;
}

} // namespace

void setPaused(bool paused) {
    g_paused.store(paused, std::memory_order_relaxed);
}

void setMasterGain(float gain) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 4.0f) gain = 4.0f;
    g_masterGain.store(gain, std::memory_order_relaxed);
}

bool init() {
    if (g_port >= 0 && g_mixerStarted) return true;

    logf("[audio-init] begin port=%d mixer=%d\n",
         g_port, g_mixerStarted ? 1 : 0);

    if (g_port < 0) {
        g_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, kGrainSamples,
                                     kSampleRate, SCE_AUDIO_OUT_MODE_STEREO);
        logf("[audio-init] open BGM rc=%d\n", g_port);
        if (g_port < 0) {
            logf("[audio] sceAudioOutOpenPort(BGM) failed: %#x\n", g_port);
            return false;
        }
    }

    int volumes[2] = { SCE_AUDIO_OUT_MAX_VOL, SCE_AUDIO_OUT_MAX_VOL };
    const int volumeRc = sceAudioOutSetVolume(
        g_port,
        (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH |
                                 SCE_AUDIO_VOLUME_FLAG_R_CH),
        volumes);
    // Enable Vita's standard speaker ALC (MODE1) so quiet ambient layers
    // (-29 to -36 dB RMS horror tracks) remain audible on the Vita's speakers
    // rather than dropping below the speaker floor when ALC is forced OFF.
    const int alcRc = sceAudioOutSetAlcMode(SCE_AUDIO_ALC_MODE1);
    logf("[audio-init] volume rc=%d alc rc=%d adopt=%d\n",
         volumeRc, alcRc, sceAudioOutGetAdopt(SCE_AUDIO_OUT_PORT_TYPE_BGM));

    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_voices.size() < kMaxVoices) g_voices.resize(kMaxVoices);
        if (g_stores.empty()) g_stores.resize(1);
    } catch (...) {
        logf("[audio-init] container allocation threw; output disabled\n");
        sceAudioOutReleasePort(g_port);
        g_port = -1;
        return false;
    }

    g_traceMixer = host::fileExists("ux0:/data/audio_mixer_trace.flag");
    g_streamCtrlMutex.ensure("aud_ctrl_mu");
    if (g_streamWakeSema < 0)
        g_streamWakeSema = sceKernelCreateSema("aud_dec_sem", 0, 0, 16, nullptr);
    g_running.store(true, std::memory_order_release);
    pthread_attr_t audioAttr;
    pthread_attr_init(&audioAttr);
    pthread_attr_setstacksize(&audioAttr, 256 * 1024);
    if (!g_streamDecodeStarted) {
        const int decRc = pthread_create(&g_streamDecodeThread, &audioAttr,
                                         streamDecodeThreadEntry, nullptr);
        if (decRc == 0) {
            pthread_detach(g_streamDecodeThread);
            g_streamDecodeStarted = true;
        } else {
            logf("[audio-init] stream decoder thread create failed rc=%d\n", decRc);
        }
    }
    logf("[audio-init] pthread_create begin\n");
    const int threadRc = pthread_create(&g_mixerThread, &audioAttr,
                                        mixerThreadEntry, nullptr);
    pthread_attr_destroy(&audioAttr);
    logf("[audio-init] pthread_create rc=%d\n", threadRc);
    if (threadRc != 0) {
        g_running.store(false);
        wakeStreamDecoder();
        sceAudioOutReleasePort(g_port);
        g_port = -1;
        return false;
    }
    g_mixerStarted = true;

    const int detachRc = pthread_detach(g_mixerThread);
    logf("[audio-init] pthread_detach rc=%d\n", detachRc);
    logf("[audio] output open on BGM port %d volume_rc=%d alc_rc=%d adopt=%d\n",
         g_port, volumeRc, alcRc,
         sceAudioOutGetAdopt(SCE_AUDIO_OUT_PORT_TYPE_BGM));
    return true;
}

// Admission includes in-progress decodes and never evicts live owners or voices.
int createEmptyBuffer(int channels, int length, int sampleRate) {
    if (length <= 0 || channels < 1 || channels > 2 || sampleRate <= 0) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    const uint64_t bytes = (uint64_t)length * kChannels * sizeof(int16_t);
    if (bytes > kPcmBudget - pcmBytesLocked() - g_pendingPcmBytes) return 0;
    try {
        PcmStore store;
        store.samples.assign((size_t)length * kChannels, 0);
        return admitBufferLocked(std::move(store));
    } catch (...) { return 0; }
}

void setChannelFloat(int id, int channel, const float *data, int count) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = bufferSlotLocked(id);
    if (!slot || !data || count <= 0) return;
    PcmStore &st = g_stores[slot];
    st.lastUse = ++g_opSeq;
    if ((size_t)count > st.samples.size() / kChannels) return;
    st.sourceHash = 0;
    st.sourceBytes = 0;
    const int ch = (channel <= 0) ? 0 : 1;
    for (int i = 0; i < count; i++) {
        float v = data[i];
        if (v > 1.0f) v = 1.0f;
        if (v < -1.0f) v = -1.0f;
        st.samples[(size_t)i * kChannels + ch] = (int16_t)(v * 32767.0f);
    }
}

int bufferChannels(int id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return bufferSlotLocked(id) ? kChannels : 0;
}
int bufferLength(int id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = bufferSlotLocked(id);
    return slot ? (int)(g_stores[slot].samples.size() / kChannels) : 0;
}
int bufferSampleRate(int id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return bufferSlotLocked(id) ? kSampleRate : 0;
}

// FNV-1a over *compressed* Ogg bytes: deterministic, no decoder allocation.
// Size plus 64-bit hash prevents false reuse of different sounds in practice.
static uint64_t fingerprintOgg(const uint8_t *data, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; i++) {
        h ^= data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

// decodeAudioData() is invoked for the *same* .ogg_ assets on each map load.
// Stores are immutable after decode, and each playback uses a separate Voice
// cursor. Share PCM by compressed-source fingerprint rather than repeatedly
// expanding identical files; never evict an active voice or invalidate JS IDs.
// Every successful deduplication acquires a separate AudioBuffer owner.
static int findBufferLocked(uint64_t hash, size_t size) {
    for (size_t i = 1; i < g_stores.size(); ++i) {
        PcmStore &store = g_stores[i];
        if (!store.samples.empty() && store.sourceHash == hash &&
            store.sourceBytes == size) {
            if (store.owners == std::numeric_limits<int>::max()) return 0;
            ++store.owners;
            store.lastUse = ++g_opSeq;
            alogf("[audio] pcm-reuse buffer=%d compressed=%uB pcm=%uKB\n",
                  store.handle, (unsigned)size,
                  (unsigned)(store.samples.size() * sizeof(int16_t) / 1024));
            return store.handle;
        }
    }
    return 0;
}

int findCachedBuffer(const uint8_t *data, size_t size) {
    if (!data || !size) return 0;
    const uint64_t hash = fingerprintOgg(data, size);
    std::lock_guard<std::mutex> lock(g_mutex);
    return findBufferLocked(hash, size);
}

int createBuffer(const uint8_t *data, size_t size) {
    if (!data || !size) return 0;
    const uint64_t hash = fingerprintOgg(data, size);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const int cached = findBufferLocked(hash, size);
        if (cached) return cached;
    }
    PcmReservation reservation;
    try {
        PcmStore store;
        if (size > kSeStreamThresholdBytes) {
            float durSec = 0.0f;
            if (probeCompressedAudio(data, size, durSec)) {
                store.compressed.assign(data, data + size);
                store.streamDurationSec = durSec;
                store.sourceHash = hash;
                store.sourceBytes = size;
                std::lock_guard<std::mutex> lock(g_mutex);
                const int cached = findBufferLocked(hash, size);
                if (cached) return cached;
                const int handle = admitBufferLocked(std::move(store));
                logf("[audio] large SE (%uKB, %.2fs) registered for memory streaming -> buf %d\n",
                     (unsigned)(size >> 10), durSec, handle);
                return handle;
            }
        }
        if (!decodeOgg(data, size, store, reservation) &&
            !decodeMp3(data, size, store, reservation))
            return 0;
        store.sourceHash = hash;
        store.sourceBytes = size;
        std::lock_guard<std::mutex> lock(g_mutex);
        const int cached = findBufferLocked(hash, size);
        if (cached) return cached;
        const int handle = admitBufferLocked(std::move(store));
        reservation.consumeLocked();
        return handle;
    } catch (...) { return 0; }
}

// Shared admission for file and memory streams. Takes ownership of decoder
// (and of memory, which must hold the bytes the decoder reads from).
static int admitStream(stb_vorbis *decoder, const std::string &path,
                             const std::string &prepared,
                             std::vector<uint8_t> &&memory, size_t sourceBytes,
                             StreamInfo *outInfo) {

    std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> decoderOwner(
        decoder, stb_vorbis_close);
    const stb_vorbis_info info = stb_vorbis_get_info(decoder);
    const uint64_t totalFrames = stb_vorbis_stream_length_in_samples(decoder);
    const double duration = info.sample_rate > 0
        ? (double)totalFrames / (double)info.sample_rate : 0.0;
    uint64_t loopStart = 0;
    uint64_t loopLength = 0;
    const stb_vorbis_comment comments = stb_vorbis_get_comment(decoder);
    for (int i = 0; i < comments.comment_list_length; ++i) {
        const char *comment = comments.comment_list[i];
        const uint64_t start = parseLoopComment(comment, "LOOPSTART");
        const uint64_t length = parseLoopComment(comment, "LOOPLENGTH");
        if (start) loopStart = start;
        if (length) loopLength = length;
    }
    if (loopStart >= totalFrames) loopStart = 0;
    if (loopLength > totalFrames - loopStart) loopLength = 0;
    const uint64_t loopEnd =
        loopLength ? loopStart + loopLength : totalFrames;

    std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
    const size_t slot = pickStreamSlotLocked();
    if (!slot || g_nextStreamHandle == std::numeric_limits<int>::max()) {
        logf("[audio-stream] no free stream slots path=%s\n", path.c_str());
        return 0;
    }

    StreamRing &ring = g_streamRings[slot];
    if (!ring.pcm) {
        ring.pcm = new (std::nothrow) int16_t[kStreamRingFrames * kChannels];
        if (!ring.pcm) {
            logf("[audio-stream] ring buffer alloc failed path=%s\n", path.c_str());
            return 0;
        }
    }

    StreamStore &st = g_streams[slot];
    const int newHandle = g_nextStreamHandle++;
    st.handle = newHandle;
    st.decoder = decoder;
    st.sourcePath = path;
    st.preparedPath = prepared;
    st.memory = std::move(memory);
    st.sampleRate = (int)info.sample_rate;
    st.channels = info.channels;
    st.totalFrames = totalFrames;
    st.decoderFrame = 0;
    st.loopStartFrame = loopStart;
    st.loopEndFrame = loopEnd;
    st.active = false;
    st.closing = false;
    st.seekPending = false;
    st.seekFrame = 0;
    st.seekEpoch = 0;
    st.lastUse = ++g_opSeq;

    ring.playing.store(0u, std::memory_order_relaxed);
    ring.wantPlaying.store(0u, std::memory_order_relaxed);
    ring.mixerFinished.store(0u, std::memory_order_relaxed);
    ring.eof.store(0u, std::memory_order_relaxed);
    ring.readPos.store(0u, std::memory_order_relaxed);
    ring.writePos.store(0u, std::memory_order_relaxed);
    ring.seekOriginFrame.store(0u, std::memory_order_relaxed);
    ring.playbackFrame.store(0u, std::memory_order_relaxed);
    ring.sampleRate.store((int)info.sample_rate, std::memory_order_relaxed);
    ring.totalFrames.store((uint32_t)totalFrames, std::memory_order_relaxed);
    ring.loopStartFrame.store((uint32_t)loopStart, std::memory_order_relaxed);
    ring.loopEndFrame.store((uint32_t)loopEnd, std::memory_order_relaxed);
    ring.loop.store(0u, std::memory_order_relaxed);
    ring.volume.store(1.0f, std::memory_order_relaxed);
    ring.rate.store(1.0f, std::memory_order_relaxed);
    ring.generation.fetch_add(1u, std::memory_order_relaxed);
    ring.handle.store(newHandle, std::memory_order_release);
    decoderOwner.release();

    if (outInfo) {
        outInfo->sampleRate = (int)info.sample_rate;
        outInfo->channels = info.channels;
        outInfo->totalFrames = totalFrames;
        outInfo->duration = duration;
        outInfo->loopStartFrame = loopStart;
        outInfo->loopLengthFrames = loopLength;
    }

    logf("[audio-stream] open id=%u path=%s cache=%s compressed=%.2fMB "
         "rate=%u ch=%d frames=%llu duration=%.2fs loop=%llu+%llu\n",
         (unsigned)newHandle, path.c_str(), prepared.c_str(),
         sourceBytes / (1024.0 * 1024.0),
         (unsigned)info.sample_rate, info.channels,
         (unsigned long long)totalFrames, duration,
         (unsigned long long)loopStart,
         (unsigned long long)loopLength);
    return newHandle;
}

void closeStream(int stream);

static void reapFinishedAutoStreams() {
    std::vector<int> toClose;
    {
        std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
        for (size_t i = 1; i < kMaxStreamSlots; ++i) {
            StreamStore &st = g_streams[i];
            if (!st.autoReclaim || st.closing || st.handle <= 0) continue;
            if (g_streamRings[i].mixerFinished.load(std::memory_order_acquire) != 0)
                toClose.push_back(st.handle);
        }
    }
    for (int h : toClose) closeStream(h);
}

static int admitMp3Stream(drmp3 *mp3, const std::string &path,
                          const std::string &prepared,
                          std::vector<uint8_t> &&memory, size_t sourceBytes,
                          StreamInfo *outInfo, bool autoReclaim = false) {
    struct Mp3PtrGuard {
        drmp3 *p;
        ~Mp3PtrGuard() {
            if (p) { drmp3_uninit(p); delete p; }
        }
    } guard{mp3};
    const uint32_t sr = mp3->sampleRate;
    const uint32_t ch = mp3->channels;
    const uint64_t totalFrames = (uint64_t)drmp3_get_pcm_frame_count(mp3);
    if (!sr || ch < 1 || ch > 2 || !totalFrames) return 0;
    drmp3_seek_to_pcm_frame(mp3, 0);
    const double duration = (double)totalFrames / (double)sr;

    reapFinishedAutoStreams();
    std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
    const size_t slot = pickStreamSlotLocked();
    if (!slot || g_nextStreamHandle == std::numeric_limits<int>::max()) {
        logf("[audio-stream] no free stream slots for MP3 path=%s\n", path.c_str());
        return 0;
    }
    StreamRing &ring = g_streamRings[slot];
    if (!ring.pcm) {
        ring.pcm = new (std::nothrow) int16_t[kStreamRingFrames * kChannels];
        if (!ring.pcm) return 0;
    }
    StreamStore &st = g_streams[slot];
    const int newHandle = g_nextStreamHandle++;
    st.handle = newHandle;
    st.decoder = nullptr;
    st.mp3Decoder = mp3;
    st.autoReclaim = autoReclaim;
    st.sourcePath = path;
    st.preparedPath = prepared;
    st.memory = std::move(memory);
    st.sampleRate = (int)sr;
    st.channels = (int)ch;
    st.totalFrames = totalFrames;
    st.decoderFrame = 0;
    st.loopStartFrame = 0;
    st.loopEndFrame = totalFrames;
    st.active = false;
    st.closing = false;
    st.seekPending = false;
    st.seekFrame = 0;
    st.seekEpoch = 0;
    st.lastUse = ++g_opSeq;

    ring.playing.store(0u, std::memory_order_relaxed);
    ring.wantPlaying.store(0u, std::memory_order_relaxed);
    ring.mixerFinished.store(0u, std::memory_order_relaxed);
    ring.eof.store(0u, std::memory_order_relaxed);
    ring.readPos.store(0u, std::memory_order_relaxed);
    ring.writePos.store(0u, std::memory_order_relaxed);
    ring.seekOriginFrame.store(0u, std::memory_order_relaxed);
    ring.playbackFrame.store(0u, std::memory_order_relaxed);
    ring.sampleRate.store((int)sr, std::memory_order_relaxed);
    ring.totalFrames.store((uint32_t)totalFrames, std::memory_order_relaxed);
    ring.loopStartFrame.store(0u, std::memory_order_relaxed);
    ring.loopEndFrame.store((uint32_t)totalFrames, std::memory_order_relaxed);
    ring.loop.store(0u, std::memory_order_relaxed);
    ring.volume.store(1.0f, std::memory_order_relaxed);
    ring.rate.store(1.0f, std::memory_order_relaxed);
    ring.generation.fetch_add(1u, std::memory_order_relaxed);
    ring.handle.store(newHandle, std::memory_order_release);

    guard.p = nullptr;
    if (outInfo) {
        outInfo->sampleRate = (int)sr;
        outInfo->channels = (int)ch;
        outInfo->totalFrames = totalFrames;
        outInfo->loopStartFrame = 0;
        outInfo->loopLengthFrames = 0;
        outInfo->duration = duration;
    }
    logf("[audio-stream] open MP3 id=%d path=%s bytes=%u sr=%u ch=%u dur=%.2fs\n",
         newHandle, path.c_str(), (unsigned)sourceBytes, sr, ch, duration);
    return newHandle;
}

void prepareStream(host::VorbisOpen &job) {
    job.open(kStreamMemoryMaxBytes);
}

int finishStream(host::VorbisOpen &job, const std::string &path, StreamInfo *outInfo) {
    if (!job.decoder || !init()) return 0;
    reapFinishedAutoStreams();
    const std::string kind = job.memory.empty() ? "(direct)" : "(memory)";
    stb_vorbis *decoder = job.decoder;
    job.decoder = nullptr;
    return admitStream(decoder, path, kind, std::move(job.memory), job.sourceBytes, outInfo);
}

int createStream(const std::string &path, StreamInfo *outInfo) {
    try {
        if (!init()) return 0;
        reapFinishedAutoStreams();

        // Check for .mp3 tracks (e.g. OMORI BGM/BGS/ME).
        bool isMp3Ext = false;
        if (path.size() >= 4) {
            std::string tail = path.substr(path.size() - 4);
            for (char &c : tail) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
            isMp3Ext = (tail == ".mp3");
        }
        if (isMp3Ext) {
            const std::string resolved = host::resolvePath(path);
            if (host::FileData *fd = host::readFile(path)) {
                if (fd->size <= kStreamMemoryMaxBytes) {
                    std::vector<uint8_t> mem(fd->data, fd->data + fd->size);
                    host::freeFile(fd);
                    drmp3 *mp3 = new (std::nothrow) drmp3{};
                    if (mp3 && drmp3_init_memory(mp3, mem.data(), mem.size(), nullptr)) {
                        const size_t n = mem.size();
                        return admitMp3Stream(mp3, path, "(memory)", std::move(mem), n, outInfo);
                    }
                    delete mp3;
                } else {
                    const size_t n = fd->size;
                    host::freeFile(fd);
                    drmp3 *mp3 = new (std::nothrow) drmp3{};
                    if (mp3 && drmp3_init_file(mp3, resolved.c_str(), nullptr)) {
                        return admitMp3Stream(mp3, path, resolved, {}, n, outInfo);
                    }
                    delete mp3;
                }
            }
            return 0;
        }

        // Small streams (<= 1.5 MB: ambient loops, short BGM/BGS/ME) decode
        // directly from RAM with zero audio-cache writes and zero SD card seeks.
        std::vector<uint8_t> memBytes;
        size_t sourceBytes = 0;
        if (host::readVorbisStreamMemory(path, kStreamMemoryMaxBytes,
                                         &memBytes, &sourceBytes) &&
            !memBytes.empty()) {
            int memErr = 0;
            stb_vorbis *memDec = stb_vorbis_open_memory(
                memBytes.data(), (int)memBytes.size(), &memErr, nullptr);
            if (memDec) {
                const size_t n = memBytes.size();
                return admitStream(memDec, path, "(memory)",
                                   std::move(memBytes), n, outInfo);
            }
            memBytes.clear();
        }

        // The small-stream probe already obtained the file size. Avoid
        // copying a whole encrypted BGM to SD before the first sample.
        if (sourceBytes > kStreamMemoryMaxBytes) {
            if (auto *direct = host::openVorbisStream(path, sourceBytes))
                return admitStream(direct, path, "(direct)", {}, sourceBytes, outInfo);
        }

        std::string prepared;
        sourceBytes = 0;
        if (!host::prepareVorbisStreamFile(path, &prepared, &sourceBytes)) {
            logf("[audio-stream] prepare FAILED path=%s\n", path.c_str());
            return 0;
        }

        int error = 0;
        FILE *f = fopen(prepared.c_str(), "rb");
        if (!f) {
            logf("[audio-stream] fopen FAILED path=%s prepared=%s\n",
                 path.c_str(), prepared.c_str());
            return 0;
        }
        // newlib defaults to a 1 KB stdio buffer; a 64 KB buffer cuts syscalls
        // during vorbis header + stream-length scanning dramatically on Vita.
        setvbuf(f, nullptr, _IOFBF, 65536);
        stb_vorbis *decoder = stb_vorbis_open_file(f, 1, &error, nullptr);
        if (!decoder) {
            // stb_vorbis_open_file owns f even on failure (close_on_free=1).
            // Fallback: try MP3 in case an encrypted/renamed track is MP3.
            drmp3 *mp3 = new (std::nothrow) drmp3{};
            if (mp3 && drmp3_init_file(mp3, prepared.c_str(), nullptr)) {
                return admitMp3Stream(mp3, path, prepared, {}, sourceBytes, outInfo);
            }
            delete mp3;
            logf("[audio-stream] open FAILED path=%s prepared=%s error=%d\n",
                 path.c_str(), prepared.c_str(), error);
            return 0;
        }
        return admitStream(decoder, path, prepared, {}, sourceBytes, outInfo);
    } catch (...) { return 0; }
}

int createMemoryStream(std::vector<uint8_t> &&bytes, const std::string &label,
                       StreamInfo *outInfo) {
    try {
        if (!init() || bytes.empty()) return 0;
        reapFinishedAutoStreams();
        int error = 0;
        stb_vorbis *decoder = stb_vorbis_open_memory(
            bytes.data(), (int)bytes.size(), &error, nullptr);
        if (decoder) {
            const size_t n = bytes.size();
            return admitStream(decoder, label, "(memory)", std::move(bytes), n,
                               outInfo);
        }
        drmp3 *mp3 = new (std::nothrow) drmp3{};
        if (mp3 && drmp3_init_memory(mp3, bytes.data(), bytes.size(), nullptr)) {
            const size_t n = bytes.size();
            return admitMp3Stream(mp3, label, "(memory)", std::move(bytes), n, outInfo);
        }
        delete mp3;
        logf("[audio-stream] memory open FAILED label=%s bytes=%u error=%d\n",
             label.c_str(), (unsigned)bytes.size(), error);
        return 0;
    } catch (...) { return 0; }
}

void closeStream(int stream) {
    size_t slot = 0;
    std::string closedPath;
    {
        std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
        slot = streamSlotLocked(stream);
        if (!slot) return;
        StreamStore &st = g_streams[slot];
        closedPath = st.sourcePath;
        st.closing = true;
        st.active = false;
        st.seekPending = false;
        StreamRing &ring = g_streamRings[slot];
        ring.playing.store(0u, std::memory_order_release);
        ring.wantPlaying.store(0u, std::memory_order_release);
        ring.handle.store(0, std::memory_order_release);
    }
    logf("[audio-stream] close id=%d path=%s\n", stream, closedPath.c_str());

    // Wait for any in-flight decode on THIS slot only (never nested with ctrl lock).
    StreamStore &st = g_streams[slot];
    {
        std::lock_guard<VitaAtomicMutex> dlk(st.decMu);
        closeStreamDecoder(st);
        st.autoReclaim = false;
        std::vector<uint8_t>().swap(st.memory);
        st.sourcePath.clear();
        st.preparedPath.clear();
    }
    {
        std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
        st.handle = 0;
        st.sampleRate = 0;
        st.channels = 0;
        st.totalFrames = 0;
        st.decoderFrame = 0;
        st.loopStartFrame = 0;
        st.loopEndFrame = 0;
        st.closing = false;
    }
}

void playStream(int stream, bool loop, float volume, double offsetSeconds) {
    uint64_t frame = 0;
    bool ok = false;
    {
        std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
        const size_t slot = streamSlotLocked(stream);
        if (slot) {
            StreamStore &st = g_streams[slot];
            if (volume < 0.0f) volume = 0.0f;
            if (volume > 1.0f) volume = 1.0f;
            if (offsetSeconds > 0.0 && st.sampleRate > 0)
                frame = (uint64_t)(offsetSeconds * st.sampleRate);
            if (frame >= st.totalFrames) frame = 0;

            StreamRing &ring = g_streamRings[slot];
            ring.playing.store(0u, std::memory_order_release);
            ring.loop.store(loop ? 1u : 0u, std::memory_order_relaxed);
            ring.volume.store(volume, std::memory_order_relaxed);
            ring.playbackFrame.store((uint32_t)frame, std::memory_order_relaxed);
            ring.mixerFinished.store(0u, std::memory_order_relaxed);
            ring.wantPlaying.store(1u, std::memory_order_release);

            st.seekFrame = frame;
            st.seekPending = true;
            st.seekEpoch++;
            st.active = true;
            st.lastUse = ++g_opSeq;
            ok = true;
        }
    }
    if (!ok) return;
    wakeStreamDecoder();
    logf("[audio-stream] play id=%d loop=%d volume=%.3f offset=%.2f frame=%llu\n",
         stream, loop ? 1 : 0, volume, offsetSeconds,
         (unsigned long long)frame);
}

void pauseStream(int stream) {
    std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
    const size_t slot = streamSlotLocked(stream);
    if (slot) {
        g_streams[slot].active = false;
        g_streamRings[slot].playing.store(0u, std::memory_order_release);
        g_streamRings[slot].wantPlaying.store(0u, std::memory_order_release);
    }
}

void resumeStream(int stream) {
    bool wake = false;
    {
        std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
        const size_t slot = streamSlotLocked(stream);
        if (slot) {
            StreamStore &st = g_streams[slot];
            StreamRing &ring = g_streamRings[slot];
            st.active = true;
            st.lastUse = ++g_opSeq;
            ring.mixerFinished.store(0u, std::memory_order_relaxed);
            ring.wantPlaying.store(1u, std::memory_order_release);
            if (!st.seekPending)
                ring.playing.store(1u, std::memory_order_release);
            wake = true;
        }
    }
    if (wake) wakeStreamDecoder();
}

void stopStream(int stream) {
    std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
    const size_t slot = streamSlotLocked(stream);
    if (!slot) return;
    StreamStore &st = g_streams[slot];
    StreamRing &ring = g_streamRings[slot];
    st.active = false;
    st.seekFrame = 0;
    st.seekPending = true;
    st.seekEpoch++;
    st.lastUse = ++g_opSeq;
    ring.playing.store(0u, std::memory_order_release);
    ring.wantPlaying.store(0u, std::memory_order_release);
    ring.playbackFrame.store(0u, std::memory_order_relaxed);
}

void setStreamVolume(int stream, float volume) {
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    if (StreamRing *r = findStreamRing(stream))
        r->volume.store(volume, std::memory_order_relaxed);
}

void setStreamLoop(int stream, bool loop) {
    if (StreamRing *r = findStreamRing(stream))
        r->loop.store(loop ? 1u : 0u, std::memory_order_relaxed);
}

void setStreamRate(int stream, float rate) {
    if (rate < 0.25f) rate = 0.25f;
    if (rate > 4.0f) rate = 4.0f;
    if (StreamRing *r = findStreamRing(stream))
        r->rate.store(rate, std::memory_order_relaxed);
}

bool streamIsPlaying(int stream) {
    StreamRing *r = findStreamRing(stream);
    return r &&
           r->wantPlaying.load(std::memory_order_acquire) != 0 &&
           r->mixerFinished.load(std::memory_order_acquire) == 0 &&
           r->handle.load(std::memory_order_acquire) == stream;
}

double streamPosition(int stream) {
    StreamRing *r = findStreamRing(stream);
    if (!r) return 0.0;
    const int sr = r->sampleRate.load(std::memory_order_relaxed);
    const uint32_t pf = r->playbackFrame.load(std::memory_order_relaxed);
    if (sr <= 0 || r->handle.load(std::memory_order_acquire) != stream) return 0.0;
    return (double)pf / (double)sr;
}

double streamDuration(int stream) {
    StreamRing *r = findStreamRing(stream);
    if (!r) return 0.0;
    const int sr = r->sampleRate.load(std::memory_order_relaxed);
    const uint32_t tf = r->totalFrames.load(std::memory_order_relaxed);
    if (sr <= 0 || r->handle.load(std::memory_order_acquire) != stream) return 0.0;
    return (double)tf / (double)sr;
}

int createVoice(const uint8_t *data, size_t size) {
    const int buffer = createBuffer(data, size);
    if (buffer == 0) return 0;
    int voice = 0;
    playBuffer(buffer, false, 1.0f, &voice);
    if (voice) pauseVoice(voice);
    freeBuffer(buffer);
    return voice;
}

void freeBuffer(int buffer) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = bufferSlotLocked(buffer);
    if (!slot) return;
    PcmStore &store = g_stores[slot];
    if (store.owners > 0) --store.owners;
    releaseUnusedStoreLocked(store);
}

void freeVoice(int voice) {
    stopVoice(voice);
}

void playBuffer(int buffer, bool loop, float volume, int *outVoice) {
    if (outVoice) *outVoice = 0;
    std::vector<uint8_t> streamedBytes;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const size_t slot = bufferSlotLocked(buffer);
        if (!slot) return;
        if (g_stores[slot].samples.empty()) {
            if (g_stores[slot].compressed.empty()) return;
            streamedBytes = g_stores[slot].compressed;
            g_stores[slot].lastUse = ++g_opSeq;
        } else {
            const int idx = newVoiceLocked();
            if (idx == 0) return;
            int handle = g_nextVoiceHandle++;
            if (g_nextVoiceHandle <= 0) g_nextVoiceHandle = 1;
            Voice &v = g_voices[(size_t)idx];
            v.handle = handle;
            v.store = (int)slot;
            v.pos = 0;
            v.startSeq = ++g_opSeq;
            v.loop = loop;
            v.playing = true;
            v.volume = volume;
            g_stores[slot].refs++;
            if (outVoice) *outVoice = handle;
            return;
        }
    }
    if (!streamedBytes.empty()) {
        const int sh = createMemoryStream(std::move(streamedBytes), "se-stream", nullptr);
        if (sh > 0) {
            {
                std::lock_guard<VitaLwMutex> lock(g_streamCtrlMutex);
                const size_t sslot = streamSlotLocked(sh);
                if (sslot) g_streams[sslot].autoReclaim = true;
            }
            playStream(sh, loop, volume, 0.0);
            if (outVoice) *outVoice = -sh;
        }
    }
}

void playVoice(int voice, bool loop, float volume) {
    if (voice < 0) { playStream(-voice, loop, volume, 0.0); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (!slot) return;
    Voice &v = g_voices[slot];
    v.loop = loop;
    v.volume = volume;
    v.startSeq = ++g_opSeq;
    v.playing = true;
}

void pauseVoice(int voice) {
    if (voice < 0) { pauseStream(-voice); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (slot) g_voices[slot].playing = false;
}

void resumeVoice(int voice) {
    if (voice < 0) { resumeStream(-voice); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (slot) g_voices[slot].playing = true;
}

void stopVoice(int voice) {
    if (voice < 0) { closeStream(-voice); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    releaseVoiceLocked(voice);
}

void setVoiceVolume(int voice, float volume) {
    if (voice < 0) { setStreamVolume(-voice, volume); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (slot) {
        if (volume < 0.0f) volume = 0.0f;
        if (volume > 1.0f) volume = 1.0f;
        g_voices[slot].volume = volume;
    }
}

void setVoiceLoop(int voice, bool loop) {
    if (voice < 0) { setStreamLoop(-voice, loop); return; }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (slot) g_voices[slot].loop = loop;
}

bool voiceIsPlaying(int voice) {
    if (voice < 0) return streamIsPlaying(-voice);
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    return slot ? g_voices[slot].playing : false;
}

float voicePosition(int voice) {
    if (voice < 0) return (float)streamPosition(-voice);
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    return slot ? (float)g_voices[slot].pos / (float)kSampleRate : 0.0f;
}

float voiceDuration(int voice) {
    if (voice < 0) return (float)streamDuration(-voice);
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = voiceSlotLocked(voice);
    if (!slot) return 0.0f;
    const int store = g_voices[slot].store;
    if (store <= 0 || store >= (int)g_stores.size()) return 0.0f;
    return (float)(g_stores[store].samples.size() / kChannels) / (float)kSampleRate;
}

float bufferDuration(int buffer) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t slot = bufferSlotLocked(buffer);
    if (!slot) return 0.0f;
    if (!g_stores[slot].samples.empty())
        return (float)(g_stores[slot].samples.size() / kChannels) / kSampleRate;
    return g_stores[slot].streamDurationSec;
}

Diagnostics diagnostics() {
    Diagnostics d;
    d.mixCount = g_mixCount.load();
    d.peakUs = g_peakUs.load();
    d.mixPeakUs = g_mixPeakUs.load();
    d.winMixPeakUs = g_winMixPeakUs.load();
    d.streamUnderruns = g_streamUnderruns.load();
    d.outputErrors = g_outputErrors.load();
    d.lastPeakSample = g_lastPeakSample.load();
    d.lastOutputResult = g_lastOutputResult.load();
    d.restSamples = (g_port >= 0) ? sceAudioOutGetRestSample(g_port) : -1;
    d.bgmAdopt = sceAudioOutGetAdopt(SCE_AUDIO_OUT_PORT_TYPE_BGM);
    for (size_t i = 1; i < kMaxStreamSlots; ++i) {
        if (g_streamRings[i].handle.load(std::memory_order_relaxed) > 0 &&
            g_streamRings[i].wantPlaying.load(std::memory_order_relaxed) != 0 &&
            g_streamRings[i].mixerFinished.load(std::memory_order_relaxed) == 0)
            d.activeStreams++;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    for (size_t i = 1; i < g_voices.size(); ++i) {
        if (g_voices[i].playing && g_voices[i].store > 0)
            d.activeVoices++;
    }
    for (size_t i = 1; i < g_stores.size(); ++i)
        d.pcmBytes +=
            (uint64_t)g_stores[i].samples.size() * sizeof(int16_t);
    return d;
}

void stats(unsigned long *mixCount, unsigned long *peakUs) {
    if (mixCount) *mixCount = g_mixCount.load();
    if (peakUs) *peakUs = g_peakUs.load();
}

size_t trimIdlePcm(size_t targetBytes) {
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return 0;
    const uint64_t before = pcmBytesLocked();
    uint64_t freed = 0;
    while (evictOldestUnownedLocked()) {
        const uint64_t now = pcmBytesLocked();
        freed = (before > now) ? (before - now) : 0;
        if (targetBytes > 0 && freed >= targetBytes) break;
    }
    return static_cast<size_t>(freed);
}

} // namespace vita_audio
