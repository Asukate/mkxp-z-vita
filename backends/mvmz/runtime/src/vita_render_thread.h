#pragma once

#include <cstdint>
#include <utility>

namespace vita_render_thread {

// Spawns the dedicated vitaGL/GXM render thread pinned to Core 1.
// All vitaGL/OpenGL calls (including vglInitWithCustomThreshold, draws,
// present, and vglSwapBuffers) must execute on this thread.
bool start();
void stop();
bool active();
bool isRenderThread();

// Frame sequence tracking (Core 0 increments submitFrame on each
// submitFrameAndPace; Core 1 publishes drawsDoneFrame right before
// vglSwapBuffers and completedFrame after vglSwapBuffers).
uint32_t currentSubmitFrame();
uint32_t completedFrame();
uint32_t drawsDoneFrame();
void markDrawsDone();
void waitDrawsDone(uint32_t targetFrame);

// Enqueue an asynchronous command onto Core 1 without waiting.
void postAsync(void (*fn)(void *), void *ctx);

// Wait until Core 1 has executed every command queued before this call.
void flush();

// Wait until Core 1 has finished the previous frame (max 1 frame in flight),
// then enqueue this frame's present+swap task and advance currentSubmitFrame.
// Returns the wait time in microseconds spent waiting for frame N-1.
uint64_t submitFrameAndPace(void (*fn)(void *), void *ctx);

// Run an arbitrary callable synchronously on Core 1 (inline if already on Core 1).
void runSyncRaw(void (*fn)(void *), void *ctx);

template <typename Fn>
inline void runSync(Fn &&fn) {
    if (!active() || isRenderThread()) {
        fn();
        return;
    }
    auto *p = &fn;
    runSyncRaw([](void *raw) { (*static_cast<Fn *>(raw))(); }, p);
}

} // namespace vita_render_thread
