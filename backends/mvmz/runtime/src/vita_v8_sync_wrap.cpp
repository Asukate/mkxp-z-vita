// Zero-kernel-UID atomic implementations of v8::base synchronization primitives
// for PS Vita (linked via -Wl,--wrap=... on vita_runtime_vita.elf).
//
// Why this exists:
// VitaSDK's pthread-embedded allocates 1 SceKernelSema per pthread_mutex_init,
// 2 per sem_init, 5 per pthread_cond_init, and 7 per pthread_rwlock_init.
// PS Vita enforces a hard per-process kernel semaphore UID limit
// (SCE_KERNEL_ERROR_UID_RL_OVERFLOW = 0x8002450D). Large MV/MZ games (e.g.
// Karryn's Prison, ~63 MB V8 heap) create enough V8 heap pages/spaces/locks to
// exhaust the entire process's SceKernelSema table even in --single-threaded
// mode, breaking subsequent sceKernelCreateSema / pthread_create calls in the
// runtime's background I/O, image, audio, and logging workers.
//
// Each v8::base sync primitive stores a single 4-byte pthread handle at offset
// 0, which we repurpose in-place as a 4-byte atomic word. All operations are
// thread-safe and consume zero kernel UIDs.

#ifdef VITA

#include <stdint.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

namespace {

inline uint32_t currentThreadTag16() {
    uint32_t tag = (uint32_t)(sceKernelGetThreadId() & 0xFFFFu);
    return tag ? tag : 1u;
}

inline void lockWord(uint32_t *w) {
    for (int spin = 0; spin < 32; ++spin) {
        if (__atomic_exchange_n(w, 1u, __ATOMIC_ACQUIRE) == 0u) return;
        __asm__ volatile("yield" ::: "memory");
    }
    while (__atomic_exchange_n(w, 1u, __ATOMIC_ACQUIRE) != 0u) {
        sceKernelDelayThread(50);
    }
}

inline void unlockWord(uint32_t *w) {
    __atomic_store_n(w, 0u, __ATOMIC_RELEASE);
}

inline bool tryLockWord(uint32_t *w) {
    return __atomic_exchange_n(w, 1u, __ATOMIC_ACQUIRE) == 0u;
}

} // namespace

extern "C" {

// ---- v8::base::Mutex -------------------------------------------------------

void *__wrap__ZN2v84base5MutexC1Ev(void *self) {
    __atomic_store_n(static_cast<uint32_t *>(self), 0u, __ATOMIC_RELAXED);
    return self;
}
void *__wrap__ZN2v84base5MutexC2Ev(void *self) {
    return __wrap__ZN2v84base5MutexC1Ev(self);
}
void *__wrap__ZN2v84base5MutexD1Ev(void *self) { return self; }
void *__wrap__ZN2v84base5MutexD2Ev(void *self) { return self; }
void __wrap__ZN2v84base5Mutex4LockEv(void *self) {
    lockWord(static_cast<uint32_t *>(self));
}
void __wrap__ZN2v84base5Mutex6UnlockEv(void *self) {
    unlockWord(static_cast<uint32_t *>(self));
}
bool __wrap__ZN2v84base5Mutex7TryLockEv(void *self) {
    return tryLockWord(static_cast<uint32_t *>(self));
}

// ---- v8::base::RecursiveMutex ----------------------------------------------
// Packed word: (ownerTag16 << 16) | depth16.

void *__wrap__ZN2v84base14RecursiveMutexC1Ev(void *self) {
    __atomic_store_n(static_cast<uint32_t *>(self), 0u, __ATOMIC_RELAXED);
    return self;
}
void *__wrap__ZN2v84base14RecursiveMutexC2Ev(void *self) {
    return __wrap__ZN2v84base14RecursiveMutexC1Ev(self);
}
void *__wrap__ZN2v84base14RecursiveMutexD1Ev(void *self) { return self; }
void *__wrap__ZN2v84base14RecursiveMutexD2Ev(void *self) { return self; }

void __wrap__ZN2v84base14RecursiveMutex4LockEv(void *self) {
    uint32_t *w = static_cast<uint32_t *>(self);
    const uint32_t me = currentThreadTag16();
    int spin = 0;
    for (;;) {
        uint32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (cur == 0u) {
            uint32_t next = (me << 16) | 1u;
            if (__atomic_compare_exchange_n(w, &cur, next, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                return;
            }
        } else if ((cur >> 16) == me) {
            __atomic_store_n(w, cur + 1u, __ATOMIC_RELAXED);
            return;
        } else if (spin < 32) {
            ++spin;
            __asm__ volatile("yield" ::: "memory");
        } else {
            sceKernelDelayThread(50);
        }
    }
}

void __wrap__ZN2v84base14RecursiveMutex6UnlockEv(void *self) {
    uint32_t *w = static_cast<uint32_t *>(self);
    const uint32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
    const uint32_t depth = cur & 0xFFFFu;
    if (depth <= 1u) {
        __atomic_store_n(w, 0u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(w, cur - 1u, __ATOMIC_RELAXED);
    }
}

bool __wrap__ZN2v84base14RecursiveMutex7TryLockEv(void *self) {
    uint32_t *w = static_cast<uint32_t *>(self);
    const uint32_t me = currentThreadTag16();
    uint32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
    if (cur == 0u) {
        uint32_t next = (me << 16) | 1u;
        return __atomic_compare_exchange_n(w, &cur, next, false,
                                           __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    }
    if ((cur >> 16) == me) {
        __atomic_store_n(w, cur + 1u, __ATOMIC_RELAXED);
        return true;
    }
    return false;
}

// ---- v8::base::SharedMutex -------------------------------------------------
// State int32_t: 0 = unlocked, >0 = reader count, -1 = exclusive writer.

void *__wrap__ZN2v84base11SharedMutexC1Ev(void *self) {
    __atomic_store_n(static_cast<int32_t *>(self), 0, __ATOMIC_RELAXED);
    return self;
}
void *__wrap__ZN2v84base11SharedMutexC2Ev(void *self) {
    return __wrap__ZN2v84base11SharedMutexC1Ev(self);
}
void *__wrap__ZN2v84base11SharedMutexD1Ev(void *self) { return self; }
void *__wrap__ZN2v84base11SharedMutexD2Ev(void *self) { return self; }

void __wrap__ZN2v84base11SharedMutex10LockSharedEv(void *self) {
    int32_t *w = static_cast<int32_t *>(self);
    int spin = 0;
    for (;;) {
        int32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (cur >= 0) {
            if (__atomic_compare_exchange_n(w, &cur, cur + 1, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                return;
            }
        } else if (spin < 32) {
            ++spin;
            __asm__ volatile("yield" ::: "memory");
        } else {
            sceKernelDelayThread(50);
        }
    }
}

void __wrap__ZN2v84base11SharedMutex12UnlockSharedEv(void *self) {
    __atomic_sub_fetch(static_cast<int32_t *>(self), 1, __ATOMIC_RELEASE);
}

bool __wrap__ZN2v84base11SharedMutex13TryLockSharedEv(void *self) {
    int32_t *w = static_cast<int32_t *>(self);
    int32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (cur >= 0) {
        if (__atomic_compare_exchange_n(w, &cur, cur + 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return true;
        }
    }
    return false;
}

void __wrap__ZN2v84base11SharedMutex13LockExclusiveEv(void *self) {
    int32_t *w = static_cast<int32_t *>(self);
    int spin = 0;
    for (;;) {
        int32_t expected = 0;
        if (__atomic_compare_exchange_n(w, &expected, -1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return;
        }
        if (spin < 32) {
            ++spin;
            __asm__ volatile("yield" ::: "memory");
        } else {
            sceKernelDelayThread(50);
        }
    }
}

void __wrap__ZN2v84base11SharedMutex15UnlockExclusiveEv(void *self) {
    __atomic_store_n(static_cast<int32_t *>(self), 0, __ATOMIC_RELEASE);
}

bool __wrap__ZN2v84base11SharedMutex16TryLockExclusiveEv(void *self) {
    int32_t *w = static_cast<int32_t *>(self);
    int32_t expected = 0;
    return __atomic_compare_exchange_n(w, &expected, -1, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

// ---- v8::base::ConditionVariable -------------------------------------------
// Generation counter word.

void *__wrap__ZN2v84base17ConditionVariableC1Ev(void *self) {
    __atomic_store_n(static_cast<uint32_t *>(self), 0u, __ATOMIC_RELAXED);
    return self;
}
void *__wrap__ZN2v84base17ConditionVariableC2Ev(void *self) {
    return __wrap__ZN2v84base17ConditionVariableC1Ev(self);
}
void *__wrap__ZN2v84base17ConditionVariableD1Ev(void *self) { return self; }
void *__wrap__ZN2v84base17ConditionVariableD2Ev(void *self) { return self; }

void __wrap__ZN2v84base17ConditionVariable9NotifyOneEv(void *self) {
    __atomic_add_fetch(static_cast<uint32_t *>(self), 1u, __ATOMIC_RELEASE);
}

void __wrap__ZN2v84base17ConditionVariable9NotifyAllEv(void *self) {
    __atomic_add_fetch(static_cast<uint32_t *>(self), 1u, __ATOMIC_RELEASE);
}

void __wrap__ZN2v84base17ConditionVariable4WaitEPNS0_5MutexE(void *self, void *mutex) {
    uint32_t *gen = static_cast<uint32_t *>(self);
    uint32_t *mu = static_cast<uint32_t *>(mutex);
    const uint32_t snap = __atomic_load_n(gen, __ATOMIC_ACQUIRE);
    unlockWord(mu);
    for (int spin = 0; spin < 8; ++spin) {
        if (__atomic_load_n(gen, __ATOMIC_ACQUIRE) != snap) {
            lockWord(mu);
            return;
        }
        __asm__ volatile("yield" ::: "memory");
    }
    while (__atomic_load_n(gen, __ATOMIC_ACQUIRE) == snap) {
        sceKernelDelayThread(250);
    }
    lockWord(mu);
}

bool __wrap__ZN2v84base17ConditionVariable7WaitForEPNS0_5MutexERKNS0_9TimeDeltaE(
    void *self, void *mutex, const void *relTimeDelta) {
    uint32_t *gen = static_cast<uint32_t *>(self);
    uint32_t *mu = static_cast<uint32_t *>(mutex);
    const int64_t relUs = relTimeDelta ? *static_cast<const int64_t *>(relTimeDelta) : 0;
    const uint32_t snap = __atomic_load_n(gen, __ATOMIC_ACQUIRE);
    const uint64_t start = sceKernelGetProcessTimeWide();
    unlockWord(mu);
    bool signaled = false;
    for (;;) {
        if (__atomic_load_n(gen, __ATOMIC_ACQUIRE) != snap) {
            signaled = true;
            break;
        }
        if (relUs <= 0 || (int64_t)(sceKernelGetProcessTimeWide() - start) >= relUs) {
            break;
        }
        sceKernelDelayThread(500);
    }
    lockWord(mu);
    return signaled;
}

// ---- v8::base::Semaphore ---------------------------------------------------
// Atomic counter word.

void *__wrap__ZN2v84base9SemaphoreC1Ei(void *self, int count) {
    __atomic_store_n(static_cast<int32_t *>(self), count, __ATOMIC_RELAXED);
    return self;
}
void *__wrap__ZN2v84base9SemaphoreC2Ei(void *self, int count) {
    return __wrap__ZN2v84base9SemaphoreC1Ei(self, count);
}
void *__wrap__ZN2v84base9SemaphoreD1Ev(void *self) { return self; }
void *__wrap__ZN2v84base9SemaphoreD2Ev(void *self) { return self; }

void __wrap__ZN2v84base9Semaphore6SignalEv(void *self) {
    __atomic_add_fetch(static_cast<int32_t *>(self), 1, __ATOMIC_RELEASE);
}

void __wrap__ZN2v84base9Semaphore4WaitEv(void *self) {
    int32_t *w = static_cast<int32_t *>(self);
    int spin = 0;
    for (;;) {
        int32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (cur > 0) {
            if (__atomic_compare_exchange_n(w, &cur, cur - 1, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                return;
            }
        } else if (spin < 8) {
            ++spin;
            __asm__ volatile("yield" ::: "memory");
        } else {
            sceKernelDelayThread(250);
        }
    }
}

bool __wrap__ZN2v84base9Semaphore7WaitForERKNS0_9TimeDeltaE(
    void *self, const void *relTimeDelta) {
    int32_t *w = static_cast<int32_t *>(self);
    const int64_t relUs = relTimeDelta ? *static_cast<const int64_t *>(relTimeDelta) : 0;
    const uint64_t start = sceKernelGetProcessTimeWide();
    int spin = 0;
    for (;;) {
        int32_t cur = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (cur > 0) {
            if (__atomic_compare_exchange_n(w, &cur, cur - 1, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                return true;
            }
            continue;
        }
        if (relUs <= 0 || (int64_t)(sceKernelGetProcessTimeWide() - start) >= relUs) {
            return false;
        }
        if (spin < 8) {
            ++spin;
            __asm__ volatile("yield" ::: "memory");
        } else {
            sceKernelDelayThread(250);
        }
    }
}

} // extern "C"

#endif // VITA
