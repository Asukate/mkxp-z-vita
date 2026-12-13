// host_fs.cpp - host file/asset layer with MV decryption.
#ifdef VITA
// Route stb_image's large decode buffers (>= 256 KB) through vita_mem's
// kernel MMU large allocator (4 KB pages, zero newlib heap fragmentation,
// automatic non-destructive cache trim on pressure).
#include "vita_mem.h"
#include <psp2/kernel/sysmem.h>
#include <psp2/io/fcntl.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
namespace {
struct StbiBlock { SceUID uid; size_t size; size_t pad[2]; };   // 16 bytes
constexpr size_t kStbiBigAlloc = vita_mem::kLargeThreshold;
void *stbiMalloc(size_t n) {
    if (n >= kStbiBigAlloc) {
        if (void *big = vita_mem::allocLarge(n + sizeof(StbiBlock))) {
            StbiBlock *h = (StbiBlock *)big;
            h->uid = 1; // owned by vita_mem
            h->size = n;
            return h + 1;
        }
        const size_t total = (n + sizeof(StbiBlock) + 4095) & ~(size_t)4095;
        SceUID uid = sceKernelAllocMemBlock("hrpg_stbi", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                            total, nullptr);
        void *base = nullptr;
        if (uid >= 0 && sceKernelGetMemBlockBase(uid, &base) >= 0 && base) {
            StbiBlock *h = (StbiBlock *)base;
            h->uid = uid; h->size = n;
            return h + 1;
        }
        if (uid >= 0) sceKernelFreeMemBlock(uid);
    }
    StbiBlock *h = (StbiBlock *)malloc(n + sizeof(StbiBlock));
    if (!h) {
        if (vita_mem::reclaimCaches(n + sizeof(StbiBlock)) > 0)
            h = (StbiBlock *)malloc(n + sizeof(StbiBlock));
        if (!h) return nullptr;
    }
    h->uid = -1; h->size = n;
    return h + 1;
}
void stbiFree(void *p) {
    if (!p) return;
    StbiBlock *h = (StbiBlock *)p - 1;
    if (h->uid == 1) {
        if (!vita_mem::freeIfLarge(h)) free(h);
    } else if (h->uid >= 0) {
        sceKernelFreeMemBlock(h->uid);
    } else {
        free(h);
    }
}
void *stbiRealloc(void *p, size_t n) {
    if (!p) return stbiMalloc(n);
    StbiBlock *h = (StbiBlock *)p - 1;
    if (h->uid < 0 && n < kStbiBigAlloc) {
        StbiBlock *g = (StbiBlock *)realloc(h, n + sizeof(StbiBlock));
        if (!g) return nullptr;
        g->size = n;
        return g + 1;
    }
    void *q = stbiMalloc(n);
    if (!q) return nullptr;
    memcpy(q, p, h->size < n ? h->size : n);
    stbiFree(p);
    return q;
}
} // namespace
#define STBI_MALLOC(sz) stbiMalloc(sz)
#define STBI_REALLOC(p, newsz) stbiRealloc(p, newsz)
#define STBI_FREE(p) stbiFree(p)
#endif
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "vorbis_reader.h"
#define STB_VORBIS_FILE_READER VorbisReader
#include "stb_vorbis.c"
#undef STB_VORBIS_FILE_READER

#include <png.h>
#include <webp/decode.h>
#include <csetjmp>
#include "host_fs.h"
#include "host_iface.h"
#include <cstdio>
#include <cstdarg>
#include <algorithm>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <cerrno>
#include <new>
#ifdef VITA
#include <malloc.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <unordered_map>
#include <unordered_set>
#endif
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>

namespace host {

static std::string g_root;
#ifdef VITA
namespace slowdir { void forget(const std::string &full); }
#endif

namespace hostimpl {
void setGameRoot(const std::string &root);
const std::string &gameRoot() { return g_root; }

} // namespace hostimpl

static std::string resolveUrl(const std::string &url) {
    std::string path = url;
    // Accept Windows-style paths from Node/NW.js applications.
    for (char &ch : path) if (ch == '\\') ch = '/';
    // strip leading "file://" or "./"
    if (path.rfind("file://", 0) == 0) path = path.substr(7);
    if (path.rfind("./", 0) == 0) path = path.substr(2);
    // percent-decode: the engine encodes special chars in asset names
    // ($Fog1.rpgmvp -> %24Fog1.rpgmvp), which breaks fopen on the host
    std::string out;
    out.reserve(path.size());
    for (size_t i = 0; i < path.size(); i++) {
        if (path[i] == '%' && i + 2 < path.size() &&
            isxdigit((unsigned char)path[i + 1]) &&
            isxdigit((unsigned char)path[i + 2])) {
            std::string hex = path.substr(i + 1, 2);
            out.push_back((char)strtol(hex.c_str(), nullptr, 16));
            i += 2;
        } else {
            out.push_back(path[i]);
        }
    }

    // Filesystem shims can hand us already-absolute paths (for example,
    // StorageManager builds /home/.../save paths on the desktop host).
    // Vita device paths use a three-character device prefix such as ux0:/.
    if (!out.empty() && out[0] == '/') return out;
    if (out.size() >= 3 && std::isalpha((unsigned char)out[0]) &&
        out[1] == ':' && (out[2] == '/' || out[2] == '\\')) return out;
    // Vita device paths use an alphanumeric device prefix such as ux0:/, app0:/,
    // uma0:/, or savedata0:/.
    {
        const size_t colon = out.find(':');
        if (colon >= 2 && colon <= 12 && colon + 1 < out.size() && out[colon + 1] == '/') {
            bool devOk = true;
            for (size_t i = 0; i < colon; ++i) {
                if (!isalnum((unsigned char)out[i])) { devOk = false; break; }
            }
            if (devOk) return out;
        }
    }

    return g_root + "/" + out;
}

std::string resolvePath(const std::string &path) {
    return resolveUrl(path);
}

bool renameFreshFile(const std::string &source, const std::string &destination) {
    const std::string src = resolveUrl(source), dst = resolveUrl(destination);
#ifdef VITA
    slowdir::forget(src);
    slowdir::forget(dst);
#endif
    struct stat info{};
    if (stat(dst.c_str(), &info) == 0) return false;
    return rename(src.c_str(), dst.c_str()) == 0;
}

// Decrypt .rpgmv*: verify 16-byte header, strip it, XOR first 16 bytes with
// the encryption key from System.json.
static const uint8_t kEncryptionKey[16] = {
    0xd4, 0x1d, 0x8c, 0xd9, 0x8f, 0x00, 0xb2, 0x04,
    0xe9, 0x80, 0x09, 0x98, 0xec, 0xf8, 0x42, 0x7e,
};

static bool isEncryptedExt(const std::string &url) {
    return url.size() > 7 &&
           (url.compare(url.size() - 7, 7, ".rpgmvp") == 0 ||
            url.compare(url.size() - 7, 7, ".rpgmvo") == 0 ||
            url.compare(url.size() - 7, 7, ".rpgmvm") == 0);
}

static bool hasValidHeader(const uint8_t *data, size_t size) {
    static const uint8_t sig[16] = {
        0x52, 0x50, 0x47, 0x4d, 0x56, 0x00, 0x00, 0x00,
        0x00, 0x03, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    return size >= 16 && memcmp(data, sig, 16) == 0;
}

static uint64_t fnv1a64(const char *data, size_t size) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < size; ++i) {
        h ^= (uint8_t)data[i];
        h *= 1099511628211ull;
    }
    return h;
}

static bool hasSuffix(const std::string &s, const char *suffix) {
    const size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

static std::string g_runtimeKeyRoot;
static bool g_runtimeKeySet = false;
static uint8_t g_runtimeKey[16] = {};

void setEncryptionKeyHex(const char *hex32) {
    if (!hex32 || strlen(hex32) < 32) return;
    uint8_t parsed[16];
    for (size_t i = 0; i < 16; ++i) {
        const char hi = hex32[i * 2];
        const char lo = hex32[i * 2 + 1];
        if (!isxdigit((unsigned char)hi) || !isxdigit((unsigned char)lo)) return;
        char pair[3] = {hi, lo, 0};
        parsed[i] = (uint8_t)strtoul(pair, nullptr, 16);
    }
    memcpy(g_runtimeKey, parsed, 16);
    g_runtimeKeyRoot = g_root;
    g_runtimeKeySet = true;
}

static bool loadEncryptionKey(uint8_t outKey[16]) {
    if (g_runtimeKeySet && g_runtimeKeyRoot == g_root) {
        memcpy(outKey, g_runtimeKey, 16);
        return true;
    }
    static std::string s_cachedRoot;
    static bool s_hasCachedKey = false;
    static uint8_t s_cachedKey[16] = {};
    if (s_hasCachedKey && s_cachedRoot == g_root) {
        memcpy(outKey, s_cachedKey, 16);
        return true;
    }
    FileData *system = readFile("data/System.json");
    if (!system) return false;
    std::string json;
    try { json.assign((const char *)system->data, system->size); }
    catch (...) { freeFile(system); return false; }
    freeFile(system);
    size_t pos = json.find("\"encryptionKey\"");
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + 15);
    if (pos == std::string::npos) return false;
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos || pos + 33 >= json.size() ||
        json[pos + 33] != '"') return false;
    uint8_t parsed[16];
    for (size_t i = 0; i < 16; ++i) {
        const char hi = json[pos + 1 + i * 2];
        const char lo = json[pos + 2 + i * 2];
        if (!isxdigit((unsigned char)hi) || !isxdigit((unsigned char)lo)) return false;
        char pair[3] = {hi, lo, 0};
        parsed[i] = (uint8_t)strtoul(pair, nullptr, 16);
    }
    memcpy(s_cachedKey, parsed, 16);
    s_cachedRoot = g_root;
    s_hasCachedKey = true;
    memcpy(outKey, parsed, 16);
    return true;
}

VorbisOpen::~VorbisOpen() {
    if (decoder) stb_vorbis_close(decoder);
}

bool VorbisOpen::capture(const std::string &url) {
    full = resolveUrl(url);
    const bool mz = hasSuffix(full, ".ogg_");
    encrypted = mz || hasSuffix(full, ".rpgmvo");
    if (!encrypted) return hasSuffix(full, ".ogg");
    memcpy(key, kEncryptionKey, sizeof(key));
    return loadEncryptionKey(key) || !mz;
}

static bool readSmallVorbis(const VorbisOpen &input, size_t maxBytes,
                            std::vector<uint8_t> *outBytes, size_t *outSourceBytes) {
    const auto &full = input.full;
    struct stat st{};
    if (stat(full.c_str(), &st) != 0 || st.st_size <= 0) return false;
    const size_t fileSize = (size_t)st.st_size;
    if (outSourceBytes) *outSourceBytes = fileSize;
    if (fileSize > maxBytes || (input.encrypted && fileSize <= 16)) return false;

    std::vector<uint8_t> raw;
    try { raw.resize(fileSize); }
    catch (...) { return false; }

    size_t got = 0;
#ifdef VITA
    SceUID fd = sceIoOpen(full.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    while (got < fileSize) {
        const int n = sceIoRead(fd, raw.data() + got, (SceSize)(fileSize - got));
        if (n <= 0) break;
        got += (size_t)n;
    }
    sceIoClose(fd);
#else
    FILE *f = fopen(full.c_str(), "rb");
    if (!f) return false;
    got = fread(raw.data(), 1, fileSize, f);
    fclose(f);
#endif
    if (got != fileSize) return false;

    if (!input.encrypted) {
        *outBytes = std::move(raw);
        return true;
    }
    if (!hasValidHeader(raw.data(), raw.size())) return false;
    const size_t payloadLen = fileSize - 16;
    memmove(raw.data(), raw.data() + 16, payloadLen);
    raw.resize(payloadLen);
    const size_t xorLen = payloadLen < 16 ? payloadLen : 16;
    for (size_t i = 0; i < xorLen; ++i) raw[i] ^= input.key[i];
    *outBytes = std::move(raw);
    return true;
}

bool readVorbisStreamMemory(const std::string &path, size_t maxBytes,
                            std::vector<uint8_t> *outBytes, size_t *outSourceBytes) {
    if (outSourceBytes) *outSourceBytes = 0;
    if (!outBytes || maxBytes == 0) return false;
    outBytes->clear();
    VorbisOpen input;
    return input.capture(path) && readSmallVorbis(input, maxBytes, outBytes, outSourceBytes);
}

static stb_vorbis *openDirectVorbis(const VorbisOpen &input, size_t sourceBytes) {
    if (sourceBytes <= 16 || sourceBytes > 0x7fffffffu) return nullptr;
    const auto &full = input.full;
    FILE *file = fopen(full.c_str(), "rb");
    if (!file) return nullptr;
    setvbuf(file, nullptr, _IOFBF, 4096);
    if (input.encrypted) {
        uint8_t header[16];
        if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
            !hasValidHeader(header, sizeof(header))) {
            fclose(file);
            return nullptr;
        }
        sourceBytes -= sizeof(header);
    }
    // The same setup as stb_vorbis_open_file_section, but with a logical
    // payload offset and a buffered reader shared by all seek operations.
    vorb state;
    vorbis_init(&state, nullptr);
    state.stream_len = (uint32_t)sourceBytes;
    state.reader = new (std::nothrow) VorbisReader(file, state.stream_len,
                                                   input.encrypted ? input.key : nullptr);
    if (!state.reader) {
        fclose(file);
        return nullptr;
    }
    if (start_decoder(&state)) {
        if (stb_vorbis *decoder = vorbis_alloc(&state)) {
            *decoder = state;
            vorbis_pump_first_frame(decoder);
            return decoder;
        }
    }
    vorbis_deinit(&state);
    return nullptr;
}

stb_vorbis *openVorbisStream(const std::string &path, size_t sourceBytes) {
    VorbisOpen input;
    return input.capture(path) ? openDirectVorbis(input, sourceBytes) : nullptr;
}

void VorbisOpen::open(size_t maxMemoryBytes) {
    if (full.empty() || decoder) return;
    sourceBytes = 0;
    if (readSmallVorbis(*this, maxMemoryBytes, &memory, &sourceBytes)) {
        decoder = stb_vorbis_open_memory(memory.data(), (int)memory.size(), nullptr, nullptr);
    } else if (sourceBytes > maxMemoryBytes) {
        decoder = openDirectVorbis(*this, sourceBytes);
    }
    // This first length query can seek through the tail of a large file.
    // stb caches the result for the JS thread's later admitStream call.
    if (decoder) stb_vorbis_stream_length_in_samples(decoder);
}

bool prepareVorbisStreamFile(const std::string &path, std::string *outPath,
                             size_t *outSourceBytes) {
    if (!outPath) return false;
    outPath->clear();

    const std::string full = resolveUrl(path);
    struct stat st{};
    if (stat(full.c_str(), &st) != 0 || st.st_size <= 0) {
        fprintf(stderr, "[audio-stream] stat failed path=%s errno=%d\n",
                full.c_str(), errno);
        return false;
    }
    if (outSourceBytes) *outSourceBytes = (size_t)st.st_size;

    if (hasSuffix(path, ".ogg") || hasSuffix(full, ".ogg")) {
        *outPath = full;
        return true;
    }
    const bool mzEncrypted = hasSuffix(full, ".ogg_");
    if (!hasSuffix(path, ".rpgmvo") && !hasSuffix(full, ".rpgmvo") && !mzEncrypted) {
        fprintf(stderr, "[audio-stream] unsupported source=%s\n", full.c_str());
        return false;
    }
    if (st.st_size <= 16) {
        fprintf(stderr, "[audio-stream] encrypted source too small=%s size=%lld\n",
                full.c_str(), (long long)st.st_size);
        return false;
    }

    uint8_t streamKey[16];
    memcpy(streamKey, kEncryptionKey, sizeof(streamKey));
    if (mzEncrypted) {
        // MZ stores the per-game key in System.json, rather than using the
        // legacy MV fixture key. Do not create a cache entry without it.
        if (!loadEncryptionKey(streamKey)) return false;
    } else {
        loadEncryptionKey(streamKey);
    }

    // Include path/size/mtime in the cache key so a replaced imported asset
    // never reuses stale decrypted bytes.
    std::string keyMaterial = full + "#" + std::to_string((long long)st.st_size) +
                              "#" + std::to_string((long long)st.st_mtime);
    keyMaterial.append((const char *)streamKey, sizeof(streamKey));
    const uint64_t hash = fnv1a64(keyMaterial.data(), keyMaterial.size());
    char name[96];
    snprintf(name, sizeof(name), "ux0:/data/webview-vita/audio-cache/%016llx.ogg",
             (unsigned long long)hash);
    const std::string cached = name;
    const size_t expected = (size_t)st.st_size - 16;

    mkdirs("ux0:/data/webview-vita/audio-cache");
    struct stat cachedSt{};
    if (stat(cached.c_str(), &cachedSt) == 0 &&
        (size_t)cachedSt.st_size == expected) {
        *outPath = cached;
        return true;
    }

    const std::string tmp = cached + ".tmp";
    bool ok = true;
    size_t total = 0;
#ifdef VITA
    SceUID inFd = sceIoOpen(full.c_str(), SCE_O_RDONLY, 0);
    if (inFd < 0) {
        fprintf(stderr, "[audio-stream] open source failed=%s rc=%#x\n",
                full.c_str(), inFd);
        return false;
    }
    uint8_t header[16];
    if (sceIoRead(inFd, header, sizeof(header)) != (int)sizeof(header) ||
        !hasValidHeader(header, sizeof(header))) {
        fprintf(stderr, "[audio-stream] invalid RPGMV header source=%s\n",
                full.c_str());
        sceIoClose(inFd);
        return false;
    }
    SceUID outFd = sceIoOpen(tmp.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (outFd < 0) {
        fprintf(stderr, "[audio-stream] open cache failed=%s rc=%#x\n",
                tmp.c_str(), outFd);
        sceIoClose(inFd);
        return false;
    }
    constexpr size_t kChunk = 256 * 1024;
    std::vector<uint8_t> chunk(kChunk);
    bool firstPayload = true;
    for (;;) {
        const int n = sceIoRead(inFd, chunk.data(), (SceSize)kChunk);
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        if (firstPayload) {
            const int xorBytes = n < 16 ? n : 16;
            for (int i = 0; i < xorBytes; ++i)
                chunk[(size_t)i] ^= streamKey[i];
            firstPayload = false;
        }
        int off = 0;
        while (off < n) {
            const int w = sceIoWrite(outFd, chunk.data() + off, (SceSize)(n - off));
            if (w <= 0) { ok = false; break; }
            off += w;
        }
        if (!ok) break;
        total += (size_t)n;
    }
    sceIoClose(inFd);
    sceIoClose(outFd);
#else
    FILE *in = fopen(full.c_str(), "rb");
    if (!in) {
        fprintf(stderr, "[audio-stream] open source failed=%s errno=%d\n",
                full.c_str(), errno);
        return false;
    }

    uint8_t header[16];
    if (fread(header, 1, sizeof(header), in) != sizeof(header) ||
        !hasValidHeader(header, sizeof(header))) {
        fprintf(stderr, "[audio-stream] invalid RPGMV header source=%s\n",
                full.c_str());
        fclose(in);
        return false;
    }

    FILE *out = fopen(tmp.c_str(), "wb");
    if (!out) {
        fprintf(stderr, "[audio-stream] open cache failed=%s errno=%d\n",
                tmp.c_str(), errno);
        fclose(in);
        return false;
    }

    bool firstPayload = true;
    uint8_t chunk[16 * 1024];
    for (;;) {
        const size_t n = fread(chunk, 1, sizeof(chunk), in);
        if (n == 0) {
            if (ferror(in)) ok = false;
            break;
        }
        if (firstPayload) {
            const size_t xorBytes = n < 16 ? n : 16;
            for (size_t i = 0; i < xorBytes; ++i)
                chunk[i] ^= streamKey[i];
            firstPayload = false;
        }
        if (fwrite(chunk, 1, n, out) != n) {
            ok = false;
            break;
        }
        total += n;
    }
    fclose(in);
    if (fflush(out) != 0) ok = false;
    fclose(out);
#endif

    if (!ok || total != expected) {
        fprintf(stderr,
                "[audio-stream] cache copy failed source=%s expected=%u wrote=%u errno=%d\n",
                full.c_str(), (unsigned)expected, (unsigned)total, errno);
        remove(tmp.c_str());
        return false;
    }

    remove(cached.c_str());
    if (rename(tmp.c_str(), cached.c_str()) != 0) {
        fprintf(stderr, "[audio-stream] cache rename failed tmp=%s dst=%s errno=%d\n",
                tmp.c_str(), cached.c_str(), errno);
        remove(tmp.c_str());
        return false;
    }

    *outPath = cached;
    fprintf(stderr, "[audio-stream] cached %s -> %s bytes=%u\n",
            full.c_str(), cached.c_str(), (unsigned)total);
    return true;
}


#ifdef VITA
// Slow game folders. Opening a name the Vita has not looked up since boot
// scans its folder from the start, and the scan time grows with the number of
// files: in Noelle Does Her Best! (32,293 files in img/pictures) each first
// open took 0.1-2.8 s, so its first menu open (41 small pictures) took 53 s.
// Opens on several threads do not overlap (16 files on 4 threads: 29 s), and
// listing the folder does not help (sceIoDread restarts the scan every call:
// 202 s for one listing). A name opened once opens in 2 ms until the Vita
// reboots. (Issue 50.)
//
// So files whose open was slow are copied into a per-game pack,
// ux0:/data/hardrpg/cache/fs/<root hash>.pack, and read from it later: after
// a reboot they never scan the folder again. The pack is dropped when
// data/System.json changes (RPG Maker rewrites it on every project save) or a
// cached folder's modification time changes. Only files up to 2 MB are kept,
// up to 48 MB per game. Missing names in a slow folder are remembered for the
// session, and the case-insensitive fallback never lists a slow folder: Vita
// file systems already ignore case.
extern "C" void vita_log(const char *msg);
namespace slowdir {
// Lines go to the game log (stderr is not kept on the Vita).
__attribute__((format(printf, 1, 2)))
static void plog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}
constexpr uint64_t kSlowOpenUs = 150000;
constexpr uint32_t kMaxFileBytes = 2u << 20;
constexpr uint64_t kMaxPackBytes = 48ull << 20;
constexpr uint32_t kRecFile = 0x31434552u;   // "REC1"
constexpr uint32_t kRecDir = 0x31524944u;    // "DIR1"
static const char kMagic[8] = {'H', 'R', 'P', 'G', 'F', 'S', 'P', '1'};

struct Entry { uint32_t off, size; };
struct RecHead { uint32_t kind, pathLen, size, pad; SceDateTime mtime; };   // 32 bytes
struct PackHead { char magic[8]; uint32_t sysSize, pad; SceDateTime sysMtime; };  // 32 bytes

static SceUID g_mu = -1;
static bool g_tried = false, g_disabled = false;
static SceUID g_fd = -1;
static uint64_t g_end = 0;
static std::string g_packRoot;
static std::unordered_map<std::string, Entry> g_files;
static std::unordered_set<std::string> g_packDirs, g_slowDirs, g_missing;
static uint32_t g_loaded = 0, g_added = 0, g_hits = 0;

static uint64_t nowUs() { return sceKernelGetProcessTimeWide(); }
static void lock() { if (g_mu >= 0) sceKernelLockMutex(g_mu, 1, nullptr); }
static void unlock() { if (g_mu >= 0) sceKernelUnlockMutex(g_mu, 1); }
static std::string dirOf(const std::string &full) {
    const size_t slash = full.find_last_of('/');
    return slash == std::string::npos ? std::string() : full.substr(0, slash);
}
static bool sameTime(const SceDateTime &a, const SceDateTime &b) {
    return memcmp(&a, &b, sizeof(SceDateTime)) == 0;
}
static uint64_t hashPath(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}
static bool underRoot(const std::string &full) {
    return !g_root.empty() && full.size() > g_root.size() + 1 &&
           full.compare(0, g_root.size(), g_root) == 0 && full[g_root.size()] == '/' &&
           full.compare(g_root.size() + 1, 5, "save/") != 0;   // saves change
}

// Caller holds the lock.
static bool readExact(SceUID fd, void *buf, uint32_t n, uint64_t off) {
    // A partial transfer is not EOF. Retry one interrupted pack read before
    // falling back to the original asset, which may be in a very slow folder.
    uint32_t got = 0;
    bool retried = false;
    while (got < n) {
        int rc = sceIoPread(fd, static_cast<uint8_t *>(buf)+got, n-got, (SceOff)(off+got));
        if (rc > 0) {
            got += (uint32_t)rc;
        } else if (!retried) {
            retried = true;
            plog("[fs-pack] retry read rc=%08x off=%llu bytes=%u/%u\n",
                 (unsigned)rc, (unsigned long long)off, got, n);
            sceKernelDelayThread(2000);
        } else {
            return false;
        }
    }
    return true;
}
static void resetPack(const std::string &path, const SceIoStat &sys, const char *why) {
    if (g_fd >= 0) sceIoClose(g_fd);
    g_files.clear();
    g_packDirs.clear();
    g_fd = sceIoOpen(path.c_str(), SCE_O_RDWR | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (g_fd < 0) { g_disabled = true; return; }
    PackHead h{};
    memcpy(h.magic, kMagic, sizeof(kMagic));
    h.sysSize = (uint32_t)sys.st_size;
    h.sysMtime = sys.st_mtime;
    if (sceIoPwrite(g_fd, &h, sizeof(h), 0) != (int)sizeof(h)) {
        sceIoClose(g_fd); g_fd = -1; g_disabled = true; return;
    }
    g_end = sizeof(h);
    plog("[fs-pack] new pack %s (%s)\n", path.c_str(), why);
}
static void openPack() {
    g_tried = true;
    g_packRoot = g_root;
    SceIoStat sys{};
    if (sceIoGetstat((g_root + "/data/System.json").c_str(), &sys) < 0) { g_disabled = true; return; }
    sceIoMkdir("ux0:/data/hardrpg", 0777);
    sceIoMkdir("ux0:/data/hardrpg/cache", 0777);
    sceIoMkdir("ux0:/data/hardrpg/cache/fs", 0777);
    char name[96];
    snprintf(name, sizeof(name), "ux0:/data/hardrpg/cache/fs/%016llx.pack",
             (unsigned long long)hashPath(g_root));
    const std::string path = name;
    const uint64_t t0 = nowUs();
    g_fd = sceIoOpen(path.c_str(), SCE_O_RDWR, 0);
    if (g_fd < 0) { resetPack(path, sys, "none yet"); return; }
    PackHead h{};
    const SceOff fileEnd = sceIoLseek(g_fd, 0, SCE_SEEK_END);
    if (fileEnd < (SceOff)sizeof(h) || !readExact(g_fd, &h, sizeof(h), 0) ||
        memcmp(h.magic, kMagic, sizeof(kMagic)) != 0) {
        resetPack(path, sys, "bad header"); return;
    }
    if (h.sysSize != (uint32_t)sys.st_size || !sameTime(h.sysMtime, sys.st_mtime)) {
        resetPack(path, sys, "game changed"); return;
    }
    uint64_t off = sizeof(h);
    uint64_t bytes = 0;
    std::vector<char> pathBuf;
    while (off + sizeof(RecHead) <= (uint64_t)fileEnd) {
        RecHead r{};
        if (!readExact(g_fd, &r, sizeof(r), off) || r.pathLen == 0 || r.pathLen > 1024 ||
            (r.kind != kRecFile && r.kind != kRecDir)) break;
        const uint64_t dataOff = off + sizeof(r) + r.pathLen;
        if (dataOff + r.size > (uint64_t)fileEnd) break;   // torn tail: drop it
        pathBuf.resize(r.pathLen);
        if (!readExact(g_fd, pathBuf.data(), r.pathLen, off + sizeof(r))) break;
        std::string full = g_root + "/" + std::string(pathBuf.data(), r.pathLen);
        if (r.kind == kRecDir) {
            SceIoStat ds{};
            if (sceIoGetstat(full.c_str(), &ds) < 0 || !sameTime(ds.st_mtime, r.mtime)) {
                resetPack(path, sys, "folder changed"); return;
            }
            g_packDirs.insert(full);
            g_slowDirs.insert(full);
        } else {
            g_files[full] = Entry{(uint32_t)dataOff, r.size};
            bytes += r.size;
        }
        off = dataOff + r.size;
    }
    g_end = off;
    g_loaded = (uint32_t)g_files.size();
    plog("[fs-pack] %s files=%u bytes=%llu dirs=%u ms=%.1f\n", path.c_str(),
            g_loaded, (unsigned long long)bytes, (unsigned)g_packDirs.size(),
            (nowUs() - t0) / 1000.0);
}
// Caller holds the lock.
static bool ready() {
    if (g_disabled || g_root.empty()) return false;
    if (g_tried && g_packRoot != g_root) {   // a different game: start over
        if (g_fd >= 0) sceIoClose(g_fd);
        g_fd = -1; g_tried = false; g_files.clear(); g_packDirs.clear();
        g_slowDirs.clear(); g_missing.clear();
    }
    if (!g_tried) openPack();
    return !g_disabled && g_fd >= 0;
}
static bool appendRec(uint32_t kind, const std::string &rel, const void *data, uint32_t size,
                      const SceDateTime *mtime) {
    RecHead r{};
    r.kind = kind; r.pathLen = (uint32_t)rel.size(); r.size = size;
    if (mtime) r.mtime = *mtime;
    const uint64_t off = g_end;
    if (sceIoPwrite(g_fd, &r, sizeof(r), (SceOff)off) != (int)sizeof(r) ||
        sceIoPwrite(g_fd, rel.data(), r.pathLen, (SceOff)(off + sizeof(r))) != (int)r.pathLen ||
        (size && sceIoPwrite(g_fd, data, size, (SceOff)(off + sizeof(r) + r.pathLen)) != (int)size)) {
        g_disabled = true;   // card full or write error: stop caching
        plog("[fs-pack] write failed; caching off\n");
        return false;
    }
    g_end = off + sizeof(r) + r.pathLen + size;
    if (kind == kRecFile) {
        g_files[g_root + "/" + rel] = Entry{(uint32_t)(off + sizeof(r) + r.pathLen), size};
    }
    return true;
}

void init() { if (g_mu < 0) g_mu = sceKernelCreateMutex("hrpg_fspack", 0, 0, nullptr); }

// The runtime wrote, removed or renamed `full`: never serve the old copy.
// (On disk the pack keeps it; the folder's new modification time drops the
// whole pack at the next start.)
void forget(const std::string &full) {
    lock();
    g_files.erase(full);
    g_missing.erase(full);
    unlock();
}

// A cached copy of `full`, or nullptr.
FileData *read(const std::string &full) {
    if (!underRoot(full)) return nullptr;
    lock();
    FileData *out = nullptr;
    if (ready()) {
        auto it = g_files.find(full);
        if (it != g_files.end()) {
            out = new (std::nothrow) FileData();
            if (out) {
                out->size = it->second.size;
                out->data = new (std::nothrow) uint8_t[out->size ? out->size : 1];
                if (!out->data || !readExact(g_fd, out->data, it->second.size, it->second.off)) {
                    delete[] out->data; delete out; out = nullptr;
                } else if (++g_hits <= 8 || (g_hits & 63) == 0) {
                    plog("[fs-pack] hit %s (hits=%u)\n",
                            full.c_str() + g_root.size() + 1, g_hits);
                }
            }
        }
    }
    unlock();
    return out;
}
bool cachedSize(const std::string &full, long long *size) {
    if (!underRoot(full)) return false;
    lock();
    bool hit = false;
    if (ready()) {
        auto it = g_files.find(full);
        if (it != g_files.end()) { hit = true; if (size) *size = it->second.size; }
    }
    unlock();
    return hit;
}
bool knownMissing(const std::string &full) {
    lock();
    const bool m = g_missing.count(full) != 0;
    unlock();
    return m;
}
bool slowDir(const std::string &dir) {
    lock();
    const bool slow = g_slowDirs.count(dir) != 0;
    unlock();
    return slow;
}
// An open of `full` took `openUs`; `data` is its content. Every file read
// from a slow folder is kept, fast opens included: those names are only warm
// until the Vita reboots.
void noteOpen(const std::string &full, uint64_t openUs, const uint8_t *data, size_t size) {
    if (!underRoot(full)) return;
    const std::string dir = dirOf(full);
    lock();
    if (openUs >= kSlowOpenUs) g_slowDirs.insert(dir);
    if (g_slowDirs.count(dir) && data && size <= kMaxFileBytes && ready() && !g_files.count(full) &&
        g_end + size + 2048 <= kMaxPackBytes) {
        const std::string rel = full.substr(g_root.size() + 1);
        bool ok = true;
        if (!g_packDirs.count(dir)) {
            SceIoStat ds{};
            ok = sceIoGetstat(dir.c_str(), &ds) >= 0 &&
                 appendRec(kRecDir, dir.substr(g_root.size() + 1), nullptr, 0, &ds.st_mtime);
            if (ok) g_packDirs.insert(dir);
        }
        if (ok && appendRec(kRecFile, rel, data, (uint32_t)size, nullptr)) {
            ++g_added;
            plog("[fs-pack] cached %s open_ms=%.1f bytes=%u total=%u\n", rel.c_str(),
                    openUs / 1000.0, (unsigned)size, (unsigned)g_files.size());
        }
    }
    unlock();
}
// A missing name; remembered only in slow folders (a miss there scans the
// whole folder, ~3 s in Noelle).
void noteMissing(const std::string &full, uint64_t us) {
    const std::string dir = dirOf(full);
    lock();
    if (us >= kSlowOpenUs) g_slowDirs.insert(dir);
    if (g_slowDirs.count(dir) && !g_files.count(full)) g_missing.insert(full);
    unlock();
}
} // namespace slowdir
#endif

namespace hostimpl {
void setGameRoot(const std::string &root) {
#ifdef VITA
    slowdir::init();
#endif
    g_root = root;
}
} // namespace hostimpl

#ifdef VITA
// newlib's fread moved big files in small pieces (Troops.json, 12.5 MB, read
// at 3.8 MB/s); sceIoRead takes the whole buffer in large reads.
static FileData *readFileSceIo(const std::string &full) {
    if (FileData *cached = slowdir::read(full)) return cached;
    if (slowdir::knownMissing(full)) return nullptr;
    const uint64_t openStart = slowdir::nowUs();
    SceUID fd = sceIoOpen(full.c_str(), SCE_O_RDONLY, 0);
    const uint64_t openUs = slowdir::nowUs() - openStart;
    if (fd < 0) {
        // VitaSDK maps the low byte of a filesystem error to errno. A slow
        // device error does not mean a file is missing for the whole session.
        const int err = fd & 0xff;
        if (err == EINVAL) return nullptr; // invalid path, e.g. a nested mount prefix
        if (err == ENOENT && openUs < slowdir::kSlowOpenUs) {
            slowdir::noteMissing(full, openUs);
            return nullptr;
        }
        // Confirm an unusually slow ENOENT before treating it as a missing
        // game asset. An interrupted device read can otherwise poison the
        // negative cache for the rest of the session.
        slowdir::plog("[fs] retry open rc=%08x us=%llu %s\n", (unsigned)fd,
                      (unsigned long long)openUs, full.c_str());
        sceKernelDelayThread(2000);
        fd = sceIoOpen(full.c_str(), SCE_O_RDONLY, 0);
        if (fd < 0) {
            if (err == ENOENT && (fd & 0xff) == ENOENT) slowdir::noteMissing(full, openUs);
            return nullptr;
        }
    }
    const SceOff end = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (end < 0 || end > 0x7fffffff || sceIoLseek(fd, 0, SCE_SEEK_SET) != 0) {
        slowdir::plog("[fs] seek failed end=%lld %s\n", (long long)end, full.c_str());
        sceIoClose(fd);
        return nullptr;
    }
    FileData *fd2 = new (std::nothrow) FileData();
    if (!fd2) { sceIoClose(fd); return nullptr; }
    fd2->size = (size_t)end;
    fd2->data = new (std::nothrow) uint8_t[fd2->size ? fd2->size : 1];
    if (!fd2->data) { sceIoClose(fd); delete fd2; return nullptr; }
    size_t got = 0;
    while (got < fd2->size) {
        const size_t chunk = std::min<size_t>(fd2->size - got, 4u << 20);
        const int rc = sceIoRead(fd, fd2->data + got, (SceSize)chunk);
        if (rc <= 0) break;
        got += (size_t)rc;
    }
    sceIoClose(fd);
    if (got != fd2->size) {
        slowdir::plog("[fs] readFile short sceIoRead path=%s expected=%u got=%u\n",
                full.c_str(), (unsigned)fd2->size, (unsigned)got);
        freeFile(fd2);
        return nullptr;
    }
    slowdir::noteOpen(full, openUs, fd2->data, fd2->size);
    return fd2;
}
#endif

static std::string resolveCaseInsensitive(const std::string &full) {
    // Strip trailing slashes (preserving "/" or "ux0:/").
    std::string trimmed = full;
    while (trimmed.size() > 1 && trimmed.back() == '/' &&
           !(trimmed.size() >= 2 && trimmed[trimmed.size() - 2] == ':')) {
        trimmed.pop_back();
    }
    struct stat st{};
    if (stat(trimmed.c_str(), &st) == 0) return trimmed;

    // Walk component-by-component from the deepest existing prefix (starting at
    // g_root when under the game tree) so mismatched directory casing like
    // "/Languages/en/file.HERO" resolves to "/languages/en/file.HERO".
    std::string cur;
    size_t pos = 0;
    if (!g_root.empty() && trimmed.size() > g_root.size() &&
        trimmed.compare(0, g_root.size(), g_root) == 0 &&
        trimmed[g_root.size()] == '/') {
        cur = g_root;
        pos = g_root.size() + 1;
    } else if (trimmed.size() >= 5 && trimmed[3] == ':' && trimmed[4] == '/') {
        cur = trimmed.substr(0, 5);
        pos = 5;
    } else if (!trimmed.empty() && trimmed[0] == '/') {
        cur = "/";
        pos = 1;
    } else {
        cur = ".";
        pos = 0;
    }

    while (pos < trimmed.size()) {
        while (pos < trimmed.size() && trimmed[pos] == '/') ++pos;
        if (pos >= trimmed.size()) break;
        size_t next = trimmed.find('/', pos);
        std::string comp = (next == std::string::npos)
            ? trimmed.substr(pos) : trimmed.substr(pos, next - pos);
        pos = (next == std::string::npos) ? trimmed.size() : next + 1;
        if (comp.empty() || comp == ".") continue;

        std::string candidate = (cur.empty() || cur.back() == '/')
            ? (cur + comp) : (cur + "/" + comp);
        if (stat(candidate.c_str(), &st) == 0) {
            cur = std::move(candidate);
            continue;
        }
#ifdef VITA
        // Vita file systems ignore case, and listing a big folder costs
        // minutes (sceIoDread rescans per entry).
        if (slowdir::slowDir(cur)) return full;
#endif
        DIR *dp = opendir(cur.c_str());
        if (!dp) return full;
        std::string matched;
        while (struct dirent *de = readdir(dp)) {
            const char *name = de->d_name;
            if (strlen(name) != comp.size()) continue;
            bool eq = true;
            for (size_t i = 0; i < comp.size(); ++i) {
                if (std::tolower((unsigned char)name[i]) != std::tolower((unsigned char)comp[i])) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                matched = (cur.empty() || cur.back() == '/')
                    ? (cur + name) : (cur + "/" + name);
                break;
            }
        }
        closedir(dp);
        if (matched.empty()) return full;
        cur = std::move(matched);
    }
    return cur.empty() ? full : cur;
}

static bool isInvalidFsPath(const std::string &p) {
    if (p.empty() || p.size() >= 1024) return true;
    if (p.rfind("data:", 0) == 0 || p.rfind("blob:", 0) == 0 ||
        p.rfind("http://", 0) == 0 || p.rfind("https://", 0) == 0 ||
        p.rfind("javascript:", 0) == 0) {
        return true;
    }
    for (unsigned char c : p) {
        if (c == '\n' || c == '\r') return true;
    }
    return false;
}

FileData *readFile(const std::string &path) {
    if (isInvalidFsPath(path)) return nullptr;
    std::string full = resolveUrl(path);
    if (isInvalidFsPath(full)) return nullptr;
#ifdef VITA
    if (FileData *fast = readFileSceIo(full)) return fast;
    if (slowdir::knownMissing(full)) return nullptr;
#endif
    FILE *f = fopen(full.c_str(), "rb");
    if (!f) {
        std::string ci = resolveCaseInsensitive(full);
        if (ci != full) f = fopen(ci.c_str(), "rb");
    }
    if (!f) {
        // try raw path (already resolved by caller)
        f = fopen(path.c_str(), "rb");
        if (!f) {
            fprintf(stderr, "[fs] readFile open failed path=%.200s resolved=%.200s errno=%d\n",
                    path.c_str(), full.c_str(), errno);
            return nullptr;
        }
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "[fs] readFile seek-end failed path=%s errno=%d\n",
                path.c_str(), errno);
        fclose(f);
        return nullptr;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fprintf(stderr, "[fs] readFile ftell failed path=%s errno=%d\n",
                path.c_str(), errno);
        fclose(f);
        return nullptr;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "[fs] readFile seek-start failed path=%s errno=%d\n",
                path.c_str(), errno);
        fclose(f);
        return nullptr;
    }
    FileData *fd = new (std::nothrow) FileData();
    if (!fd) {
        fprintf(stderr, "[fs] readFile metadata OOM path=%s size=%ld\n",
                path.c_str(), sz);
        fclose(f);
        return nullptr;
    }
    fd->size = static_cast<size_t>(sz);
    fd->data = new (std::nothrow) uint8_t[fd->size ? fd->size : 1];
    if (!fd->data) {
        fprintf(stderr, "[fs] readFile payload OOM path=%s size=%ld\n",
                path.c_str(), sz);
        fclose(f);
        freeFile(fd);
        return nullptr;
    }
    size_t got = fread(fd->data, 1, fd->size, f);
    if (got != fd->size) {
        fprintf(stderr, "[fs] readFile short read path=%s expected=%u got=%u errno=%d ferror=%d\n",
                path.c_str(), (unsigned)fd->size, (unsigned)got, errno, ferror(f));
        fclose(f);
        freeFile(fd);
        return nullptr;
    }
    fclose(f);
    return fd;
}

void freeFile(FileData *f) {
    if (f) {
        delete[] f->data;
        delete f;
    }
}

bool fileExists(const std::string &path) {
    if (isInvalidFsPath(path)) return false;
    struct stat st;
    std::string full = resolveUrl(path);
    if (isInvalidFsPath(full)) return false;
#ifdef VITA
    if (slowdir::cachedSize(full, nullptr)) return true;
    if (slowdir::knownMissing(full)) return false;
    const uint64_t t0 = slowdir::nowUs();
    if (stat(full.c_str(), &st) == 0) return true;
    if (errno == ENOENT) slowdir::noteMissing(full, slowdir::nowUs() - t0);
#else
    if (stat(full.c_str(), &st) == 0) return true;
#endif
    std::string ci = resolveCaseInsensitive(full);
    return ci != full && stat(ci.c_str(), &st) == 0;
}

bool mkdirs(const std::string &path) {
    std::string full = resolveUrl(path);
    std::string cur;
    for (char ch : full) {
        cur += ch;
        if (ch == '/') {
            mkdir(cur.c_str(), 0755);
        }
    }
    return mkdir(full.c_str(), 0755) == 0 || errno == EEXIST;
}

bool writeFile(const std::string &path, const uint8_t *data, size_t size) {
    std::string full = resolveUrl(path);
#ifdef VITA
    slowdir::forget(full);
#endif
    // ensure parent dirs
    size_t slash = full.find_last_of('/');
    if (slash != std::string::npos) mkdirs(full.substr(0, slash));
    FILE *f = fopen(full.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, size, f) == size;
    fclose(f);
    return ok;
}

bool removeFile(const std::string &path) {
    std::string full = resolveUrl(path);
#ifdef VITA
    slowdir::forget(full);
#endif
    if (std::remove(full.c_str()) == 0) return true;
    std::string ci = resolveCaseInsensitive(full);
    if (ci != full && std::remove(ci.c_str()) == 0) return true;
    // readFile() also permits already-resolved/raw paths; mirror that behavior.
    if (full != path && std::remove(path.c_str()) == 0) return true;
    return false;
}

XhrResult *xhrGet(const std::string &url) {
    FileData *f = readFile(url);
    XhrResult *r = new XhrResult();
    if (!f) {
        r->status = 404;
        r->data = nullptr;
        r->size = 0;
        return r;
    }
    r->status = 200;
    r->size = f->size;
    r->data = f->data;
    delete f; // keep data buffer alive, free separately
    // NOTE: no decryption here. The engine's Decrypter handles .rpgmv*
    // itself (header check + XOR + blob URL). Decrypting in the host layer
    // would break Decrypter.decryptArrayBuffer's signature validation.
    return r;
}

void freeXhr(XhrResult *r) {
    if (r) {
        delete[] r->data;
        delete r;
    }
}

static thread_local const char *g_lastDecodeFailure = "";
const char *lastDecodeFailure() { return g_lastDecodeFailure; }
void freeImage(uint8_t *pixels) { stbi_image_free(pixels); }

namespace {
struct PngSource { const uint8_t *data; size_t size, pos; };
void pngRead(png_structp png, png_bytep out, png_size_t n) {
    PngSource *src = (PngSource *)png_get_io_ptr(png);
    if (n > src->size - src->pos) png_error(png, "truncated");
    memcpy(out, src->data + src->pos, n);
    src->pos += n;
}
void pngWarn(png_structp, png_const_charp) {}
void pngFail(png_structp png, png_const_charp msg) {
    g_lastDecodeFailure = "png error";
    (void)msg;
    png_longjmp(png, 1);
}
// Kept free of C++ objects with destructors: libpng errors longjmp out.
int decodePngRows(png_structp png, png_infop info, PngSource *src, int *outW,
                  int *outH, uint8_t *(*alloc)(void *, int, int), void *ctx) {
    if (setjmp(png_jmpbuf(png))) return 0;
    png_set_read_fn(png, src, pngRead);
    // Like stb_image: tolerate bad checksums and benign errors.
    png_set_crc_action(png, PNG_CRC_QUIET_USE, PNG_CRC_QUIET_USE);
    png_set_benign_errors(png, 1);
    png_read_info(png, info);
    png_uint_32 w = 0, h = 0;
    int depth = 0, type = 0, interlace = 0;
    png_get_IHDR(png, info, &w, &h, &depth, &type, &interlace, nullptr, nullptr);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) { g_lastDecodeFailure = "bad size"; return 0; }
    png_set_expand(png);                       // palette, low-bit gray, tRNS
    png_set_strip_16(png);                     // 16-bit -> 8 (stb truncates too)
    if (type == PNG_COLOR_TYPE_GRAY || type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (!(type & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_add_alpha(png, 0xff, PNG_FILLER_AFTER);
    const int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (png_size_t)w * 4) {
        g_lastDecodeFailure = "png row layout"; return 0;
    }
    uint8_t *dst = alloc(ctx, (int)w, (int)h);
    if (!dst) { g_lastDecodeFailure = "outofmem"; return 0; }
    for (int pass = 0; pass < passes; ++pass)
        for (png_uint_32 y = 0; y < h; ++y)
            png_read_row(png, dst + (size_t)y * w * 4, nullptr);
    png_read_end(png, nullptr);
    *outW = (int)w;
    *outH = (int)h;
    return 1;
}
} // namespace

namespace {
struct StripJob {
    int stripRows;
    int (*begin)(void *, int, int);
    int (*rows)(void *, int, int, uint8_t *);
    void *ctx;
    uint8_t *buf;      // freed by the caller (longjmp-safe)
    int declined;
};
int decodePngStripRows(png_structp png, png_infop info, PngSource *src, StripJob *job) {
    if (setjmp(png_jmpbuf(png))) return 0;
    png_set_read_fn(png, src, pngRead);
    png_set_crc_action(png, PNG_CRC_QUIET_USE, PNG_CRC_QUIET_USE);
    png_set_benign_errors(png, 1);
    png_read_info(png, info);
    png_uint_32 w = 0, h = 0;
    int depth = 0, type = 0, interlace = 0;
    png_get_IHDR(png, info, &w, &h, &depth, &type, &interlace, nullptr, nullptr);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) { g_lastDecodeFailure = "bad size"; return 0; }
    if (interlace != PNG_INTERLACE_NONE) { job->declined = 1; return 0; }
    png_set_expand(png);
    png_set_strip_16(png);
    if (type == PNG_COLOR_TYPE_GRAY || type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (!(type & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_add_alpha(png, 0xff, PNG_FILLER_AFTER);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (png_size_t)w * 4) {
        g_lastDecodeFailure = "png row layout"; return 0;
    }
    if (!job->begin(job->ctx, (int)w, (int)h)) { job->declined = 1; return 0; }
    job->buf = (uint8_t *)malloc((size_t)w * 4 * job->stripRows);
    if (!job->buf) { g_lastDecodeFailure = "outofmem"; return 0; }
    for (png_uint_32 y = 0; y < h; y += job->stripRows) {
        const int n = (int)std::min<png_uint_32>(job->stripRows, h - y);
        for (int r = 0; r < n; ++r)
            png_read_row(png, job->buf + (size_t)r * w * 4, nullptr);
        if (!job->rows(job->ctx, (int)y, n, job->buf)) {
            g_lastDecodeFailure = "strip sink failed"; return 0;
        }
    }
    png_read_end(png, nullptr);
    return 1;
}
} // namespace

int decodePngStrips(const uint8_t *data, size_t size, int stripRows,
                    int (*begin)(void *ctx, int w, int h),
                    int (*rows)(void *ctx, int y, int n, uint8_t *rgba),
                    void *ctx) {
    g_lastDecodeFailure = "";
    if (size < 8 || png_sig_cmp(data, 0, 8) != 0) return -1;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr,
                                             pngFail, pngWarn);
    if (!png) { g_lastDecodeFailure = "outofmem"; return 0; }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        g_lastDecodeFailure = "outofmem";
        return 0;
    }
    PngSource src{data, size, 0};
    StripJob job{stripRows > 0 ? stripRows : 64, begin, rows, ctx, nullptr, 0};
    const int ok = decodePngStripRows(png, info, &src, &job);
    png_destroy_read_struct(&png, &info, nullptr);
    free(job.buf);
    if (!ok && job.declined) return -2;
    return ok;
}

namespace {
bool isWebp(const uint8_t *data, size_t size) {
    return size >= 12 && memcmp(data, "RIFF", 4) == 0 &&
           memcmp(data + 8, "WEBP", 4) == 0;
}

int decodeWebpInto(const uint8_t *data, size_t size, int *outW, int *outH,
                   uint8_t *(*alloc)(void *, int, int), void *ctx) {
    WebPDecoderConfig config;
    if (!WebPInitDecoderConfig(&config) ||
        WebPGetFeatures(data, size, &config.input) != VP8_STATUS_OK) {
        g_lastDecodeFailure = "webp header";
        return 0;
    }
    if (config.input.has_animation) {
        g_lastDecodeFailure = "animated webp unsupported";
        return 0;
    }

    const int w = config.input.width;
    const int h = config.input.height;
    uint8_t *pixels = alloc(ctx, w, h);
    if (!pixels) {
        g_lastDecodeFailure = "outofmem";
        return 0;
    }

    // Decode straight RGBA into the caller's buffer. Canvas code handles
    // premultiplication and prepacking just as it does for PNG.
    config.output.colorspace = MODE_RGBA;
    config.output.is_external_memory = 1;
    config.output.u.RGBA.rgba = pixels;
    config.output.u.RGBA.stride = w * 4;
    config.output.u.RGBA.size = (size_t)w * h * 4;
    const VP8StatusCode result = WebPDecode(data, size, &config);
    WebPFreeDecBuffer(&config.output);
    if (result != VP8_STATUS_OK) {
        g_lastDecodeFailure = result == VP8_STATUS_OUT_OF_MEMORY ? "outofmem" : "webp decode";
        return 0;
    }

    *outW = w;
    *outH = h;
    return 1;
}
} // namespace

int decodeImageInto(const uint8_t *data, size_t size, int *outW, int *outH,
                    uint8_t *(*alloc)(void *ctx, int w, int h), void *ctx) {
    g_lastDecodeFailure = "";
    if (isWebp(data, size))
        return decodeWebpInto(data, size, outW, outH, alloc, ctx);
    if (size < 8 || png_sig_cmp(data, 0, 8) != 0) return -1;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr,
                                             pngFail, pngWarn);
    if (!png) { g_lastDecodeFailure = "outofmem"; return 0; }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        g_lastDecodeFailure = "outofmem";
        return 0;
    }
    PngSource src{data, size, 0};
    const int ok = decodePngRows(png, info, &src, outW, outH, alloc, ctx);
    png_destroy_read_struct(&png, &info, nullptr);
    return ok;
}

int decodeImage(const uint8_t *data, size_t size, int *outW, int *outH,
                uint8_t **outPixels) {
    int w, h, comp;
    g_lastDecodeFailure = "";
    if (isWebp(data, size)) {
        uint8_t *pixels = nullptr;
        auto allocate = [](void *ctx, int width, int height) -> uint8_t * {
            auto &buf = *static_cast<uint8_t **>(ctx);
            buf = static_cast<uint8_t *>(STBI_MALLOC((size_t)width * height * 4));
            return buf;
        };
        const int result = decodeWebpInto(data, size, outW, outH, allocate, &pixels);
        if (!result) {
            freeImage(pixels);
            return 0;
        }
        *outPixels = pixels;
        return 1;
    }
    uint8_t *px = stbi_load_from_memory(data, (int)size, &w, &h, &comp, 4);
    if (!px) {
        const char *reason = stbi_failure_reason();
        g_lastDecodeFailure = reason ? reason : "unknown";
#ifdef VITA
        bool pngHeader = false;
        uint32_t pngW = 0, pngH = 0;
        static const uint8_t pngSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
        if (size >= 24 && memcmp(data, pngSig, sizeof(pngSig)) == 0 &&
            memcmp(data + 12, "IHDR", 4) == 0) {
            pngHeader = true;
            auto be32 = [](const uint8_t *p) -> uint32_t {
                return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
            };
            pngW = be32(data + 16);
            pngH = be32(data + 20);
        }
        const struct mallinfo after = mallinfo();
        fprintf(stderr,
                "[img-decode] stb failure input=%u png=%d %ux%u reason=%s heap=%u/%uMB free=%uMB top=%uKB\n",
                (unsigned)size, pngHeader ? 1 : 0,
                (unsigned)pngW, (unsigned)pngH,
                reason ? reason : "unknown",
                (unsigned)(after.uordblks / (1024 * 1024)),
                (unsigned)(after.arena / (1024 * 1024)),
                (unsigned)(after.fordblks / (1024 * 1024)),
                (unsigned)(after.keepcost / 1024));
#else
        fprintf(stderr, "[img-decode] stb failure input=%u reason=%s\n",
                (unsigned)size, reason ? reason : "unknown");
#endif
        return 0;
    }
    *outW = w;
    *outH = h;
    *outPixels = px;
    return 1; // texture id assigned by renderer; for CPU path we use raw pixels
}

int decodeAudio(const uint8_t *data, size_t size, float **outPcm,
                int *outChannels, int *outSampleRate) {
    // stb_vorbis needs the buffer to remain alive during decode; it copies.
    int channels, sampleRate;
    short *samples;
    int n = stb_vorbis_decode_memory(data, (int)size, &channels, &sampleRate,
                                     &samples);
    if (n <= 0) return 0;
    float *f32 = new float[(size_t)n * channels];
    for (size_t i = 0; i < (size_t)n * channels; i++) {
        f32[i] = samples[i] / 32768.0f;
    }
    free(samples);
    *outPcm = f32;
    *outChannels = channels;
    *outSampleRate = sampleRate;
    return n;
}

void pumpFrame() {
    // host loop is driven from main.cpp; this is a no-op on host.
}

std::vector<std::string> listDir(const std::string &path) {
    std::vector<std::string> names;
    if (isInvalidFsPath(path)) return names;
    std::string full = resolveUrl(path);
    if (isInvalidFsPath(full)) return names;
    DIR *d = opendir(full.c_str());
    if (!d) {
        std::string ci = resolveCaseInsensitive(full);
        if (ci != full) d = opendir(ci.c_str());
    }
    if (!d) return names;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        names.push_back(e->d_name);
    }
    closedir(d);
    return names;
}

bool appendFile(const std::string &path, const uint8_t *data, size_t size) {
    std::string full = resolveUrl(path);
#ifdef VITA
    slowdir::forget(full);
#endif
    size_t slash = full.find_last_of('/');
    if (slash != std::string::npos) mkdirs(full.substr(0, slash));
    FILE *f = fopen(full.c_str(), "ab");
    if (!f) return false;
    bool ok = fwrite(data, 1, size, f) == size;
    fclose(f);
    return ok;
}

StatInfo statPath(const std::string &path) {
    StatInfo info{false, false, 0};
    if (isInvalidFsPath(path)) return info;
    std::string full = resolveUrl(path);
    if (isInvalidFsPath(full)) return info;
#ifdef VITA
    long long cachedBytes = 0;
    if (slowdir::cachedSize(full, &cachedBytes)) {
        info.exists = true;
        info.size = cachedBytes;
        return info;
    }
    if (slowdir::knownMissing(full)) return info;
#endif
    struct stat st;
    if (stat(full.c_str(), &st) == 0) {
        info.exists = true;
    } else {
        std::string ci = resolveCaseInsensitive(full);
        if (ci != full && stat(ci.c_str(), &st) == 0) {
            info.exists = true;
        } else if (full != path && stat(path.c_str(), &st) == 0) {
            info.exists = true;
        } else {
            return info;
        }
    }
    info.isDir = S_ISDIR(st.st_mode) != 0;
    info.size = static_cast<long long>(st.st_size);
    return info;
}


} // namespace host
