#include "vita_mem.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

#ifdef VITA
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#endif

namespace vita_mem {

namespace {

#ifdef VITA
struct LargeSlot {
    uintptr_t addr = 0;
    SceUID uid = -1;
    size_t bytes = 0;
};

// Open-addressed hash table (size = 512, power of 2, load factor <= 0.5 with
// kMaxLargeBlocks = 256). Static storage so it never allocates via operator new.
constexpr size_t kTableSize = 512;
constexpr size_t kTableMask = kTableSize - 1;

LargeSlot g_table[kTableSize];
SceUID g_mu = -1;
std::atomic<bool> g_enabled{false};
std::atomic<uintptr_t> g_newlibLo{0};
std::atomic<uintptr_t> g_newlibHi{0};
std::atomic<size_t> g_liveBytes{0};
std::atomic<size_t> g_peakBytes{0};
std::atomic<unsigned> g_liveBlocks{0};
std::atomic<unsigned> g_totalAllocs{0};
std::atomic<unsigned> g_reclaimHits{0};

constexpr int kMaxReclaimHooks = 8;
ReclaimFn g_reclaimHooks[kMaxReclaimHooks] = {};
std::atomic<int> g_reclaimHookCount{0};

inline size_t hashAddr(uintptr_t addr) noexcept {
    // Memblocks are 4 KB aligned; shift off page offset and mix.
    uintptr_t x = addr >> 12;
    x ^= x >> 16;
    x *= 0x45d9f3bu;
    x ^= x >> 16;
    return static_cast<size_t>(x) & kTableMask;
}

bool insertSlotLocked(uintptr_t addr, SceUID uid, size_t bytes) noexcept {
    size_t idx = hashAddr(addr);
    for (size_t step = 0; step < kTableSize; ++step) {
        LargeSlot &s = g_table[idx];
        if (s.addr == 0) {
            s = LargeSlot{addr, uid, bytes};
            return true;
        }
        idx = (idx + 1) & kTableMask;
    }
    return false;
}

bool removeSlotLocked(uintptr_t addr, SceUID &uidOut, size_t &bytesOut) noexcept {
    size_t idx = hashAddr(addr);
    for (size_t step = 0; step < kTableSize; ++step) {
        LargeSlot &s = g_table[idx];
        if (s.addr == 0) return false;
        if (s.addr == addr) {
            uidOut = s.uid;
            bytesOut = s.bytes;
            // Backward-shift deletion: zero tombstones, O(1) lookup forever.
            size_t hole = idx;
            size_t cur = (hole + 1) & kTableMask;
            while (g_table[cur].addr != 0) {
                const size_t home = hashAddr(g_table[cur].addr);
                const size_t distCur = (cur - home) & kTableMask;
                const size_t distHole = (hole - home) & kTableMask;
                if (distHole < distCur) {
                    g_table[hole] = g_table[cur];
                    hole = cur;
                }
                cur = (cur + 1) & kTableMask;
            }
            g_table[hole] = LargeSlot{};
            return true;
        }
        idx = (idx + 1) & kTableMask;
    }
    return false;
}
#endif

} // namespace

void enableLargeAlloc(uintptr_t newlibLo, uintptr_t newlibHi) {
#ifdef VITA
    if (g_mu < 0)
        g_mu = sceKernelCreateMutex("hrpg_lmem", 0, 0, nullptr);
    g_newlibLo.store(newlibLo, std::memory_order_relaxed);
    g_newlibHi.store(newlibHi, std::memory_order_relaxed);
    g_enabled.store(newlibLo < newlibHi && g_mu >= 0, std::memory_order_release);
#else
    (void)newlibLo;
    (void)newlibHi;
#endif
}

bool largeAllocEnabled() noexcept {
#ifdef VITA
    return g_enabled.load(std::memory_order_acquire);
#else
    return false;
#endif
}

size_t kernelUserFreeBytes() noexcept {
#ifdef VITA
    SceKernelFreeMemorySizeInfo info;
    std::memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) < 0) return 0;
    return static_cast<size_t>(info.size_user);
#else
    return 0;
#endif
}

size_t kernelUserHeadroomBytes() noexcept {
    const size_t freeB = kernelUserFreeBytes();
    return freeB > kKernelOsReserve ? (freeB - kKernelOsReserve) : 0;
}

void *allocLarge(size_t bytes) noexcept {
#ifdef VITA
    if (!g_enabled.load(std::memory_order_acquire)) return nullptr;
    if (bytes < kLargeThreshold) return nullptr;
    if (g_liveBlocks.load(std::memory_order_relaxed) >= kMaxLargeBlocks) return nullptr;

    const size_t aligned = (bytes + 4095u) & ~size_t(4095u);
    if (aligned < bytes) return nullptr; // overflow guard

    auto tryAlloc = [&](size_t sz) -> void * {
        if (kernelUserFreeBytes() < sz + kKernelOsReserve) return nullptr;
        SceUID uid = sceKernelAllocMemBlock("hrpg_big", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                            static_cast<SceSize>(sz), nullptr);
        if (uid < 0) return nullptr;
        void *base = nullptr;
        if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
            sceKernelFreeMemBlock(uid);
            return nullptr;
        }
        const uintptr_t addr = reinterpret_cast<uintptr_t>(base);
        const uintptr_t lo = g_newlibLo.load(std::memory_order_relaxed);
        const uintptr_t hi = g_newlibHi.load(std::memory_order_relaxed);
        if (addr >= lo && addr < hi) {
            // Unexpected overlap with newlib range: refuse safely.
            sceKernelFreeMemBlock(uid);
            return nullptr;
        }
        sceKernelLockMutex(g_mu, 1, nullptr);
        const bool ok = (g_liveBlocks.load(std::memory_order_relaxed) < kMaxLargeBlocks) &&
                        insertSlotLocked(addr, uid, sz);
        sceKernelUnlockMutex(g_mu, 1);
        if (!ok) {
            sceKernelFreeMemBlock(uid);
            return nullptr;
        }
        const size_t live = g_liveBytes.fetch_add(sz, std::memory_order_relaxed) + sz;
        size_t peak = g_peakBytes.load(std::memory_order_relaxed);
        while (live > peak && !g_peakBytes.compare_exchange_weak(peak, live, std::memory_order_relaxed)) {}
        g_liveBlocks.fetch_add(1, std::memory_order_relaxed);
        g_totalAllocs.fetch_add(1, std::memory_order_relaxed);
        return base;
    };

    if (void *p = tryAlloc(aligned)) return p;

    // If kernel user pool is tight, trim non-destructive caches once and retry.
    if (reclaimCaches(aligned) > 0) {
        if (void *p = tryAlloc(aligned)) return p;
    }
    return nullptr;
#else
    (void)bytes;
    return nullptr;
#endif
}

bool freeIfLarge(void *p) noexcept {
#ifdef VITA
    if (!p || !g_enabled.load(std::memory_order_acquire)) return false;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    // Fast 2-instruction check: all newlib heap pointers live inside [lo, hi).
    if (addr >= g_newlibLo.load(std::memory_order_relaxed) &&
        addr < g_newlibHi.load(std::memory_order_relaxed))
        return false;
    // All kernel memblocks are 4 KB page-aligned.
    if ((addr & 4095u) != 0) return false;

    SceUID uid = -1;
    size_t sz = 0;
    sceKernelLockMutex(g_mu, 1, nullptr);
    const bool found = removeSlotLocked(addr, uid, sz);
    sceKernelUnlockMutex(g_mu, 1);
    if (!found) return false;

    sceKernelFreeMemBlock(uid);
    g_liveBytes.fetch_sub(sz, std::memory_order_relaxed);
    g_liveBlocks.fetch_sub(1, std::memory_order_relaxed);
    return true;
#else
    (void)p;
    return false;
#endif
}

bool canAlloc(size_t bytes) noexcept {
    if (bytes == 0) return true;
#ifdef VITA
    if (g_enabled.load(std::memory_order_acquire) && bytes >= kLargeThreshold &&
        g_liveBlocks.load(std::memory_order_relaxed) < kMaxLargeBlocks) {
        const size_t aligned = (bytes + 4095u) & ~size_t(4095u);
        if (aligned >= bytes && kernelUserFreeBytes() >= aligned + kKernelOsReserve)
            return true;
    }
#endif
    void *probe = std::malloc(bytes);
    if (probe) {
        std::free(probe);
        return true;
    }
#ifdef VITA
    if (reclaimCaches(bytes) > 0) {
        if (g_enabled.load(std::memory_order_acquire) && bytes >= kLargeThreshold &&
            g_liveBlocks.load(std::memory_order_relaxed) < kMaxLargeBlocks) {
            const size_t aligned = (bytes + 4095u) & ~size_t(4095u);
            if (aligned >= bytes && kernelUserFreeBytes() >= aligned + kKernelOsReserve)
                return true;
        }
        probe = std::malloc(bytes);
        if (probe) {
            std::free(probe);
            return true;
        }
    }
#endif
    return false;
}

void registerReclaimHook(ReclaimFn fn) noexcept {
#ifdef VITA
    if (!fn) return;
    const int idx = g_reclaimHookCount.fetch_add(1, std::memory_order_acq_rel);
    if (idx >= 0 && idx < kMaxReclaimHooks)
        g_reclaimHooks[idx] = fn;
#else
    (void)fn;
#endif
}

size_t reclaimCaches(size_t wantBytes) noexcept {
#ifdef VITA
    static thread_local bool t_inReclaim = false;
    if (t_inReclaim) return 0;
    t_inReclaim = true;
    size_t freed = 0;
    const int n = g_reclaimHookCount.load(std::memory_order_acquire);
    for (int i = 0; i < n && i < kMaxReclaimHooks; ++i) {
        ReclaimFn fn = g_reclaimHooks[i];
        if (!fn) continue;
        const size_t rem = (wantBytes > freed) ? (wantBytes - freed) : 0;
        freed += fn(rem ? rem : (4u << 20));
        if (wantBytes > 0 && freed >= wantBytes) break;
    }
    if (freed > 0) g_reclaimHits.fetch_add(1, std::memory_order_relaxed);
    t_inReclaim = false;
    return freed;
#else
    (void)wantBytes;
    return 0;
#endif
}

size_t largeBytesLive() noexcept {
#ifdef VITA
    return g_liveBytes.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

size_t largeBytesPeak() noexcept {
#ifdef VITA
    return g_peakBytes.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

unsigned largeBlocksLive() noexcept {
#ifdef VITA
    return g_liveBlocks.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

unsigned largeAllocsTotal() noexcept {
#ifdef VITA
    return g_totalAllocs.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

unsigned reclaimHitsTotal() noexcept {
#ifdef VITA
    return g_reclaimHits.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

} // namespace vita_mem
