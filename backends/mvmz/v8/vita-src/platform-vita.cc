// V8 platform layer for the PS Vita (vitasdk, newlib, pthreads).
//
// Memory: the Vita has no mmap. V8 gets two fixed regions, each managed by a
// page bitmap (4 KB pages) so V8 can free any page range it allocated:
//   - data: one block from the app heap (size set by the embedder),
//   - code: the app's single executable window (sceKernelAllocMemBlockForVM).
// Code pages are RWX in V8's terms. A thread may write them only between
// SetJitWriteProtected(0) and SetJitWriteProtected(1), which map to
// sceKernelOpenVMDomain / sceKernelCloseVMDomain (closed only when no thread writes).

#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include <vector>

#include "src/base/macros.h"
#include "src/base/platform/mutex.h"
#include "src/base/platform/platform-posix-time.h"
#include "src/base/platform/platform-posix.h"
#include "src/base/platform/platform.h"

// Sizes the embedder may override (define these symbols in the app).
extern "C" {
__attribute__((weak)) size_t v8_vita_data_bytes = 160u << 20;
__attribute__((weak)) size_t v8_vita_code_bytes = 16u << 20;
}

namespace {

constexpr size_t kPage = 4096;

class Region {
 public:
  bool Init(uint8_t* base, size_t size) {
    base_ = base;
    pages_ = size / kPage;
    bits_.assign((pages_ + 31) / 32, 0);
    free_ = pages_;
    return base_ != nullptr;
  }
  bool Contains(const void* p) const {
    auto a = static_cast<const uint8_t*>(p);
    return base_ && a >= base_ && a < base_ + pages_ * kPage;
  }

  void* Alloc(size_t size, size_t alignment) {
    size_t n = (size + kPage - 1) / kPage;
    size_t align = alignment > kPage ? alignment / kPage : 1;
    // Align in address terms, not page-index terms.
    size_t base_off = (reinterpret_cast<uintptr_t>(base_) / kPage) % align;
    v8::base::MutexGuard guard(&mutex_);
    if (n > free_) return nullptr;
    size_t i = 0;
    while (i + n <= pages_) {
      size_t mis = (i + base_off) % align;
      if (mis) {
        i += align - mis;
        continue;
      }
      size_t j = 0;
      while (j < n && !Test(i + j)) j++;
      if (j == n) {
        for (size_t k = 0; k < n; k++) Set(i + k);
        free_ -= n;
        return base_ + i * kPage;
      }
      i += j + 1;  // skip past the used page
    }
    return nullptr;
  }
  void Free(void* p, size_t size) {
    size_t i = (static_cast<uint8_t*>(p) - base_) / kPage;
    size_t n = (size + kPage - 1) / kPage;
    v8::base::MutexGuard guard(&mutex_);
    for (size_t k = 0; k < n && i + k < pages_; k++) {
      if (Test(i + k)) {
        Clear(i + k);
        free_++;
      }
    }
  }
  size_t free_bytes() const { return free_ * kPage; }

 private:
  bool Test(size_t i) const { return bits_[i >> 5] & (1u << (i & 31)); }
  void Set(size_t i) { bits_[i >> 5] |= 1u << (i & 31); }
  void Clear(size_t i) { bits_[i >> 5] &= ~(1u << (i & 31)); }

  uint8_t* base_ = nullptr;
  size_t pages_ = 0, free_ = 0;
  std::vector<uint32_t> bits_;
  v8::base::Mutex mutex_;
};

Region* g_data;
Region* g_code;
SceUID g_code_uid = -1;
thread_local int t_code_writable = 0;

// Errors go to the app's log file: stderr is not visible on the Vita.
void VitaLog(const char* msg) {
  SceUID fd = sceIoOpen("ux0:/data/v8vita/out.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
  if (fd >= 0) {
    sceIoWrite(fd, msg, strlen(msg));
    sceIoClose(fd);
  }
}

void InitRegionsOnce();
void InitRegions() {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, InitRegionsOnce);
}

void InitRegionsOnce() {
  g_data = new Region();
  g_code = new Region();
  void* data = memalign(256 * 1024, v8_vita_data_bytes);
  if (!data) {
    char m[96];
    snprintf(m, sizeof(m), "v8-vita: data region of %u bytes failed\n",
             static_cast<unsigned>(v8_vita_data_bytes));
    VitaLog(m);
    abort();
  }
  g_data->Init(static_cast<uint8_t*>(data), v8_vita_data_bytes);
  g_code_uid = sceKernelAllocMemBlockForVM("v8code", v8_vita_code_bytes);
  if (g_code_uid < 0) {
    char m[96];
    snprintf(m, sizeof(m), "v8-vita: code window of %u bytes failed 0x%08x\n",
             static_cast<unsigned>(v8_vita_code_bytes), static_cast<unsigned>(g_code_uid));
    VitaLog(m);
    abort();
  }
  void* code = nullptr;
  sceKernelGetMemBlockBase(g_code_uid, &code);
  g_code->Init(static_cast<uint8_t*>(code), v8_vita_code_bytes);
}

// Zero memory in either region; code pages need the write window.
uint64_t g_zero_bytes = 0, g_zero_us = 0;
void ZeroPagesImpl(void* address, size_t size);
void ZeroPages(void* address, size_t size) {
  SceUInt64 t = sceKernelGetProcessTimeWide();
  ZeroPagesImpl(address, size);
  g_zero_us += sceKernelGetProcessTimeWide() - t;
  g_zero_bytes += size;
}
void ZeroPagesImpl(void* address, size_t size) {
  if (g_code->Contains(address)) {
    bool open = t_code_writable == 0;
    if (open) sceKernelOpenVMDomain();
    memset(address, 0, size);
    if (open) sceKernelCloseVMDomain();
    sceKernelSyncVMDomain(g_code_uid, address, size);
  } else {
    memset(address, 0, size);
  }
}

bool IsJitPermission(v8::base::OS::MemoryPermission access) {
  using P = v8::base::OS::MemoryPermission;
  return access == P::kNoAccessWillJitLater || access == P::kReadWriteExecute ||
         access == P::kReadExecute;
}

class VitaMemoryMappedFile final : public v8::base::OS::MemoryMappedFile {
 public:
  VitaMemoryMappedFile(void* memory, size_t size)
      : memory_(memory), size_(size) {}
  ~VitaMemoryMappedFile() final { free(memory_); }
  void* memory() const final { return memory_; }
  size_t size() const final { return size_; }

 private:
  void* memory_;
  size_t size_;
};

}  // namespace

extern "C" void v8_vita_flush_code(void* start, size_t size) {
  if (g_code && g_code->Contains(start))
    sceKernelSyncVMDomain(g_code_uid, start, size);
}

extern "C" size_t v8_vita_code_free_bytes() { return g_code ? g_code->free_bytes() : 0; }
extern "C" int v8_vita_domain_opens();
extern "C" size_t v8_vita_data_free_bytes() { return g_data ? g_data->free_bytes() : 0; }

namespace v8 {
namespace base {

int v8_vita_thread_id() { return sceKernelGetThreadId(); }

// Write access to the code window (an ARM MMU domain) is per thread, and
// running code with it open costs nothing (both measured on the Vita). So each
// thread opens it once and never closes it: no toggles, and no dependence on
// V8's per-thread write-scope counters.
static int g_domain_opens = 0;

void VitaOpenCodeWindowForThisThread() {
  if (t_code_writable) return;
  // Opening before the window exists does nothing, so create it first.
  InitRegions();
  int r = sceKernelOpenVMDomain();
  if (r < 0) {
    char m[64];
    snprintf(m, sizeof(m), "v8-vita: OpenVMDomain failed 0x%08x\n", static_cast<unsigned>(r));
    VitaLog(m);
    return;
  }
  t_code_writable = 1;
  __atomic_add_fetch(&g_domain_opens, 1, __ATOMIC_RELAXED);
}

void SetJitWriteProtected(int enable) {
  if (!enable) VitaOpenCodeWindowForThisThread();
}

// --- memory ---------------------------------------------------------------

// static
void* OS::Allocate(void* hint, size_t size, size_t alignment,
                   MemoryPermission access) {
  InitRegions();
  Region* r = IsJitPermission(access) ? g_code : g_data;
  void* p = r->Alloc(size, alignment);
  if (p) ZeroPages(p, size);
  return p;
}

// static
void* OS::AllocateShared(size_t size, MemoryPermission access) { return nullptr; }

// static
void* OS::AllocateShared(void* hint, size_t size, MemoryPermission access,
                         PlatformSharedMemoryHandle handle, uint64_t offset) {
  return nullptr;
}

// static
void OS::Free(void* address, size_t size) {
  (g_code->Contains(address) ? g_code : g_data)->Free(address, size);
}

// static
void OS::FreeShared(void* address, size_t size) {}

// static
void OS::Release(void* address, size_t size) { Free(address, size); }

// static
bool OS::SetPermissions(void* address, size_t size, MemoryPermission access) {
  return true;
}

// static
void OS::SetDataReadOnly(void* address, size_t size) {}

// static
bool OS::RecommitPages(void* address, size_t size, MemoryPermission access) {
  return true;
}

// static
bool OS::DiscardSystemPages(void* address, size_t size) { return true; }

// static
bool OS::DecommitPages(void* address, size_t size) {
  // Decommitted pages must read as zero when used again.
  ZeroPages(address, size);
  return true;
}

// static
bool OS::CanReserveAddressSpace() { return true; }

// static
Optional<AddressSpaceReservation> OS::CreateAddressSpaceReservation(
    void* hint, size_t size, size_t alignment,
    MemoryPermission max_permission) {
  MemoryPermission permission =
      max_permission == MemoryPermission::kReadWriteExecute
          ? MemoryPermission::kNoAccessWillJitLater
          : MemoryPermission::kNoAccess;
  void* reservation = Allocate(hint, size, alignment, permission);
  if (!reservation) return {};
  return AddressSpaceReservation(reservation, size);
}

// static
void OS::FreeAddressSpaceReservation(AddressSpaceReservation reservation) {
  Free(reservation.base(), reservation.size());
}

// static
PlatformSharedMemoryHandle OS::CreateSharedMemoryHandleForTesting(size_t size) {
  return kInvalidSharedMemoryHandle;
}

// static
void OS::DestroySharedMemoryHandle(PlatformSharedMemoryHandle handle) {}

// static
bool OS::HasLazyCommits() { return false; }

// Pages inside a reservation are already backed; only zeroing matters.
Optional<AddressSpaceReservation> AddressSpaceReservation::CreateSubReservation(
    void* address, size_t size, OS::MemoryPermission max_permission) {
  return AddressSpaceReservation(address, size);
}
bool AddressSpaceReservation::FreeSubReservation(
    AddressSpaceReservation reservation) {
  return true;
}
bool AddressSpaceReservation::Allocate(void* address, size_t size,
                                       OS::MemoryPermission access) {
  return true;
}
bool AddressSpaceReservation::Free(void* address, size_t size) {
  return OS::DecommitPages(address, size);
}
bool AddressSpaceReservation::AllocateShared(void* address, size_t size,
                                             OS::MemoryPermission access,
                                             PlatformSharedMemoryHandle handle,
                                             uint64_t offset) {
  return false;
}
bool AddressSpaceReservation::FreeShared(void* address, size_t size) {
  return false;
}
bool AddressSpaceReservation::SetPermissions(void* address, size_t size,
                                             OS::MemoryPermission access) {
  return true;
}
bool AddressSpaceReservation::RecommitPages(void* address, size_t size,
                                            OS::MemoryPermission access) {
  return true;
}
bool AddressSpaceReservation::DiscardSystemPages(void* address, size_t size) {
  return true;
}
bool AddressSpaceReservation::DecommitPages(void* address, size_t size) {
  return OS::DecommitPages(address, size);
}

// --- files ------------------------------------------------------------------

// static
OS::MemoryMappedFile* OS::MemoryMappedFile::open(const char* name,
                                                 FileMode mode) {
  FILE* f = fopen(name, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  void* mem = size > 0 ? malloc(size) : nullptr;
  if (size > 0 &&
      (!mem || fread(mem, 1, size, f) != static_cast<size_t>(size))) {
    free(mem);
    fclose(f);
    return nullptr;
  }
  fclose(f);
  return new VitaMemoryMappedFile(mem, size);
}

// static
OS::MemoryMappedFile* OS::MemoryMappedFile::create(const char* name,
                                                   size_t size, void* initial) {
  FILE* f = fopen(name, "wb");
  if (!f) return nullptr;
  if (size) fwrite(initial, 1, size, f);
  fclose(f);
  void* mem = malloc(size ? size : 1);
  if (size) memcpy(mem, initial, size);
  return new VitaMemoryMappedFile(mem, size);
}

// --- what platform-linux.cc provides on Linux ------------------------------

TimezoneCache* OS::CreateTimezoneCache() {
  return new PosixDefaultTimezoneCache();
}

void OS::SignalCodeMovingGC() {}

void OS::AdjustSchedulingParams() {}

void* OS::RemapShared(void* old_address, void* new_address, size_t size) {
  return nullptr;
}

std::vector<OS::MemoryRange> OS::GetFreeMemoryRangesWithin(
    Address boundary_start, Address boundary_end, size_t minimum_size,
    size_t alignment) {
  return {};
}

std::vector<OS::SharedLibraryAddress> OS::GetSharedLibraryAddresses() {
  return {};
}

bool OS::RemapPages(const void* address, size_t size, void* new_address,
                    MemoryPermission access) {
  return false;
}

int OS::GetUserTime(uint32_t* secs, uint32_t* usecs) {
  SceUInt64 t = sceKernelGetProcessTimeWide();
  *secs = static_cast<uint32_t>(t / 1000000);
  *usecs = static_cast<uint32_t>(t % 1000000);
  return 0;
}

// static
Stack::StackSlot Stack::ObtainCurrentThreadStackStart() {
  SceKernelThreadInfo info;
  memset(&info, 0, sizeof(info));
  info.size = sizeof(info);
  if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0) return nullptr;
  return static_cast<uint8_t*>(info.stack) + info.stackSize;
}

// The Vita build uses the hard-float ABI.
bool OS::ArmUsingHardFloat() { return true; }

}  // namespace base
}  // namespace v8

// newlib on the Vita has memalign but no posix_memalign.
extern "C" int posix_memalign(void** p, size_t align, size_t n) {
  void* r = memalign(align < sizeof(void*) ? sizeof(void*) : align, n ? n : 1);
  if (!r) return ENOMEM;
  *p = r;
  return 0;
}

// zlib's CPU probe is compiled out without an OS define; nothing to detect.
extern "C" void Cr_z_cpu_check_features(void) {}

extern "C" int v8_vita_domain_opens() { return v8::base::g_domain_opens; }

extern "C" void v8_vita_zero_stats(uint64_t* bytes, uint64_t* us) {
  *bytes = g_zero_bytes;
  *us = g_zero_us;
}

// Count thread_local lookups (each goes through emutls -> pthread_getspecific).
static volatile unsigned g_emutls_calls = 0;
extern "C" void* __real___emutls_get_address(void* obj);
extern "C" void* __wrap___emutls_get_address(void* obj) {
  g_emutls_calls++;
  return __real___emutls_get_address(obj);
}
extern "C" unsigned v8_vita_emutls_calls() { return g_emutls_calls; }
