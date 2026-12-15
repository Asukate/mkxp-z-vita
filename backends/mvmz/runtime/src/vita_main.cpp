// vita_main.cpp - PS Vita entry point.
//
// Same boot flow as the host spike (main.cpp), but video/input/presentation
// use vitaGL + SceCtrl instead of SDL2. The QuickJS engine, DOM shim, CPU
// canvas rasterizer, and host_fs layer are shared unchanged.

#include "jsbridge.h"
#ifdef QUICKJS_ON_V8
#include "v8_fast_runtime.h"
#endif
#include "host_fs.h"
#include "canvas2d.h"
#include "vita_mem.h"
#include "vita_render_thread.h"
#include "vita_canvas_backend.h"
#include "vita_effekseer.h"
#include "vita_shader_binary.h"
#include "fps_overlay.h"
#include "dom_shim.h"
#include "audio.h"
#include "video.h"
#include "vita_ime.h"
#include "vita_rescue.h"
#include "fault_helper/hrpg_fault.h"
#ifdef HARDRPG_IN_GAME_MENU
#include "vita_menu_layer.h"
#endif
#include <cstdio>
#include <ctime>
#include <cmath>
#include <algorithm>
#include <dirent.h>
#include <sys/stat.h>
#include <new>
#include <exception>
#include <cstdlib>
#include <malloc.h>
#include <cstring>
#include <cstdint>
#include <csignal>
#include <cstdarg>
#include <mutex>
#include <unistd.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <unistd.h>

#include <vitaGL.h>
extern "C" {
#include <vitashark.h>
}
#include <psp2/appmgr.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/modulemgr.h>
#include <atomic>
#include <pthread.h>
#include <psp2/sysmodule.h>
#include <psp2/power.h>

extern "C" {
#include "quickjs.h"
}

// ---- file log: Vita3K swallows stdout, so mirror to ux0:/data -------------
// Native Vita kernel mutex + sceIoWrite avoid pthread-embedded/newlib stdio locks
// from the raw sceKernelCreateThread log_writer thread.
struct LogLwMutex {
    SceUID id = -1;
    void ensure(const char *name) {
        if (id < 0) {
            id = sceKernelCreateMutex(name, 0, 0, nullptr);
        }
    }
    void lock() {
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

static SceUID g_logFd = -1;
static LogLwMutex g_logMutex;
static size_t g_logBytes = 0;
static constexpr size_t kRuntimeLogLimit = 4 * 1024 * 1024;

// Release builds write no log file while a game runs. Lines go to memory:
// the first 64 KB (boot: which game, settings, memory layout) and a ring
// of the latest ~256 KB. Only when the game stops with an error is that
// written to ux0:/data/hardrpg/crash-logs (newest 5 kept). The full log
// file (ux0:/data/fearhunger_log.txt, 4 MB budget, previous ones moved to
// ux0:/data/hardrpg/debug-logs, newest 10 kept) is written only when
// ux0:/data/mvmz_debug_log.flag exists or a bench/profile run asks for it.
static bool g_logToMemory = false;
static std::string g_logHead;
static std::string g_logRing;
static constexpr size_t kLogHeadBytes = 64 * 1024;
static constexpr size_t kLogRingBytes = 256 * 1024;
static void appendMemoryLog(const char *msg, size_t bytes) {
    if (g_logHead.size() < kLogHeadBytes) {
        const size_t take = std::min(bytes, kLogHeadBytes - g_logHead.size());
        g_logHead.append(msg, take);
        msg += take;
        bytes -= take;
        if (!bytes) return;
    }
    if (g_logRing.size() + bytes > kLogRingBytes) {
        // Drop the oldest third, cut at a line end.
        size_t cut = g_logRing.find('\n', kLogRingBytes / 3);
        cut = cut == std::string::npos ? g_logRing.size() : cut + 1;
        g_logRing.erase(0, cut);
    }
    g_logRing.append(msg, bytes);
}
static inline bool logBudgetSpent() {
    return !g_logToMemory && g_logBytes >= kRuntimeLogLimit;
}

// Both native and JavaScript diagnostics share one per-launch budget. The
// caller holds g_logMutex, including while updating the byte count.
// Once the writer thread runs, lines only go into g_logPending here; the
// thread writes them out. A write to the memory card can block for seconds
// now and then (seen as 2 s freezes every few minutes when it was done on
// the game thread), so the game thread never waits on the card.
static std::string g_logPending;            // guarded by g_logMutex
static std::string g_logFlushBuf;           // reused by writer thread (no per-flush malloc/free)
static LogLwMutex g_logSinkMutex;
static std::atomic<bool> g_logThreadOn{false};
static void writeLogSinks(const char *msg, size_t bytes) {
    if (g_logToMemory) {
        appendMemoryLog(msg, bytes);
    } else if (g_logFd >= 0) {
        size_t off = 0;
        while (off < bytes) {
            const int n = sceIoWrite(g_logFd, msg + off, (SceSize)(bytes - off));
            if (n <= 0) break;
            off += (size_t)n;
        }
    } else {
        fwrite(msg, 1, bytes, stdout);
    }
}
static void writeRuntimeLog(const char *msg, size_t length) {
    const size_t bytes = g_logToMemory ? length
                       : std::min(length, kRuntimeLogLimit - std::min(g_logBytes, kRuntimeLogLimit));
    if (!bytes) return;
    g_logBytes += bytes;
    if (g_logThreadOn.load(std::memory_order_relaxed)) g_logPending.append(msg, bytes);
    else writeLogSinks(msg, bytes);
}
// Writes whatever is pending. From a signal or terminate handler the lock may
// be held by the interrupted code, so those only try it.
static void flushRuntimeLog(bool tryOnly) {
    if (tryOnly) {
        if (!g_logMutex.try_lock()) return;
        if (!g_logPending.empty()) {
            writeLogSinks(g_logPending.data(), g_logPending.size());
            g_logPending.clear();
        }
        g_logMutex.unlock();
        return;
    }
    std::lock_guard<LogLwMutex> sinkLock(g_logSinkMutex);
    g_logMutex.lock();
    if (g_logPending.empty()) {
        g_logMutex.unlock();
        return;
    }
    g_logFlushBuf.swap(g_logPending);
    g_logMutex.unlock();
    writeLogSinks(g_logFlushBuf.data(), g_logFlushBuf.size());
    g_logFlushBuf.clear();
}
static int logWriterThread(SceSize, void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_1);
    sceKernelChangeThreadPriority(0, 180);
    for (;;) {
        sceKernelDelayThread(100 * 1000);
        flushRuntimeLog(false);
    }
    return 0;
}

static std::atomic<uint64_t> g_logLockWaitMaxUs{0};
static uint64_t g_lastFrameEndUs = 0;
static void noteLockWait(uint64_t t0) {
    const uint64_t w = sceKernelGetProcessTimeWide() - t0;
    if (w > g_logLockWaitMaxUs.load(std::memory_order_relaxed)) g_logLockWaitMaxUs.store(w);
}
static void logV(const char *fmt, ...) {
    // VitaSDK's stdio stream locks can be no-ops. The mixer and main thread
    // share this FILE, so serialize formatting, the budget and both sinks.
    const uint64_t lockT0 = sceKernelGetProcessTimeWide();
    std::lock_guard<LogLwMutex> lock(g_logMutex);
    noteLockWait(lockT0);
    if (logBudgetSpent()) return;
    char message[2048];
    va_list ap;
    va_start(ap, fmt);
    const int length = vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    if (length > 0)
        writeRuntimeLog(message, std::min((size_t)length, sizeof(message) - 1));
}
// mallinfo() consolidates newlib's fast bins and walks every free bin under
// the malloc lock; on a big fragmented heap that can block for a long time.
// Every call goes through here so a slow one shows up in the log.
static struct mallinfo timedMallinfo(const char *site) {
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    struct mallinfo mi = mallinfo();
    const uint64_t us = sceKernelGetProcessTimeWide() - t0;
    if (us >= 20000) logV("[mallinfo-slow] site=%s ms=%.1f arena=%dMB used=%dMB free=%dMB\n", site, us / 1000.0,
                          mi.arena >> 20, mi.uordblks >> 20, mi.fordblks >> 20);
    return mi;
}
#include <fcntl.h>
// Strong override: bridge/backend diagnostics use the same bounded sink.
extern "C" void vita_log(const char *msg) {
    std::lock_guard<LogLwMutex> lock(g_logMutex);
    if (logBudgetSpent() || !msg) return;
    writeRuntimeLog(msg, strlen(msg));
}

// Diagnostic linker wrapper: trace every guest sceGxmCreateContext call.
// Vita3K does not flush an open stdio file if the guest crashes, so this
// dedicated trace opens/appends/closes on every line.
static void persistGxmTrace(const char *msg) {
    static int on = -1;
    if (on < 0) {
        FILE *t = std::fopen("ux0:/data/gxp_trace.flag", "rb");
        on = t ? 1 : 0;
        if (t) std::fclose(t);
    }
    if (!on) return;
    FILE *f = std::fopen("ux0:/data/gxm_trace.txt", "a");
    if (!f) return;
    std::fputs(msg, f);
    std::fclose(f);
}

extern "C" int __real_sceGxmCreateContext(
    const SceGxmContextParams *params, SceGxmContext **context);
extern "C" int __wrap_sceGxmCreateContext(
    const SceGxmContextParams *params, SceGxmContext **context) {
    char buf[256];
    const void *caller = __builtin_return_address(0);
    std::snprintf(buf, sizeof(buf),
                  "[gxm-wrap] create caller=%p params=%p host=%p hostSize=%u out=%p\n",
                  caller, params, params ? params->hostMem : nullptr,
                  params ? (unsigned)params->hostMemSize : 0u, context);
    persistGxmTrace(buf);
    vita_log(buf);

    const int rc = __real_sceGxmCreateContext(params, context);

    std::snprintf(buf, sizeof(buf),
                  "[gxm-wrap] create rc=0x%08x ctx=%p value=%p\n",
                  (unsigned)rc, context,
                  (context && rc >= 0) ? *context : nullptr);
    persistGxmTrace(buf);
    vita_log(buf);
    return rc;
}
// Emergency heap reserve (OMORI-style "free memory and retry" instead of
// dying): one block held from boot, released by the new-handler on the first
// failed C++ allocation; the frame loop then frees images, runs a full GC and
// takes the reserve again.
static constexpr size_t kMemReserveBytes = 8u << 20;
static void *g_memReserve = nullptr;
extern "C" unsigned int _newlib_heap_size_user;   // defined further down
#ifdef QUICKJS_ON_V8
extern "C" size_t v8_vita_data_bytes;   // defined further down
#endif
// Fatal-error state (see hrpg_fatal below).
extern "C" [[noreturn]] void hrpg_fatal(const char *what);
static void *volatile g_fatalCaller = nullptr;   // code that failed, for the report
static std::atomic<int> g_fatalOnce{0};
static volatile SceUID g_fatalThread = -1;
static char g_fatalScene[48] = "";
static volatile int g_fatalMap = -1;
static SceUID g_mainThreadId = -1;
// Bumped by the frame loop each time it finished an emergency cleanup
// (images released, full GC); worker threads waiting for memory watch it.
static std::atomic<unsigned> g_memCleanupGen{0};
static std::atomic<int> g_memWaiters{0};
extern "C" void vita_mem_cleanup_done() { g_memCleanupGen.fetch_add(1); }
extern "C" bool vita_mem_has_waiters() { return g_memWaiters.load() > 0; }
static volatile bool g_memEmergency = false;
static unsigned g_memEmergencies = 0;
extern "C" bool vita_mem_take_emergency() {
    if (!g_memEmergency) return false;
    g_memEmergency = false;
    return true;
}
extern "C" bool vita_mem_rearm() {
    if (!g_memReserve) g_memReserve = malloc(kMemReserveBytes);
    return g_memReserve != nullptr;
}

// Size and caller of the C++ allocation that failed, for the log. The caller
// is printed next to logInit's address so it can be mapped to the ELF.
static volatile size_t g_failedNewSize = 0;
static void *volatile g_failedNewCaller = nullptr;
static void logInit();
static void *vitaOperatorNew(size_t n, void *caller) {
    if (n == 0) n = 1;
    for (;;) {
        if (n >= vita_mem::kLargeThreshold) {
            if (void *big = vita_mem::allocLarge(n)) return big;
        }
        void *p = malloc(n);
        if (p) return p;
        if (vita_mem::reclaimCaches(n) > 0) {
            if (n >= vita_mem::kLargeThreshold) {
                if (void *big = vita_mem::allocLarge(n)) return big;
            }
            if (void *q = malloc(n)) return q;
        }
        g_failedNewSize = n;
        g_failedNewCaller = caller;
        std::new_handler h = std::get_new_handler();
        if (!h) hrpg_fatal("out of memory");
        h();
    }
}
static void *vitaOperatorNewNothrow(size_t n) noexcept {
    if (n == 0) n = 1;
    if (n >= vita_mem::kLargeThreshold) {
        if (void *big = vita_mem::allocLarge(n)) return big;
    }
    if (void *p = malloc(n)) return p;
    if (vita_mem::reclaimCaches(n) > 0) {
        if (n >= vita_mem::kLargeThreshold) {
            if (void *big = vita_mem::allocLarge(n)) return big;
        }
        if (void *q = malloc(n)) return q;
    }
    return nullptr;
}
static void *vitaOperatorNewAligned(size_t n, size_t al, bool noThrow, void *caller) {
    if (n == 0) n = 1;
    if (al < sizeof(void *)) al = sizeof(void *);
    for (;;) {
        if (n >= vita_mem::kLargeThreshold && al <= 4096u) {
            if (void *big = vita_mem::allocLarge(n)) return big;
        }
        if (void *p = memalign(al, n)) return p;
        if (vita_mem::reclaimCaches(n) > 0) {
            if (n >= vita_mem::kLargeThreshold && al <= 4096u) {
                if (void *big = vita_mem::allocLarge(n)) return big;
            }
            if (void *q = memalign(al, n)) return q;
        }
        if (noThrow) return nullptr;
        g_failedNewSize = n;
        g_failedNewCaller = caller;
        std::new_handler h = std::get_new_handler();
        if (!h) hrpg_fatal("out of memory");
        h();
    }
}
static inline void vitaOperatorDelete(void *p) noexcept {
    if (!p) return;
    if (vita_mem::freeIfLarge(p)) return;
    free(p);
}
void *operator new(size_t n) { return vitaOperatorNew(n, __builtin_return_address(0)); }
void *operator new[](size_t n) { return vitaOperatorNew(n, __builtin_return_address(0)); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return vitaOperatorNewNothrow(n); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return vitaOperatorNewNothrow(n); }
void *operator new(size_t n, std::align_val_t al) { return vitaOperatorNewAligned(n, (size_t)al, false, __builtin_return_address(0)); }
void *operator new[](size_t n, std::align_val_t al) { return vitaOperatorNewAligned(n, (size_t)al, false, __builtin_return_address(0)); }
void *operator new(size_t n, std::align_val_t al, const std::nothrow_t &) noexcept { return vitaOperatorNewAligned(n, (size_t)al, true, nullptr); }
void *operator new[](size_t n, std::align_val_t al, const std::nothrow_t &) noexcept { return vitaOperatorNewAligned(n, (size_t)al, true, nullptr); }
void operator delete(void *p) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p) noexcept { vitaOperatorDelete(p); }
void operator delete(void *p, size_t) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p, size_t) noexcept { vitaOperatorDelete(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { vitaOperatorDelete(p); }
void operator delete(void *p, std::align_val_t) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p, std::align_val_t) noexcept { vitaOperatorDelete(p); }
void operator delete(void *p, size_t, std::align_val_t) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p, size_t, std::align_val_t) noexcept { vitaOperatorDelete(p); }
void operator delete(void *p, std::align_val_t, const std::nothrow_t &) noexcept { vitaOperatorDelete(p); }
void operator delete[](void *p, std::align_val_t, const std::nothrow_t &) noexcept { vitaOperatorDelete(p); }

// Largest single block malloc can still hand out (halving probe, MB steps).
static unsigned largestFreeBlockMb() {
    for (unsigned mb = 64; mb >= 1; mb /= 2) {
        void *p = malloc((size_t)mb << 20);
        if (p) {
            // Refine upward in 1 MB steps up to the next power of two.
            unsigned best = mb;
            free(p);
            for (unsigned m = mb + 1; m < mb * 2; ++m) {
                void *q = malloc((size_t)m << 20);
                if (!q) break;
                free(q);
                best = m;
            }
            return best;
        }
    }
    return 0;
}

static std::string g_archivedLogPath;

// Short name of the game in a log ("Fear_Hunger_2_Termina"), for file names.
static std::string logSlugFrom(const std::string &txt) {
    std::string slug = "game";
    std::string rawPath;
    size_t p = txt.find("HardRPG selection project=");
    if (p != std::string::npos) {
        size_t a = p + strlen("HardRPG selection project=");
        size_t b = txt.find(" root=", a);
        if (b == std::string::npos) b = txt.find('\n', a);
        if (b != std::string::npos && b > a) rawPath = txt.substr(a, b - a);
    } else {
        p = txt.find("[boot] game root: ");
        if (p != std::string::npos) {
            size_t a = p + strlen("[boot] game root: ");
            size_t b = txt.find('\n', a);
            if (b != std::string::npos && b > a) rawPath = txt.substr(a, b - a);
        }
    }
    while (!rawPath.empty() && (rawPath.back() == '/' || rawPath.back() == '\r'))
        rawPath.pop_back();
    if (rawPath.size() > 4 && rawPath.compare(rawPath.size() - 4, 4, "/www") == 0)
        rawPath.erase(rawPath.size() - 4);
    size_t slash = rawPath.find_last_of('/');
    std::string base = (slash != std::string::npos) ? rawPath.substr(slash + 1) : rawPath;
    std::string clean;
    clean.reserve(32);
    bool prevSep = false;
    for (unsigned char c : base) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            clean.push_back((char)c);
            prevSep = false;
        } else if (!clean.empty() && !prevSep) {
            clean.push_back('_');
            prevSep = true;
        }
        if (clean.size() >= 32) break;
    }
    while (!clean.empty() && clean.back() == '_') clean.pop_back();
    if (!clean.empty()) slug = clean;
    return slug;
}

// A free "<dir>/mvmz-<date>-<time>-<game>.log" name.
static std::string newLogPath(const char *dir, const std::string &slug) {
    char ts[32] = "00000000-000000";
    std::time_t now = std::time(nullptr);
    if (now > 0) {
        if (struct tm *tmLocal = std::localtime(&now)) {
            snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d",
                     tmLocal->tm_year + 1900, tmLocal->tm_mon + 1, tmLocal->tm_mday,
                     tmLocal->tm_hour, tmLocal->tm_min, tmLocal->tm_sec);
        }
    }
    sceIoMkdir("ux0:/data/hardrpg", 0777);
    sceIoMkdir(dir, 0777);
    std::string dst = std::string(dir) + "/mvmz-" + ts + "-" + slug + ".log";
    for (int suffix = 2; suffix <= 99; ++suffix) {
        SceIoStat check{};
        if (sceIoGetstat(dst.c_str(), &check) < 0) break;
        char extra[16];
        snprintf(extra, sizeof(extra), "-%d", suffix);
        dst = std::string(dir) + "/mvmz-" + ts + "-" + slug + extra + ".log";
    }
    return dst;
}

// Keeps the newest `keep` mvmz-*.log files in dir (names sort by time).
static void pruneLogDir(const char *dir, size_t keep) {
    SceUID d = sceIoDopen(dir);
    if (d < 0) return;
    std::vector<std::string> names;
    SceIoDirent ent;
    for (;;) {
        memset(&ent, 0, sizeof(ent));
        if (sceIoDread(d, &ent) <= 0) break;
        const std::string n = ent.d_name;
        if (n.size() > 9 && n.compare(0, 5, "mvmz-") == 0 &&
            n.compare(n.size() - 4, 4, ".log") == 0)
            names.push_back(n);
    }
    sceIoDclose(d);
    if (names.size() <= keep) return;
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + keep < names.size(); ++i)
        sceIoRemove((std::string(dir) + "/" + names[i]).c_str());
}

static const char *kCrashLogDir = "ux0:/data/hardrpg/crash-logs";
static const char *kDebugLogDir = "ux0:/data/hardrpg/debug-logs";
static std::string g_crashLogPath;

// Release builds: on an error, write the in-memory log (boot part and the
// latest lines). Called from hrpg_fatal with the log lock free or abandoned.
static void writeCrashLog() {
    if (!g_logToMemory) return;
    const std::string dst = newLogPath(kCrashLogDir, logSlugFrom(g_logHead));
    SceUID fd = sceIoOpen(dst.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return;
    auto put = [fd](const char *p, size_t n) {
        while (n) {
            const int w = sceIoWrite(fd, p, (SceSize)n);
            if (w <= 0) return;
            p += w;
            n -= (size_t)w;
        }
    };
    put(g_logHead.data(), g_logHead.size());
    static const char gap[] = "\n[log] ... (older lines not kept) ...\n";
    if (!g_logRing.empty()) put(gap, sizeof(gap) - 1);
    put(g_logRing.data(), g_logRing.size());
    sceIoClose(fd);
    g_crashLogPath = dst;
    pruneLogDir(kCrashLogDir, 5);
}


static void archivePreviousPlaytestLog() {
    static const char *kActiveLog = "ux0:/data/fearhunger_log.txt";
    if (!vita_mem::ux0DataMayExist(kActiveLog))
        return;
    SceIoStat st{};
    if (sceIoGetstat(kActiveLog, &st) < 0 || st.st_size <= 0)
        return;
    std::string slug = "game";
    if (FILE *old = fopen(kActiveLog, "rb")) {
        char head[8192];
        size_t n = fread(head, 1, sizeof(head) - 1, old);
        fclose(old);
        slug = logSlugFrom(std::string(head, n));
    }
    const std::string dst = newLogPath(kDebugLogDir, slug);
    if (sceIoRename(kActiveLog, dst.c_str()) >= 0)
        g_archivedLogPath = dst;
    pruneLogDir(kDebugLogDir, 10);
}

static bool fileFlagExists(const char *path) {
    if (FILE *f = fopen(path, "rb")) {
        fclose(f);
        return true;
    }
    return false;
}

static void logInit() {
    g_mainThreadId = sceKernelGetThreadId();
    std::set_terminate([] {
        hrpg_fatal("std::terminate (an unhandled C++ error)");
    });
    std::set_new_handler([] {
        const struct mallinfo mi = mallinfo();
        const bool onMain = sceKernelGetThreadId() == g_mainThreadId;
        // First failure: hand back the reserve so this allocation can
        // succeed, and let the frame loop free memory at a safe point.
        if (g_memReserve) {
            free(g_memReserve);
            g_memReserve = nullptr;
            g_memEmergency = true;
            ++g_memEmergencies;
            logV("[alloc-failure] reserve released (n=%u) arena=%d used=%d free=%d "
                 "request=%u caller=%p logInit=%p thread=%s\n",
                 g_memEmergencies, mi.arena, mi.uordblks, mi.fordblks,
                 (unsigned)g_failedNewSize, g_failedNewCaller, (void *)&logInit,
                 onMain ? "main" : "worker");
            return;
        }
        static unsigned retries = 0;
        if (!onMain) {
            // A worker (image decode, audio, rescue writer) can wait: the main
            // thread frees images and runs a full GC at the end of its frame,
            // and that GC alone takes 1-3 s on a big heap. Felvidek closed
            // here after a save: the image worker gave up after 1 s while
            // the main thread was still in that GC (with 80 MB free, just not
            // 16 MB in one piece). Ask for cleanups and wait for up to two of
            // them to finish (at most 15 s) before giving up.
            g_memWaiters.fetch_add(1);
            const unsigned gen0 = g_memCleanupGen.load();
            for (int wait = 0; wait < 1500; ++wait) {
                if (void *again = malloc(g_failedNewSize)) {
                    free(again);
                    g_memWaiters.fetch_sub(1);
                    ++retries;
                    logV("[alloc-failure] retry %u: %u bytes free after %d ms on a worker "
                         "(cleanups=%u)\n", retries, (unsigned)g_failedNewSize, wait * 10,
                         g_memCleanupGen.load() - gen0);
                    return;
                }
                if (g_memCleanupGen.load() - gen0 >= 2) break;
                if (!g_memEmergency && g_memCleanupGen.load() == gen0) g_memEmergency = true;
                sceKernelDelayThread(10000);
            }
            g_memWaiters.fetch_sub(1);
        } else {
            // The main thread is the one that frees memory, so it cannot wait
            // for a cleanup; background workers may briefly hold big decode
            // buffers, so give them up to ~1 s.
            for (int wait = 0; wait < 100; ++wait) {
                void *again = malloc(g_failedNewSize);
                if (again) {
                    free(again);
                    ++retries;
                    logV("[alloc-failure] retry %u: %u bytes free after %d ms (used=%d free=%d)\n",
                         retries, (unsigned)g_failedNewSize, wait * 10,
                         mi.uordblks, mi.fordblks);
                    return;
                }
                sceKernelDelayThread(10000);
            }
        }
        logV("[alloc-failure] C++ allocation exhausted arena=%d used=%d free=%d "
             "request=%u caller=%p logInit=%p thread=%s\n",
             mi.arena, mi.uordblks, mi.fordblks, (unsigned)g_failedNewSize,
             g_failedNewCaller, (void *)&logInit, onMain ? "main" : "worker");
        if (onMain) {
            vita_canvas_backend::logBiggestCpuCopies("alloc-failure");
#ifdef QUICKJS_ON_V8
            char stack[400];
            JS_V8_StackSummary(stack, sizeof stack);
            logV("[alloc-failure] js=%s\n", stack[0] ? stack : "(native)");
#endif
        }
        char what[160];
        snprintf(what, sizeof what,
                 "out of memory, it needed %u KB in one block",
                 (unsigned)(g_failedNewSize >> 10));
        g_fatalCaller = g_failedNewCaller;
        hrpg_fatal(what);
    });
    g_memReserve = malloc(kMemReserveBytes);
    g_logPending.reserve(65536);
    g_logFlushBuf.reserve(65536);
    // The full log file is for development runs only.
    const bool fileLog =
        !fileFlagExists("ux0:/data/mvmz_no_log.flag") &&
        (fileFlagExists("ux0:/data/mvmz_debug_log.flag") ||
         fileFlagExists("ux0:/data/runtime_bench.flag") ||
         fileFlagExists("ux0:/data/runtime_profile.flag") ||
         fileFlagExists("ux0:/data/runtime_playtest.flag") ||
         fileFlagExists("ux0:/data/runtime_diagnostics.flag"));
    g_logMutex.ensure("log_mu");
    g_logSinkMutex.ensure("log_sink_mu");
    if (!fileLog) {
        g_logToMemory = true;
        g_logHead.reserve(kLogHeadBytes);
        g_logRing.reserve(kLogRingBytes + 4096);
        // 0.7.0 kept every session's log here; clear that pile once.
        pruneLogDir("ux0:/data/hardrpg/playtest-logs", 0);
    } else {
        archivePreviousPlaytestLog();
        SceUID fd = sceIoOpen("ux0:/data/fearhunger_log.txt",
                              SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (fd >= 0) {
            g_logFd = fd;
        }
        // Create with valid default priority (0x10000100), then lower to 180 inside the thread.
        SceUID lw = sceKernelCreateThread("log_writer", logWriterThread, 0x10000100, 0x10000, 0, 0, nullptr);
        if (lw >= 0 && sceKernelStartThread(lw, 0, nullptr) >= 0) {
            g_logThreadOn.store(true);
            logV("[vita] log_writer thread started (uid=0x%x)\n", (unsigned)lw);
        } else {
            logV("[vita] log_writer thread create/start failed (rc=0x%x)\n", (unsigned)lw);
        }
        if (!g_archivedLogPath.empty())
            logV("[log] archived previous session -> %s\n", g_archivedLogPath.c_str());
    }
    // raise(SIGABRT) from this thread (newlib keeps signal handlers per
    // thread, so the wrapped abort() below is what catches the others).
    signal(SIGABRT, [](int) { hrpg_fatal("SIGABRT"); });
}


static dom::Window g_win;
static JSRuntime *g_rt = nullptr;
static JSContext *g_ctx = nullptr;

// ---- GL resources ----------------------------------------------------------
// Canvas textures/FBOs are owned by vita_canvas_backend. vita_main only
// presents the backend's native textures to the display framebuffer.

// orthographic 2d projection: x right, y down, 0..816 / 0..624
static float g_proj[16];

static void buildProj(float w, float h) {
    // The offline Cg shader evaluates mul(wvp, position), and vitaGL copies
    // these 16 floats straight into the GXM default-uniform buffer. Store the
    // transform by rows rather than using OpenGL's column-major translation
    // slots; otherwise translation lands in the W row and clips the quad.
    memset(g_proj, 0, sizeof(g_proj));
    g_proj[0] = 2.0f / w;
    g_proj[3] = -1.0f;
    g_proj[5] = -2.0f / h;   // flip Y: screen top-left origin
    g_proj[7] = 1.0f;
    g_proj[10] = -1.0f;
    g_proj[15] = 1.0f;
}

static GLuint g_prog = 0;
static GLint g_uWvp = -1;
static GLint g_aPos = -1;
static GLint g_aUV = -1;

static bool g_forceCpuCanvas = false;
static bool g_dumpCanvasPixels = false;
struct CpuPresentTexture {
    GLuint texture = 0;
    int width = 0;
    int height = 0;
};
static std::unordered_map<dom::Canvas *, CpuPresentTexture> g_cpuPresentTextures;


// Native movie presentation. video.cpp binds each decoded SceAvPlayer YUV
// surface directly to a rotating vitaGL/GXM texture, so there is no CPU color
// conversion and no full-frame texture upload in the display loop.
static GLuint nativeVideoPresentTexture() {
    return (GLuint)vita_video::textureId();
}

static void shutdownVideoPresentTexture() {
    // Texture lifetime is owned by vita_video::shutdown().
}

// Dump frames come from ux0:/data/runtime_dump_frames.txt (comma or space
// separated); default 5,10,20,40. Data instead of code, so capturing a later
// moment costs an upload, not a rebuild.
static std::vector<uint32_t> g_dumpFrames;
static std::vector<uint32_t> loadDumpFrames() {
    std::vector<uint32_t> out;
    FILE *f = fopen("ux0:/data/runtime_dump_frames.txt", "rb");
    if (f) {
        char buf[512] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        uint32_t v = 0;
        bool any = false;
        for (size_t i = 0; i < n; i++) {
            char c = buf[i];
            bool digit = false;
            if (c >= '0') {
                if (c <= '9') digit = true;
            }
            if (digit) { v = v * 10 + (uint32_t)(c - '0'); any = true; }
            else { if (any) { out.push_back(v); v = 0; any = false; } }
        }
        if (any) out.push_back(v);
    }
    if (out.empty()) {
        out.push_back(5);
        out.push_back(10);
        out.push_back(20);
        out.push_back(40);
    }
    return out;
}
static bool dumpFrameWanted(uint32_t frameNo) {
    for (size_t i = 0; i < g_dumpFrames.size(); i++)
        if (g_dumpFrames[i] == frameNo) return true;
    return false;
}

static bool fileFlagPresent(const char *path) {
    if (!vita_mem::ux0DataMayExist(path)) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char raw[16] = {0};
    size_t n = fread(raw, 1, sizeof(raw) - 1, f);
    fclose(f);
    char t[16] = {0};
    size_t j = 0;
    for (size_t i = 0; i < n && j < sizeof(t) - 1; i++) {
        char c = raw[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        t[j++] = c;
    }
    if (j == 0) return true;
    const char *off[] = {"0", "false", "off", "no"};
    for (size_t k = 0; k < 4; k++) {
        const char *o = off[k];
        size_t l = 0; while (o[l]) l++;
        if (l == j) {
            size_t m = 0; while (m < l && t[m] == o[m]) m++;
            if (m == l) return false;
        }
    }
    return true;
}

// One game-screen capture per run, the first time the player can move on a
// map (the dungeon), plus the player sprite's state in the log. Used to catch
// the player going invisible between runs. Off with
// ux0:/data/runtime_no_mapshot.flag.
static bool g_mapShotDone = false;
static uint32_t g_mapShotStable = 0;
static void captureMapShotOnce(uint32_t frameNo) {
    if (g_mapShotDone || !g_ctx) return;
    const jsbridge::HarnessState st = jsbridge::harnessState(g_ctx);
    if (st.scene != "Scene_Map" || st.mapId <= 0 || !st.playerCanMove) {
        g_mapShotStable = 0;
        return;
    }
    // A few frames after control returns, so the fade-in is over.
    if (++g_mapShotStable < 8) return;
    g_mapShotDone = true;
    static const char kProbe[] = R"JS(
(function() {
    try {
        var p = $gamePlayer, out = 'char=' + p.characterName() + '/' + p.characterIndex() +
            ' transparent=' + p.isTransparent() + ' opacity=' + p.opacity() +
            ' pos=' + p.x + ',' + p.y + ' screen=' + p.screenX() + ',' + p.screenY();
        var sc = SceneManager._scene, ss = sc && sc._spriteset;
        var list = ss && ss._characterSprites || [];
        var found = 0;
        for (var i = 0; i < list.length; i++) {
            var s = list[i];
            if (s._character !== p) continue;
            found++;
            var b = s.bitmap, par = s.parent;
            out += ' | sprite visible=' + s.visible + ' alpha=' + s.alpha + ' opacity=' + s.opacity +
                ' xy=' + Math.round(s.x) + ',' + Math.round(s.y) +
                ' frame=' + s._frame.x + ',' + s._frame.y + ',' + s._frame.width + 'x' + s._frame.height +
                ' bmp=' + (b ? (b._url || '?') + ' ready=' + b.isReady() + ' ' + b.width + 'x' + b.height : 'none') +
                ' worldVisible=' + s.worldVisible + ' parentVisible=' + (par ? par.visible : 'noparent') +
                ' children=' + (par ? par.children.indexOf(s) + '/' + par.children.length : '-');
        }
        return out + ' sprites=' + list.length + ' playerSprites=' + found;
    } catch (e) { return 'probe error ' + e; }
})()
)JS";
    JSValue r = JS_Eval(g_ctx, kProbe, sizeof(kProbe) - 1, "<mapshot-probe>",
                        JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        JSValue exc = JS_GetException(g_ctx);
        JS_FreeValue(g_ctx, exc);
        logV("[mapshot] probe threw\n");
    } else {
        const char *txt = JS_ToCString(g_ctx, r);
        logV("[mapshot] frame=%u map=%d %s\n", frameNo, st.mapId, txt ? txt : "?");
        if (txt) JS_FreeCString(g_ctx, txt);
    }
    JS_FreeValue(g_ctx, r);
    // The screen is whichever DOM-attached canvas is largest (the present
    // loop draws every attached one); gameCanvas is not always set.
    dom::Canvas *c = nullptr;
    for (dom::Canvas *k : g_win.doc.allCanvases) {
        if (!k || !k->attachedToDOM || k->width <= 0 || k->height <= 0) continue;
        if (!c || k->width * k->height > c->width * c->height) c = k;
    }
    if (!c) c = g_win.doc.gameCanvas;
    if (!c || c->width <= 0 || c->height <= 0) {
        logV("[mapshot] no screen canvas\n");
        return;
    }
    sceIoMkdir("ux0:/data/mvshots", 0777);
    char path[160];
    snprintf(path, sizeof(path), "ux0:/data/mvshots/map%d_%lld_%dx%d.raw",
             st.mapId, (long long)time(nullptr), c->width, c->height);
    FILE *f = fopen(path, "wb");
    if (!f) {
        logV("[mapshot] open failed %s\n", path);
        return;
    }
    canvas2d::syncToCpu(c);
    fwrite(c->pixels.data(), 4, (size_t)c->width * c->height, f);
    fclose(f);
    logV("[mapshot] wrote %s\n", path);
}

static bool cpuCanvasFlagPresent() {
    return fileFlagPresent("ux0:/data/fearhunger_cpu_canvas.flag");
}

static GLuint cpuPresentTexture(dom::Canvas *c) {
    if (!c || c->width <= 0 || c->height <= 0) return 0;
    const size_t count = (size_t)c->width * c->height;
    if (c->pixels.size() < count) return 0;

    CpuPresentTexture &pt = g_cpuPresentTextures[c];
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!pt.texture || pt.width != c->width || pt.height != c->height) {
        if (pt.texture) glDeleteTextures(1, &pt.texture);
        glGenTextures(1, &pt.texture);
        glBindTexture(GL_TEXTURE_2D, pt.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c->width, c->height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
        pt.width = c->width;
        pt.height = c->height;
    } else {
        glBindTexture(GL_TEXTURE_2D, pt.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->width, c->height,
                        GL_RGBA, GL_UNSIGNED_BYTE, c->pixels.data());
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    c->dirty = false;
    return glGetError() == GL_NO_ERROR ? pt.texture : 0;
}

static void shutdownCpuPresentTextures() {
    for (auto &entry : g_cpuPresentTextures) {
        if (entry.second.texture)
            glDeleteTextures(1, &entry.second.texture);
    }
    g_cpuPresentTextures.clear();
}

static bool initGLPipelineImpl() {
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/present_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, "app0:/shaders/present_f.gxp");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    g_prog = glCreateProgram();
    glAttachShader(g_prog, vs);
    glAttachShader(g_prog, fs);
    glLinkProgram(g_prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(g_prog, sizeof(log), nullptr, log);
        printf("[gl] link failed: %s\n", log);
        glDeleteProgram(g_prog);
        g_prog = 0;
        return false;
    }
    g_uWvp = glGetUniformLocation(g_prog, "wvp");
    g_aPos = glGetAttribLocation(g_prog, "aPos");
    g_aUV = glGetAttribLocation(g_prog, "aUV");

    glUseProgram(g_prog);
    glUniformMatrix4fv(g_uWvp, 1, GL_FALSE, g_proj);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(g_prog, "uTex"), 0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    logV("[gl] program=%u wvp=%d aPos=%d aUV=%d err=0x%x\n",
         g_prog, g_uWvp, g_aPos, g_aUV, glGetError());
    return g_prog != 0 && g_uWvp >= 0 && g_aPos >= 0 && g_aUV >= 0;
}

static bool initGLPipeline() {
    bool ok = false;
    vita_render_thread::runSync([&] { ok = initGLPipelineImpl(); });
    return ok;
}

static void drawQuad(float x, float y, float w, float h) {
    // interleaved pos(3)+uv(2), triangle strip
    float verts[4 * 5] = {
        x,     y,     0,  0, 0,
        x + w, y,     0,  1, 0,
        x,     y + h, 0,  0, 1,
        x + w, y + h, 0,  1, 1,
    };
    glEnableVertexAttribArray(g_aPos);
    glEnableVertexAttribArray(g_aUV);
    glVertexAttribPointer(g_aPos, 3, GL_FLOAT, GL_FALSE, 20, verts);
    glVertexAttribPointer(g_aUV, 2, GL_FLOAT, GL_FALSE, 20, verts + 3);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// Area-style downscale for game canvases shown smaller than 1:1 (e.g. a
// 960x720 MV canvas fit to 544 lines = 0.756). One bilinear tap per screen
// pixel lands between source texels at an irregular phase, so 1-px font
// strokes get 25-100% weight and thin text breaks up. Four taps spread over
// the screen pixel's footprint, averaged with coverage 1/k at draw k, behave like
// a box filter. Compose all four taps in one fragment program for normal
// source-over canvases. Retain the four draws for CSS screen blending
// and as a fallback when the presentation shader is unavailable.
// ux0:/data/present_bilinear.flag restores the single tap for comparison.
struct DownscaleProgram {
    GLuint handle = 0;
    GLint wvp = -1, pos = -1, uv = -1, alpha = -1, premul = -1, step = -1;
    bool tried = false;
};
static DownscaleProgram g_box, g_down;

static bool initDownscaleProgram(DownscaleProgram &p, bool singlePass) {
    if (p.tried) return p.handle != 0;
    p.tried = true;
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/canvas_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, singlePass ?
        "app0:/shaders/present_box_f.gxp" : "app0:/shaders/texture_f.gxp");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        logV("[present] 4-tap downscale: shader load failed\n");
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        logV("[present] 4-tap downscale: link failed\n");
        return false;
    }
    p.handle = prog;
    p.wvp = glGetUniformLocation(prog, "wvp");
    p.pos = glGetAttribLocation(prog, "aPos");
    p.uv = glGetAttribLocation(prog, "aUV");
    if (singlePass) {
        p.step = glGetUniformLocation(prog, "uStep");
    } else {
        p.alpha = glGetUniformLocation(prog, "uAlpha");
        p.premul = glGetUniformLocation(prog, "uRgbPremultiply");
    }
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "uTex"), 0);
    if (p.wvp < 0 || p.pos < 0 || p.uv < 0 || (singlePass ? p.step : p.alpha) < 0) {
        glDeleteProgram(prog);
        p.handle = 0;
        logV("[present] 4-tap downscale: missing uniforms\n");
        return false;
    }
    logV("[present] 4-tap downscale ready (%s)\n", singlePass ? "one pass" : "four passes");
    return true;
}

// Draws the bound texture into (x,y,w,h) with four taps at +-1/4 screen pixel.
// Returns false when unavailable; the caller then uses drawQuad.
static bool drawQuadDownscaled(float x, float y, float w, float h,
                               bool screenBlend) {
    static const bool off = fileFlagPresent("ux0:/data/present_bilinear.flag");
    if (off) return false;
    const float du = 1.0f / w, dv = 1.0f / h;
    if (!screenBlend && initDownscaleProgram(g_box, true)) {
        glUseProgram(g_box.handle);
        glUniformMatrix4fv(g_box.wvp, 1, GL_FALSE, g_proj);
        glUniform2f(g_box.step, 0.25f * du, 0.25f * dv);
        const float verts[4 * 4] = {
            x,     y,     0, 0,
            x + w, y,     1, 0,
            x,     y + h, 0, 1,
            x + w, y + h, 1, 1,
        };
        glEnableVertexAttribArray(g_box.pos);
        glEnableVertexAttribArray(g_box.uv);
        glVertexAttribPointer(g_box.pos, 2, GL_FLOAT, GL_FALSE, 16, verts);
        glVertexAttribPointer(g_box.uv, 2, GL_FLOAT, GL_FALSE, 16, verts + 2);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(g_prog);
        return true;
    }
    if (!initDownscaleProgram(g_down, false)) return false;
    glUseProgram(g_down.handle);
    glUniformMatrix4fv(g_down.wvp, 1, GL_FALSE, g_proj);
    if (g_down.premul >= 0) glUniform1f(g_down.premul, 0.0f);
    static const float offs[4][2] = {
        {-0.25f, -0.25f}, {0.25f, 0.25f}, {0.25f, -0.25f}, {-0.25f, 0.25f}};
    glEnableVertexAttribArray(g_down.pos);
    glEnableVertexAttribArray(g_down.uv);
    for (int k = 0; k < 4; ++k) {
        const float ou = offs[k][0] * du, ov = offs[k][1] * dv;
        float verts[4 * 4] = {
            x,     y,     0 + ou, 0 + ov,
            x + w, y,     1 + ou, 0 + ov,
            x,     y + h, 0 + ou, 1 + ov,
            x + w, y + h, 1 + ou, 1 + ov,
        };
        glUniform1f(g_down.alpha, 1.0f / (float)(k + 1));
        glVertexAttribPointer(g_down.pos, 2, GL_FLOAT, GL_FALSE, 16, verts);
        glVertexAttribPointer(g_down.uv, 2, GL_FLOAT, GL_FALSE, 16, verts + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glUseProgram(g_prog);
    return true;
}

// Sharp-bilinear presentation for game canvases upscaled onto the 960x544 OLED
// (e.g. 640x480 or 544x416). Keeps pixel edges crisp without nearest-neighbor
// shimmer. Opt out via ux0:/data/present_bilinear.flag.
struct SharpPresentProgram {
    GLuint handle = 0;
    GLint wvp = -1, pos = -1, uv = -1, size = -1, scale = -1;
};
static SharpPresentProgram g_sharp;
static bool g_sharpTried = false;
static bool g_sharpOff = false;

static bool initSharpPresentProgram() {
    if (g_sharpTried) return g_sharp.handle != 0;
    g_sharpTried = true;
    g_sharpOff = fileFlagPresent("ux0:/data/present_bilinear.flag");
    if (g_sharpOff) { logV("[present] sharp upscale off by flag\n"); return false; }
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/present_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, "app0:/shaders/present_sharp_f.gxp");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        logV("[present] sharp upscale: shader load failed\n");
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        logV("[present] sharp upscale: link failed\n");
        return false;
    }
    g_sharp.handle = prog;
    g_sharp.wvp = glGetUniformLocation(prog, "wvp");
    g_sharp.pos = glGetAttribLocation(prog, "aPos");
    g_sharp.uv = glGetAttribLocation(prog, "aUV");
    g_sharp.size = glGetUniformLocation(prog, "uSize");
    g_sharp.scale = glGetUniformLocation(prog, "uScale");
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "uTex"), 0);
    if (g_sharp.wvp < 0 || g_sharp.pos < 0 || g_sharp.uv < 0 ||
        g_sharp.size < 0 || g_sharp.scale < 0) {
        glDeleteProgram(prog);
        g_sharp = {};
        logV("[present] sharp upscale: missing uniforms\n");
        return false;
    }
    logV("[present] sharp bilinear upscale ready\n");
    return true;
}

static bool drawQuadSharp(float x, float y, float w, float h,
                          int texW, int texH, float scale) {
    if (g_sharpOff || texW <= 0 || texH <= 0 || scale <= 1.0f ||
        !initSharpPresentProgram()) return false;
    glUseProgram(g_sharp.handle);
    glUniformMatrix4fv(g_sharp.wvp, 1, GL_FALSE, g_proj);
    glUniform4f(g_sharp.size, (float)texW, (float)texH,
                1.0f / (float)texW, 1.0f / (float)texH);
    glUniform1f(g_sharp.scale, scale);
    float verts[4 * 5] = {
        x,     y,     0,  0, 0,
        x + w, y,     0,  1, 0,
        x,     y + h, 0,  0, 1,
        x + w, y + h, 0,  1, 1,
    };
    glEnableVertexAttribArray(g_sharp.pos);
    glEnableVertexAttribArray(g_sharp.uv);
    glVertexAttribPointer(g_sharp.pos, 3, GL_FLOAT, GL_FALSE, 20, verts);
    glVertexAttribPointer(g_sharp.uv, 2, GL_FLOAT, GL_FALSE, 20, verts + 3);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glUseProgram(g_prog);
    return true;
}

static bool g_runtimeDiagnostics = false;
static bool g_showFpsOverlay = false;
static GLuint g_fpsOverlayTexture = 0;
static float g_fpsOverlayValue = -1.f;
static bool g_fpsOverlayDirty = true;

static void drawFpsOverlay() {
    if (!g_showFpsOverlay) return;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 960, 544);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                        GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(g_prog);
    glUniformMatrix4fv(g_uWvp, 1, GL_FALSE, g_proj);
    glActiveTexture(GL_TEXTURE0);
    if (!g_fpsOverlayTexture) {
        glGenTextures(1, &g_fpsOverlayTexture);
        glBindTexture(GL_TEXTURE_2D, g_fpsOverlayTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        fps_overlay::Pixels pixels;
        fps_overlay::rasterize(g_fpsOverlayValue, pixels);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                     fps_overlay::width, fps_overlay::height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        if (!g_fpsOverlayTexture || glGetError() != GL_NO_ERROR) {
            if (g_fpsOverlayTexture) glDeleteTextures(1, &g_fpsOverlayTexture);
            g_fpsOverlayTexture = 0;
            g_showFpsOverlay = false;
            return;
        }
        g_fpsOverlayDirty = false;
    } else {
        glBindTexture(GL_TEXTURE_2D, g_fpsOverlayTexture);
        if (g_fpsOverlayDirty) {
            fps_overlay::Pixels pixels;
            fps_overlay::rasterize(g_fpsOverlayValue, pixels);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                            fps_overlay::width, fps_overlay::height,
                            GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            g_fpsOverlayDirty = false;
        }
    }
    drawQuad(8, 8, fps_overlay::width, fps_overlay::height);
}

// ---- boot (same as host) ---------------------------------------------------

static bool loadScript(const std::string &path) {
    jsbridge::BootResult r = jsbridge::evalFile(g_ctx, path);
    if (!r.ok) {
        logV("[boot] ERROR in %s: %s\n", path.c_str(), r.error.c_str());
        return false;
    }
    return true;
}

static void loadOptionalScript(const std::string &path) {
    if (!fileFlagPresent(path.c_str())) return;
    if (!loadScript(path)) {
        logV("[boot] optional script failed: %s\n", path.c_str());
    }
}

struct HardRpgDisplaySettings {
    bool fixedAspectRatio = true;
    bool integerScalingActive = false;
    int smoothScaling = 5;       // 0 nearest, 1 smooth/bilinear, 5 sharp
    int performanceMetrics = 0;  // 0 off .. 3 full
    bool fastForward = true;
    int audioBoost = 100;
    bool crashRescue = true;
    bool powerSaving = false;    // CPU speed: the Vita's default clocks
};

static HardRpgDisplaySettings g_hrpgSettings;
static std::string g_gameKey;
static std::string g_gameEngine;
static int g_lastGameX = 0;
// Where the first (game) canvas was drawn on the 960x544 screen last frame.
static float g_gameRectX = 0.f, g_gameRectY = 0.f, g_gameRectW = 960.f, g_gameRectH = 544.f;
static bool g_menuWanted = false;
static bool g_oskWanted = false;
static bool g_quickExitRequested = false;

static void applyHardRpgSettings(const HardRpgDisplaySettings &st, bool fromMenu = false) {
#ifdef HARDRPG_IN_GAME_MENU
    // Boot already asked for full speed, so only a change sets the clocks.
    if (st.powerSaving != g_hrpgSettings.powerSaving)
        vita_menu::applyPowerSaving(st.powerSaving, fromMenu);
#endif
    g_hrpgSettings = st;
    vita_audio::setMasterGain(static_cast<float>(st.audioBoost) / 100.0f);
    vita_rescue::setEnabled(st.crashRescue);
#ifdef HARDRPG_IN_GAME_MENU
    vita_menu::setFastForwardAllowed(st.fastForward);
    if (st.performanceMetrics <= 0)
        vita_menu::hideStatsPanel();
#endif
}

static void returnToHardRpgLauncher() {
    g_logThreadOn.store(false);
    flushRuntimeLog(false);
    {
        std::lock_guard<LogLwMutex> sinkLock(g_logSinkMutex);
        std::lock_guard<LogLwMutex> lk(g_logMutex);
        if (g_logFd >= 0) {
            sceIoClose(g_logFd);
            g_logFd = -1;
        }
    }
    char arg[] = "--hardrpg-return";
    char *args[] = {arg, nullptr};
    sceAppMgrLoadExec("app0:/eboot.bin", args, nullptr);
}

static std::vector<char> readEntireFile(const std::string &path) {
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return {};
    const SceOff sz = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (sz < 0) {
        sceIoClose(fd);
        return {};
    }
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    std::vector<char> buf((size_t)sz + 1);
    size_t got = 0;
    while (got < (size_t)sz) {
        const size_t chunk = std::min<size_t>((size_t)sz - got, 4u * 1024u * 1024u);
        const int r = sceIoRead(fd, buf.data() + got, (SceSize)chunk);
        if (r <= 0) break;
        got += (size_t)r;
    }
    sceIoClose(fd);
    if (got != (size_t)sz) return {};
    buf[(size_t)sz] = '\0';
    return buf;
}

// Respect MZ's System.json TTF choice rather than forcing the generic face.
// Accept an immediate filename under fonts/ only, never a user-supplied path.
static std::string mzFontPath(const std::string &root, const std::string &systemJson,
                              const char *keyName) {
    const std::string needle = std::string("\"") + keyName + "\"";
    size_t pos = systemJson.find(needle);
    if (pos == std::string::npos) return {};
    pos = systemJson.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = systemJson.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    const size_t end = systemJson.find('"', pos + 1);
    if (end == std::string::npos) return {};
    const std::string name = systemJson.substr(pos + 1, end - pos - 1);
    if (name.empty() || name.size() > 128 || name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos || name.find("..") != std::string::npos ||
        name.size() < 5 || name.substr(name.size() - 4) != ".ttf") return {};
    return root + "/fonts/" + name;
}

static std::string pickGameFontPath(const std::string &gameRoot);

static bool installVitaStockWebAudioStreamPatch() {
    // RPG Maker MV's stock WebAudio path materializes every BGM/BGS/ME as:
    // whole encrypted XHR -> decrypted ArrayBuffer -> whole decoded PCM.
    // On Vita the 100s eastern_wind BGS can request tens of MiB contiguously
    // while Map073 is constructing large GPU canvases, making fragmentation a
    // deterministic crash source. Keep SE on the low-latency buffered path,
    // but route long-form stock WebAudio objects through our native file-backed
    // HTML Audio shim instead. The native layer decrypts .rpgmvo incrementally
    // to a cache file and stb_vorbis decodes fixed-size grains in the mixer.
    static const char kPatch[] = R"JS(
(function() {
    if (typeof WebAudio === 'undefined' ||
        WebAudio.prototype.__vitaNativeLongStreamPatched) return;

    var p = WebAudio.prototype;
    var stock = window.__vitaStockWebAudioHooks;
    delete window.__vitaStockWebAudioHooks;
    // Plugins may supply encrypted formats or their own streaming protocol.
    // The stock file-backed path cannot bypass those decoders. Preserve them
    // and let the generic decoder bridge serve their normal load pipeline.
    if (!stock || p._load !== stock.load ||
        p._onXhrLoad !== stock.xhr || p._loading !== stock.loading) {
        console.log('[audio-stream] custom WebAudio loader preserved');
        return;
    }
    p.__vitaNativeLongStreamPatched = true;

    function isLongForm(url) {
        return /(^|\/)audio\/(bgm|bgs|me)\//i.test(url || '');
    }

    function sourceUrl(url) {
        if (typeof Decrypter !== 'undefined' &&
            Decrypter.hasEncryptedAudio) {
            return Decrypter.extToEncryptExt(url);
        }
        return url;
    }

    function nativeVolume(instance) {
        var master = (typeof WebAudio._masterVolume === 'number') ?
            WebAudio._masterVolume : 1;
        var v = (typeof instance._volume === 'number') ?
            instance._volume : 1;
        v *= master;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        return v;
    }

    var oldLoad = p._load;
    var oldStartPlaying = p._startPlaying;
    var oldRemoveNodes = p._removeNodes;
    var oldIsReady = p.isReady;
    var oldIsPlaying = p.isPlaying;
    var oldSeek = p.seek;
    var oldFadeIn = p.fadeIn;
    var oldFadeOut = p.fadeOut;
    var oldClear = p.clear;

    var volumeDesc = Object.getOwnPropertyDescriptor(p, 'volume');
    var pitchDesc = Object.getOwnPropertyDescriptor(p, 'pitch');

    p._load = function(url) {
        if (!isLongForm(url)) {
            this._vitaNativeLongStream = false;
            return oldLoad.call(this, url);
        }

        this._vitaNativeLongStream = true;
        this._hasError = false;

        var audio = new Audio();
        this._vitaNativeAudio = audio;
        audio.src = sourceUrl(url);
        audio.volume = nativeVolume(this);
        audio.playbackRate = this._pitch || 1;

        var self = this;
        audio.addEventListener('error', function() {
            if (self._vitaNativeAudio !== audio) return;
            self._hasError = true;
            console.log('[audio-stream] stock load ERROR url=' + url);
            if (self._loader) self._loader();
        });
        audio.addEventListener('ended', function() {
            if (!audio.loop) {
                // Stock WebAudio invokes stop listeners when non-looping
                // playback reaches its end. Reuse stop() so ME/battle callers
                // keep their ordinary lifecycle.
                self.stop();
            }
        });

        // Sync JS-side RPG Maker encryption key into native audio streaming
        // (needed when data/System.json is itself encrypted, e.g. OMORI).
        if (typeof window.__hrpgSetEncryptionKey === 'function') {
            var ek = (typeof $dataSystem !== 'undefined' && $dataSystem && $dataSystem.encryptionKey) ?
                $dataSystem.encryptionKey :
                ((typeof Decrypter !== 'undefined' && Decrypter._encryptionKey && Decrypter._encryptionKey.length) ?
                    Decrypter._encryptionKey : null);
            if (ek) window.__hrpgSetEncryptionKey(ek);
        }

        // Stock WebAudio.play queues a load listener while the buffer is
        // absent. Keep stop/clear and replacement of a pending song effective.
        audio.addEventListener('loadeddata', function() {
            if (self._vitaNativeAudio !== audio) return;
            self._buffer = {
                duration: audio.duration || 0,
                __vitaNativeStream: true
            };
            self._totalTime = audio.duration || 0;
            self._sampleRate = 44100;
            self._loopStart = audio.__nativeLoopStart || 0;
            self._loopLength = audio.__nativeLoopLength || self._totalTime;

            console.log('[audio-stream] stock loaded url=' + url +
                ' src=' + audio.src +
                ' duration=' + self._totalTime.toFixed(2) +
                ' loop=' + self._loopStart.toFixed(3) + '+' +
                self._loopLength.toFixed(3));
            self._onLoad();
        });
        if (/(^|\/)audio\/bgm\//i.test(url) && audio.__loadBgm && audio.__loadBgm()) return;
        audio.load();
    };

    p._startPlaying = function(loop, offset) {
        if (!this._vitaNativeLongStream) {
            return oldStartPlaying.call(this, loop, offset);
        }
        var audio = this._vitaNativeAudio;
        if (!audio) return;

        this._removeEndTimer();
        audio.loop = !!loop;
        audio.volume = nativeVolume(this);
        audio.playbackRate = this._pitch || 1;
        audio.currentTime = offset || 0;
        audio.play();

        // Stock callers use _sourceNode only as the playing-state token and
        // to recover the loop flag when pitch changes.
        this._sourceNode = {
            loop: !!loop,
            __vitaNativeStream: true
        };
        this._gainNode = null;
        this._pannerNode = null;
        this._startTime = WebAudio._context ?
            WebAudio._context.currentTime - (offset || 0) /
                (this._pitch || 1) : 0;

        console.log('[audio-stream] stock play url=' + this._url +
            ' loop=' + (loop ? 1 : 0) +
            ' offset=' + (offset || 0).toFixed(2) +
            ' volume=' + audio.volume.toFixed(3));
    };

    p._removeNodes = function() {
        if (!this._vitaNativeLongStream) {
            return oldRemoveNodes.call(this);
        }
        if (this._vitaNativeAudio) {
            this._vitaNativeAudio.pause();
            this._vitaNativeAudio.currentTime = 0;
            this._vitaFadePaused = false;
            console.log('[audio-stream] stock stop url=' + this._url);
        }
        this._sourceNode = null;
        this._gainNode = null;
        this._pannerNode = null;
    };

    p.isReady = function() {
        if (this._vitaNativeLongStream) {
            return !!this._vitaNativeAudio && !!this._buffer &&
                   !this._hasError;
        }
        return oldIsReady.call(this);
    };

    p.isPlaying = function() {
        if (this._vitaNativeLongStream) {
            var audio = this._vitaNativeAudio;
            return !!audio && !audio.paused && !audio.ended;
        }
        return oldIsPlaying.call(this);
    };

    p.seek = function() {
        if (this._vitaNativeLongStream) {
            return this._vitaNativeAudio ?
                (this._vitaNativeAudio.currentTime || 0) : 0;
        }
        return oldSeek.call(this);
    };

    p.fadeIn = function(duration) {
        if (!this._vitaNativeLongStream) {
            return oldFadeIn.call(this, duration);
        }
        // We do not allocate a WebAudio gain graph for native streams. Apply
        // the target gain atomically; if fadeOut paused an otherwise-running
        // stream, resume from its preserved native position.
        var audio = this._vitaNativeAudio;
        if (audio) {
            audio.volume = nativeVolume(this);
            if (this._vitaFadePaused) {
                audio.play();
                this._vitaFadePaused = false;
            }
            console.log('[audio-stream] stock fadeIn url=' + this._url +
                ' volume=' + audio.volume.toFixed(3));
        }
    };

    p.fadeOut = function(duration) {
        if (!this._vitaNativeLongStream) {
            return oldFadeOut.call(this, duration);
        }
        var audio = this._vitaNativeAudio;
        if (audio) {
            // Scene_Title calls fadeOutAll() immediately before leaving for
            // Map010. With native movie blocking, relying only on a later
            // pumpNativeAudioElements() volume update can leave the old title
            // stream audible under Map073 BGS. Pause synchronously here; this
            // is also what our previous zero-duration approximation intended.
            this._vitaFadePaused = !audio.paused;
            audio.volume = 0;
            audio.pause();
            console.log('[audio-stream] stock fadeOut url=' + this._url +
                ' duration=' + duration + ' paused=1');
        }
        this._autoPlay = false;
    };

    p.clear = function() {
        oldClear.call(this);
        this._vitaNativeAudio = null;
        this._vitaNativeLongStream = false;
    };

    if (volumeDesc && volumeDesc.get && volumeDesc.set) {
        Object.defineProperty(p, 'volume', {
            get: volumeDesc.get,
            set: function(value) {
                volumeDesc.set.call(this, value);
                if (this._vitaNativeLongStream &&
                    this._vitaNativeAudio) {
                    this._vitaNativeAudio.volume = nativeVolume(this);
                }
            },
            configurable: true
        });
    }

    if (pitchDesc && pitchDesc.get && pitchDesc.set) {
        Object.defineProperty(p, 'pitch', {
            get: pitchDesc.get,
            set: function(value) {
                if (this._vitaNativeLongStream) {
                    this._pitch = value;
                    if (this._vitaNativeAudio)
                        this._vitaNativeAudio.playbackRate = value;
                } else {
                    pitchDesc.set.call(this, value);
                }
            },
            configurable: true
        });
    }

    console.log('[audio-stream] stock WebAudio long-form patch installed');
})();
)JS";

    JSValue ret = JS_Eval(g_ctx, kPatch, sizeof(kPatch) - 1,
                          "<vita-stock-webaudio-stream>",
                          JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(g_ctx);
        const char *msg = JS_ToCString(g_ctx, exc);
        logV("[audio-stream] stock WebAudio patch install failed: %s\n",
             msg ? msg : "?");
        if (msg) JS_FreeCString(g_ctx, msg);
        JS_FreeValue(g_ctx, exc);
        JS_FreeValue(g_ctx, ret);
        return false;
    }
    JS_FreeValue(g_ctx, ret);
    return true;
}

// Catch-up cap. MV runs its logic at 60 ticks/s and, when a tick is slower
// than 16.7 ms, runs up to 15 ticks before each draw (0.25 s of owed time),
// so a slow game shows ~1 fps. ux0:/data/runtime_max_ticks.txt (a number,
// e.g. 2) caps the owed time at that many ticks: same logic per tick, more
// draws, slow motion instead. Capping SceneManager._accumulator works for the
// stock loop and for plugins that replace updateMain (TDDP_FluidTimestep).
#ifdef QUICKJS_ON_V8
// Logs large GPU->CPU readbacks with their cost and the JS code that asked.
static void logReadback(int w, int h, double ms, bool full) {
    static unsigned count = 0;
    if ((uint64_t)w * h < 65536) return;
    ++count;
    if (count > 40 && count % 50 != 0) return;
    char stack[400];
    JS_V8_StackSummary(stack, sizeof stack);
    logV("[readback] #%u %s %dx%d ms=%.1f js=%s\n", count, full ? "full" : "part", w, h, ms,
         stack[0] ? stack : "(native)");
}
#endif

static const char kHardRpgMvmzMarker[] = "HardRPG MVMZ backend";
static bool g_hardrpgLaunch = false;
static bool g_returnToLauncher = false;

// ---- Fatal errors ----
// A native failure (memory that never came back, a V8 fatal error, abort()
// from any library, std::terminate) used to end in abort(): the Vita then
// wrote a psp2core dump and closed the whole app, with no report for the
// player and the last log lines lost in the log buffer. Every such path now
// ends here. The reason goes to the log and to last-error.txt (the launcher
// shows it), the latest crash-rescue checkpoint is committed, and the app
// goes back to the HardRPG launcher. Real CPU faults (bad pointers) and GPU
// faults still end in a dump: user code cannot catch those on the Vita.
static void fatalLog(const char *text) {
    // try_lock only: the failing thread may hold the log lock.
    for (int i = 0; i < 50; ++i) {
        if (g_logMutex.try_lock()) {
            if (!g_logPending.empty()) {
                writeLogSinks(g_logPending.data(), g_logPending.size());
                g_logPending.clear();
            }
            writeLogSinks(text, strlen(text));
            g_logMutex.unlock();
            return;
        }
        sceKernelDelayThread(10000);
    }
    if (g_logFd >= 0) {
        sceIoWrite(g_logFd, text, (SceSize)strlen(text));
    }
}

extern "C" [[noreturn]] void hrpg_fatal(const char *what) {
    if (g_fatalOnce.exchange(1) != 0) {
        // Another thread is already reporting and ends the process.
        for (;;) sceKernelDelayThread(1000000);
    }
    g_fatalThread = sceKernelGetThreadId();
    if (g_memReserve) {
        free(g_memReserve);
        g_memReserve = nullptr;
    }
    const bool onMain = sceKernelGetThreadId() == g_mainThreadId;
    const struct mallinfo mi = mallinfo();
    const unsigned largest = largestFreeBlockMb();
    // First line: what happened (the launcher's resume offer shows only
    // that). The rest: where, memory, and the code address for the ELF.
    char first[256];
    snprintf(first, sizeof first, "The game stopped: %s.", what ? what : "native error");
    char msg[768];
    snprintf(msg, sizeof msg,
             "%s\n"
             "Where: %s, map %d, %s thread.\n"
             "Memory: %u MB used of the %u MB heap, largest free block %u MB\n"
             "Code address: %p.\n"
             "The log is in %s (newest mvmz log).",
             first, g_fatalScene[0] ? g_fatalScene : "unknown scene", (int)g_fatalMap,
             onMain ? "main" : "worker", (unsigned)mi.uordblks >> 20,
             _newlib_heap_size_user >> 20, largest,
             g_fatalCaller ? g_fatalCaller : __builtin_return_address(0),
             g_logToMemory ? kCrashLogDir : "ux0:/data/fearhunger_log.txt");
    char line[900];
    snprintf(line, sizeof line, "[fatal] %s\n", msg);
    for (char *c = line; *c && c[1]; ++c)
        if (*c == '\n') *c = ' ';
    fatalLog(line);
    writeCrashLog();
    if (!vita_rescue::onWriterThread())
        vita_rescue::flushSync("", "", "", false, first);
    vita_rescue::writeLastError(msg);
    fatalLog(g_hardrpgLaunch ? "[fatal] returning to the HardRPG launcher\n"
                             : "[fatal] exiting\n");
    if (g_logFd >= 0) sceIoSync("ux0:", 0);
    if (g_hardrpgLaunch) {
        char arg[] = "--hardrpg-return";
        char *args[] = {arg, nullptr};
        sceAppMgrLoadExec("app0:/eboot.bin", args, nullptr);
    }
    sceKernelExitProcess(1);
    for (;;) sceKernelDelayThread(1000000);
}

// ---- CPU faults (bad pointers) ----
// With a kubridge that has an exception API, the optional helper module
// src/fault_helper (hrpg_fault.suprx, or hrpg_fault_old.suprx for older
// kubridge) calls this on the faulting thread for a data abort (bad read
// or write) or a prefetch abort (jump to a bad code address). Without one
// the Vita refuses the helper, nothing changes, and such a crash still
// ends in a system dump. Returning from here hands the fault back to the
// system (the helper releases its handler first), so a fault while a
// report is being written ends in a dump instead of a hang.
static const char *g_faultHelper = nullptr;
static void onNativeFault(const HrpgFaultInfo *f) {
    const SceUID me = sceKernelGetThreadId();
    if (g_fatalOnce.load()) {
        if (g_fatalThread == me) return;
        // Give the reporting thread up to 10 s to end the process.
        for (int i = 0; i < 1000; ++i) sceKernelDelayThread(10000);
        return;
    }
    char line[200];
    snprintf(line, sizeof line,
             "[fault] %s abort pc=%08x lr=%08x sp=%08x far=%08x fsr=%08x api=%u\n",
             f->type == 1 ? "prefetch" : "data", (unsigned)f->pc, (unsigned)f->lr,
             (unsigned)f->sp, (unsigned)f->far, (unsigned)f->fsr, (unsigned)f->api);
    fatalLog(line);
    char what[160];
    if (f->type == 1)
        snprintf(what, sizeof what, "a native crash (jump to bad code address 0x%08x)",
                 (unsigned)f->pc);
    else
        snprintf(what, sizeof what, "a native crash (bad memory %s at address 0x%08x)",
                 (f->fsr & 0x800) ? "write" : "read", (unsigned)f->far);
    // A jump to a bad address has no useful pc; lr is the code that jumped.
    g_fatalCaller = reinterpret_cast<void *>(static_cast<uintptr_t>(f->type == 1 ? f->lr : f->pc));
    hrpg_fatal(what);
}

static void loadFaultHelper() {
    static HrpgFaultArgs args = {sizeof(HrpgFaultArgs), onNativeFault};
    // ux0:/data/mvmz_fault_helper.txt (device tests) names the modules to
    // try instead, e.g. the hrpg_fault_fake*.suprx builds the Vita must refuse.
    char names[256] = "hrpg_fault.suprx hrpg_fault_old.suprx";
    if (vita_mem::ux0DataMayExist("ux0:/data/mvmz_fault_helper.txt")) {
        if (FILE *f = fopen("ux0:/data/mvmz_fault_helper.txt", "rb")) {
            const size_t n = fread(names, 1, sizeof names - 1, f);
            names[n] = 0;
            fclose(f);
            logV("[fault] helper list from mvmz_fault_helper.txt: %s\n", names);
        }
    }
    char *save = nullptr;
    for (char *name = strtok_r(names, " \t\r\n", &save); name;
         name = strtok_r(nullptr, " \t\r\n", &save)) {
        char path[160];
        snprintf(path, sizeof path, "app0:/%s", name);
        SceIoStat st{};
        if (sceIoGetstat(path, &st) < 0) {
            logV("[fault] %s: not in the package\n", name);
            continue;
        }
        int status = 0;
        const SceUID mod = sceKernelLoadStartModule(path, sizeof args, &args, 0, nullptr, &status);
        if (mod >= 0 && status == 0) {
            static char loaded[64];
            snprintf(loaded, sizeof loaded, "%s", name);
            g_faultHelper = loaded;
            logV("[fault] crash catcher on: %s (module 0x%x)\n", name, (unsigned)mod);
            return;
        }
        logV("[fault] %s refused (rc=0x%08x status=%d): this kubridge lacks its API "
             "or is not installed\n", name, (unsigned)mod, status);
    }
    logV("[fault] no crash catcher: bad-pointer crashes end in a system dump\n");
}

// Linked with -Wl,--wrap=abort: abort() from any code in the app (V8 with
// --no-hard-abort, newlib's assert, libstdc++, zlib...) comes here.
extern "C" [[noreturn]] void __wrap_abort(void) {
    if (!g_fatalCaller) g_fatalCaller = __builtin_return_address(0);
    hrpg_fatal("abort() in native code");
}

static void installMaxTicksPatch() {
    int ticks = 0;
    if (g_hardrpgLaunch) {
        ticks = 2;
    } else {
        FILE *f = fopen("ux0:/data/runtime_max_ticks.txt", "rb");
        if (!f) return;
        char buf[16] = {0};
        fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        ticks = atoi(buf);
        if (ticks < 1 || ticks > 15) {
            logV("[ticks] ignoring runtime_max_ticks.txt value '%s'\n", buf);
            return;
        }
    }
    char js[512];
    snprintf(js, sizeof(js),
        "(function(){var cap=(%d+0.5)/60,v=0;"
        "Object.defineProperty(SceneManager,'_accumulator',{configurable:true,"
        "get:function(){return v;},set:function(x){v=x>cap?cap:x;}});})();",
        ticks);
    JSValue r = JS_Eval(g_ctx, js, strlen(js), "<max-ticks>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        JSValue exc = JS_GetException(g_ctx);
        JS_FreeValue(g_ctx, exc);
        logV("[ticks] cap patch failed\n");
    } else {
        logV("[ticks] at most %d logic ticks per drawn frame\n", ticks);
    }
    JS_FreeValue(g_ctx, r);
}

// MV keeps up to ImageCache.limit pixels of unused images (F&H: 10 million,
// about 40 MB of textures) on top of what the scene holds. The Vita runs out
// of texture and heap memory when battle images load on top of that, so cap
// it; a smaller cache only means evicted images load again later.
// ux0:/data/runtime_image_cache_mpx.txt overrides the cap (million pixels).
static void installImageCacheCap() {
    // 16-bit image textures halve VRAM cost, so 24M pixels (~48 MB) keeps a
    // map's character sheets alive across battles (preventing post-battle
    // 1-6 FPS re-fetch storms) while still bounding total cache memory.
    int mpx = 24;
    if (FILE *f = fopen("ux0:/data/runtime_image_cache_mpx.txt", "rb")) {
        char buf[16] = {0};
        fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        const int v = atoi(buf);
        if (v >= 1 && v <= 100) mpx = v;
    }
    char js[768];
    snprintf(js, sizeof(js),
        "(function(){if(typeof ImageCache==='undefined')return;"
        "var cap=%d*1000*1000;"
        "ImageCache.limit=cap;"
        "var t=ImageCache.prototype._truncateCache;"
        "ImageCache.prototype._truncateCache=function(){"
        "ImageCache.limit=cap;"
        "var items=this._items,before=items?Object.keys(items):[];"
        "var r=t.apply(this,arguments);"
        "if(items&&before.length){for(var i=0;i<before.length;i++){var k=before[i];if(!items[k]){/*evicted*/}}}"
        "return r;};})();",
        mpx);
    JSValue r = JS_Eval(g_ctx, js, strlen(js), "<image-cache-cap>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        JS_FreeValue(g_ctx, JS_GetException(g_ctx));
        logV("[img-cache] cap patch failed\n");
    } else {
        logV("[img-cache] image cache capped at %d million pixels\n", mpx);
    }
    JS_FreeValue(g_ctx, r);
}

static bool installVitaSceneTransitionGcPatch() {
    // MV normally terminates the old scene and immediately creates the new
    // scene in the same JS call. With periodic QuickJS GC disabled, native
    // Canvas wrappers from the old Scene_Map can remain unreachable-but-live
    // until the new tilemap is already allocating. On F&H Map010->Map073 that
    // deterministically exhausts the 224-MiB newlib arena.
    //
    // Split replacement across two engine frames: terminate/detach and drop
    // SceneManager's last strong reference, then let jsbridge run one full GC
    // after the JS frame returns. The next engine frame creates _nextScene.
    // This preserves ordinary scene semantics at the cost of one blank
    // transition frame and avoids the cost of periodic full GC.
    static const char kPatch[] = R"JS(
(function() {
    if (typeof SceneManager === 'undefined' || SceneManager.__vitaTransitionGcPatched) return;
    var origChangeScene = SceneManager.changeScene;
    if (typeof origChangeScene !== 'function') return;
    SceneManager.__vitaTransitionGcPatched = true;
    SceneManager.changeScene = function() {
        // updateMain() may invoke changeScene many times inside one rAF while
        // catching up. Once the old scene has been dropped, keep every later
        // call in this same JS frame out until native C++ performs the GC and
        // explicitly clears the latch.
        if (this.__vitaSceneGcWaiting) return;
        if (this.isSceneChanging() && !this.isCurrentSceneBusy() && this._scene) {
            var oldName = this._scene.constructor && this._scene.constructor.name;
            var nextName = this._nextScene && this._nextScene.constructor &&
                           this._nextScene.constructor.name;
            this._scene.terminate();
            // MV before 1.5 has no image reservations (detachReservation).
            if (typeof this._scene.detachReservation === 'function')
                this._scene.detachReservation();
            this._previousClass = this._scene.constructor;
            this._scene = null;
            this.__vitaSceneGcWaiting = true;
            window.__vitaSceneGcPending = true;
            console.log('[scene-gc] armed old=' + oldName + ' next=' + nextName);
            return;
        }
        return origChangeScene.apply(this, arguments);
    };
})();
)JS";

    JSValue ret = JS_Eval(g_ctx, kPatch, sizeof(kPatch) - 1,
                          "<vita-scene-transition-gc>",
                          JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(g_ctx);
        const char *msg = JS_ToCString(g_ctx, exc);
        logV("[scene-gc] patch install failed: %s\n", msg ? msg : "?");
        if (msg) JS_FreeCString(g_ctx, msg);
        JS_FreeValue(g_ctx, exc);
        JS_FreeValue(g_ctx, ret);
        return false;
    }
    JS_FreeValue(g_ctx, ret);
    logV("[scene-gc] transition patch installed\n");
    return true;
}

// Characters missing from a game's own font (accents, CJK, Thai, ...) are
// drawn from its other font files (smallest first, as a PC would find some
// installed font that has them), then from the fonts bundled with HardRPG.
static void registerFallbackFonts(const std::string &root) {
    std::vector<std::pair<long, std::string>> files;
    const std::string dir = root + "/fonts/";
    if (DIR *d = opendir(dir.c_str())) {
        while (struct dirent *e = readdir(d)) {
            std::string name = e->d_name;
            if (name.size() < 5) continue;
            std::string ext = name.substr(name.size() - 4);
            for (char &ch : ext) ch = (char)tolower((unsigned char)ch);
            if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;
            struct stat st;
            const std::string full = dir + name;
            if (stat(full.c_str(), &st) != 0) continue;
            // Huge fonts (full Unicode sets) cost too much memory to hold.
            if (st.st_size > 8L * 1024 * 1024) continue;
            files.push_back({(long)st.st_size, full});
        }
        closedir(d);
    }
    std::sort(files.begin(), files.end());
    for (const auto &f : files) canvas2d::addFallbackFont(f.second);
    canvas2d::addFallbackFont("app0:/font-cjk.ttf");
    canvas2d::addFallbackFont("app0:/mz/mz_font_fallback.ttf");
    canvas2d::addFallbackFont("app0:/font.ttf");
    logV("[font] %u fallback fonts from the game, then the bundled ones\n", (unsigned)files.size());
}

static bool g_runtimePlaytest = false;
static bool g_runtimeBench = false;
static bool g_runtimeProfile = false;

static std::string computeCodeCachePackKey(const std::string &root) {
    if (g_gameKey.size() == 16) return g_gameKey;
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](const void *p, size_t n) {
        const unsigned char *b = static_cast<const unsigned char *>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ULL; }
    };
    mix(root.data(), root.size());
    SceIoStat st{};
    if (sceIoGetstat((root + "/data/System.json").c_str(), &st) >= 0) {
        mix(&st.st_size, sizeof(st.st_size));
        mix(&st.st_mtime, sizeof(st.st_mtime));
    }
    char hex[20];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
    return hex;
}

static bool bootGame(const std::string &root) {
    host::hostimpl::setGameRoot(root);
    canvas2d::init();
    // MZ detection: rmmz_core.js exists only in MZ projects. MV behavior
    // below is untouched; MZ takes a parallel runtime-provided boot path.
    const bool mzGame = !readEntireFile(root + "/js/rmmz_core.js").empty();
    logV("[boot] engine=%s root=%s\n", mzGame ? "MZ" : "MV", root.c_str());
    if (mzGame) {
        // Prefer per-game TTF before first window refresh, retaining the
        // packaged fallback for games with WOFF or missing font resources.
        const auto systemBytes = readEntireFile(root + "/data/System.json");
        const std::string systemJson(systemBytes.empty() ? "" : systemBytes.data(),
                                     systemBytes.empty() ? 0 : systemBytes.size() - 1);
        for (const auto &spec : {std::pair<const char *, const char *>{"rmmz-mainfont", "mainFontFilename"},
                                 {"rmmz-numberfont", "numberFontFilename"}}) {
            const std::string path = mzFontPath(root, systemJson, spec.second);
            if (!path.empty()) canvas2d::loadFont(spec.first, path);
            if (!canvas2d::isFontLoaded(spec.first)) {
                canvas2d::loadFont(spec.first, "app0:/mz/mz_font_fallback.ttf");
                logV("[font] MZ %s using VPK fallback (System.json TTF absent/unsupported)\n", spec.first);
            } else {
                logV("[font] MZ %s using game TTF: %s\n", spec.first, path.c_str());
            }
        }
    } else {
        // RPG Maker MV projects declare their font in fonts/gamefont.css.
        const std::string fontPath = pickGameFontPath(root);
        if (!fontPath.empty()) {
            canvas2d::loadFont("GameFont", fontPath);
            logV("[font] GameFont resolved to %s\n", fontPath.c_str());
        } else {
            logV("[font] no usable .ttf under %s/fonts -- text will be skipped\n",
                 root.c_str());
        }
    }
    registerFallbackFonts(root);

#ifdef QUICKJS_ON_V8
    // V8 engine: its messages go to the runtime log; extra V8 flags (one
    // line, V8 syntax) can be tried from ux0:/data/v8runtime_flags.txt.
    JS_V8_SetLogger(vita_log);
    if (!g_hardrpgLaunch && vita_mem::ux0DataMayExist("ux0:/data/v8runtime_flags.txt")) {
        FILE *ff = fopen("ux0:/data/v8runtime_flags.txt", "rb");
        if (ff) {
            char flags[512] = {0};
            size_t n = fread(flags, 1, sizeof(flags) - 1, ff);
            fclose(ff);
            while (n > 0 && (flags[n - 1] == '\n' || flags[n - 1] == '\r')) flags[--n] = 0;
            if (n > 0) {
                JS_V8_SetFlags(flags);
                // V8 prints traces (--trace-opt, --trace-deopt) to stdout,
                // which the Vita drops; keep them in a file next to the flags.
                if (strstr(flags, "--trace"))
                {
                    freopen("ux0:/data/v8runtime_stdout.txt", "w", stdout);
                    // Full buffering; flushed with each [fps] line.
                    setvbuf(stdout, nullptr, _IOFBF, 64 * 1024);
                }
            }
        }
    }
#endif
    g_rt = JS_NewRuntime();
    // Vita user RAM ~192MB shared between JS heap + canvases + GPU pools.
    // The parsed database inflates to well over 100MB in QuickJS; without
    // headroom JSON.parse fails mid-boot.
    JS_SetMemoryLimit(g_rt, 160 * 1024 * 1024);
    // 512KB overflowed the real main-thread stack on Vita/Vita3K before
    // QuickJS's own check fired; keep the JS limit well inside it.
    JS_SetMaxStackSize(g_rt, 128 * 1024);
    g_ctx = JS_NewContext(g_rt);
    g_win.gameRoot = root;
#ifdef QUICKJS_ON_V8
    {
        const std::string packKey = computeCodeCachePackKey(root);
        JS_V8_BeginCodeCachePack(packKey.c_str());
    }
    struct BootPackGuard {
        ~BootPackGuard() {
            jsbridge::stopScriptPrefetch();
            JS_V8_EndCodeCachePack();
        }
    } bootPackGuard;
#endif
    jsbridge::install(g_ctx, &g_win);
    {
        JSValue global = JS_GetGlobalObject(g_ctx);
        JS_SetPropertyStr(g_ctx, global, "__vitaGpuCanvas", JS_NewBool(g_ctx, canvas2d::backend() != nullptr));
        JS_FreeValue(g_ctx, global);
    }

    // polyfills (RegExp.$1 etc), from app0: data dir (uses prefetched copy when ready)
    (void)jsbridge::evalFile(g_ctx, "app0:/polyfills.js");

    const std::string jsDir = root + "/js";
    if (mzGame) {
        // MZ order mirrors the validated host probe: pixi-legacy substitutes
        // the game's WebGL-only pixi.js, the early adapter precedes rmmz_*,
        // the late adapter follows plugins.js. The game's main.js is NOT
        // used: it would load pixi.js and block on effekseer.wasm.
        // vorbisdecoder.js is optional (probe parity: absent in some builds).
        // Exact-version pixi-legacy: sniff the game's own pixi.js header
        // ("pixi.js - vX.Y.Z") and substitute the matching legacy bundle so
        // the engine/pixi pair stays stock. Falls back to 5.2.4.
        std::string mzPixi = "app0:/mz/pixi-legacy-5.2.4.min.js";
        {
            char head[600] = {0};
            FILE *pf = fopen((root + "/js/libs/pixi.js").c_str(), "rb");
            if (pf) {
                size_t hn = fread(head, 1, sizeof(head) - 1, pf);
                head[hn] = 0;
                fclose(pf);
            }
            std::string hs(head);
            size_t vp = hs.find(" v5.");
            if (vp != std::string::npos) {
                int major = 0, minor = 0, patch = 0;
                if (sscanf(hs.c_str() + vp + 1, "v%d.%d.%d",
                           &major, &minor, &patch) == 3) {
                    char cand[80];
                    snprintf(cand, sizeof(cand),
                             "app0:/mz/pixi-legacy-%d.%d.%d.min.js",
                             major, minor, patch);
                    if (!readEntireFile(cand).empty()) {
                        mzPixi = cand;
                    } else {
                        logV("[boot] no legacy bundle for pixi %d.%d.%d, using 5.2.4\n",
                             major, minor, patch);
                    }
                }
            }
        }
        logV("[boot] MZ pixi-legacy: %s\n", mzPixi.c_str());
        struct MzLoad { const char *path; bool required; };
        // Load js/plugins.js first (pure $plugins data) so Core 2 can prefetch
        // rmmz_*.js, enabled js/plugins/*.js, and app0:/ overlays in parallel
        // while pixi-legacy and rmmz_* evaluate on Core 0.
        const MzLoad mzScripts[] = {
            {"js/plugins.js", true},
            {mzPixi.c_str(), true},
            {"app0:/mz/mz_adapter_early.js", true},
            {"js/libs/pako.min.js", true},
            {"js/libs/localforage.min.js", true},
            {"js/libs/effekseer.min.js", true},
            // vorbisdecoder.js is a WASM Ogg fallback that always throws without
            // WebAssembly; native audio.cpp decodes Ogg Vorbis directly in C++.
            {"js/rmmz_core.js", true},
            {"js/rmmz_managers.js", true},
            {"js/rmmz_objects.js", true},
            {"js/rmmz_scenes.js", true},
            {"js/rmmz_sprites.js", true},
            {"js/rmmz_windows.js", true},
            {"app0:/rpg_update_helpers.js", true},
            {"app0:/mz/mz_file_store.js", true},
            {"app0:/mz/mz_adapter_late.js", true},
            {"app0:/mz/mz_canvas_screen.js", true},
            {"app0:/mz/mz_canvas_tiles.js", true},
            {"app0:/mz/mz_webaudio_stream.js", true},
            {"app0:/mz/mz_pattern_release.js", true},
        };
        for (size_t mi = 0; mi < sizeof(mzScripts) / sizeof(mzScripts[0]); ++mi) {
            const MzLoad &l = mzScripts[mi];
            std::string p = l.path;
            if (p.rfind("app0:/", 0) != 0) p = root + "/" + p;
            if (!loadScript(p)) {
                if (l.required) return false;
                logV("[boot] optional MZ script missing: %s\n", p.c_str());
            }
            if (mi == 0) {
                std::vector<std::string> pf;
                for (size_t mj = 1; mj < sizeof(mzScripts) / sizeof(mzScripts[0]); ++mj) {
                    std::string q = mzScripts[mj].path;
                    if (q.rfind("app0:/", 0) != 0) q = root + "/" + q;
                    pf.push_back(std::move(q));
                }
                JSValue glob = JS_GetGlobalObject(g_ctx);
                JSValue arr = JS_GetPropertyStr(g_ctx, glob, "$plugins");
                if (JS_IsObject(arr)) {
                    JSValue lenV = JS_GetPropertyStr(g_ctx, arr, "length");
                    uint32_t len = 0;
                    if (JS_ToUint32(g_ctx, &len, lenV) == 0 && len <= 1024) {
                        for (uint32_t i = 0; i < len; ++i) {
                            JSValue item = JS_GetPropertyUint32(g_ctx, arr, i);
                            if (JS_IsObject(item)) {
                                JSValue st = JS_GetPropertyStr(g_ctx, item, "status");
                                if (JS_ToBool(g_ctx, st) == 1) {
                                    JSValue nm = JS_GetPropertyStr(g_ctx, item, "name");
                                    const char *cs = JS_ToCString(g_ctx, nm);
                                    if (cs && cs[0])
                                        pf.push_back(std::string("js/plugins/") + cs + ".js");
                                    if (cs) JS_FreeCString(g_ctx, cs);
                                    JS_FreeValue(g_ctx, nm);
                                }
                                JS_FreeValue(g_ctx, st);
                            }
                            JS_FreeValue(g_ctx, item);
                        }
                    }
                    JS_FreeValue(g_ctx, lenV);
                }
                JS_FreeValue(g_ctx, arr);
                JS_FreeValue(g_ctx, glob);
                pf.push_back("app0:/mv_plugin_rewrites.js");
                pf.push_back("app0:/mv_window_release.js");
                pf.push_back("app0:/mv_image_adopt.js");
                pf.push_back("app0:/mv_logic_fast.js");
                pf.push_back("app0:/pixi_walk_fast.js");
                pf.push_back("app0:/cheats.js");
                pf.push_back("app0:/mvmz_osk.js");
                pf.push_back("app0:/crash_rescue_mvmz.js");
                jsbridge::appendScriptPrefetch(pf);
            }
        }
        if (!fileFlagPresent("ux0:/data/runtime_no_plugin_rewrites.flag")) {
            if (!loadScript("app0:/mv_plugin_rewrites.js")) return false;
        }
        // Boot directly (probe parity): stock main.js would re-add pixi.js
        // and wait for effekseer.wasm, both unsupported by design.
        static const char kMzBoot[] = R"JS(
(function() {
    PluginManager.setup($plugins);
    window.__vitaInstallMzAudioStreams();
    window.__vitaMzFilesReady.then(function() {
        SceneManager.initialize();
        SceneManager.goto(Scene_Boot);
        Graphics.startGameLoop();
    });
    return "mz-boot-scheduled setup=" + (typeof $plugins !== "undefined") +
        " proto=" + JSON.stringify(window.__mzproto || {}) +
        " log=[ " + (window.__mzlog || []).join(" | ") + " ]";
})())JS";
        JSValue bv = JS_Eval(g_ctx, kMzBoot, sizeof(kMzBoot) - 1,
                             "<vita-mz-boot>", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(bv)) {
            JSValue exc = JS_GetException(g_ctx);
            const char *msg = JS_ToCString(g_ctx, exc);
            logV("[boot] MZ boot eval failed: %s\n", msg ? msg : "?");
            if (msg) JS_FreeCString(g_ctx, msg);
            JSValue st = JS_GetPropertyStr(g_ctx, exc, "stack");
            if (!JS_IsUndefined(st) && !JS_IsNull(st)) {
                const char *s = JS_ToCString(g_ctx, st);
                if (s) { logV("[boot] %s\n", s); JS_FreeCString(g_ctx, s); }
            }
            JS_FreeValue(g_ctx, st);
            JS_FreeValue(g_ctx, exc);
            JS_FreeValue(g_ctx, bv);
            return false;
        }
        {
            const char *s = JS_ToCString(g_ctx, bv);
            logV("[boot] %s\n", s ? s : "mz-boot-ok(?)");
            if (s) JS_FreeCString(g_ctx, s);
        }
        JS_FreeValue(g_ctx, bv);
        if (!fileFlagPresent("ux0:/data/runtime_no_window_release.flag")) {
            if (!loadScript("app0:/mv_window_release.js")) return false;
        }
        if (!fileFlagPresent("ux0:/data/runtime_no_image_adopt.flag")) {
            if (!loadScript("app0:/mv_image_adopt.js")) return false;
        }
        installImageCacheCap();
        if (!fileFlagPresent("ux0:/data/runtime_no_logic_fast.flag")) {
            if (!loadScript("app0:/mv_logic_fast.js")) return false;
            if (fileFlagPresent("ux0:/data/runtime_full_map_refresh.flag")) {
                static const char kFull[] = "window.__hrpgFullMapRefresh=true;";
                JS_FreeValue(g_ctx, JS_Eval(g_ctx, kFull, sizeof(kFull) - 1, "<full-map-refresh>", JS_EVAL_TYPE_GLOBAL));
            }
            if (fileFlagPresent("ux0:/data/runtime_check_map_refresh.flag")) {
                static const char kCheck[] = "window.__hrpgCheckMapRefresh=true;";
                JS_FreeValue(g_ctx, JS_Eval(g_ctx, kCheck, sizeof(kCheck) - 1, "<check-map-refresh>", JS_EVAL_TYPE_GLOBAL));
            }
            if (fileFlagPresent("ux0:/data/runtime_visuals_every_tick.flag")) {
                static const char kEveryTick[] = "window.__hrpgVisualsEveryTick=true;";
                JS_FreeValue(g_ctx, JS_Eval(g_ctx, kEveryTick, sizeof(kEveryTick) - 1, "<visuals-every-tick>", JS_EVAL_TYPE_GLOBAL));
                logV("[logic-fast] map visuals every tick (flag)\n");
            }
        }
        // Same-result Pixi tree walk (pixi_walk_fast.js); the flag keeps stock.
        if (!fileFlagPresent("ux0:/data/runtime_no_walk_fast.flag")) {
            static const char kNoBatch[] = "window.__hrpgNoDrawBatch=true;";
            if (fileFlagPresent("ux0:/data/runtime_no_draw_batch.flag")) {
                JS_FreeValue(g_ctx, JS_Eval(g_ctx, kNoBatch, sizeof(kNoBatch) - 1, "<no-draw-batch>", JS_EVAL_TYPE_GLOBAL));
                logV("[draw-batch] off (flag)\n");
            }
            canvas2d::setBatchRuns(!fileFlagPresent("ux0:/data/runtime_no_batch_runs.flag"));
            if (!loadScript("app0:/pixi_walk_fast.js")) return false;
        }
        loadOptionalScript("app0:/cheats.js");
        loadOptionalScript("app0:/mvmz_osk.js");
        loadOptionalScript("app0:/crash_rescue_mvmz.js");
        g_runtimePlaytest = !g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_playtest.flag");
        if (g_runtimePlaytest) {
            if (!loadScript("app0:/playtest.js")) return false;
        }
        if (!g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_profile.flag")) {
            g_runtimeProfile = true;
            if (!loadScript("app0:/profile_hooks.js")) return false;
        }
        if (fileFlagPresent("ux0:/data/runtime_bench.flag") &&
            fileFlagPresent("ux0:/data/runtime_bench.js")) {
            g_runtimeBench = true;
            if (!loadScript("ux0:/data/runtime_bench.js")) return false;
        }
        logV("[boot] MZ boot complete, entering frame loop\n");
        return true;
    }
    // Parse <script src="..."> tags from index.html in document order so MV
    // games with custom libraries, PixiJS v7, root-level scripts (e.g.
    // eraseThis.js / Achievements.js), or post-main.js scripts (e.g.
    // Mihil_DatabaseOverwriter.js / MOD_reader.js) load like a browser.
    std::vector<std::string> mvScripts;
    std::vector<std::string> mvPostMainScripts;
    std::vector<std::string> mvInline; // bodies of inline <script> blocks
    {
        const std::vector<char> htmlBuf = readEntireFile(root + "/index.html");
        const std::string html(htmlBuf.begin(), htmlBuf.end());
        if (!html.empty()) {
            // Strip HTML comments before scanning <script src="...">.
            std::string clean;
            clean.reserve(html.size());
            for (size_t i = 0; i < html.size(); ) {
                if (i + 3 < html.size() && html.compare(i, 4, "<!--") == 0) {
                    size_t end = html.find("-->", i + 4);
                    i = (end == std::string::npos) ? html.size() : (end + 3);
                } else {
                    clean.push_back(html[i++]);
                }
            }
            bool seenMain = false;
            size_t pos = 0;
            while ((pos = clean.find("<script", pos)) != std::string::npos) {
                size_t tagEnd = clean.find('>', pos);
                if (tagEnd == std::string::npos) break;
                std::string tag = clean.substr(pos, tagEnd - pos);
                pos = tagEnd + 1;
                size_t srcPos = tag.find("src=");
                if (srcPos == std::string::npos) {
                    // An inline <script> block (e.g. Your Turn To Die sets
                    // $dataFolder there): run it in page order, like a browser.
                    size_t bodyEnd = clean.find("</script", pos);
                    if (bodyEnd == std::string::npos) break;
                    std::string body = clean.substr(pos, bodyEnd - pos);
                    pos = bodyEnd;
                    const size_t typePos = tag.find("type=");
                    if (typePos != std::string::npos &&
                        tag.find("javascript", typePos) == std::string::npos)
                        continue;
                    if (body.find_first_not_of(" \t\r\n") == std::string::npos) continue;
                    std::string tok = std::string(1, '\x01') + std::to_string(mvInline.size());
                    if (seenMain) mvPostMainScripts.push_back(std::move(tok));
                    else mvScripts.push_back(std::move(tok));
                    mvInline.push_back(std::move(body));
                    continue;
                }
                size_t q = srcPos + 4;
                while (q < tag.size() && (tag[q] == ' ' || tag[q] == '\t')) ++q;
                if (q >= tag.size() || (tag[q] != '"' && tag[q] != '\'')) continue;
                char quote = tag[q++];
                size_t qEnd = tag.find(quote, q);
                if (qEnd == std::string::npos) continue;
                std::string src = tag.substr(q, qEnd - q);
                // Ignore external remote URLs.
                if (src.rfind("http://", 0) == 0 || src.rfind("https://", 0) == 0 ||
                    src.rfind("//", 0) == 0)
                    continue;
                while (src.rfind("./", 0) == 0) src.erase(0, 2);
                while (!src.empty() && src[0] == '/') src.erase(0, 1);
                if (src.empty()) continue;
                if (src == "js/main.js") {
                    seenMain = true;
                    continue;
                }
                if (src == "js/plugins.js") continue;
                if (seenMain) mvPostMainScripts.push_back(src);
                else mvScripts.push_back(src);
            }
        }
    }
    size_t mvSrcCount = 0;
    for (const std::string &s : mvScripts)
        if (s.empty() || s[0] != '\x01') ++mvSrcCount;
    if (mvSrcCount == 0) {
        mvScripts.erase(std::remove_if(mvScripts.begin(), mvScripts.end(),
                                       [](const std::string &s) { return !s.empty() && s[0] != '\x01'; }),
                        mvScripts.end());
        mvScripts.insert(mvScripts.end(), {
            "js/libs/pixi.js",
            "js/libs/pixi-tilemap.js",
            "js/libs/pixi-picture.js",
            "js/libs/fpsmeter.js",
            "js/libs/lz-string.js",
            "js/libs/iphone-inline-video.browser.js",
            "js/rpg_core.js",
            "js/rpg_managers.js",
            "js/rpg_objects.js",
            "js/rpg_scenes.js",
            "js/rpg_sprites.js",
            "js/rpg_windows.js",
        });
    }
    // Load js/plugins.js first so background SD prefetch of js/plugins/*.js runs
    // in parallel while pixi + rpg_*.js evaluate on the main thread.
    mvScripts.insert(mvScripts.begin(), "js/plugins.js");
    logV("[boot] MV scripts (%u pre-main, %u post-main from %s)\n",
         (unsigned)mvScripts.size(), (unsigned)mvPostMainScripts.size(),
         (mvScripts.size() > 13 || !mvPostMainScripts.empty()) ? "index.html" : "index.html/default");
    auto isCoreMvScript = [](const std::string &s) {
        return s == "js/plugins.js" || s == "js/libs/pixi.js" ||
               s == "js/rpg_core.js" || s == "js/rpg_managers.js" ||
               s == "js/rpg_objects.js" || s == "js/rpg_scenes.js" ||
               s == "js/rpg_sprites.js" || s == "js/rpg_windows.js";
    };
    auto evalHtmlScriptList = [&](const std::vector<std::string> &list) -> bool {
        for (const std::string &s : list) {
            if (!s.empty() && s[0] == '\x01') {
                const std::string &code = mvInline[std::stoul(s.substr(1))];
                JSValue r = JS_Eval(g_ctx, code.c_str(), code.size(), "<index.html inline>",
                                    JS_EVAL_TYPE_GLOBAL);
                if (JS_IsException(r)) {
                    // A browser reports the error and goes on with the page.
                    JSValue exc = JS_GetException(g_ctx);
                    const char *msg = JS_ToCString(g_ctx, exc);
                    logV("[boot] inline index.html script error: %s\n", msg ? msg : "?");
                    if (msg) JS_FreeCString(g_ctx, msg);
                    JS_FreeValue(g_ctx, exc);
                } else {
                    logV("[boot] ran inline index.html script (%u bytes)\n", (unsigned)code.size());
                }
                JS_FreeValue(g_ctx, r);
                continue;
            }
            const std::string fullPath = root + "/" + s;
            if (!loadScript(fullPath)) {
                if (isCoreMvScript(s)) return false;
                logV("[boot] non-core index.html script failed, continuing: %s\n", s.c_str());
                continue;
            }
            if (s == "js/libs/pixi.js") {
                static const char kGuardPixi[] =
                    "if(typeof __hrpgInstallPixiFilterGuards==='function')__hrpgInstallPixiFilterGuards();";
                JS_FreeValue(g_ctx, JS_Eval(g_ctx, kGuardPixi, sizeof(kGuardPixi) - 1,
                                            "<pixi-filter-guard>", JS_EVAL_TYPE_GLOBAL));
                // Upgraded MV games using PixiJS v6/v7 (no CanvasRenderer) need
                // HTMLCanvasElement/HTMLImageElement prototypes + Canvas2D Renderer shim.
                static const char kCheckPixi7[] =
                    "(typeof PIXI!=='undefined'&&PIXI&&!PIXI.CanvasRenderer&&typeof PIXI.Renderer==='function')";
                JSValue p7 = JS_Eval(g_ctx, kCheckPixi7, sizeof(kCheckPixi7) - 1,
                                     "<check-pixi7>", JS_EVAL_TYPE_GLOBAL);
                const bool isPixi7 = JS_ToBool(g_ctx, p7) == 1;
                JS_FreeValue(g_ctx, p7);
                if (isPixi7) {
                    logV("[boot] PixiJS without CanvasRenderer detected -> loading pixi7 Canvas2D adapter\n");
                    if (!loadScript("app0:/mz/mz_adapter_early.js")) return false;
                    if (!loadScript("app0:/pixi7_canvas.js")) return false;
                }
            }
            // As soon as plugins.js defines $plugins, kick off background SD reads
            // of core scripts, runtime overlays, and enabled js/plugins/*.js on Core 2.
            if (s == "js/plugins.js") {
                std::vector<std::string> pf;
                for (const std::string &ms : mvScripts) {
                    if (ms == "js/plugins.js" || (!ms.empty() && ms[0] == '\x01')) continue;
                    pf.push_back(root + "/" + ms);
                }
                pf.push_back("app0:/rpg_update_helpers.js");
                pf.push_back("app0:/mv_plugin_rewrites.js");
                pf.push_back("app0:/mv_window_release.js");
                pf.push_back("app0:/mv_image_adopt.js");
                JSValue glob = JS_GetGlobalObject(g_ctx);
                JSValue arr = JS_GetPropertyStr(g_ctx, glob, "$plugins");
                if (JS_IsObject(arr)) {
                    JSValue lenV = JS_GetPropertyStr(g_ctx, arr, "length");
                    uint32_t len = 0;
                    if (JS_ToUint32(g_ctx, &len, lenV) == 0 && len <= 1024) {
                        pf.reserve(pf.size() + len + 16);
                        for (uint32_t i = 0; i < len; ++i) {
                            JSValue item = JS_GetPropertyUint32(g_ctx, arr, i);
                            if (JS_IsObject(item)) {
                                JSValue st = JS_GetPropertyStr(g_ctx, item, "status");
                                if (JS_ToBool(g_ctx, st) == 1) {
                                    JSValue nm = JS_GetPropertyStr(g_ctx, item, "name");
                                    const char *cs = JS_ToCString(g_ctx, nm);
                                    if (cs && cs[0])
                                        pf.push_back(std::string("js/plugins/") + cs + ".js");
                                    if (cs) JS_FreeCString(g_ctx, cs);
                                    JS_FreeValue(g_ctx, nm);
                                }
                                JS_FreeValue(g_ctx, st);
                            }
                            JS_FreeValue(g_ctx, item);
                        }
                    }
                    JS_FreeValue(g_ctx, lenV);
                }
                JS_FreeValue(g_ctx, arr);
                JS_FreeValue(g_ctx, glob);
                for (const std::string &ps : mvPostMainScripts) {
                    if (!ps.empty() && ps[0] != '\x01') pf.push_back(root + "/" + ps);
                }
                pf.push_back("app0:/mv_natives.js");
                pf.push_back("app0:/mv_logic_fast.js");
                pf.push_back("app0:/pixi_walk_fast.js");
                pf.push_back("app0:/cheats.js");
                pf.push_back("app0:/mvmz_osk.js");
                pf.push_back("app0:/crash_rescue_mvmz.js");
                if (!pf.empty()) jsbridge::appendScriptPrefetch(pf);
            }
        }
        return true;
    };
    if (!evalHtmlScriptList(mvScripts)) return false;

    if (!loadScript("app0:/rpg_update_helpers.js")) return false;
    // Plugin source rewrites must exist before main.js loads the plugins.
    if (!fileFlagPresent("ux0:/data/runtime_no_plugin_rewrites.flag")) {
        if (!loadScript("app0:/mv_plugin_rewrites.js")) return false;
    }
    // Free replaced MV window parts at once (V8 would keep them to the next GC).
    if (!fileFlagPresent("ux0:/data/runtime_no_window_release.flag")) {
        if (!loadScript("app0:/mv_window_release.js")) return false;
    }
    // Big loaded bitmaps use their image's canvas instead of an 11 MB copy.
    if (!fileFlagPresent("ux0:/data/runtime_no_image_adopt.flag")) {
        if (!loadScript("app0:/mv_image_adopt.js")) return false;
    }

    // Snapshot the stock loader before main.js evaluates game plugins. The
    // long-form stream patch applies only if these hooks remain stock.
    const char kAudioSnapshot[] = R"JS(
(function() {
    if (typeof WebAudio === 'undefined') return;
    var p = WebAudio.prototype;
    window.__vitaStockWebAudioHooks = {
        load:p._load, xhr:p._onXhrLoad, loading:p._loading
    };
})();
)JS";
    JSValue audioSnapshot = JS_Eval(g_ctx, kAudioSnapshot, sizeof(kAudioSnapshot)-1,
                                    "<vita-stock-audio-snapshot>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(audioSnapshot)) {
        JSValue exc = JS_GetException(g_ctx);
        JS_FreeValue(g_ctx, exc);
        JS_FreeValue(g_ctx, audioSnapshot);
        logV("[audio-stream] failed to snapshot stock hooks\n");
        return false;
    }
    JS_FreeValue(g_ctx, audioSnapshot);
    if (!loadScript(jsDir + "/main.js")) return false;
    if (!mvPostMainScripts.empty()) {
        if (!evalHtmlScriptList(mvPostMainScripts)) return false;
    }
    if (!installVitaStockWebAudioStreamPatch()) return false;
    if (!installVitaSceneTransitionGcPatch()) return false;
    installMaxTicksPatch();
#ifdef QUICKJS_ON_V8
    canvas2d::setReadbackObserver(logReadback);
#endif
    installImageCacheCap();
    // Native C versions of unchanged stock MV methods (see mv_natives.h).
    // The flag keeps the plain JS versions for comparisons.
    if (!fileFlagPresent("ux0:/data/runtime_no_natives.flag")) {
        if (!loadScript("app0:/mv_natives.js")) return false;
    }
    // Same-result MV logic speedups (mv_logic_fast.js); the flag keeps stock
    // MV logic for comparisons.
    if (!fileFlagPresent("ux0:/data/runtime_no_logic_fast.flag")) {
        if (!loadScript("app0:/mv_logic_fast.js")) return false;
        // Map visuals update every logic tick again (section H off), for comparisons.
        // Stock full map refresh (section K off), or K checked against stock.
        if (fileFlagPresent("ux0:/data/runtime_full_map_refresh.flag")) {
            static const char kFull[] = "window.__hrpgFullMapRefresh=true;";
            JS_FreeValue(g_ctx, JS_Eval(g_ctx, kFull, sizeof(kFull) - 1, "<full-map-refresh>", JS_EVAL_TYPE_GLOBAL));
        }
        if (fileFlagPresent("ux0:/data/runtime_check_map_refresh.flag")) {
            static const char kCheck[] = "window.__hrpgCheckMapRefresh=true;";
            JS_FreeValue(g_ctx, JS_Eval(g_ctx, kCheck, sizeof(kCheck) - 1, "<check-map-refresh>", JS_EVAL_TYPE_GLOBAL));
        }
        if (fileFlagPresent("ux0:/data/runtime_visuals_every_tick.flag")) {
            static const char kEveryTick[] = "window.__hrpgVisualsEveryTick=true;";
            JS_FreeValue(g_ctx, JS_Eval(g_ctx, kEveryTick, sizeof(kEveryTick) - 1, "<visuals-every-tick>", JS_EVAL_TYPE_GLOBAL));
            logV("[logic-fast] map visuals every tick (flag)\n");
        }
    }
    // Same-result Pixi tree walk (pixi_walk_fast.js); the flag keeps stock.
    if (!fileFlagPresent("ux0:/data/runtime_no_walk_fast.flag")) {
        static const char kNoBatch[] = "window.__hrpgNoDrawBatch=true;";
        if (fileFlagPresent("ux0:/data/runtime_no_draw_batch.flag")) {
            JS_FreeValue(g_ctx, JS_Eval(g_ctx, kNoBatch, sizeof(kNoBatch) - 1, "<no-draw-batch>", JS_EVAL_TYPE_GLOBAL));
            logV("[draw-batch] off (flag)\n");
        }
        canvas2d::setBatchRuns(!fileFlagPresent("ux0:/data/runtime_no_batch_runs.flag"));
        if (!loadScript("app0:/pixi_walk_fast.js")) return false;
    }
    loadOptionalScript("app0:/cheats.js");
    loadOptionalScript("app0:/mvmz_osk.js");
    loadOptionalScript("app0:/crash_rescue_mvmz.js");
    // Opt-in, packaged test driver. It hooks MV's own update cycle, never
    // timers or remote input, and never writes a save.
    g_runtimePlaytest = !g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_playtest.flag");
    if (g_runtimePlaytest) {
        if (!loadScript("app0:/playtest.js")) return false;
    }
    // Opt-in function profiler (see profile_hooks.js). No game files change.
    if (!g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_profile.flag")) {
        g_runtimeProfile = true;
        if (!loadScript("app0:/profile_hooks.js")) return false;
    }
    if (fileFlagPresent("ux0:/data/runtime_bench.flag") &&
        fileFlagPresent("ux0:/data/runtime_bench.js")) {
        g_runtimeBench = true;
        if (!loadScript("ux0:/data/runtime_bench.js")) return false;
    }
    {
        // Old MV (before 1.5) font check: see __hrpgFontLoaded in jsbridge.cpp.
        // Wraps whatever Graphics.isFontLoaded is now (stock or a plugin's), so
        // a font the canvas really loaded reports true; anything else keeps the
        // game's own answer.
        static const char kFontCheck[] =
            "(function(){if(typeof Graphics==='undefined'||typeof Graphics.isFontLoaded!=='function'"
            "||typeof __hrpgFontLoaded!=='function')return;var o=Graphics.isFontLoaded;"
            "Graphics.isFontLoaded=function(n){if(__hrpgFontLoaded(String(n)))return true;"
            "return o.apply(this,arguments);};})();";
        JS_FreeValue(g_ctx, JS_Eval(g_ctx, kFontCheck, sizeof(kFontCheck) - 1, "<font-check>",
                                    JS_EVAL_TYPE_GLOBAL));
    }
    logV("[boot] main.js loaded, firing onload\n");
    jsbridge::fireOnload(g_ctx);
    return true;
}

// ---- input -----------------------------------------------------------------

struct KeyMapEntry { unsigned int sce; int keyCode; };
static const KeyMapEntry kBtnMap[] = {
    {SCE_CTRL_CROSS,    13},   // enter (ok)
    {SCE_CTRL_CIRCLE,   27},   // escape (cancel)
    {SCE_CTRL_UP,       38},
    {SCE_CTRL_DOWN,     40},
    {SCE_CTRL_LEFT,     37},
    {SCE_CTRL_RIGHT,    39},
    {SCE_CTRL_SQUARE,   16},   // Shift -> dash/run
    {SCE_CTRL_TRIANGLE, 88},   // X -> escape/menu
    {SCE_CTRL_LTRIGGER, 33},   // pageup
    {SCE_CTRL_RTRIGGER, 34},   // pagedown
    {SCE_CTRL_START,    27},   // menu/escape
    {SCE_CTRL_SELECT,   9},    // Tab
};
static const int kBtnMapLen = sizeof(kBtnMap) / sizeof(kBtnMap[0]);

// Releases deferred to the end of the frame. A keydown+keyup pair that both land
// between two rAF callbacks is invisible to the game: update() runs, checks
// Input.isTriggered('ok'), and the key is already up. Menus then ignore injected
// or very short presses (seen on hardware: down@646 / up@647, scene never moved).
static bool g_upPending[kBtnMapLen];

// ---- deterministic route playback (test-only) -------------------------------
// ux0:/data/route.txt, one "<frame> <down|up> <keyCode>" per line. Dispatched at
// the requested frame through the same path as pad input, so a scripted route
// exercises the real pipeline and needs nothing driving the console from outside.
struct RouteEvent { unsigned int frame; bool down; int key; };
static std::vector<RouteEvent> g_route;
static size_t g_routeNext = 0;

static void loadRoute() {
    if (!vita_mem::ux0DataMayExist("ux0:/data/route.txt")) return;
    FILE *f = fopen("ux0:/data/route.txt", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        unsigned int frame = 0;
        char dir[8] = {0};
        int key = 0;
        if (sscanf(line, "%u %7s %d", &frame, dir, &key) == 3 && key > 0) {
            RouteEvent e;
            e.frame = frame;
            e.down = (dir[0] == 'd' || dir[0] == 'D');
            e.key = key;
            g_route.push_back(e);
        }
    }
    fclose(f);
    logV("[route] loaded %u event(s)\n", (unsigned)g_route.size());
}

static void pumpRoute(unsigned int frameNo) {
    while (g_routeNext < g_route.size() && g_route[g_routeNext].frame <= frameNo) {
        const RouteEvent &e = g_route[g_routeNext++];
        jsbridge::dispatchKeyEvent(g_ctx, e.down, e.key);
        logV("[route] frame=%u %s key=%d\n", frameNo, e.down ? "down" : "up", e.key);
    }
}


// ---- semantic F&H opening autoroute (test-only) -----------------------------
// Enabled only by ux0:/data/fearhunger_autoroute.flag. Unlike route.txt this
// never depends on absolute frame numbers. It observes RPG Maker scene/message
// state and invokes the engine's own command/choice methods, so a 10-second
// frame is no less reliable than a 16-ms frame.
enum class AutoHarnessPhase {
    WaitTitle,
    WaitSelector,
    WaitName,
    Opening,
    Done,
};

static bool g_autoHarnessEnabled = false;
static AutoHarnessPhase g_autoHarnessPhase = AutoHarnessPhase::WaitTitle;
static std::string g_autoHarnessName = "Cahara";
static int g_autoHarnessReleaseKey = 0;
static unsigned g_autoHarnessChoiceNo = 0;
static unsigned g_autoHarnessMessageNo = 0;
static unsigned g_autoHarnessStablePlayable = 0;
static unsigned g_autoHarnessSelectorWait = 0;

static std::string loadAutoHarnessName() {
    if (!vita_mem::ux0DataMayExist("ux0:/data/fearhunger_autoroute_name.txt")) return "Cahara";
    FILE *f = fopen("ux0:/data/fearhunger_autoroute_name.txt", "rb");
    if (!f) return "Cahara";
    char buf[64] = {0};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    std::string out(buf, n);
    while (!out.empty() &&
           (out.back() == '\n' || out.back() == '\r' ||
            out.back() == ' ' || out.back() == '\t'))
        out.pop_back();
    if (out.empty()) out = "Cahara";
    if (out.size() > 10) out.resize(10); // Scene_Name max length on F&H route
    return out;
}

static bool isFhStartingMap(int mapId) {
    // Map074 transfers the opening route to one of these four dungeon starts,
    // depending on the route RNG/variable 121.
    return mapId == 1 || mapId == 29 || mapId == 51 || mapId == 183;
}

static void initAutoHarness() {
    g_autoHarnessEnabled =
        fileFlagPresent("ux0:/data/fearhunger_autoroute.flag");
    if (!g_autoHarnessEnabled) return;
    g_autoHarnessName = loadAutoHarnessName();
    if (!g_route.empty()) {
        logV("[autoroute] ignoring %u legacy route event(s) while semantic harness is enabled\n",
             (unsigned)g_route.size());
        g_route.clear();
        g_routeNext = 0;
    }
    g_autoHarnessPhase = AutoHarnessPhase::WaitTitle;
    g_autoHarnessChoiceNo = 0;
    g_autoHarnessMessageNo = 0;
    g_autoHarnessStablePlayable = 0;
    g_autoHarnessSelectorWait = 0;
    logV("[autoroute] enabled name=%s; semantic New Game -> slot1 route\n",
         g_autoHarnessName.c_str());
}

static void autoHarnessPulseKey(int keyCode, const char *why) {
    if (!g_ctx || g_autoHarnessReleaseKey) return;
    logV("[autoroute] engine-key down key=%d why=%s\n", keyCode, why);
    jsbridge::dispatchKeyEvent(g_ctx, true, keyCode);
    g_autoHarnessReleaseKey = keyCode;
}

static void releaseAutoHarnessKey() {
    if (!g_ctx || !g_autoHarnessReleaseKey) return;
    jsbridge::dispatchKeyEvent(g_ctx, false, g_autoHarnessReleaseKey);
    logV("[autoroute] engine-key up key=%d\n", g_autoHarnessReleaseKey);
    g_autoHarnessReleaseKey = 0;
}

static void autoHarnessHeartbeat(uint32_t frameNo,
                                 const jsbridge::HarnessState &st) {
    logV("[autoroute-hb] frame=%u scene=%s map=%d pos=%d,%d dir=%d "
         "move=%d msg=%d choice=%d choices=%d open=%d contents=%d video=%d/%d "
         "sw296=%d sw214=%d sw295=%d sw246=%d "
         "mapInterp=e%d/i%d/c%d wait=%d/%s "
         "ev1=p%d/i%d/c%d wait=%d/%s "
         "ev3=p%d/i%d/c%d wait=%d/%s\n",
         frameNo, st.scene.c_str(), st.mapId,
         st.playerX, st.playerY, st.playerDirection,
         st.playerCanMove ? 1 : 0,
         st.messageBusy ? 1 : 0,
         st.choiceActive ? 1 : 0,
         st.choiceCount,
         st.choiceOpenness,
         st.choiceContentsVisible ? 1 : 0,
         st.videoLoading ? 1 : 0,
         st.videoVisible ? 1 : 0,
         st.selectorReady ? 1 : 0,
         st.selectorAccepted ? 1 : 0,
         st.introReady ? 1 : 0,
         st.mercenarySelected ? 1 : 0,
         st.mapEventId, st.mapInterpreterIndex, st.mapInterpreterCode,
         st.mapWaitCount, st.mapWaitMode.c_str(),
         st.event1PageIndex, st.event1InterpreterIndex,
         st.event1InterpreterCode, st.event1WaitCount,
         st.event1WaitMode.c_str(),
         st.event3PageIndex, st.event3InterpreterIndex,
         st.event3InterpreterCode, st.event3WaitCount,
         st.event3WaitMode.c_str());
}

// Device test for the fatal-error path (hrpg_fatal): only with
// ux0:/data/mvmz_fatal_test.txt, which holds "<kind> <frames>". <frames>
// after the first Scene_Map frame the runtime fails on purpose:
//   worker-oom   a worker thread asks for 512 MB (waits for the cleanups)
//   worker-abort a worker thread calls abort()
//   main-abort   the main thread calls abort()
//   worker-segv  a worker thread writes to address 0x10
//   worker-jump  a worker thread calls address 0x8
//   main-segv    the main thread writes to address 0x10
static void fatalTestFault(int kind) {
    if (kind == 2) {
        void (*volatile bad)() = reinterpret_cast<void (*)()>(static_cast<uintptr_t>(8));
        bad();
    }
    *reinterpret_cast<volatile int *>(static_cast<uintptr_t>(0x10)) = 1;
}
static void *fatalTestFaultWorker(void *arg) {
    logV("[fatal-test] worker fault kind=%d\n", (int)(intptr_t)arg);
    fatalTestFault((int)(intptr_t)arg);
    return nullptr;
}
static void *fatalTestWorker(void *arg) {
    const bool oom = arg != nullptr;
    logV("[fatal-test] worker %s\n", oom ? "oom" : "abort");
    if (oom) {
        // A direct operator new call (an unused vector was optimized away)
        // for more than the whole 256 MB heap.
        static volatile size_t want = 300u << 20;
        volatile uint8_t *big = static_cast<volatile uint8_t *>(::operator new(want));
        big[0] = 1;
        logV("[fatal-test] unexpected: got %u bytes\n", (unsigned)want);
        ::operator delete(const_cast<uint8_t *>(big));
        return nullptr;
    }
    abort();
}
static void pumpFatalTest(const std::string &scene) {
    static int state = -1;   // -1 unread, 0 off, 1 armed
    static char kind[32];
    static int frames = 0, mapFrames = 0;
    if (state == 0) return;
    if (state < 0) {
        state = 0;
        if (!vita_mem::ux0DataMayExist("ux0:/data/mvmz_fatal_test.txt")) return;
        FILE *f = fopen("ux0:/data/mvmz_fatal_test.txt", "rb");
        if (!f) return;
        if (fscanf(f, "%31s %d", kind, &frames) == 2 && frames > 0) state = 1;
        fclose(f);
        if (state) logV("[fatal-test] armed kind=%s frames=%d\n", kind, frames);
        return;
    }
    if (mapFrames == 0 && scene != "Scene_Map") return;
    if (++mapFrames < frames) return;
    state = 0;
    logV("[fatal-test] firing %s\n", kind);
    if (!strcmp(kind, "main-abort")) abort();
    if (!strcmp(kind, "main-segv")) fatalTestFault(1);
    if (!strcmp(kind, "worker-segv") || !strcmp(kind, "worker-jump")) {
        pthread_t th{};
        const intptr_t k = !strcmp(kind, "worker-jump") ? 2 : 1;
        if (pthread_create(&th, nullptr, fatalTestFaultWorker, (void *)k) == 0)
            pthread_detach(th);
        return;
    }
    const bool oom = !strcmp(kind, "worker-oom");
    if (!oom && strcmp(kind, "worker-abort")) return;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    pthread_t th{};
    if (pthread_create(&th, &attr, fatalTestWorker, oom ? (void *)1 : nullptr) == 0)
        pthread_detach(th);
    pthread_attr_destroy(&attr);
}

static void pumpAutoHarnessBeforeFrame(uint32_t frameNo) {
    if (!g_autoHarnessEnabled || !g_ctx ||
        g_autoHarnessPhase == AutoHarnessPhase::Done)
        return;

    const jsbridge::HarnessState st = jsbridge::harnessState(g_ctx);

    if (g_autoHarnessPhase == AutoHarnessPhase::Opening &&
        (frameNo % 60) == 0) {
        autoHarnessHeartbeat(frameNo, st);
    }

    switch (g_autoHarnessPhase) {
    case AutoHarnessPhase::WaitTitle:
        if (st.scene == "Scene_Title") {
            if (jsbridge::harnessTitleNewGame(g_ctx)) {
                logV("[autoroute] frame=%u title -> New Game via command window\n",
                     frameNo);
                g_autoHarnessPhase = AutoHarnessPhase::WaitSelector;
            }
        }
        break;

    case AutoHarnessPhase::WaitSelector:
        if (st.scene == "Scene_Name") {
            logV("[autoroute] frame=%u selector accepted -> Scene_Name\n", frameNo);
            g_autoHarnessPhase = AutoHarnessPhase::WaitName;
            break;
        }
        if (st.selectorAccepted) {
            // F&H switch 214 is raised by the selector's real OK branch before
            // Scene_Name is pushed. Treat it as an acknowledgement and stop
            // retrying Enter during the transition.
            break;
        }
        if (st.scene == "Scene_Map" && st.mapId == 10 && st.selectorReady) {
            // Map010 starts with Mercenary selected (variable 9 = 1). Exercise
            // the game's actual Input.isTriggered('ok') branch rather than
            // mutating its selection switches. Retry after a few *engine*
            // frames if a very slow/stalled update failed to consume a pulse.
            if (g_autoHarnessSelectorWait == 0) {
                autoHarnessPulseKey(13, "Map010 Mercenary selector");
                g_autoHarnessSelectorWait = 4;
            } else {
                --g_autoHarnessSelectorWait;
            }
        }
        break;

    case AutoHarnessPhase::WaitName:
        if (st.scene == "Scene_Name") {
            if (jsbridge::harnessConfirmName(g_ctx, g_autoHarnessName)) {
                logV("[autoroute] frame=%u Scene_Name -> name=%s confirmed\n",
                     frameNo, g_autoHarnessName.c_str());
                g_autoHarnessPhase = AutoHarnessPhase::Opening;
                autoHarnessHeartbeat(frameNo, st);
            }
        }
        break;

    case AutoHarnessPhase::Opening:
        // F&H's Map073 route deliberately offers a save screen before moving
        // through Map074. Save it, pop back to the interpreter, then continue;
        // the final starting-map save below overwrites slot 1 with the durable
        // post-intro fixture we actually want.
        if (st.scene == "Scene_Save") {
            const bool saved = jsbridge::harnessSaveSlot(g_ctx, 1, true);
            logV("[autoroute] frame=%u intro Scene_Save slot1=%s; pop=%s\n",
                 frameNo, saved ? "ok" : "FAIL", saved ? "yes" : "no");
            break;
        }

        if (st.scene == "Scene_Name") {
            // Safety for any route/plugin that asks for the name again.
            if (jsbridge::harnessConfirmName(g_ctx, g_autoHarnessName))
                logV("[autoroute] frame=%u repeated name scene confirmed\n",
                     frameNo);
            break;
        }

        if (st.scene != "Scene_Map") break;

        // The opening uses large numeric waits purely for fades, pictures and
        // pacing. At current Vita performance those become minutes of dead
        // time. Collapse only numeric wait counters on known opening maps;
        // semantic wait modes such as message/transfer/video remain untouched.
        if (st.mapId == 10 || st.mapId == 73 || st.mapId == 74) {
            const int cleared = jsbridge::harnessClearNumericWaits(g_ctx);
            if (cleared > 0 && (frameNo <= 120 || (frameNo % 60) == 0))
                logV("[autoroute] fast-wait frame=%u map=%d interpreters=%d\n",
                     frameNo, st.mapId, cleared);
        }

        if (isFhStartingMap(st.mapId) &&
            !st.messageBusy && !st.eventRunning && st.playerCanMove) {
            if (++g_autoHarnessStablePlayable >= 3) {
                const bool saved = jsbridge::harnessSaveSlot(g_ctx, 1, false);
                logV("[autoroute] COMPLETE frame=%u map=%d movable=1 slot1=%s "
                     "choices=%u messages=%u\n",
                     frameNo, st.mapId, saved ? "ok" : "FAIL",
                     g_autoHarnessChoiceNo, g_autoHarnessMessageNo);
                if (saved) g_autoHarnessPhase = AutoHarnessPhase::Done;
            }
            break;
        }
        g_autoHarnessStablePlayable = 0;

        if (st.choiceActive) {
            // A player cannot see the labels until both the open animation and
            // Window.updateTransform() have completed. On Vita those can land
            // in different host frames, so require the actual contents sprite
            // to be visible before automation presses OK.
            if ((st.choiceOpenness >= 0 && st.choiceOpenness < 255) ||
                !st.choiceContentsVisible) {
                if (st.choiceOpenness == 0 || st.choiceOpenness >= 224)
                    logV("[autoroute] choice-wait map=%d open=%d contents=%d text=%s\n",
                         st.mapId, st.choiceOpenness,
                         st.choiceContentsVisible ? 1 : 0,
                         st.firstChoice.c_str());
                break;
            }
            const int choice = 0; // deterministic baseline: first enabled path
            logV("[autoroute] choice#%u map=%d index=%d/%d open=%d contents=%d text=%s\n",
                 g_autoHarnessChoiceNo + 1, st.mapId, choice,
                 st.choiceCount, st.choiceOpenness,
                 st.choiceContentsVisible ? 1 : 0,
                 st.firstChoice.c_str());
            if (jsbridge::harnessChoose(g_ctx, choice))
                ++g_autoHarnessChoiceNo;
            break;
        }

        if (st.messageBusy) {
            if (jsbridge::harnessAdvanceMessage(g_ctx)) {
                ++g_autoHarnessMessageNo;
                if (g_autoHarnessMessageNo <= 8 ||
                    (g_autoHarnessMessageNo % 10) == 0) {
                    logV("[autoroute] message#%u map=%d skipped through "
                         "Window_Message::terminateMessage\n",
                         g_autoHarnessMessageNo, st.mapId);
                }
            }
        }
        break;

    case AutoHarnessPhase::Done:
        break;
    }
}


static std::vector<int> g_customKeysHeld;
static std::vector<int> g_customUpPending;
static std::vector<int> g_kbKeysHeld;
static std::vector<int> g_kbUpPending;
static unsigned int g_prevPadButtons = 0;
static bool g_stickLHeld[4] = {false, false, false, false};

static void flushPendingReleases() {
    for (int i = 0; i < kBtnMapLen; i++) {
        if (g_upPending[i]) {
            jsbridge::dispatchKeyEvent(g_ctx, false, kBtnMap[i].keyCode);
            g_upPending[i] = false;
        }
    }
    if (!g_customUpPending.empty()) {
        for (int kc : g_customUpPending)
            jsbridge::dispatchKeyEvent(g_ctx, false, kc);
        g_customUpPending.clear();
    }
    if (!g_kbUpPending.empty()) {
        for (int kc : g_kbUpPending)
            jsbridge::dispatchKeyEvent(g_ctx, false, kc);
        g_kbUpPending.clear();
    }
}

// A slow game frame (a second or more while the map catches up) used to
// read the pad once per frame, so a quick tap that went down and up between
// two reads was lost. This thread samples the pad every 8 ms and remembers
// every button seen down; the frame treats those as pressed once, and the
// release follows on the next frame.
static std::atomic<unsigned int> g_padSeenDown{0};
static int padSamplerThread(SceSize, void *) {
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_1);
    sceKernelChangeThreadPriority(0, 170);
    for (;;) {
        SceCtrlData pad;
        memset(&pad, 0, sizeof(pad));
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons) g_padSeenDown.fetch_or(pad.buttons, std::memory_order_relaxed);
        sceKernelDelayThread(8000);
    }
    return 0;
}
static void startPadSampler() {
    SceUID th = sceKernelCreateThread("pad_sampler", padSamplerThread, 0x10000100,
                                      16 * 1024, 0, 0, nullptr);
    if (th >= 0) sceKernelStartThread(th, 0, nullptr);
    logV("[input] pad sampler %s\n", th >= 0 ? "on" : "failed");
}

// Mouse pointer the game sees (MV/MZ TouchInput listens to document mouse
// events). Fed by the front touch screen, or by the control profile's
// pointer (touch, rear trackpad, right stick) and Mouse left/right mappings.
struct PointerState {
    bool known = false;
    float u = 0.5f, v = 0.5f; // game picture, 0..1
    bool left = false, right = false;
};
static PointerState g_ptr;

static void updatePointer(bool has, float u, float v, bool left, bool right) {
    if (!g_ctx) return;
    u = std::max(0.f, std::min(u, 1.f));
    v = std::max(0.f, std::min(v, 1.f));
    if (!has && !g_ptr.known) left = right = false;
    const int buttons = (left ? 1 : 0) | (right ? 2 : 0);
    if (has && (!g_ptr.known || std::fabs(u - g_ptr.u) > 1e-4f || std::fabs(v - g_ptr.v) > 1e-4f)) {
        g_ptr.known = true;
        g_ptr.u = u;
        g_ptr.v = v;
        jsbridge::dispatchPointerEvent(g_ctx, "mousemove", u, v, 0, buttons);
    }
    if (left != g_ptr.left)
        jsbridge::dispatchPointerEvent(g_ctx, left ? "mousedown" : "mouseup", g_ptr.u, g_ptr.v, 0, buttons);
    if (right != g_ptr.right)
        jsbridge::dispatchPointerEvent(g_ctx, right ? "mousedown" : "mouseup", g_ptr.u, g_ptr.v, 2, buttons);
    g_ptr.left = left;
    g_ptr.right = right;
}

// Plain front touch as the mouse, Android style (hardrpg::TouchGesture): one
// finger is the left button where it touches, two fingers tapped together
// are a right click, MV/MZ's cancel. A touch that starts outside the game
// picture (black borders) is ignored. Returns true while touch owns the
// pointer, so a stick or rear-pad pointer leaves it alone meanwhile.
static bool g_touchOwnsPointer = false;
static bool updateTouchPointer(bool overlayCaptured) {
#ifdef HARDRPG_IN_GAME_MENU
    vita_menu::TouchPoint points[SCE_TOUCH_MAX_REPORT];
#else
    struct { int id; float x, y; } points[SCE_TOUCH_MAX_REPORT];
#endif
    int count = 0;
    SceTouchData tdata{};
    const bool off = overlayCaptured || g_gameRectW <= 0.f || g_gameRectH <= 0.f;
    if (!off && sceTouchPeek(SCE_TOUCH_PORT_FRONT, &tdata, 1) >= 0) {
        for (unsigned i = 0; i < tdata.reportNum && i < SCE_TOUCH_MAX_REPORT; ++i)
            points[count++] = {(int)tdata.report[i].id,
                               (tdata.report[i].x * 0.5f - g_gameRectX) / g_gameRectW,
                               (tdata.report[i].y * 0.5f - g_gameRectY) / g_gameRectH};
    }
#ifdef HARDRPG_IN_GAME_MENU
    const auto g = vita_menu::frontTouchGesture(sceKernelGetProcessTimeWide() / 1000,
                                                points, count, off);
#else
    // Without the HardRPG layer: one finger as the left button, no gestures.
    struct { bool down, cancel, active; float x, y; } g{false, false, false, 0.f, 0.f};
    if (count > 0 && (g_touchOwnsPointer || (points[0].x >= 0.f && points[0].x <= 1.f &&
                                             points[0].y >= 0.f && points[0].y <= 1.f))) {
        g.down = g.active = true;
        g.x = std::max(0.f, std::min(points[0].x, 1.f));
        g.y = std::max(0.f, std::min(points[0].y, 1.f));
    }
#endif
    bool owns = g.active;
    if (g.down) {
        updatePointer(true, g.x, g.y, true, false);
#ifdef HARDRPG_IN_GAME_MENU
        vita_menu::syncPointer(g.x, g.y);
#endif
        g_touchOwnsPointer = true;
        owns = true;
    } else if (g_touchOwnsPointer) {
        updatePointer(false, 0.f, 0.f, false, false); // the finger lifted
        g_touchOwnsPointer = false;
        owns = true;
    }
    if (g.cancel && g_ctx) {
        jsbridge::dispatchPointerEvent(g_ctx, "mousedown", g_ptr.u, g_ptr.v, 2, 2);
        jsbridge::dispatchPointerEvent(g_ctx, "mouseup", g_ptr.u, g_ptr.v, 2, 0);
        owns = true;
    }
    return owns;
}

static void releasePointer() {
    if (!g_ctx) return;
    if (g_ptr.left)
        jsbridge::dispatchPointerEvent(g_ctx, "mouseup", g_ptr.u, g_ptr.v, 0, g_ptr.right ? 2 : 0);
    if (g_ptr.right)
        jsbridge::dispatchPointerEvent(g_ctx, "mouseup", g_ptr.u, g_ptr.v, 2, 0);
    g_ptr.left = g_ptr.right = false;
}

static void releaseAllHeldKeys() {
    if (!g_ctx) return;
    releasePointer();
    flushPendingReleases();
    for (int i = 0; i < kBtnMapLen; ++i) {
        if (g_prevPadButtons & kBtnMap[i].sce)
            jsbridge::dispatchKeyEvent(g_ctx, false, kBtnMap[i].keyCode);
    }
    const int stickCodes[4] = {37, 39, 38, 40};
    for (int i = 0; i < 4; ++i) {
        if (g_stickLHeld[i]) {
            jsbridge::dispatchKeyEvent(g_ctx, false, stickCodes[i]);
            g_stickLHeld[i] = false;
        }
    }
    for (int kc : g_customKeysHeld)
        jsbridge::dispatchKeyEvent(g_ctx, false, kc);
    g_customKeysHeld.clear();
    for (int kc : g_kbKeysHeld)
        jsbridge::dispatchKeyEvent(g_ctx, false, kc);
    g_kbKeysHeld.clear();
    g_prevPadButtons = 0;
    g_padSeenDown.exchange(0, std::memory_order_relaxed);
#ifdef HARDRPG_IN_GAME_MENU
    vita_menu::resetControls();
#endif
    jsbridge::clearGameInput(g_ctx);
}

static void pollInput() {
    static bool samplerStarted = false;
    static uint64_t returnChordSince = 0;
    static uint64_t menuChordSince = 0;
    static bool touchStarted = false;
    if (!samplerStarted) { samplerStarted = true; startPadSampler(); }
    if (!touchStarted) {
        touchStarted = true;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    }
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    const unsigned int liveButtons = pad.buttons;
    // Taps that started and ended since the last frame count as down now.
    pad.buttons |= g_padSeenDown.exchange(0, std::memory_order_relaxed);

    static constexpr unsigned int kReturnChord =
        SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_SELECT;
    static constexpr unsigned int kMenuChord =
        SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START;
    static constexpr uint64_t kChordHoldUs = 500000ULL;
    const uint64_t nowUs = sceKernelGetProcessTimeWide();

    auto chordHeld = [&](unsigned int chord, uint64_t &since) -> bool {
        if ((liveButtons & chord) != chord) {
            since = 0;
            return false;
        }
        if (!since) since = nowUs;
        return (nowUs - since) >= kChordHoldUs;
    };

    if (g_hardrpgLaunch && !g_returnToLauncher && nowUs > 1500000ULL &&
        chordHeld(kReturnChord, returnChordSince)) {
        logV("[vita] L+R+Select held; quick-exit returning to HardRPG launcher\n");
        g_quickExitRequested = true;
        g_returnToLauncher = true;
        return;
    }

#ifdef HARDRPG_IN_GAME_MENU
    if (g_gameKey.size() == 16 && !g_menuWanted && nowUs > 1500000ULL &&
        chordHeld(kMenuChord, menuChordSince)) {
        menuChordSince = ~0ULL >> 1; // fire once per hold
        g_menuWanted = true;
        return;
    }

    // HardRPG custom frosted-glass virtual keyboard: while active or draining,
    // it captures pad + front touch and forwards real key/char events to JS.
    if (g_gameKey.size() == 16 && vita_menu::keyboardCapturing()) {
        auto kb = vita_menu::stepKeyboard(pad, g_lastGameX);
        for (int kc : kb.keyCodes) {
            if (std::find(g_kbKeysHeld.begin(), g_kbKeysHeld.end(), kc) == g_kbKeysHeld.end()) {
                jsbridge::dispatchKeyEvent(g_ctx, true, kc);
                g_kbUpPending.erase(
                    std::remove(g_kbUpPending.begin(), g_kbUpPending.end(), kc),
                    g_kbUpPending.end());
            }
        }
        for (int kc : g_kbKeysHeld) {
            if (std::find(kb.keyCodes.begin(), kb.keyCodes.end(), kc) == kb.keyCodes.end()) {
                g_kbUpPending.push_back(kc);
            }
        }
        g_kbKeysHeld = std::move(kb.keyCodes);
        if (kb.typedChar != 0) {
            jsbridge::dispatchCharEvent(g_ctx, static_cast<uint32_t>(static_cast<unsigned char>(kb.typedChar)));
        }
        if (kb.menuWanted) {
            vita_menu::closeKeyboard();
            releaseAllHeldKeys();
            g_menuWanted = true;
        }
        if (!kb.capturing) {
            releaseAllHeldKeys();
            logV("[keyboard] close\n");
        }
        g_prevPadButtons = pad.buttons;
        return;
    }

    // Left-border icons (pillarboxed) or fullscreen auto-hiding vertical slice.
    if (g_gameKey.size() == 16) {
        SceTouchData tdata{};
        bool tDown = false;
        int tx = 0, ty = 0;
        if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &tdata, 1) >= 0 && tdata.reportNum > 0) {
            tDown = true;
            tx = tdata.report[0].x / 2;
            ty = tdata.report[0].y / 2;
        }
        const auto act = vita_menu::handleOverlayTouch(g_lastGameX, tDown, tx, ty, nowUs);
        if (act == vita_menu::OverlayAction::OpenMenu) {
            g_menuWanted = true;
        } else if (act == vita_menu::OverlayAction::OpenKeyboard) {
            releaseAllHeldKeys();
            vita_menu::toggleKeyboard(g_lastGameX);
            logV("[keyboard] open gameX=%d\n", g_lastGameX);
            g_prevPadButtons = pad.buttons;
            return;
        }
    }

    const bool lHeld = (liveButtons & SCE_CTRL_LTRIGGER) != 0;
    const bool rHeld = (liveButtons & SCE_CTRL_RTRIGGER) != 0;
    const bool chordModifier = (liveButtons & (SCE_CTRL_START | SCE_CTRL_SELECT)) != 0;

    if (vita_menu::customControlsEnabled()) {
        vita_menu::GameRect gameRect{g_gameRectX, g_gameRectY, g_gameRectW, g_gameRectH};
        auto mapped = vita_menu::pollMappedControls(pad, true, true, &gameRect);
        vita_menu::updateTouchButtons(gameRect);
        if (mapped.pointer) {
            // A stick / rear-pad pointer; a front tap still clicks where it
            // lands when the profile gives the front screen nothing else.
            const bool touched = !vita_menu::profileUsesFrontTouch() &&
                                 updateTouchPointer(vita_menu::overlayTouchCaptured());
            if (!touched)
                updatePointer(true, mapped.px, mapped.py, mapped.mouseLeft, mapped.mouseRight);
        } else if (!vita_menu::profileUsesFrontTouch()) {
            updateTouchPointer(vita_menu::overlayTouchCaptured());
        } else {
            updatePointer(false, 0.f, 0.f, mapped.mouseLeft, mapped.mouseRight);
        }
        const bool cursor = mapped.pointer && vita_menu::pointerCursorWanted() && g_ptr.known;
        vita_menu::setPointerCursor(cursor,
            (int)std::lround(g_gameRectX + g_ptr.u * g_gameRectW),
            (int)std::lround(g_gameRectY + g_ptr.v * g_gameRectH),
            g_ptr.left || g_ptr.right);
        vita_menu::updateFastForward(lHeld, rHeld, chordModifier, mapped.fastForward);
        // Dispatch keydown for newly held codes, defer keyup for released codes.
        for (int kc : mapped.keyCodes) {
            if (std::find(g_customKeysHeld.begin(), g_customKeysHeld.end(), kc) == g_customKeysHeld.end()) {
                jsbridge::dispatchKeyEvent(g_ctx, true, kc);
                g_customUpPending.erase(
                    std::remove(g_customUpPending.begin(), g_customUpPending.end(), kc),
                    g_customUpPending.end());
            }
        }
        for (int kc : g_customKeysHeld) {
            if (std::find(mapped.keyCodes.begin(), mapped.keyCodes.end(), kc) == mapped.keyCodes.end()) {
                g_customUpPending.push_back(kc);
            }
        }
        g_customKeysHeld = std::move(mapped.keyCodes);
        g_prevPadButtons = pad.buttons;
        return;
    }
    vita_menu::updateFastForward(lHeld, rHeld, chordModifier, false);
    vita_menu::setPointerCursor(false, 0, 0);
    vita_menu::updateTouchButtons(vita_menu::GameRect{0.f, 0.f, 0.f, 0.f});
    updateTouchPointer(vita_menu::overlayTouchCaptured());
    // Suppress game buttons while L+R are held together for chords / fast-forward.
    if (lHeld && rHeld) {
        pad.buttons &= ~(SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START | SCE_CTRL_SELECT);
    }
#endif

    unsigned int pressed = pad.buttons & ~g_prevPadButtons;
    unsigned int released = g_prevPadButtons & ~pad.buttons;
    g_prevPadButtons = pad.buttons;

    for (int i = 0; i < kBtnMapLen; i++) {
        if (pressed & kBtnMap[i].sce) {
            jsbridge::dispatchKeyEvent(g_ctx, true, kBtnMap[i].keyCode);
            g_upPending[i] = false;
        }
        if (released & kBtnMap[i].sce) {
            // Do not send the keyup here: guarantee at least one frame's update()
            // observes the key as down. flushPendingReleases() sends it after.
            g_upPending[i] = true;
        }
    }

    // Vita analog axes are unsigned 0..255 and center around 128.
    // Convert them to signed offsets before applying a deadzone.
    const int DEADZONE = 48;
    const int x = static_cast<int>(pad.lx) - 128;
    const int y = static_cast<int>(pad.ly) - 128;
    const bool on[4] = {
        x < -DEADZONE,  // left
        x >  DEADZONE,  // right
        y < -DEADZONE,  // up
        y >  DEADZONE,  // down
    };
    const int code[4] = {37, 39, 38, 40};

    for (int i = 0; i < 4; i++) {
        if (on[i] && !g_stickLHeld[i])
            jsbridge::dispatchKeyEvent(g_ctx, true, code[i]);
        if (!on[i] && g_stickLHeld[i])
            jsbridge::dispatchKeyEvent(g_ctx, false, code[i]);
        g_stickLHeld[i] = on[i];
    }
}

// Optional deterministic input mailbox for headless Vita3K regression tests.
// Writing a browser keyCode (for example 13=Enter, 38=Up, 40=Down) to
// ux0:/data/webview_test_key.txt presses that key for one game frame. The
// file is consumed immediately and the key is released on the next frame.
// Normal Vita/controller behavior is unchanged when the mailbox is absent.
//
// Opening a missing file on the memory card costs ~46 ms on the Vita, so
// checking the mailbox every frame cost a third of every map frame. It is now
// checked only when ux0:/data/webview_test_input.flag exists at startup.
static int g_testKeyHeld = -1;
static int g_testMailboxOn = -1;   // -1 = not checked yet
static void pollTestInput() {
    if (!g_ctx || g_hardrpgLaunch) return;
    if (g_testMailboxOn < 0) {
        g_testMailboxOn = fileFlagPresent("ux0:/data/webview_test_input.flag") ? 1 : 0;
        logV("[test-input] key mailbox %s\n", g_testMailboxOn ? "on" : "off");
    }
    if (!g_testMailboxOn) return;

    if (g_testKeyHeld >= 0) {
        jsbridge::dispatchKeyEvent(g_ctx, false, g_testKeyHeld);
        logV("[test-input] keyup %d\n", g_testKeyHeld);
        g_testKeyHeld = -1;
    }

    const char *path = "ux0:/data/webview_test_key.txt";
    FILE *f = fopen(path, "r");
    if (!f) return;

    int keyCode = 0;
    const int parsed = fscanf(f, "%d", &keyCode);
    fclose(f);
    remove(path);

    if (parsed == 1 && keyCode > 0) {
        jsbridge::dispatchKeyEvent(g_ctx, true, keyCode);
        g_testKeyHeld = keyCode;
        logV("[test-input] keydown %d\n", keyCode);
    } else {
        logV("[test-input] ignored malformed mailbox\n");
    }
}


// native heap telemetry: log every N frames so we can see what grows
#include <malloc.h>
static void logNativeHeap(const char *tag) {
    struct mallinfo mi = timedMallinfo("heap-log");
    logV("[mem] %s: arena=%dMB used=%dMB free=%dMB large_mmu=%uMB(blk=%u peak=%uMB) kfree=%uMB\n", tag,
         mi.arena / (1024 * 1024), mi.uordblks / (1024 * 1024),
         mi.fordblks / (1024 * 1024),
         (unsigned)(vita_mem::largeBytesLive() >> 20),
         vita_mem::largeBlocksLive(),
         (unsigned)(vita_mem::largeBytesPeak() >> 20),
         (unsigned)(vita_mem::kernelUserFreeBytes() >> 20));
#ifdef QUICKJS_ON_V8
    // The V8 heap lives in a fixed region inside "used"; show how much of it
    // V8 really occupies (heap pages, its own mallocs, external buffers).
    if (g_rt) {
        JSMemoryUsage u = {};
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        JS_ComputeMemoryUsage(g_rt, &u);
        const uint64_t us = sceKernelGetProcessTimeWide() - t0;
        if (us >= 20000) logV("[jsmem-slow] ms=%.1f\n", us / 1000.0);
        // Peak since start: what the fixed region (v8_vita_data_bytes) must hold.
        static int64_t peak = 0;
        if ((int64_t)u.malloc_size > peak) peak = (int64_t)u.malloc_size;
        logV("[mem] %s: v8 heap committed=%lldMB used=%lldMB limit=%lldMB peak=%lldMB region=%uMB\n", tag,
             (long long)(u.malloc_size >> 20), (long long)(u.memory_used_size >> 20),
             (long long)(u.malloc_limit >> 20), (long long)(peak >> 20),
             (unsigned)(v8_vita_data_bytes >> 20));
    }
#endif
}

static void logRuntimeTelemetry(uint32_t frameNo, const char *tag) {
    if (!g_runtimeDiagnostics) return;
    const struct mallinfo mi = timedMallinfo("telemetry");
    JSMemoryUsage js = {};
    const uint64_t probeStart = sceKernelGetProcessTimeWide();
    if (g_rt) JS_ComputeMemoryUsage(g_rt, &js);
    const double probeMs = (sceKernelGetProcessTimeWide() - probeStart) / 1000.0;
    const vita_canvas_backend::MemoryStats gpu =
        g_forceCpuCanvas ? vita_canvas_backend::MemoryStats{}
                         : vita_canvas_backend::memoryStats();
    const vita_audio::Diagnostics audio = vita_audio::diagnostics();
    logV("[telemetry] tag=%s frame=%u heap_arena=%.1fMB heap_used=%.1fMB "
         "heap_free=%.1fMB js=%.1fMB js_probe_ms=%.2f canvas_cpu=%.1fMB canvas_zip=%.1fMB "
         "gpu_canvas_active=%.1fMB gpu_canvas_retired=%.1fMB "
         "canvases=%u/%u fb=%u/%u audio_pcm=%.1fMB voices=%u streams=%u "
         "audio_peak=%d audio_out=%d audio_errors=%lu audio_rest=%d\n",
         tag, frameNo,
         mi.arena / (1024.0 * 1024.0),
         mi.uordblks / (1024.0 * 1024.0),
         mi.fordblks / (1024.0 * 1024.0),
         js.malloc_size / (1024.0 * 1024.0), probeMs,
         gpu.cpuBackingBytes / (1024.0 * 1024.0),
         gpu.compressedBackingBytes / (1024.0 * 1024.0),
         gpu.activeTextureBytes / (1024.0 * 1024.0),
         gpu.retiredTextureBytes / (1024.0 * 1024.0),
         gpu.activeCanvases, gpu.retiredCanvases,
         gpu.activeFramebuffers, gpu.retiredFramebuffers,
         audio.pcmBytes / (1024.0 * 1024.0), audio.activeVoices,
         audio.activeStreams,
         audio.lastPeakSample, audio.lastOutputResult, audio.outputErrors,
         audio.restSamples);
    size_t vramFree = 0, ramFree = 0, slowFree = 0;
    vita_render_thread::runSync([&] {
        vramFree = vglMemFree(VGL_MEM_VRAM);
        ramFree = vglMemFree(VGL_MEM_RAM);
        slowFree = vglMemFree(VGL_MEM_SLOW);
    });
    logV("[vgl-mem] tag=%s frame=%u free vram=%.1fMB ram=%.1fMB slow=%.1fMB tex_in_heap=%u\n",
         tag, frameNo, vramFree / 1048576.0,
         ramFree / 1048576.0, slowFree / 1048576.0,
         vita_canvas_backend::texturesInGameHeap());
}

// vitasdk newlib defaults to a 128MB heap (see _init_vita_heap in libc.a);
// the parsed MV database alone inflates to ~100MB in QuickJS, so claim the
// extended 320MB block instead. Vita3K honors this guest allocation.
// The shipped value is 224MB: the hardware runs that fixed the canvas/target
// pressure used it, and the smaller guest heap leaves the rest of the system
// more room for GXM surfaces. The 320MB figure below is kept only as the
// historical Vita3K-oriented value.
extern "C" {
#ifdef QUICKJS_ON_V8
// Rebalanced with vita_mem kernel MMU large-block routing:
// - 200 MB newlib heap holds 136 MB V8 slab (112 MB old-gen) + 64 MB small C++ objects (<256 KB).
// - 104 MB kernel_user RAM (kVglRamReserve) serves V8's 16 MB code VM + thread stacks +
//   ~75 MB usable zero-fragmentation kernel MMU RAM for >=256 KB Canvas/Audio/JSON/PNG buffers.
unsigned int _newlib_heap_size_user = 200u * 1024 * 1024;
// V8 assumes about 1 MB of stack (--stack-size); give the main thread room.
int sceUserMainThreadStackSize = 4 * 1024 * 1024;
size_t v8_vita_data_bytes = 136u << 20;
#else
unsigned int _newlib_heap_size_user = 224u * 1024 * 1024;
#endif
extern char *__malloc_sbrk_base;
}

// ---- hardware boot breadcrumbs ---------------------------------------------
// Append + close on every call so a hard CPU fault (which kills the process
// without flushing anything) still leaves footprints on the card. fh_boot.txt
// accumulates across launches; delete it before a run for a clean trace.
static uint64_t g_bootZeroUs = 0;
static void fhBootMark(const char *msg) {
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (!g_bootZeroUs) g_bootZeroUs = now;
    const unsigned long long elapsedMs =
        (unsigned long long)((now - g_bootZeroUs) / 1000ull);
    static int traceBootFile = -1;
    if (traceBootFile < 0) {
        FILE *tf = fopen("ux0:/data/fh_boot_trace.flag", "rb");
        traceBootFile = tf ? 1 : 0;
        if (tf) fclose(tf);
    }
    if (traceBootFile == 1) {
        FILE *f = fopen("ux0:/data/fh_boot.txt", "a");
        if (f) {
            fprintf(f, "%s elapsed_ms=%llu\n", msg, elapsedMs);
            fclose(f);
        }
    }
    if (g_logFd >= 0)
        logV("[boot-time] mark=%s elapsed_ms=%llu\n", msg, elapsedMs);
}
static void fhFaultHandler(int sig) {
    flushRuntimeLog(true);
    FILE *f = fopen("ux0:/data/fh_boot.txt", "a");
    if (f) {
        char buf[64];
        snprintf(buf, sizeof(buf), "FAULT signal=%d", sig);
        fputs(buf, f);
        fputc('\n', f);
        fclose(f);
    }
    _exit(3);
}
// Constructor-priority sandwich: 101 fires before every default-priority
// constructor in the binary; 65534 fires just before the default batch.
__attribute__((constructor(101))) static void fh_ctor_101(void) { fhBootMark("ctor-101"); }
__attribute__((constructor(102))) static void fh_ctor_102(void) { fhBootMark("ctor-102"); }
__attribute__((constructor(65534))) static void fh_ctor_65534(void) { fhBootMark("ctor-65534"); }

// ---- font discovery (engine-side) ----------------------------------------
// RPG Maker MV projects declare their font the standard way: fonts/gamefont.css
// holds an @font-face rule pointing at a .ttf in the same folder. The loader
// used to hardcode one project's font file (Eczar-Regular.ttf, from the Fear &
// Hunger work), so any title without that exact file ended up with no font at
// all. Resolution order: gamefont.css -> any usable .ttf in fonts/ -> the old
// hardcoded default -> nothing (text is then skipped rather than crashing).
static bool fontFileReadable(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fclose(f);
    return sz > 64;
}

static std::string pickGameFontPath(const std::string &gameRoot) {
    const std::string dir = gameRoot + "/fonts/";

    FILE *css = fopen((dir + "gamefont.css").c_str(), "rb");
    if (css) {
        std::string text;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), css)) > 0) text.append(buf, n);
        fclose(css);
        size_t u = text.find("url(");
        if (u != std::string::npos) {
            size_t a = u + 4;
            while (a < text.size() && (text[a] == ' ' || text[a] == '"' || text[a] == 0x27))
                a++;
            size_t b = a;
            while (b < text.size() && text[b] != '"' && text[b] != 0x27 &&
                   text[b] != ')' && text[b] != ' ')
                b++;
            std::string ref = text.substr(a, b - a);
            if (!ref.empty() && fontFileReadable(dir + ref)) return dir + ref;
        }
    }

    DIR *d = opendir(dir.c_str());
    if (d) {
        std::string best;
        struct dirent *e;
        while ((e = readdir(d)) != nullptr) {
            std::string name = e->d_name;
            if (name.size() < 5) continue;
            if (name.compare(name.size() - 4, 4, ".ttf") != 0) continue;
            std::string full = dir + name;
            if (!fontFileReadable(full)) continue;
            if (name.find("Regular") != std::string::npos ||
                name.find("regular") != std::string::npos) {
                best = full;
                break;
            }
            if (best.empty()) best = full;
        }
        closedir(d);
        if (!best.empty()) return best;
    }

    const std::string legacy = dir + "Eczar-Regular.ttf";
    if (fontFileReadable(legacy)) return legacy;
    return std::string();
}

struct HardRpgSelection {
    std::string project;
    std::string configKey;
    std::string engine;
};

static std::string extractJsonStringField(const std::string &text, const char *key) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return std::string();
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::string();
    pos = text.find('"', pos + 1);
    if (pos == std::string::npos) return std::string();
    std::string out;
    for (size_t i = pos + 1; i < text.size(); ++i) {
        char c = text[i];
        if (c == '\\' && i + 1 < text.size()) {
            out.push_back(text[++i]);
        } else if (c == '"') {
            return out;
        } else {
            out.push_back(c);
        }
    }
    return std::string();
}

static HardRpgSelection readHardRpgSelection() {
    HardRpgSelection sel;
    const char *path = "ux0:/data/hardrpg/selection.json";
    std::vector<char> buf = readEntireFile(path);
    remove(path);
    if (buf.empty()) return sel;
    const std::string text(buf.data());
    sel.project = extractJsonStringField(text, "project");
    sel.configKey = extractJsonStringField(text, "config");
    sel.engine = extractJsonStringField(text, "engine");
    return sel;
}

struct PresentCanvasSnap {
    dom::Canvas *c = nullptr;
    int width = 0;
    int height = 0;
    bool cssScreenBlend = false;
};

struct PresentJob {
    std::vector<PresentCanvasSnap> canvases;
    HardRpgDisplaySettings settings{};
    bool nativeMovieBlocking = false;
    bool drawFps = false;
    bool drawMenuOverlay = false;
    bool fastForward = false;
    bool gpuFinishProbe = false;
};

static PresentJob g_presentJobs[2];

static void presentGameCanvasesSnap(bool nativeMovieBlocking,
                                    const PresentCanvasSnap *snaps, size_t snapCount,
                                    const HardRpgDisplaySettings &st) {
    if (!g_forceCpuCanvas) vita_canvas_backend::noteScreenTarget();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 960, 544);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g_prog);

    if (nativeMovieBlocking) {
        const GLuint tex = nativeVideoPresentTexture();
        if (tex) {
            const int vw = vita_video::frameWidth();
            const int vh = vita_video::frameHeight();
            glUniformMatrix4fv(g_uWvp, 1, GL_FALSE, g_proj);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glBindTexture(GL_TEXTURE_2D, tex);
            const float rs = 960.f / (float)vw;
            const float rv = 544.f / (float)vh;
            const float scale = rs < rv ? rs : rv;
            const float dw = (float)vw * scale;
            const float dh = (float)vh * scale;
            drawQuad((960.f - dw) * 0.5f, (544.f - dh) * 0.5f, dw, dh);
        }
        return;
    }

    bool firstCanvas = true;
    for (size_t si = 0; si < snapCount; ++si) {
        dom::Canvas *c = snaps[si].c;
        const int cw = snaps[si].width;
        const int ch = snaps[si].height;
        const bool screenBlend = snaps[si].cssScreenBlend;
        GLuint tex = g_forceCpuCanvas
            ? cpuPresentTexture(c)
            : canvas2d::nativeTexture(c);
        if (!tex) continue;
        float dw = 960.f, dh = 544.f;
        float scale = 1.f;
        if (!st.fixedAspectRatio) {
            dw = 960.f;
            dh = 544.f;
            scale = std::min(960.f / (float)cw, 544.f / (float)ch);
        } else if (st.integerScalingActive &&
                   cw <= 960 && ch <= 544) {
            const int k = std::max(1, std::min(960 / cw, 544 / ch));
            scale = (float)k;
            dw = (float)(cw * k);
            dh = (float)(ch * k);
        } else {
            const float rs = 960.f / (float)cw;
            const float rv = 544.f / (float)ch;
            scale = rs < rv ? rs : rv;
            dw = (float)cw * scale;
            dh = (float)ch * scale;
        }
        const float px = std::floor((960.f - dw) * 0.5f);
        const float py = std::floor((544.f - dh) * 0.5f);
        const float texScale = g_forceCpuCanvas ? 1.f : canvas2d::nativeTextureScale(c);
        const float presentScale = scale / texScale;
        const bool down = firstCanvas && st.smoothScaling != 0 && presentScale < 0.99f;
        const bool up = firstCanvas && st.smoothScaling == 5 && presentScale > 1.01f;
        if (firstCanvas) {
            g_lastGameX = (int)px;
            g_gameRectX = px;
            g_gameRectY = py;
            g_gameRectW = dw;
            g_gameRectH = dh;
#ifdef HARDRPG_IN_GAME_MENU
            if (g_gameKey.size() == 16)
                vita_menu::updateBorderIcons(g_lastGameX, false);
#endif
        }
        firstCanvas = false;

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, 960, 544);
        glUseProgram(g_prog);
        glUniformMatrix4fv(g_uWvp, 1, GL_FALSE, g_proj);
        glBlendEquation(GL_FUNC_ADD);
        if (screenBlend) {
            glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR,
                                GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        const GLint filter = (st.smoothScaling == 0) ? GL_NEAREST : GL_LINEAR;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);

        if (down && drawQuadDownscaled(px, py, dw, dh, screenBlend)) {
            // presented with 4-tap box filter
        } else if (up && drawQuadSharp(px, py, dw, dh,
                                       std::max(1, (int)std::ceil(cw * texScale)),
                                       std::max(1, (int)std::ceil(ch * texScale)),
                                       presentScale)) {
            // presented with sharp-bilinear filter
        } else {
            drawQuad(px, py, dw, dh);
        }
    }
}

static void execPresentFrame(void *raw) {
    PresentJob *pj = static_cast<PresentJob *>(raw);
    const uint64_t tPres0 = sceKernelGetProcessTimeWide();
    presentGameCanvasesSnap(pj->nativeMovieBlocking,
                            pj->canvases.data(), pj->canvases.size(),
                            pj->settings);
    if (pj->drawFps) drawFpsOverlay();
#ifdef HARDRPG_IN_GAME_MENU
    if (pj->drawMenuOverlay)
        vita_menu::drawOverlays(g_proj, g_lastGameX, pj->fastForward);
#endif
    // All CPU canvas pixel reads for this frame are done; let Core 0 safely
    // mutate CPU canvases for frame N+1 without waiting behind vglSwapBuffers.
    vita_render_thread::markDrawsDone();
    const uint64_t tSwap0 = sceKernelGetProcessTimeWide();
    vglSwapBuffers(GL_FALSE);
    const uint64_t tSwap1 = sceKernelGetProcessTimeWide();
    vita_canvas_backend::noteScreenTarget();
    if (!g_forceCpuCanvas) {
        vita_canvas_backend::evictIdleImagesAtFrameBoundary();
        vita_canvas_backend::moveTexturesToVram();
    }
    if (pj->gpuFinishProbe) glFinish();
    const uint64_t tEnd = sceKernelGetProcessTimeWide();
    if (tEnd - tPres0 >= 40000) {
        static unsigned s_slowPresents = 0;
        if (++s_slowPresents <= 40 || (s_slowPresents % 50) == 0)
            logV("[present-slow] draw=%.1f swap=%.1f after=%.1f canvases=%u n=%u\n",
                 (tSwap0 - tPres0) / 1000.0, (tSwap1 - tSwap0) / 1000.0,
                 (tEnd - tSwap1) / 1000.0, (unsigned)pj->canvases.size(), s_slowPresents);
    }
}

static void presentGameCanvases(bool nativeMovieBlocking) {
    std::vector<PresentCanvasSnap> snaps;
    snaps.reserve(g_win.doc.allCanvases.size());
    for (dom::Canvas *c : g_win.doc.allCanvases) {
        if (!c->attachedToDOM || c->width <= 0 || c->height <= 0 || c->alpha <= 0.001f) continue;
        snaps.push_back(PresentCanvasSnap{c, c->width, c->height, c->cssScreenBlend});
    }
    const HardRpgDisplaySettings st = g_hrpgSettings;
    vita_render_thread::runSync([&] {
        presentGameCanvasesSnap(nativeMovieBlocking, snaps.data(), snaps.size(), st);
    });
}

static void drainButtonsAfterModal() {
    for (int i = 0; i < 120; ++i) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (!pad.buttons) break;
        vita_render_thread::runSync([] {
            presentGameCanvases(false);
            vglSwapBuffers(GL_FALSE);
        });
        sceKernelDelayThread(16000);
    }
    releaseAllHeldKeys();
}

int main(int argc, char **argv) {
    fhBootMark("main-enter");
    vita_mem::preloadUx0DataIndex();
    signal(SIGSEGV, fhFaultHandler);
    signal(SIGILL, fhFaultHandler);
    signal(SIGBUS, fhFaultHandler);
    signal(SIGFPE, fhFaultHandler);
    logInit();
    logV("[vita] starting VitaRuntime (%s)\n", kHardRpgMvmzMarker);
    loadFaultHelper();
    fhBootMark("main-loginit-done");

    // Run at the clocks HardRPG's RPG Maker engine uses (src/main.cpp). The
    // system default leaves the CPU at 333 MHz and the GPU at 111 MHz.
    logV("[vita] clocks before: arm=%d bus=%d gpu=%d xbar=%d\n",
         scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
         scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    logV("[vita] clocks now: arm=%d bus=%d gpu=%d xbar=%d\n",
         scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
         scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());

    // F&H needs two different kinds of headroom:
    //   * ordinary/newlib RAM for QuickJS + native Canvas objects;
    //   * physically-contiguous RAM for SceAvPlayer decode surfaces.
    //
    // Run 3 measured the old vglInitExtended() partition at boot:
    //   VGL_MEM_SLOW = 26 MiB total / 119 KiB free
    //   kernel PHYCONT = 0
    // so vitaGL had consumed virtually every physical page before AVPlayer
    // could request its four ~3.75 MiB decoded-frame surfaces.
    //
    // Reserve 24 MiB PHYCONT outside vitaGL: five 4-MiB-aligned AVPlayer
    // surfaces fit with one extra 4-MiB margin. Shrink vitaGL's huge default
    // 32-MiB circular vertex pool to 8 MiB and use double buffering so the
    // displaced CPU-visible GXM allocations can live in the still-large VRAM
    // pool instead of merely moving the pressure into newlib.
    // What vitaGL leaves to the system; the rest of the free user memory
    // becomes its RAM pool. With no pool, textures that do not fit in VRAM
    // spill into the game heap and fragment it (V8 build: 48 MB, heap 256 MB).
#ifdef QUICKJS_ON_V8
    static constexpr int kVglRamReserve = 104 * 1024 * 1024;
#else
    static constexpr int kVglRamReserve = 64 * 1024 * 1024;
#endif
    static constexpr int kAvPlayerPhycontReserve = 24 * 1024 * 1024;
    static constexpr int kVglCircularPool = 8 * 1024 * 1024;
    const bool useDoubleBuf = fileFlagPresent("ux0:/data/runtime_double_buffer.flag");
    const bool noRenderThread = fileFlagPresent("ux0:/data/runtime_no_render_thread.flag");
    if (!noRenderThread) {
        vita_render_thread::start();
    }
    GLboolean vglOk = GL_FALSE;
    bool extraMemOff = false;
    size_t initRamFree = 0, initRamTot = 0, initSlowFree = 0, initSlowTot = 0;
    size_t initVramFree = 0, initVramTot = 0;
    {
        if (vita_mem::ux0DataMayExist("ux0:/data/runtime_vgl_no_extra_mem.flag")) {
            FILE *off = fopen("ux0:/data/runtime_vgl_no_extra_mem.flag", "rb");
            if (off) { fclose(off); extraMemOff = true; }
        }
    }
#ifndef SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE
#define SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE 0x8C6000
#endif
    vita_render_thread::runSync([&] {
        vglUseTripleBuffering(useDoubleBuf ? GL_FALSE : GL_TRUE);
        vglSetCircularPoolSize(kVglCircularPool);
        vglOk = vglInitWithCustomThreshold(
            0x800000, 960, 544,
            kVglRamReserve,
            0,
            kAvPlayerPhycontReserve,
            SCE_KERNEL_MAX_MAIN_CDIALOG_MEM_SIZE,
            SCE_GXM_MULTISAMPLE_NONE);
        vglUseExtraMem(extraMemOff ? GL_FALSE : GL_TRUE);
        initRamFree = vglMemFree(VGL_MEM_RAM);
        initRamTot = vglMemTotal(VGL_MEM_RAM);
        initSlowFree = vglMemFree(VGL_MEM_SLOW);
        initSlowTot = vglMemTotal(VGL_MEM_SLOW);
        initVramFree = vglMemFree(VGL_MEM_VRAM);
        initVramTot = vglMemTotal(VGL_MEM_VRAM);
    });
    logV("[vita-mem] config ram_reserve=%dMB phycont_reserve=%dMB "
         "circular=%dMB display_buffers=%d render_thread=%d\n",
         kVglRamReserve / (1024 * 1024),
         kAvPlayerPhycontReserve / (1024 * 1024),
         kVglCircularPool / (1024 * 1024),
         useDoubleBuf ? 2 : 3,
         vita_render_thread::active() ? 1 : 0);
    logV("[vita] vglInitWithCustomThreshold resolutionFallback=%d\n", (int)vglOk);
    logV("[vita] vitaGL allocations in game heap when pools are full: %s\n", extraMemOff ? "off" : "on");
    {
        SceKernelFreeMemorySizeInfo freeInfo;
        memset(&freeInfo, 0, sizeof(freeInfo));
        freeInfo.size = sizeof(freeInfo);
        const int freeRc = sceKernelGetFreeMemorySize(&freeInfo);
        logV("[vita-mem] pools after-vgl ram=%llu/%lluKB slow=%llu/%lluKB "
             "vram=%llu/%lluKB kernel_user=%uKB kernel_phycont=%uKB "
             "kernel_cdram=%uKB rc=0x%08x\n",
             (unsigned long long)(initRamFree / 1024u),
             (unsigned long long)(initRamTot / 1024u),
             (unsigned long long)(initSlowFree / 1024u),
             (unsigned long long)(initSlowTot / 1024u),
             (unsigned long long)(initVramFree / 1024u),
             (unsigned long long)(initVramTot / 1024u),
             (unsigned)(freeInfo.size_user / 1024u),
             (unsigned)(freeInfo.size_phycont / 1024u),
             (unsigned)(freeInfo.size_cdram / 1024u),
             (unsigned)freeRc);
        // Enable kernel MMU large-block routing now that newlib heap bounds
        // are established and vitaGL has sized its pools.
        const uintptr_t nlLo = reinterpret_cast<uintptr_t>(__malloc_sbrk_base);
        const uintptr_t nlHi = nlLo + static_cast<uintptr_t>(_newlib_heap_size_user);
        vita_mem::enableLargeAlloc(nlLo, nlHi);
        vita_mem::registerReclaimHook(&vita_canvas_backend::trimTransientCaches);
        vita_mem::registerReclaimHook(&vita_audio::trimIdlePcm);
        logV("[vita-mem] large-alloc on: newlib=[0x%08x..0x%08x) thresh=%uKB kernel_headroom=%uMB\n",
             (unsigned)nlLo, (unsigned)nlHi,
             (unsigned)(vita_mem::kLargeThreshold >> 10),
             (unsigned)(vita_mem::kernelUserHeadroomBytes() >> 20));
    }
    fhBootMark("main-vgl-done");

    buildProj(960.f, 544.f);

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);

    std::string root = "ux0:/data/fearhunger/www";
    if (argc > 1 && strcmp(argv[1], "--hardrpg-play") == 0) {
        g_hardrpgLaunch = true;
        HardRpgSelection sel = readHardRpgSelection();
        std::string selected = sel.project;
        g_gameKey = sel.configKey;
        g_gameEngine = sel.engine;
        if (selected.empty()) {
            logV("[boot] %s missing selection.json; returning to launcher\n", kHardRpgMvmzMarker);
            flushRuntimeLog(true);
            returnToHardRpgLauncher();
            sceKernelExitProcess(0);
            return 0;
        }
        while (selected.size() > 1 && selected.back() == '/') selected.pop_back();
        auto hasFile = [](const std::string &p) {
            FILE *f = fopen(p.c_str(), "rb");
            if (!f) return false;
            fclose(f);
            return true;
        };
        if (hasFile(selected + "/www/js/rpg_core.js") ||
            hasFile(selected + "/www/js/rmmz_core.js")) {
            root = selected + "/www";
        } else {
            root = selected;
        }
        logV("[boot] HardRPG selection project=%s root=%s key=%s engine=%s\n",
             selected.c_str(), root.c_str(), g_gameKey.c_str(), g_gameEngine.c_str());
        if (g_gameKey.size() == 16) {
            vita_rescue::init(g_gameKey);
#ifdef HARDRPG_IN_GAME_MENU
            vita_menu::Settings ms = vita_menu::loadSettings(g_gameKey);
            HardRpgDisplaySettings ds;
            ds.fixedAspectRatio = ms.fixedAspectRatio;
            ds.integerScalingActive = ms.integerScalingActive;
            ds.smoothScaling = ms.smoothScaling;
            ds.performanceMetrics = ms.performanceMetrics;
            ds.fastForward = ms.fastForward;
            ds.audioBoost = ms.audioBoost;
            ds.crashRescue = ms.crashRescue;
            ds.powerSaving = ms.powerSaving;
            applyHardRpgSettings(ds);
            if (ms.powerLog)
                vita_menu::startPowerLog("RPG Maker MV/MZ", selected, ds.powerSaving);
            logV("[boot] clocks arm=%d bus=%d gpu=%d xbar=%d powerSaving=%d\n", scePowerGetArmClockFrequency(),
                 scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(),
                 scePowerGetGpuXbarClockFrequency(), ds.powerSaving ? 1 : 0);
            vita_menu::loadControlProfile(g_gameKey);
            logV("[boot] HardRPG settings aspect=%d int=%d filter=%d metrics=%d ff=%d boost=%d rescue=%d\n",
                 ds.fixedAspectRatio ? 1 : 0, ds.integerScalingActive ? 1 : 0,
                 ds.smoothScaling, ds.performanceMetrics, ds.fastForward ? 1 : 0,
                 ds.audioBoost, ds.crashRescue ? 1 : 0);
#endif
        }
    } else {
        if (argc > 1) root = argv[1];
        // MZ test hook: point the runtime at another game dir without rebuilding.
        // The file holds one line, e.g. "ux0:/data/mztest_root.txt". Absent = MV default.
        if (vita_mem::ux0DataMayExist("ux0:/data/mztest_root.txt")) {
            std::vector<char> rbuf = readEntireFile("ux0:/data/mztest_root.txt");
            if (!rbuf.empty()) {
                std::string alt(rbuf.data());
                alt.erase(alt.find_last_not_of(" \t\r\n") + 1);
                alt.erase(0, alt.find_first_not_of(" \t\r\n"));
                if (!alt.empty()) {
                    logV("[boot] mztest_root.txt overrides game root: %s\n", alt.c_str());
                    root = alt;
                }
            }
        }
    }

    if (!initGLPipeline()) {
        logV("[gl] presentation GXP pipeline failed\n");
        return 2;
    }
    host::hostimpl::setGameRoot(root);
    // Overlap V8 code-cache pack read + app0:/ overlay script prefetch on Core 2
    // with canvas shader setup, font loading, and V8 runtime creation on Core 0/1.
    jsbridge::startScriptPrefetch({
        "app0:/polyfills.js",
        "app0:/rpg_update_helpers.js",
        "app0:/mv_plugin_rewrites.js",
        "app0:/mv_window_release.js",
        "app0:/mv_image_adopt.js",
        "app0:/mv_natives.js",
        "app0:/mv_logic_fast.js",
        "app0:/pixi_walk_fast.js",
    });
#ifdef QUICKJS_ON_V8
    {
        const std::string packKey = computeCodeCachePackKey(root);
        JS_V8_PreloadCodeCachePackAsync(packKey.c_str());
    }
#endif
    fhBootMark("main-glpipeline-done");
    if (g_hardrpgLaunch) {
        g_forceCpuCanvas = false;
#ifdef HARDRPG_IN_GAME_MENU
        g_showFpsOverlay = fileFlagPresent("ux0:/data/runtime_fps.flag");
#else
        g_showFpsOverlay = !fileFlagPresent("ux0:/data/mvmz_no_fps.flag");
#endif
        g_runtimeDiagnostics = fileFlagPresent("ux0:/data/runtime_diagnostics.flag");
        jsbridge::setDiagnosticsEnabled(g_runtimeDiagnostics);
        g_dumpCanvasPixels = false;
        g_mapShotDone = true;
    } else {
        g_forceCpuCanvas = cpuCanvasFlagPresent();
        g_showFpsOverlay = fileFlagPresent("ux0:/data/runtime_fps.flag");
        g_runtimeDiagnostics = fileFlagPresent("ux0:/data/runtime_diagnostics.flag");
        jsbridge::setDiagnosticsEnabled(g_runtimeDiagnostics);
        g_dumpCanvasPixels = fileFlagPresent("ux0:/data/fearhunger_canvas_dumps.flag");
        g_mapShotDone = !fileFlagPresent("ux0:/data/runtime_mapshot.flag");
        g_dumpFrames = loadDumpFrames();
    }
    {
        std::string list;
        char tmp[24];
        for (size_t i2 = 0; i2 < g_dumpFrames.size(); i2++) {
            snprintf(tmp, sizeof(tmp), "%u,", g_dumpFrames[i2]);
            list += tmp;
        }
        logV("[canvas] dump frames: %s\n", list.c_str());
    }
    if (g_dumpCanvasPixels)
        logV("[canvas] raw diagnostic dumps enabled by ux0:/data/fearhunger_canvas_dumps.flag\n");
    if (g_forceCpuCanvas) {
        logV("[canvas] CPU fallback forced by ux0:/data/fearhunger_cpu_canvas.flag\n");
    } else {
        vita_canvas_backend::install();
    }
    fhBootMark(g_forceCpuCanvas ? "main-canvas-cpu" : "main-canvas-gpu");
    logNativeHeap("after-gl-pipeline");
    if (!g_hardrpgLaunch) {
        loadRoute();
        initAutoHarness();
    }
    jsbridge::setOskCallback([](const std::string &title, const std::string &initial,
                                int maxLen, bool numericOnly, std::string &out) -> bool {
        logV("[osk] open title=%s max=%d numeric=%d\n",
             title.c_str(), maxLen, numericOnly ? 1 : 0);
        releaseAllHeldKeys();
        vita_audio::setPaused(true);
        bool ok = vita_ime::open(
            title, initial, maxLen, numericOnly,
            [] { presentGameCanvases(false); },
            out);
        vita_audio::setPaused(false);
        logV("[osk] close ok=%d len=%u\n", ok ? 1 : 0, (unsigned)out.size());
        g_padSeenDown.exchange(0, std::memory_order_relaxed);
        if (g_ctx) jsbridge::resetClockAfterPause(g_ctx);
        return ok;
    });
    fhBootMark("main-bootgame-begin");
    if (!bootGame(root)) {
        logV("[boot] failed; continuing to render loop\n");
    }
    fhBootMark("main-bootgame-end");
    logNativeHeap("after-boot");

    // The scale-to-fit box is computed per canvas at present time (below). It used
    // to be derived from MV's default 816x624 canvas, which squashed any game with
    // a different canvas size into a 1.31:1 box -- Coffin's 1280x720 canvas came
    // out ~26% narrow. Never assume a canvas size here.

    bool running = true;
    int memFrame = 0;
    uint32_t frameNo = 0;
    const uint64_t loopStartUs = sceKernelGetProcessTimeWide();
    uint64_t perfStart = loopStartUs;
    uint64_t perfUpdateUs = 0, perfPresentUs = 0, perfMaxUs = 0, perfJsUs = 0, perfPreJsUs = 0;
    // Where the time before the JS frame goes (top of loop, input, test mailbox, media).
    uint64_t perfPreTopUs = 0, perfPreInputUs = 0, perfPreTestUs = 0, perfPreMediaUs = 0;
    // Where present time goes: screen draws, vglSwapBuffers, post-swap maintenance, and GPU probe.
    uint64_t perfPresentDrawUs = 0, perfSwapUs = 0, perfPostSwapUs = 0, perfGpuFinishUs = 0;
    const bool gpuFinishProbe = !g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_gpu_finish_probe.flag");
    if (gpuFinishProbe) logV("[fps] GPU finish probe on (glFinish after each swap)\n");
    // GPU skip test: from 150 frames after the first Scene_Map, drop one kind of
    // GPU op per 80-frame phase, with normal phases in between (diagnostics).
    const bool gpuSkipTest = !g_hardrpgLaunch && fileFlagPresent("ux0:/data/runtime_gpu_skip_test.flag");
    static const unsigned kSkipPhases[] = {0, 1, 0, 2, 0, 4, 0, 8, 0, 15, 0};
    uint32_t gpuSkipStart = 0;
    int gpuSkipPhase = -1;
    uint32_t perfFrames = 0;
    uint64_t overlayStart = loopStartUs;
    uint32_t overlayFrames = 0;
    uint32_t perfSlow100 = 0, perfSlow250 = 0, perfSlow1000 = 0;
    uint32_t perfOver17 = 0, perfOver20 = 0, perfOver33 = 0;
    static uint32_t perfFrameUsBuf[512];
    uint32_t perfFrameUsCount = 0;
    const bool logPlaytestDrops = (g_logFd >= 0) && g_hardrpgLaunch &&
        !fileFlagPresent("ux0:/data/mvmz_no_drops.flag");
    auto currentMapId = [](JSContext *ctx) -> int {
        if (!ctx) return -1;
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue gm = JS_GetPropertyStr(ctx, g, "$gameMap");
        int id = -1;
        if (JS_IsObject(gm)) {
            JSValue mv = JS_GetPropertyStr(ctx, gm, "_mapId");
            int32_t v = -1;
            if (JS_ToInt32(ctx, &v, mv) == 0 && v >= 0) id = v;
            JS_FreeValue(ctx, mv);
        }
        JS_FreeValue(ctx, gm);
        JS_FreeValue(ctx, g);
        return id;
    };
    std::string lastScene;
    int lastMapId = -1;
    while (running && !g_returnToLauncher) {
        const uint64_t frameStart = sceKernelGetProcessTimeWide();
        // Render scale follows the biggest canvas on screen (the game canvas):
        // 1280x720 on 960x544 -> 0.75. Only new blank canvases pick it up.
        if (!g_forceCpuCanvas) {
            int gw = 0, gh = 0;
            for (dom::Canvas *c : g_win.doc.allCanvases)
                if (c->attachedToDOM && (int64_t)c->width * c->height > (int64_t)gw * gh) {
                    gw = c->width;
                    gh = c->height;
                }
            if (gw > 0 && gh > 0) {
                float rs = std::min(960.f / gw, 544.f / gh);
                if (rs >= 0.95f) rs = 1.f;
                vita_canvas_backend::setRenderScale(rs);
            }
        }
        frameNo++;
        if ((frameNo % 60u) == 0u)
            sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
        const canvas2d::Stats frameOpsBefore = canvas2d::stats();
#ifdef QUICKJS_ON_V8
        uint64_t finalUsBefore = 0; uint32_t finalNBefore = 0;
        JS_HrpgFinalizerStats(&finalUsBefore, &finalNBefore);
        uint64_t gcMinorBefore = 0, gcMajorBefore = 0; uint32_t gcMinorNB = 0, gcMajorNB = 0;
        JS_HrpgGcStats(&gcMinorBefore, &gcMinorNB, &gcMajorBefore, &gcMajorNB);
#endif
        if (frameNo == 1 || frameNo == 10 || frameNo == 60 || frameNo == 300)
            fhBootMark(frameNo == 1 ? "loop-f1" : frameNo == 10 ? "loop-f10"
                     : frameNo == 60 ? "loop-f60" : "loop-f300");
        if (frameNo <= 5 || (g_runtimeDiagnostics && (frameNo <= 30 || frameNo % 60 == 0))) {
            struct mallinfo mi = timedMallinfo("loop-top");
            logV("[loop] frame %u begin native=%uMB\n", frameNo,
                 (unsigned)(mi.uordblks / (1024 * 1024)));
        }
        bool nativeMovieBlocking = false;
        uint64_t tJsEnd = 0;
        try {
            const uint64_t tInput = sceKernelGetProcessTimeWide();
            perfPreTopUs += tInput - frameStart;
            pollInput();
#ifdef HARDRPG_IN_GAME_MENU
            if (g_menuWanted && g_gameKey.size() == 16) {
                g_menuWanted = false;
                vita_menu::closeKeyboard();
                vita_render_thread::flush();
                logV("[menu] open frame=%u scene=%s map=%d\n",
                     frameNo, lastScene.empty() ? "unknown" : lastScene.c_str(), lastMapId);
                releaseAllHeldKeys();
                vita_audio::setPaused(true);
                const bool backToLib = vita_menu::runModalMenu(
                    g_gameKey,
                    g_proj,
                    [] { presentGameCanvases(false); },
                    [](const char *cmd, int row, std::string &reply) -> bool {
                        const bool ok = g_ctx && jsbridge::callCheat(g_ctx, cmd, row, reply);
                        logV("[cheat] cmd=%s row=%d ok=%d reply=%s\n",
                             cmd ? cmd : "", row, ok ? 1 : 0, reply.c_str());
                        return ok;
                    },
                    [](const vita_menu::Settings &ms) {
                        HardRpgDisplaySettings ds;
                        ds.fixedAspectRatio = ms.fixedAspectRatio;
                        ds.integerScalingActive = ms.integerScalingActive;
                        ds.smoothScaling = ms.smoothScaling;
                        ds.performanceMetrics = ms.performanceMetrics;
                        ds.fastForward = ms.fastForward;
                        ds.audioBoost = ms.audioBoost;
                        ds.crashRescue = ms.crashRescue;
                        ds.powerSaving = ms.powerSaving;
                        applyHardRpgSettings(ds, true);
                        logV("[menu] settings aspect=%d int=%d filter=%d metrics=%d ff=%d boost=%d rescue=%d\n",
                             ds.fixedAspectRatio ? 1 : 0, ds.integerScalingActive ? 1 : 0,
                             ds.smoothScaling, ds.performanceMetrics, ds.fastForward ? 1 : 0,
                             ds.audioBoost, ds.crashRescue ? 1 : 0);
                    });
                vita_audio::setPaused(false);
                logV("[menu] close frame=%u back_to_lib=%d\n", frameNo, backToLib ? 1 : 0);
                if (backToLib) {
                    g_quickExitRequested = true;
                    g_returnToLauncher = true;
                    break;
                }
                drainButtonsAfterModal();
                if (g_ctx) jsbridge::resetClockAfterPause(g_ctx);
                continue;
            }
#endif
            if (g_oskWanted && g_ctx) {
                g_oskWanted = false;
                logV("[osk] host_trigger frame=%u scene=%s map=%d\n",
                     frameNo, lastScene.empty() ? "unknown" : lastScene.c_str(), lastMapId);
                jsbridge::triggerOskFromHost(g_ctx);
            }
            const uint64_t tTest = sceKernelGetProcessTimeWide();
            perfPreInputUs += tTest - tInput;
            pollTestInput();
            const uint64_t tMedia = sceKernelGetProcessTimeWide();
            perfPreTestUs += tMedia - tTest;

            // Native media is clocked by SceAvPlayer, not by RPG Maker's slow
            // Canvas update. It may fire loadeddata here, whose JS handler calls
            // video.play(); once that happens suspend the game frame until the
            // movie ends. This keeps video smooth even when Scene_Map is 1-5fps.
            if (g_ctx) jsbridge::pumpNativeMedia(g_ctx);
            nativeMovieBlocking = vita_video::isBlocking();
            perfPreMediaUs += sceKernelGetProcessTimeWide() - tMedia;

            if (!nativeMovieBlocking) {
                pumpRoute(frameNo);       // legacy absolute-frame route, if any
                pumpAutoHarnessBeforeFrame(frameNo);
                pumpFatalTest(lastScene);
                const uint64_t jsStart = sceKernelGetProcessTimeWide();
                perfPreJsUs += jsStart - frameStart;
                if (g_ctx) jsbridge::frame(g_ctx);
#ifdef HARDRPG_IN_GAME_MENU
                if (vita_menu::fastForwardActive() && g_ctx &&
                    (sceKernelGetProcessTimeWide() - jsStart) < 12000ULL) {
                    jsbridge::frame(g_ctx);
                }
#endif
                tJsEnd = sceKernelGetProcessTimeWide();
                perfJsUs += tJsEnd - jsStart;
                releaseAutoHarnessKey();  // one engine frame is enough for trigger
                if (g_runtimePlaytest && g_ctx) {
                    JSValue global = JS_GetGlobalObject(g_ctx);
                    JSValue done = JS_GetPropertyStr(g_ctx, global, "__vitaPlaytestDone");
                    if (JS_ToBool(g_ctx, done) == 1) {
                        logV("[playtest-native] driver finished; clean exit\n");
                        running = false;
                    }
                    JS_FreeValue(g_ctx, done);
                    JS_FreeValue(g_ctx, global);
                    if (sceKernelGetProcessTimeWide() - loopStartUs > 300000000ULL) {
                        logV("[playtest-native] FAIL total deadline; clean exit\n");
                        running = false;
                    }
                }
                if (g_runtimeBench && g_ctx && (frameNo % 15u) == 0u) {
                    JSValue global = JS_GetGlobalObject(g_ctx);
                    JSValue done = JS_GetPropertyStr(g_ctx, global, "__hrpgBenchDone");
                    if (JS_ToBool(g_ctx, done) == 1) {
                        logV("[real-bench-native] bench done; returning to launcher=%d\n",
                             g_hardrpgLaunch ? 1 : 0);
                        g_returnToLauncher = g_hardrpgLaunch;
                        running = false;
                    }
                    JS_FreeValue(g_ctx, done);
                    JS_FreeValue(g_ctx, global);
                }
            }
            flushPendingReleases();   // after any frame's input observation
        } catch (const std::exception &e) {
            logV("[loop] C++ EXCEPTION frame %u: %s\n", frameNo, e.what());
            break;
        } catch (...) {
            logV("[loop] UNKNOWN EXCEPTION frame %u\n", frameNo);
            break;
        }

        const uint64_t tTry = sceKernelGetProcessTimeWide();
        int curMap = lastMapId;
        if (g_ctx) {
            const std::string scene = jsbridge::currentSceneName(g_ctx);
            if (!scene.empty() && scene != lastScene) {
                const uint64_t now = sceKernelGetProcessTimeWide();
                logV("[scene] frame=%u name=%s process_ms=%.1f loop_ms=%.1f\n",
                     frameNo, scene.c_str(), now / 1000.0,
                     (now - loopStartUs) / 1000.0);
                lastScene = scene;
                snprintf(g_fatalScene, sizeof g_fatalScene, "%s", scene.c_str());
                if (scene == "Scene_Title") fhBootMark("scene-title");
                if (scene == "Scene_Load") fhBootMark("scene-load");
                if (scene == "Scene_Map") fhBootMark("scene-map");
#ifdef QUICKJS_ON_V8
                if (scene != "Scene_Boot") JS_V8_TriggerPendingCodeCacheFlush();
#endif
            }
#ifdef QUICKJS_ON_V8
            if (frameNo == 240u) JS_V8_TriggerPendingCodeCacheFlush();
#endif
            curMap = currentMapId(g_ctx);
            if (curMap != lastMapId) {
                const uint64_t now = sceKernelGetProcessTimeWide();
                logV("[map-change] frame=%u prev=%d -> map=%d scene=%s process_ms=%.1f\n",
                     frameNo, lastMapId, curMap,
                     lastScene.empty() ? "unknown" : lastScene.c_str(),
                     now / 1000.0);
                lastMapId = curMap;
                g_fatalMap = curMap;
                if (curMap > 0) {
                    logNativeHeap("map-change");
                    if (!g_forceCpuCanvas) vita_canvas_backend::logGpuPlacement();
                }
            }
        }

        const uint64_t tScene = sceKernelGetProcessTimeWide();
        const uint32_t heapPeriod = g_runtimeDiagnostics ? 60u : (g_hardrpgLaunch ? 600u : 300u);
        if ((g_logFd >= 0 || !g_hardrpgLaunch || g_runtimeDiagnostics) &&
            ++memFrame % heapPeriod == 0) {
            const uint64_t t0 = sceKernelGetProcessTimeWide();
            logNativeHeap("frame");
            if (g_hardrpgLaunch && !g_forceCpuCanvas) vita_canvas_backend::logGpuPlacement();
            const uint64_t us = sceKernelGetProcessTimeWide() - t0;
            if (us >= 20000) logV("[heaplog-slow] frame=%u ms=%.1f\n", frameNo, us / 1000.0);
        }
        const uint64_t tHeap = sceKernelGetProcessTimeWide();
        if (!g_hardrpgLaunch && frameNo % 120 == 0) {
            const canvas2d::Stats &st = canvas2d::stats();
            double areaDraw, areaFill, areaGrad, areaClear;
            vita_canvas_backend::takeGpuArea(areaDraw, areaFill, areaGrad, areaClear);
            logV("[canvas-prof] fill=%llu/%llu clear=%llu/%llu draw=%llu/%llu "
                 "text=%llu/%llu path=%llu/%llu stroke=%llu/%llu put=%llu/%llu "
                 "readbacks=%llu full=%llu pixels=%llu fill_ms=%.2f clear_ms=%.2f draw_ms=%.2f targets=%.1f area_mpx[draw=%.2f fill=%.2f grad=%.2f clear=%.2f] (per frame)\n",
                 (unsigned long long)st.gpuFillRect, (unsigned long long)st.fillRectCalls,
                 (unsigned long long)st.gpuClearRect, (unsigned long long)st.clearRectCalls,
                 (unsigned long long)st.gpuDrawImage, (unsigned long long)st.drawImageCalls,
                 (unsigned long long)st.gpuText, (unsigned long long)st.textCalls,
                 (unsigned long long)st.gpuPath, (unsigned long long)st.pathCalls,
                 (unsigned long long)st.gpuStroke, (unsigned long long)st.strokeCalls,
                 (unsigned long long)st.gpuPutImageData, (unsigned long long)st.putImageDataCalls,
                 (unsigned long long)st.partialReadbacks,
                 (unsigned long long)st.fullReadbacks,
                 (unsigned long long)st.readbackPixels,
                 st.fillRectUs / 120000.0, st.clearRectUs / 120000.0, st.drawImageUs / 120000.0,
                 vita_canvas_backend::takeTargetSwitches() / 120.0,
                 areaDraw / 120e6, areaFill / 120e6, areaGrad / 120e6, areaClear / 120e6);
            if (st.batchCalls)
                logV("[draw-batch] items=%.1f batches=%.1f gl_draws=%.1f (per frame)\n",
                     st.batchItems / 120.0, st.batchCalls / 120.0, st.batchGlDraws / 120.0);
            canvas2d::resetStats();
            vita_canvas_backend::logGpuPlacement();
        }

        const uint64_t tProf = sceKernelGetProcessTimeWide();
        const canvas2d::Stats frameOpsAfter = canvas2d::stats();
        const uint64_t frameDrawCalls =
            frameOpsAfter.drawImageCalls >= frameOpsBefore.drawImageCalls
                ? frameOpsAfter.drawImageCalls - frameOpsBefore.drawImageCalls : 0;
        const uint64_t frameGpuDrawCalls =
            frameOpsAfter.gpuDrawImage >= frameOpsBefore.gpuDrawImage
                ? frameOpsAfter.gpuDrawImage - frameOpsBefore.gpuDrawImage : 0;
        const uint64_t frameTextCalls =
            frameOpsAfter.textCalls >= frameOpsBefore.textCalls
                ? frameOpsAfter.textCalls - frameOpsBefore.textCalls : 0;
        const uint64_t framePathCalls =
            frameOpsAfter.pathCalls >= frameOpsBefore.pathCalls
                ? frameOpsAfter.pathCalls - frameOpsBefore.pathCalls : 0;
        const uint64_t frameReadbackPixels =
            frameOpsAfter.readbackPixels >= frameOpsBefore.readbackPixels
                ? frameOpsAfter.readbackPixels - frameOpsBefore.readbackPixels : 0;

        if (gpuSkipTest) {
            if (!gpuSkipStart && lastScene == "Scene_Map") gpuSkipStart = frameNo + 150;
            if (gpuSkipStart && frameNo >= gpuSkipStart) {
                const int phase = (int)((frameNo - gpuSkipStart) / 80);
                const int count = (int)(sizeof(kSkipPhases) / sizeof(kSkipPhases[0]));
                if (phase != gpuSkipPhase && phase <= count) {
                    gpuSkipPhase = phase;
                    const unsigned mask = phase < count ? kSkipPhases[phase] : 0;
                    vita_canvas_backend::setGpuSkipMask(mask);
                    logV("[gpu-skip] frame=%u phase=%d mask=%u\n", frameNo, phase, mask);
                }
            }
        }
        const uint64_t presentStart = sceKernelGetProcessTimeWide();
        if (tJsEnd && presentStart - tJsEnd >= 50000)
            logV("[post-slow] frame=%u total=%.1f after_js=%.1f scene=%.1f heap=%.1f prof=%.1f rest=%.1f lock_wait_max=%.1f\n",
                 frameNo, (presentStart - tJsEnd) / 1000.0, (tTry - tJsEnd) / 1000.0, (tScene - tTry) / 1000.0,
                 (tHeap - tScene) / 1000.0, (tProf - tHeap) / 1000.0, (presentStart - tProf) / 1000.0,
                 g_logLockWaitMaxUs.exchange(0) / 1000.0);
        if (g_lastFrameEndUs && frameStart - g_lastFrameEndUs >= 50000)
            logV("[gap-slow] frame=%u between_frames=%.1f\n", frameNo, (frameStart - g_lastFrameEndUs) / 1000.0);
        const bool wantDiagSync = (g_dumpCanvasPixels && dumpFrameWanted(frameNo)) || !g_mapShotDone;
        uint64_t swapStart = presentStart;
        uint64_t postSwapStart = presentStart;
        uint64_t swapEnd = presentStart;
        if (!wantDiagSync && vita_render_thread::active() && !g_forceCpuCanvas) {
            PresentJob &pj = g_presentJobs[frameNo & 1];
            pj.canvases.clear();
            const uint32_t sf = vita_render_thread::currentSubmitFrame();
            for (dom::Canvas *c : g_win.doc.allCanvases) {
                if (!c->attachedToDOM || c->width <= 0 || c->height <= 0 || c->alpha <= 0.001f)
                    continue;
                pj.canvases.push_back(PresentCanvasSnap{c, c->width, c->height, c->cssScreenBlend});
                c->queuedFrame = sf;
                c->hasGpuEntry = 1;
            }
            pj.settings = g_hrpgSettings;
            pj.nativeMovieBlocking = nativeMovieBlocking;
#ifdef HARDRPG_IN_GAME_MENU
            pj.drawFps = (g_hrpgSettings.performanceMetrics <= 0);
            pj.drawMenuOverlay = (g_gameKey.size() == 16);
            pj.fastForward = vita_menu::fastForwardActive();
#else
            pj.drawFps = true;
            pj.drawMenuOverlay = false;
            pj.fastForward = false;
#endif
            pj.gpuFinishProbe = gpuFinishProbe;
            swapStart = sceKernelGetProcessTimeWide();
            perfPresentDrawUs += swapStart - presentStart;
            const uint64_t waitUs = vita_render_thread::submitFrameAndPace(execPresentFrame, &pj);
#ifdef HARDRPG_IN_GAME_MENU
            vita_menu::countPowerLogFrame();
#endif
            postSwapStart = sceKernelGetProcessTimeWide();
            perfSwapUs += waitUs;
            swapEnd = postSwapStart;
            perfPostSwapUs += 0;
        } else {
            presentGameCanvases(nativeMovieBlocking);
            if (g_dumpCanvasPixels &&
                dumpFrameWanted(frameNo)) {
                std::vector<dom::Canvas *> targets = g_win.doc.allCanvases;
                if (g_win.doc.gameCanvas) targets.push_back(g_win.doc.gameCanvas);
                if (g_win.doc.hiddenCanvas) targets.push_back(g_win.doc.hiddenCanvas);
                logV("[canvas] dump frame %u: %u target(s) allCanvases=%u game=%d hidden=%d\n",
                     frameNo, (unsigned)targets.size(),
                     (unsigned)g_win.doc.allCanvases.size(),
                     g_win.doc.gameCanvas ? 1 : 0, g_win.doc.hiddenCanvas ? 1 : 0);
                for (dom::Canvas *c : targets) {
                    if (!c || c->width <= 0) continue;
                    char path[128];
                    snprintf(path, sizeof(path), "ux0:/data/fh_%s_f%u.raw",
                             c->id.empty() ? "c" : c->id.c_str(), frameNo);
                    FILE *f = fopen(path, "wb");
                    if (f) {
                        canvas2d::syncToCpu(c);
                        fwrite(c->pixels.data(), 4, (size_t)c->width * c->height, f);
                        fclose(f);
                        logV("[loop] dumped %s (%dx%d attached=%d)\n", path,
                             c->width, c->height, c->attachedToDOM ? 1 : 0);
                    } else {
                        logV("[canvas] dump open failed: %s\n", path);
                    }
                }
            }
            captureMapShotOnce(frameNo);
            vita_render_thread::runSync([&] {
#ifdef HARDRPG_IN_GAME_MENU
                if (g_hrpgSettings.performanceMetrics <= 0) drawFpsOverlay();
                if (g_gameKey.size() == 16)
                    vita_menu::drawOverlays(g_proj, g_lastGameX, vita_menu::fastForwardActive());
#else
                drawFpsOverlay();
#endif
                swapStart = sceKernelGetProcessTimeWide();
                perfPresentDrawUs += swapStart - presentStart;
                vglSwapBuffers(GL_FALSE);
#ifdef HARDRPG_IN_GAME_MENU
                vita_menu::countPowerLogFrame();
#endif
                postSwapStart = sceKernelGetProcessTimeWide();
                perfSwapUs += postSwapStart - swapStart;
                vita_canvas_backend::noteScreenTarget();
                if (!g_forceCpuCanvas) {
                    vita_canvas_backend::evictIdleImagesAtFrameBoundary();
                    vita_canvas_backend::moveTexturesToVram();
                }
                swapEnd = sceKernelGetProcessTimeWide();
                perfPostSwapUs += swapEnd - postSwapStart;
                if (gpuFinishProbe) {
                    glFinish();
                    perfGpuFinishUs += sceKernelGetProcessTimeWide() - swapEnd;
                }
            });
        }
        const uint64_t frameEnd = sceKernelGetProcessTimeWide();
        g_lastFrameEndUs = frameEnd;
        const uint64_t frameUs = frameEnd - frameStart;
#ifdef QUICKJS_ON_V8
        v8_fast_runtime::setLastHwFrameUs(frameUs);
#endif
        const uint64_t updateUs = presentStart - frameStart;
        const uint64_t presentUs = frameEnd - presentStart;
        perfUpdateUs += updateUs;
        perfPresentUs += presentUs;
        if (frameUs > perfMaxUs) perfMaxUs = frameUs;
        if (frameUs > 17500u) perfOver17++;
        if (frameUs > 20000u) perfOver20++;
        if (frameUs > 33500u) perfOver33++;
        if (perfFrameUsCount < 512u)
            perfFrameUsBuf[perfFrameUsCount++] =
                frameUs > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)frameUs;
        if (frameUs >= 100000u) perfSlow100++;
        if (frameUs >= 250000u) perfSlow250++;
        if (frameUs >= 1000000u) perfSlow1000++;
        ++perfFrames;
        ++overlayFrames;
        if (g_showFpsOverlay || g_hrpgSettings.performanceMetrics > 0) {
            const uint64_t ovElapsed = frameEnd - overlayStart;
            if (ovElapsed >= 500000u) {
                const double ovFps = overlayFrames * 1000000.0 / ovElapsed;
                g_fpsOverlayValue = (float)ovFps;
                g_fpsOverlayDirty = true;
#ifdef HARDRPG_IN_GAME_MENU
                if (g_hrpgSettings.performanceMetrics > 0 && perfFrames > 0) {
                    const double avgFrameMs = (double)(perfUpdateUs + perfPresentUs) / (1000.0 * perfFrames);
                    const double avgJsMs = (double)perfJsUs / (1000.0 * perfFrames);
                    vita_menu::updateStatsPanel(g_hrpgSettings.performanceMetrics,
                                                g_lastGameX, ovFps, avgFrameMs, avgJsMs);
                }
#endif
                overlayStart = frameEnd;
                overlayFrames = 0;
            }
        }

        if ((g_runtimeBench || g_runtimeProfile || logPlaytestDrops) && frameNo >= 60u && frameUs >= 25000u) {
            static uint32_t s_dropLogs = 0;
            if (s_dropLogs < 2500u) {
                ++s_dropLogs;
                const jsbridge::FrameDetailSplit ds = jsbridge::lastFrameDetailSplit();
                uint64_t fDrawUs = frameOpsAfter.drawImageUs >= frameOpsBefore.drawImageUs
                    ? frameOpsAfter.drawImageUs - frameOpsBefore.drawImageUs : 0;
                uint64_t fFillUs = frameOpsAfter.fillRectUs >= frameOpsBefore.fillRectUs
                    ? frameOpsAfter.fillRectUs - frameOpsBefore.fillRectUs : 0;
                uint64_t fClearUs = frameOpsAfter.clearRectUs >= frameOpsBefore.clearRectUs
                    ? frameOpsAfter.clearRectUs - frameOpsBefore.clearRectUs : 0;
#ifdef QUICKJS_ON_V8
                uint64_t dFinUs = 0, dGcMinUs = 0, dGcMajUs = 0;
                uint32_t dFinN = 0, dGcMinN = 0, dGcMajN = 0;
                JS_HrpgFinalizerStats(&dFinUs, &dFinN);
                JS_HrpgGcStats(&dGcMinUs, &dGcMinN, &dGcMajUs, &dGcMajN);
                logV("[drop] f=%u tot=%.1f | js=%.1f (raf=%.1f jobs=%.1f aud=%.1f img=%.1f xhr=%.1f sgc=%.1f) post=%.1f | "
                     "gcMin=%u/%.1f gcMaj=%u/%.1f fin=%u/%.1f | gpu(draw=%.1f fill=%.1f clr=%.1f rb=%llu) | "
                     "pres(dr=%.1f sw=%.1f ps=%.1f) | scene=%s map=%d\n",
                     frameNo, frameUs / 1000.0,
                     ds.totalUs / 1000.0, ds.rafUs / 1000.0, ds.jobsUs / 1000.0,
                     ds.bgAudioUs / 1000.0, ds.bgImgUs / 1000.0, ds.xhrUs / 1000.0, ds.sceneGcUs / 1000.0,
                     (tJsEnd && presentStart > tJsEnd) ? (presentStart - tJsEnd) / 1000.0 : 0.0,
                     dGcMinN - gcMinorNB, (dGcMinUs - gcMinorBefore) / 1000.0,
                     dGcMajN - gcMajorNB, (dGcMajUs - gcMajorBefore) / 1000.0,
                     dFinN - finalNBefore, (dFinUs - finalUsBefore) / 1000.0,
                     fDrawUs / 1000.0, fFillUs / 1000.0, fClearUs / 1000.0,
                     (unsigned long long)frameReadbackPixels,
                     (swapStart - presentStart) / 1000.0,
                     (postSwapStart - swapStart) / 1000.0,
                     (swapEnd - postSwapStart) / 1000.0,
                     lastScene.empty() ? "unknown" : lastScene.c_str(),
                     currentMapId(g_ctx));
#endif
            }
        }

        if (frameUs >= 1000000u) {
#ifdef QUICKJS_ON_V8
            uint64_t finalUsAfter = 0; uint32_t finalNAfter = 0;
            JS_HrpgFinalizerStats(&finalUsAfter, &finalNAfter);
            uint64_t gcMinorAfter = 0, gcMajorAfter = 0; uint32_t gcMinorNA = 0, gcMajorNA = 0;
            JS_HrpgGcStats(&gcMinorAfter, &gcMinorNA, &gcMajorAfter, &gcMajorNA);
            uint64_t jsTotalUs = 0, jsRafUs = 0, jsJobsUs = 0;
            jsbridge::lastFrameSplit(&jsTotalUs, &jsRafUs, &jsJobsUs);
            logV("[stall-final] frame=%u finalizers=%u ms=%.1f gc_major=%u ms=%.1f gc_minor=%u ms=%.1f "
                 "js_total_ms=%.1f raf_ms=%.1f jobs_ms=%.1f\n", frameNo,
                 finalNAfter - finalNBefore, (finalUsAfter - finalUsBefore) / 1000.0,
                 gcMajorNA - gcMajorNB, (gcMajorAfter - gcMajorBefore) / 1000.0,
                 gcMinorNA - gcMinorNB, (gcMinorAfter - gcMinorBefore) / 1000.0,
                 jsTotalUs / 1000.0, jsRafUs / 1000.0, jsJobsUs / 1000.0);
#endif
            const uint64_t frameDrawUs = frameOpsAfter.drawImageUs >= frameOpsBefore.drawImageUs
                ? frameOpsAfter.drawImageUs - frameOpsBefore.drawImageUs : 0;
            const uint64_t frameClearUs = frameOpsAfter.clearRectUs >= frameOpsBefore.clearRectUs
                ? frameOpsAfter.clearRectUs - frameOpsBefore.clearRectUs : 0;
            const uint64_t frameFillUs = frameOpsAfter.fillRectUs >= frameOpsBefore.fillRectUs
                ? frameOpsAfter.fillRectUs - frameOpsBefore.fillRectUs : 0;
            logV("[stall] frame=%u total_ms=%.1f update_ms=%.1f present_ms=%.1f "
                 "draw=%llu/%llu draw_ms=%.1f clear_ms=%.1f fill_ms=%.1f text=%llu path=%llu readback_px=%llu scene=%s map=%d\n",
                 frameNo, frameUs / 1000.0, updateUs / 1000.0,
                 presentUs / 1000.0,
                 (unsigned long long)frameGpuDrawCalls,
                 (unsigned long long)frameDrawCalls,
                 frameDrawUs / 1000.0, frameClearUs / 1000.0, frameFillUs / 1000.0,
                 (unsigned long long)frameTextCalls,
                 (unsigned long long)framePathCalls,
                 (unsigned long long)frameReadbackPixels,
                 lastScene.empty() ? "unknown" : lastScene.c_str(),
                 currentMapId(g_ctx));
            logRuntimeTelemetry(frameNo, "stall");
            if (!g_runtimeDiagnostics) {
                logNativeHeap("stall");
                if (!g_forceCpuCanvas) vita_canvas_backend::logGpuPlacement();
            }
        }

        const uint64_t elapsed = frameEnd - perfStart;
        if (elapsed >= 2000000u) {
            g_fpsOverlayValue = (float)(perfFrames * 1000000.0 / elapsed);
            g_fpsOverlayDirty = true;
            double p50Ms = 0.0, p95Ms = 0.0, p99Ms = 0.0, onePctLowFps = 0.0;
            if (perfFrameUsCount > 0) {
                std::sort(perfFrameUsBuf, perfFrameUsBuf + perfFrameUsCount);
                auto pct = [&](double q) -> double {
                    size_t idx = (size_t)((perfFrameUsCount - 1) * q);
                    if (idx >= perfFrameUsCount) idx = perfFrameUsCount - 1;
                    return perfFrameUsBuf[idx] / 1000.0;
                };
                p50Ms = pct(0.50);
                p95Ms = pct(0.95);
                p99Ms = pct(0.99);
                const uint32_t slowCount = std::max<uint32_t>(1u, perfFrameUsCount / 100u);
                uint64_t slowSum = 0;
                for (uint32_t si = perfFrameUsCount - slowCount; si < perfFrameUsCount; ++si)
                    slowSum += perfFrameUsBuf[si];
                const double slowAvgUs = (double)slowSum / (double)slowCount;
                onePctLowFps = slowAvgUs > 0.0 ? (1000000.0 / slowAvgUs) : 0.0;
            }
            logV("[fps] frame=%u frames=%u window_ms=%.1f fps=%.2f "
                 "ft_ms[p50=%.2f p95=%.2f p99=%.2f 1pct_low=%.1f] over[17=%u 20=%u 33=%u] "
                 "update_ms=%.2f (pre_js=%.2f js=%.2f post_js=%.2f) present_ms=%.2f max_ms=%.2f "
                 "slow100=%u slow250=%u slow1000=%u scene=%s map=%d clk=%d/%d pre[top=%.2f input=%.2f test=%.2f media=%.2f] present[draw=%.2f swap=%.2f post=%.2f gpu_finish=%.2f]\n",
                 frameNo, perfFrames, elapsed / 1000.0,
                 perfFrames * 1000000.0 / elapsed,
                 p50Ms, p95Ms, p99Ms, onePctLowFps,
                 perfOver17, perfOver20, perfOver33,
                 perfUpdateUs / (1000.0 * perfFrames),
                 perfPreJsUs / (1000.0 * perfFrames), perfJsUs / (1000.0 * perfFrames),
                 (double)(perfUpdateUs - perfPreJsUs - perfJsUs) / (1000.0 * perfFrames),
                 perfPresentUs / (1000.0 * perfFrames), perfMaxUs / 1000.0,
                 perfSlow100, perfSlow250, perfSlow1000,
                 lastScene.empty() ? "unknown" : lastScene.c_str(),
                 currentMapId(g_ctx),
                 scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(),
                 perfPreTopUs / (1000.0 * perfFrames), perfPreInputUs / (1000.0 * perfFrames),
                 perfPreTestUs / (1000.0 * perfFrames), perfPreMediaUs / (1000.0 * perfFrames),
                 perfPresentDrawUs / (1000.0 * perfFrames), perfSwapUs / (1000.0 * perfFrames),
                 perfPostSwapUs / (1000.0 * perfFrames),
                 perfGpuFinishUs / (1000.0 * perfFrames));
            fflush(stdout);
            logRuntimeTelemetry(frameNo, "window");
            perfStart = frameEnd;
            perfFrames = 0;
            perfUpdateUs = perfPresentUs = perfMaxUs = perfJsUs = perfPreJsUs = 0;
            perfPreTopUs = perfPreInputUs = perfPreTestUs = perfPreMediaUs = 0;
            perfPresentDrawUs = perfSwapUs = perfPostSwapUs = perfGpuFinishUs = 0;
            perfSlow100 = perfSlow250 = perfSlow1000 = 0;
            perfOver17 = perfOver20 = perfOver33 = 0;
            perfFrameUsCount = 0;
        }
        if (frameNo <= 30 || frameNo % 60 == 0) logV("[loop] frame %u present done\n", frameNo);
    }


    logV("[session] end frame=%u return=%d quick_exit=%d scene=%s map=%d\n",
         frameNo, g_returnToLauncher ? 1 : 0, g_quickExitRequested ? 1 : 0,
         lastScene.empty() ? "unknown" : lastScene.c_str(), lastMapId);
    if (g_quickExitRequested && g_ctx) {
        logV("[rescue] committing quick-exit snapshot before returning to launcher\n");
        jsbridge::callRescueQuickExit(g_ctx);
    }
    vita_rescue::shutdown();
    vita_render_thread::flush();
#ifdef HARDRPG_IN_GAME_MENU
    vita_render_thread::runSync([] { vita_menu::releaseOverlays(); });
#endif
    if (g_ctx) jsbridge::shutdownNativeMedia(g_ctx);
    vita_render_thread::runSync([] {
        vita_video::shutdown();
        vita_effekseer::shutdown();
        shutdownVideoPresentTexture();
        if (g_fpsOverlayTexture) glDeleteTextures(1, &g_fpsOverlayTexture);
    });
    if (g_ctx) JS_FreeContext(g_ctx);
    if (g_rt) JS_FreeRuntime(g_rt);
#ifdef QUICKJS_ON_V8
    JS_V8_WaitPendingCodeCacheFlush();
#endif
    if (g_forceCpuCanvas)
        vita_render_thread::runSync([] { shutdownCpuPresentTextures(); });
    else
        vita_canvas_backend::shutdown();
    vita_render_thread::stop();
    flushRuntimeLog(false);
    if (g_returnToLauncher) {
        returnToHardRpgLauncher();
    }
    sceKernelExitProcess(0);
    return 0;
}
