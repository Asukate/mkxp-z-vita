#include "vita_render_thread.h"

#ifdef VITA
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <atomic>
#include <cstdio>
#include <deque>

extern "C" void vita_log(const char *msg);

namespace vita_render_thread {
namespace {

enum class CmdKind : uint8_t { Async, Sync, Present, Stop };

struct Cmd {
    CmdKind kind = CmdKind::Async;
    void (*fn)(void *) = nullptr;
    void *ctx = nullptr;
    uint32_t frameSeq = 0;
};

SceUID g_threadUid = -1;
SceUID g_mu = -1;
SceUID g_workSema = -1;
SceUID g_syncSema = -1;
SceUID g_frameSema = -1;
std::deque<Cmd> g_queue;

std::atomic<bool> g_active{false};
std::atomic<uint32_t> g_completedFrame{0};
std::atomic<uint32_t> g_drawsDoneFrame{0};
uint32_t g_activePresentSeq = 0;
uint32_t g_submitFrame = 1;

static int renderThreadEntry(SceSize, void *) {
    // Dedicated Core 1 render thread at priority 150: preempts Core 1's low-prio
    // I/O/image workers (175-180) immediately while staying completely isolated
    // from Core 0 (V8) and Core 2 (real-time audio).
    const int affRc = sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_1);
    const int priRc = sceKernelChangeThreadPriority(0, 150);
    g_threadUid = sceKernelGetThreadId();
    g_active.store(true, std::memory_order_release);
    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  "[render-thread] up tid=0x%x core=1 aff_rc=%d pri_rc=%d\n",
                  (unsigned)g_threadUid, affRc, priRc);
    vita_log(buf);
    sceKernelSignalSema(g_syncSema, 1);

    for (;;) {
        sceKernelWaitSema(g_workSema, 1, nullptr);
        Cmd cmd;
        bool has = false;
        sceKernelLockMutex(g_mu, 1, nullptr);
        if (!g_queue.empty()) {
            cmd = g_queue.front();
            g_queue.pop_front();
            has = true;
        }
        sceKernelUnlockMutex(g_mu, 1);
        if (!has) continue;

        if (cmd.kind == CmdKind::Stop) {
            g_active.store(false, std::memory_order_release);
            sceKernelSignalSema(g_syncSema, 1);
            break;
        }
        if (cmd.kind == CmdKind::Present) {
            g_activePresentSeq = cmd.frameSeq;
        }
        if (cmd.fn) cmd.fn(cmd.ctx);
        if (cmd.kind == CmdKind::Sync) {
            sceKernelSignalSema(g_syncSema, 1);
        } else if (cmd.kind == CmdKind::Present) {
            if (g_drawsDoneFrame.load(std::memory_order_relaxed) < cmd.frameSeq)
                g_drawsDoneFrame.store(cmd.frameSeq, std::memory_order_release);
            g_completedFrame.store(cmd.frameSeq, std::memory_order_release);
            sceKernelSignalSema(g_frameSema, 1);
        }
    }
    return 0;
}

} // namespace

bool start() {
    if (g_active.load(std::memory_order_acquire)) return true;
    g_mu = sceKernelCreateMutex("rth_mu", 0, 0, nullptr);
    g_workSema = sceKernelCreateSema("rth_work", 0, 0, 4096, nullptr);
    g_syncSema = sceKernelCreateSema("rth_sync", 0, 0, 16, nullptr);
    // Initial count = 1 allows 1 frame in flight while Core 0 builds frame N+1.
    g_frameSema = sceKernelCreateSema("rth_frm", 0, 1, 1, nullptr);
    if (g_mu < 0 || g_workSema < 0 || g_syncSema < 0 || g_frameSema < 0) {
        vita_log("[render-thread] sync primitive init failed\n");
        return false;
    }
    SceUID th = sceKernelCreateThread("vita_render", renderThreadEntry,
                                      0x10000100, 256 * 1024, 0,
                                      SCE_KERNEL_CPU_MASK_USER_1, nullptr);
    if (th < 0 || sceKernelStartThread(th, 0, nullptr) < 0) {
        vita_log("[render-thread] thread create/start failed\n");
        return false;
    }
    sceKernelWaitSema(g_syncSema, 1, nullptr);
    return g_active.load(std::memory_order_acquire);
}

void stop() {
    if (!g_active.load(std::memory_order_acquire)) return;
    if (isRenderThread()) return;
    flush();
    sceKernelLockMutex(g_mu, 1, nullptr);
    g_queue.push_back(Cmd{CmdKind::Stop, nullptr, nullptr, 0});
    sceKernelUnlockMutex(g_mu, 1);
    sceKernelSignalSema(g_workSema, 1);
    sceKernelWaitSema(g_syncSema, 1, nullptr);
}

bool active() {
    return g_active.load(std::memory_order_acquire);
}

bool isRenderThread() {
    if (!g_active.load(std::memory_order_relaxed)) return false;
    return sceKernelGetThreadId() == g_threadUid;
}

uint32_t currentSubmitFrame() { return g_submitFrame; }

uint32_t completedFrame() {
    return g_completedFrame.load(std::memory_order_acquire);
}

uint32_t drawsDoneFrame() {
    return g_drawsDoneFrame.load(std::memory_order_acquire);
}

void markDrawsDone() {
    if (g_activePresentSeq > 0)
        g_drawsDoneFrame.store(g_activePresentSeq, std::memory_order_release);
}

void waitDrawsDone(uint32_t targetFrame) {
    if (!active() || isRenderThread()) return;
    if (g_drawsDoneFrame.load(std::memory_order_acquire) >= targetFrame) return;
    // If targetFrame is the current frame still being built (not yet submitted
    // as Present), flush queued draws directly; otherwise spin-wait briefly
    // until Core 1 finishes draws+present (before its vglSwapBuffers VSync wait).
    if (targetFrame >= g_submitFrame) {
        flush();
        return;
    }
    for (int spin = 0; spin < 256; ++spin) {
        if (g_drawsDoneFrame.load(std::memory_order_acquire) >= targetFrame) return;
        __asm__ volatile("yield" ::: "memory");
    }
    while (g_drawsDoneFrame.load(std::memory_order_acquire) < targetFrame) {
        sceKernelDelayThread(100);
    }
}

void postAsync(void (*fn)(void *), void *ctx) {
    if (!active() || isRenderThread()) {
        if (fn) fn(ctx);
        return;
    }
    sceKernelLockMutex(g_mu, 1, nullptr);
    g_queue.push_back(Cmd{CmdKind::Async, fn, ctx, g_submitFrame});
    sceKernelUnlockMutex(g_mu, 1);
    sceKernelSignalSema(g_workSema, 1);
}

void flush() {
    if (!active() || isRenderThread()) return;
    sceKernelLockMutex(g_mu, 1, nullptr);
    g_queue.push_back(Cmd{CmdKind::Sync, nullptr, nullptr, g_submitFrame});
    sceKernelUnlockMutex(g_mu, 1);
    sceKernelSignalSema(g_workSema, 1);
    sceKernelWaitSema(g_syncSema, 1, nullptr);
}

void runSyncRaw(void (*fn)(void *), void *ctx) {
    if (!active() || isRenderThread()) {
        if (fn) fn(ctx);
        return;
    }
    sceKernelLockMutex(g_mu, 1, nullptr);
    g_queue.push_back(Cmd{CmdKind::Sync, fn, ctx, g_submitFrame});
    sceKernelUnlockMutex(g_mu, 1);
    sceKernelSignalSema(g_workSema, 1);
    sceKernelWaitSema(g_syncSema, 1, nullptr);
}

uint64_t submitFrameAndPace(void (*fn)(void *), void *ctx) {
    if (!active() || isRenderThread()) {
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        if (fn) fn(ctx);
        g_completedFrame.store(g_submitFrame, std::memory_order_release);
        ++g_submitFrame;
        return sceKernelGetProcessTimeWide() - t0;
    }
    // Wait ONLY if frame N-1 hasn't finished present+vglSwapBuffers yet.
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    sceKernelWaitSema(g_frameSema, 1, nullptr);
    const uint64_t waitUs = sceKernelGetProcessTimeWide() - t0;
    const uint32_t seq = g_submitFrame++;
    sceKernelLockMutex(g_mu, 1, nullptr);
    g_queue.push_back(Cmd{CmdKind::Present, fn, ctx, seq});
    sceKernelUnlockMutex(g_mu, 1);
    sceKernelSignalSema(g_workSema, 1);
    return waitUs;
}

} // namespace vita_render_thread
#endif
