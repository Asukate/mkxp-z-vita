#include "vita_rescue.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <vector>
#include <zlib.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/appmgr.h>

extern "C" void vita_log(const char *msg);

namespace vita_rescue {
namespace {

constexpr const char *kRescueDir = "ux0:/data/hardrpg/rescue";
constexpr const char *kLastErrorPath = "ux0:/data/hardrpg/last-error.txt";
constexpr char kMagic[4] = {'H', 'R', 'M', 'Z'};

struct PendingJob {
    enum Kind { None, Flush, Clear } kind = None;
    std::string saveJson;
    std::string metaJson;
    std::string launcherJson;
};

struct RescueLwMutex {
    SceUID id = -1;
    void ensure() {
        if (id < 0) {
            id = sceKernelCreateMutex("rescue_mu", 0, 0, nullptr);
        }
    }
    void lock() {
        ensure();
        if (id >= 0) sceKernelLockMutex(id, 1, nullptr);
    }
    bool try_lock() {
        if (id < 0) return true;
        return sceKernelTryLockMutex(id, 1) >= 0;
    }
    void unlock() {
        if (id >= 0) sceKernelUnlockMutex(id, 1);
    }
};

RescueLwMutex g_mu;
SceUID g_wakeSema = -1;
static void wakeRescueWriter() {
    if (g_wakeSema >= 0) sceKernelSignalSema(g_wakeSema, 1);
}
std::string g_basePath;
std::atomic<bool> g_enabled{true};
std::string g_pausedNote; // game thread only
bool g_threadStarted = false;
bool g_stop = false;
bool g_writing = false;
pthread_t g_thread{};
PendingJob g_pending;

// Retained latest checkpoint in RAM so quick-exit or error-flush from an
// unsafe scene (battle/message/title) can still commit it cleanly.
std::vector<uint8_t> g_lastCompressed;
std::string g_lastMetaJson;
std::string g_lastLauncherJson;
bool g_hasLast = false;

void mkdirs(const std::string &path) {
    size_t root = path.find(":/");
    if (root == std::string::npos) return;
    for (size_t i = path.find('/', root + 2); i != std::string::npos;
         i = path.find('/', i + 1)) {
        sceIoMkdir(path.substr(0, i).c_str(), 0777);
    }
    sceIoMkdir(path.c_str(), 0777);
}

bool fileExists(const std::string &path) {
    SceIoStat st{};
    return sceIoGetstat(path.c_str(), &st) >= 0;
}

bool writeAll(const std::string &path, const void *data, size_t size) {
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    size_t left = size;
    while (left > 0) {
        int w = sceIoWrite(fd, p, static_cast<SceSize>(left));
        if (w <= 0) {
            sceIoClose(fd);
            return false;
        }
        p += w;
        left -= static_cast<size_t>(w);
    }
    return sceIoClose(fd) >= 0;
}

bool readAll(const std::string &path, std::vector<uint8_t> &out) {
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    SceOff sz = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (sz < 0 || sz > 64 * 1024 * 1024) {
        sceIoClose(fd);
        return false;
    }
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    out.resize(static_cast<size_t>(sz));
    size_t got = 0;
    while (got < out.size()) {
        int r = sceIoRead(fd, out.data() + got, static_cast<SceSize>(out.size() - got));
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    sceIoClose(fd);
    return got == out.size();
}

bool compressPayload(const std::string &raw, std::vector<uint8_t> &out) {
    const uint32_t rawLen = static_cast<uint32_t>(raw.size());
    uLongf bound = compressBound(rawLen);
    out.resize(8 + bound);
    std::memcpy(out.data(), kMagic, 4);
    out[4] = static_cast<uint8_t>(rawLen & 0xFF);
    out[5] = static_cast<uint8_t>((rawLen >> 8) & 0xFF);
    out[6] = static_cast<uint8_t>((rawLen >> 16) & 0xFF);
    out[7] = static_cast<uint8_t>((rawLen >> 24) & 0xFF);
    uLongf destLen = bound;
    int rc = compress2(out.data() + 8, &destLen,
                       reinterpret_cast<const Bytef *>(raw.data()),
                       rawLen, Z_BEST_SPEED);
    if (rc != Z_OK) {
        out.clear();
        return false;
    }
    out.resize(8 + destLen);
    return true;
}

bool decompressPayload(const std::vector<uint8_t> &in, std::string &out) {
    if (in.size() < 8 || std::memcmp(in.data(), kMagic, 4) != 0)
        return false;
    const uint32_t rawLen =
        static_cast<uint32_t>(in[4]) |
        (static_cast<uint32_t>(in[5]) << 8) |
        (static_cast<uint32_t>(in[6]) << 16) |
        (static_cast<uint32_t>(in[7]) << 24);
    if (rawLen > 64u * 1024u * 1024u)
        return false;
    out.resize(rawLen);
    uLongf destLen = rawLen;
    int rc = uncompress(reinterpret_cast<Bytef *>(&out[0]), &destLen,
                        in.data() + 8, static_cast<uLong>(in.size() - 8));
    if (rc != Z_OK || destLen != rawLen) {
        out.clear();
        return false;
    }
    return true;
}

void removeRescueFiles(const std::string &base) {
    if (base.empty()) return;
    sceIoRemove((base + ".json").c_str());
    sceIoRemove((base + ".left").c_str());
    sceIoRemove((base + ".rescue").c_str());
    sceIoRemove((base + ".meta").c_str());
    sceIoRemove((base + ".failed").c_str());
}

bool commitFiles(const std::string &base,
                 const std::vector<uint8_t> &compressed,
                 const std::string &metaJson,
                 const std::string &launcherJson,
                 bool markLeft) {
    if (base.empty() || compressed.empty() || metaJson.empty() || launcherJson.empty())
        return false;
    mkdirs(kRescueDir);
    // Remove commit marker first so a crash mid-write never leaves a torn set.
    sceIoRemove((base + ".json").c_str());
    sceIoRemove((base + ".left").c_str());
    sceIoRemove((base + ".failed").c_str());

    if (!writeAll(base + ".rescue", compressed.data(), compressed.size()))
        return false;
    if (!writeAll(base + ".meta", metaJson.data(), metaJson.size()))
        return false;
    if (markLeft) {
        const char one = '1';
        writeAll(base + ".left", &one, 1);
    }
    // .json is written LAST as the atomic commit marker for Model::rescue().
    return writeAll(base + ".json", launcherJson.data(), launcherJson.size());
}

void *writerThreadMain(void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_1);
    sceKernelChangeThreadPriority(0, 180);
    for (;;) {
        PendingJob job;
        std::string base;
        for (;;) {
            {
                std::lock_guard<RescueLwMutex> lk(g_mu);
                if (g_stop && g_pending.kind == PendingJob::None)
                    return nullptr;
                if (g_pending.kind != PendingJob::None) {
                    job = std::move(g_pending);
                    g_pending = PendingJob{};
                    base = g_basePath;
                    g_writing = true;
                    break;
                }
            }
            sceKernelWaitSema(g_wakeSema, 1, nullptr);
        }

        if (job.kind == PendingJob::Clear) {
            removeRescueFiles(base);
            std::lock_guard<RescueLwMutex> lk(g_mu);
            g_lastCompressed.clear();
            g_lastMetaJson.clear();
            g_lastLauncherJson.clear();
            g_hasLast = false;
        } else if (job.kind == PendingJob::Flush && !base.empty()) {
            std::vector<uint8_t> comp;
            if (compressPayload(job.saveJson, comp)) {
                const bool ok = commitFiles(base, comp, job.metaJson, job.launcherJson, false);
                if (ok) {
                    std::lock_guard<RescueLwMutex> lk(g_mu);
                    g_lastCompressed = std::move(comp);
                    g_lastMetaJson = std::move(job.metaJson);
                    g_lastLauncherJson = std::move(job.launcherJson);
                    g_hasLast = true;
                }
            }
        }

        {
            std::lock_guard<RescueLwMutex> lk(g_mu);
            g_writing = false;
        }
    }
    return nullptr;
}

void waitForWriterIdleLocked(std::unique_lock<RescueLwMutex> &lk) {
    while (g_writing || g_pending.kind != PendingJob::None) {
        lk.unlock();
        sceKernelDelayThread(2000);
        lk.lock();
    }
}

std::string jsonEscape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) out += ' ';
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string injectErrorField(const std::string &launcherJson, const std::string &errorMsg) {
    if (errorMsg.empty() || launcherJson.empty()) return launcherJson;
    size_t brace = launcherJson.rfind('}');
    if (brace == std::string::npos) return launcherJson;
    std::string out = launcherJson.substr(0, brace);
    if (out.find("\"error\"") == std::string::npos) {
        out += ",\"error\":\"";
        out += jsonEscape(errorMsg);
        out += "\"";
    }
    out += "}";
    return out;
}

} // namespace

void init(const std::string &gameKey) {
    g_mu.ensure();
    if (g_wakeSema < 0)
        g_wakeSema = sceKernelCreateSema("rescue_sem", 0, 0, 64, nullptr);
    std::lock_guard<RescueLwMutex> lk(g_mu);
    if (gameKey.size() == 16) {
        g_basePath = std::string(kRescueDir) + "/" + gameKey;
        mkdirs(kRescueDir);
    } else {
        g_basePath.clear();
    }
    if (!g_basePath.empty() && !g_threadStarted) {
        g_stop = false;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 128 * 1024);
        const int rc = pthread_create(&g_thread, &attr, writerThreadMain, nullptr);
        pthread_attr_destroy(&attr);
        if (rc == 0) {
            g_threadStarted = true;
            vita_log("[rescue] writer thread started\n");
        } else {
            vita_log("[rescue] writer thread create failed\n");
        }
    }
}

void shutdown() {
    bool joinable = false;
    pthread_t th{};
    {
        std::unique_lock<RescueLwMutex> lk(g_mu);
        if (!g_threadStarted) return;
        g_stop = true;
        wakeRescueWriter();
        th = g_thread;
        g_threadStarted = false;
        joinable = true;
    }
    if (joinable) {
        pthread_join(th, nullptr);
    }
}

bool available() {
    std::lock_guard<RescueLwMutex> lk(g_mu);
    return !g_basePath.empty();
}

void setEnabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }
void setPausedNote(const std::string &note) { g_pausedNote = note; }
std::string pausedNote() { return g_pausedNote; }
bool enabled() {
    if (!g_enabled.load(std::memory_order_relaxed)) return false;
    return available();
}

bool hasResumeRequest() {
    std::string base;
    {
        std::lock_guard<RescueLwMutex> lk(g_mu);
        base = g_basePath;
    }
    if (base.empty()) return false;
    const std::string resumePath = base + ".resume";
    if (!fileExists(resumePath)) return false;
    sceIoRemove(resumePath.c_str());
    return fileExists(base + ".rescue") && fileExists(base + ".meta");
}

bool readRescue(std::string &outMetaJson, std::string &outSaveJson) {
    std::string base;
    {
        std::lock_guard<RescueLwMutex> lk(g_mu);
        base = g_basePath;
    }
    if (base.empty()) return false;
    std::vector<uint8_t> metaRaw, rescueRaw;
    if (!readAll(base + ".meta", metaRaw) || !readAll(base + ".rescue", rescueRaw))
        return false;
    if (!decompressPayload(rescueRaw, outSaveJson))
        return false;
    outMetaJson.assign(reinterpret_cast<const char *>(metaRaw.data()), metaRaw.size());
    // Consume the commit marker so a second boot won't prompt again until a new checkpoint.
    sceIoRemove((base + ".json").c_str());
    sceIoRemove((base + ".left").c_str());
    // Retain in RAM so quick-exit or an immediate crash can still commit it.
    std::lock_guard<RescueLwMutex> lk(g_mu);
    g_lastCompressed = std::move(rescueRaw);
    g_lastMetaJson = outMetaJson;
    g_lastLauncherJson = outMetaJson;
    g_hasLast = true;
    return true;
}

void enqueueFlush(std::string saveJson, std::string metaJson, std::string launcherJson) {
    if (!enabled()) return;
    std::lock_guard<RescueLwMutex> lk(g_mu);
    if (g_basePath.empty() || !g_threadStarted) return;
    g_pending.kind = PendingJob::Flush;
    g_pending.saveJson = std::move(saveJson);
    g_pending.metaJson = std::move(metaJson);
    g_pending.launcherJson = std::move(launcherJson);
    wakeRescueWriter();
}

bool flushSync(const std::string &saveJson,
               const std::string &metaJson,
               const std::string &launcherJson,
               bool markLeft,
               const std::string &errorMsg) {
    if (!errorMsg.empty())
        writeLastError(errorMsg);
    if (!enabled()) return false;

    std::string base;
    std::vector<uint8_t> comp;
    std::string useMeta, useLauncher;
    {
        std::unique_lock<RescueLwMutex> lk(g_mu);
        if (g_basePath.empty()) return false;
        if (g_threadStarted)
            waitForWriterIdleLocked(lk);
        base = g_basePath;
        if (!saveJson.empty() && !metaJson.empty() && !launcherJson.empty()) {
            lk.unlock();
            if (!compressPayload(saveJson, comp))
                return false;
            useMeta = metaJson;
            useLauncher = errorMsg.empty() ? launcherJson : injectErrorField(launcherJson, errorMsg);
            const bool ok = commitFiles(base, comp, useMeta, useLauncher, markLeft);
            if (ok) {
                std::lock_guard<RescueLwMutex> lk2(g_mu);
                g_lastCompressed = std::move(comp);
                g_lastMetaJson = useMeta;
                g_lastLauncherJson = useLauncher;
                g_hasLast = true;
            }
            return ok;
        }
        if (!g_hasLast) return false;
        comp = g_lastCompressed;
        useMeta = g_lastMetaJson;
        useLauncher = errorMsg.empty() ? g_lastLauncherJson : injectErrorField(g_lastLauncherJson, errorMsg);
    }
    return commitFiles(base, comp, useMeta, useLauncher, markLeft);
}

void clear() {
    std::lock_guard<RescueLwMutex> lk(g_mu);
    if (g_basePath.empty()) return;
    if (g_threadStarted) {
        g_pending = PendingJob{};
        g_pending.kind = PendingJob::Clear;
        wakeRescueWriter();
    } else {
        removeRescueFiles(g_basePath);
        g_lastCompressed.clear();
        g_lastMetaJson.clear();
        g_lastLauncherJson.clear();
        g_hasLast = false;
    }
}

void writeFailed(const std::string &reason) {
    std::string base;
    {
        std::lock_guard<RescueLwMutex> lk(g_mu);
        base = g_basePath;
    }
    if (base.empty()) return;
    const std::string msg = reason.empty() ? "Resume failed" : reason;
    writeAll(base + ".failed", msg.data(), msg.size());
}

void writeLastError(const std::string &errorMsg) {
    if (errorMsg.empty()) return;
    mkdirs("ux0:/data/hardrpg");
    std::string text = "RPG Maker MV/MZ\n" + errorMsg + "\n";
    // Same handoff as the XP/VX engine's report: every HardRPG app shares
    // this folder, and a launcher shows last-error.txt only when
    // last-error.txt.owner names its own title. Without the owner file the
    // launcher filed MV/MZ errors in the history and never showed them.
    const std::string tmp = std::string(kLastErrorPath) + ".tmp";
    const std::string prev = std::string(kLastErrorPath) + ".prev";
    const std::string owner = std::string(kLastErrorPath) + ".owner";
    if (!writeAll(tmp, text.data(), text.size())) {
        sceIoRemove(tmp.c_str());
        return;
    }
    sceIoRemove(owner.c_str());
    char title[16] = {};
    if (sceAppMgrAppParamGetString(0, 12, title, sizeof(title)) >= 0 && title[0]) {
        const std::string ownerTmp = owner + ".tmp";
        if (!writeAll(ownerTmp, title, strlen(title)) ||
            sceIoRename(ownerTmp.c_str(), owner.c_str()) < 0)
            sceIoRemove(ownerTmp.c_str());
    }
    if (fileExists(kLastErrorPath)) {
        sceIoRemove(prev.c_str());
        sceIoRename(kLastErrorPath, prev.c_str());
    }
    if (sceIoRename(tmp.c_str(), kLastErrorPath) < 0)
        sceIoRemove(tmp.c_str());
}

bool onWriterThread() {
    // try_lock: the caller may be a thread that failed while holding g_mu.
    if (!g_mu.try_lock()) return true;
    const bool on = g_threadStarted && pthread_equal(pthread_self(), g_thread);
    g_mu.unlock();
    return on;
}

// ---- Save anywhere: numbered save states, apart from the game's own saves ----
namespace {
constexpr const char *kStateDir = "ux0:/data/hardrpg/states";
std::string stateBase(int slot) {
    std::string base;
    {
        std::lock_guard<RescueLwMutex> lk(g_mu);
        base = g_basePath;
    }
    if (base.empty() || slot < 1 || slot > 99) return std::string();
    size_t cut = base.rfind('/');
    return std::string(kStateDir) + "/" + base.substr(cut + 1) + "." + std::to_string(slot);
}
} // namespace

bool writeState(int slot, const std::string &saveJson, const std::string &metaJson) {
    const std::string base = stateBase(slot);
    if (base.empty() || saveJson.empty()) return false;
    std::vector<uint8_t> comp;
    if (!compressPayload(saveJson, comp)) return false;
    mkdirs(kStateDir);
    // Write beside, then swap in: a cut-off write never replaces a good state.
    if (!writeAll(base + ".state.tmp", comp.data(), comp.size()) ||
        !writeAll(base + ".meta.tmp", metaJson.data(), metaJson.size()))
        return false;
    sceIoRemove((base + ".state").c_str());
    sceIoRemove((base + ".meta").c_str());
    return sceIoRename((base + ".state.tmp").c_str(), (base + ".state").c_str()) >= 0 &&
           sceIoRename((base + ".meta.tmp").c_str(), (base + ".meta").c_str()) >= 0;
}

bool readState(int slot, std::string &outMetaJson, std::string &outSaveJson) {
    const std::string base = stateBase(slot);
    if (base.empty()) return false;
    std::vector<uint8_t> metaRaw, raw;
    if (!readAll(base + ".meta", metaRaw) || !readAll(base + ".state", raw)) return false;
    if (!decompressPayload(raw, outSaveJson)) return false;
    outMetaJson.assign(reinterpret_cast<const char *>(metaRaw.data()), metaRaw.size());
    return true;
}

std::string stateMeta(int slot) {
    const std::string base = stateBase(slot);
    std::vector<uint8_t> metaRaw;
    if (base.empty() || !fileExists(base + ".state") || !readAll(base + ".meta", metaRaw)) return std::string();
    return std::string(reinterpret_cast<const char *>(metaRaw.data()), metaRaw.size());
}

} // namespace vita_rescue
