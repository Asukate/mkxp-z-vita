#pragma once

#include <cstddef>
#include <cstdint>

namespace vita_mem {

// C++ / buffer allocations at or above this threshold route to dedicated
// Vita kernel MMU memory blocks (sceKernelAllocMemBlock USER_RW, 4 KB pages)
// so large transient and persistent buffers never fragment newlib's flat
// contiguous heap and return physical pages immediately to the kernel on free.
constexpr size_t kLargeThreshold = 256u * 1024u;

// Always keep this much kernel user RAM untouched for Vita OS services,
// thread stacks, sockets, and SceHttp.
constexpr size_t kKernelOsReserve = 10u * 1024u * 1024u;

// Cap concurrent large memblocks well below Vita's per-process UID limit.
constexpr unsigned kMaxLargeBlocks = 256u;

using ReclaimFn = size_t (*)(size_t wantBytes);

// Enable kernel MMU routing once the newlib heap bounds are established and
// vitaGL has finished sizing its pools.
void enableLargeAlloc(uintptr_t newlibLo, uintptr_t newlibHi);
bool largeAllocEnabled() noexcept;

// Allocate a 4 KB-aligned kernel USER_RW memblock when bytes >= kLargeThreshold
// and kernel user headroom permits. Returns nullptr if declined or unavailable
// (caller should fall back to malloc or invoke reclaimCaches()).
void *allocLarge(size_t bytes) noexcept;

// Fast O(1) check: if p is outside the newlib heap and belongs to a kernel
// large block, frees the block back to the Vita kernel and returns true.
// Returns false in ~2 instructions for all newlib heap pointers.
bool freeIfLarge(void *p) noexcept;

// Non-throwing probe for whether `bytes` can currently be allocated (checks
// kernel MMU headroom for >= kLargeThreshold first, then newlib malloc).
bool canAlloc(size_t bytes) noexcept;

// Current free kernel user RAM reported by sceKernelGetFreeMemorySize.
size_t kernelUserFreeBytes() noexcept;

// Usable kernel user headroom above kKernelOsReserve.
size_t kernelUserHeadroomBytes() noexcept;

// Register a thread-safe, non-blocking cache trim callback invoked before
// reporting allocation failure (must use try_lock and never allocate).
void registerReclaimHook(ReclaimFn fn) noexcept;

// Run registered cache trim hooks until wantBytes have been freed or all hooks
// are exhausted. Re-entrancy guarded per thread.
size_t reclaimCaches(size_t wantBytes) noexcept;

// Telemetry counters for [mem] diagnostics.
size_t largeBytesLive() noexcept;
size_t largeBytesPeak() noexcept;
unsigned largeBlocksLive() noexcept;
unsigned largeAllocsTotal() noexcept;
unsigned reclaimHitsTotal() noexcept;

// Scan ux0:/data once at startup so dozens of optional flag probes don't pay
// ~150 ms per failed FAT32 directory scan on real Vita hardware.
void preloadUx0DataIndex() noexcept;
// Returns false immediately when `path` is a direct child of ux0:/data/ that
// was absent during the startup scan; returns true otherwise so callers fall
// through to normal fopen/stat.
bool ux0DataMayExist(const char *path) noexcept;

} // namespace vita_mem
