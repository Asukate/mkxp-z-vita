#pragma once

#include <cstddef>
#include <cstdint>

namespace dom { struct Canvas; }

namespace vita_canvas_backend {

struct MemoryStats {
    uint64_t activeTextureBytes = 0;
    uint64_t retiredTextureBytes = 0;
    uint64_t cpuBackingBytes = 0;
    uint64_t compressedBackingBytes = 0;
    uint32_t activeCanvases = 0;
    uint32_t retiredCanvases = 0;
    uint32_t activeFramebuffers = 0;
    uint32_t retiredFramebuffers = 0;
};

// Estimates memory owned directly by the Canvas backend. Texture byte counts
// are width*height*4 estimates, not total system/GXM VRAM.
MemoryStats memoryStats();

// Force-compress GPU-authoritative CPU backing before a native movie starts.
// Returns the number of uncompressed bytes released from canvas vectors.
// This is a bounded transition-time operation, not a per-frame path.
uint64_t trimCpuBackingForMovie();
// Canvas textures vitaGL had to place in the game heap (pools were full).
unsigned texturesInGameHeap();
// Free VRAM in KB (vitaGL main pool).
unsigned vramFreeKB();
// Once per frame after the swap: moves one slow-memory texture into VRAM if there is room.
void moveTexturesToVram();
// Once per frame after the swap (no FBO bound): safely quarantines idle decoded-image
// textures when VRAM or pools run tight so battles/maps keep VRAM headroom.
void evictIdleImagesAtFrameBoundary();
// Scale for new blank canvases that are drawn into (1 = full size).
void setRenderScale(float scale);
float renderScale();
// Out of heap: drop decoded-image textures not drawn in the last 2 frames
// (game-heap ones first), keeping their compressed copy to rebuild from.
// Returns texture bytes released. Opt-in like the idle drop.
uint64_t releaseImagesForMemory(uint64_t wanted);
// Logs the canvases holding the most RAM (CPU pixels + compressed copies).
// Allocation-free, so it can run inside the out-of-memory handler.
void logBiggestCpuCopies(const char *why);
// Render-target switches since the last call (diagnostics).
unsigned takeTargetSwitches();
// The frame loop drew to the screen, so the next canvas draw switches target.
void noteScreenTarget();
// Pixels drawn/filled/gradient-filled/cleared on the GPU since the last call.
// GPU skip test: drop ops of these kinds (1 grad, 2 solid fill, 4 draw, 8 clear).
void setGpuSkipMask(unsigned mask);
// Logs where the canvases drawn into each frame live (VRAM/RAM/heap).
void logGpuPlacement();
void takeGpuArea(double &draw, double &fill, double &grad, double &clear);

// At a scene-GC barrier, discard redundant CPU/compressed mirrors only for
// canvases whose GPU copy is authoritative and already has a readable FBO.
// Future CPU fallbacks can read those pixels back without allocating another
// render target. Returns heap bytes released.
uint64_t trimRedundantMirrorsForSceneTransition();

// At a scene-GC barrier, wait for the GPU once and release every retired
// canvas texture/FBO immediately instead of after the frame-count quarantine
// (12 frames is a minute at MV's current Vita frame rate, so the old scene's
// textures overlapped the new scene's). Returns texture bytes released.
uint64_t flushRetiredForSceneTransition();

// Lightweight mid-frame VRAM pressure flush: deletes already-retired canvases
// first without stalling on uncached VRAM readbacks, and only evicts a small
// bounded slice of stale images if VRAM stays critical.
uint64_t flushRetiredForPressure();

// Binds a canvas's GPU FBO for direct external OpenGL ES rendering (e.g. Effekseer)
// using a canvas-space viewport (vx, vy, vw, vh) mapped onto the scaled FBO.
// Always pair a successful call with endExternalDraw(c).
bool beginExternalDraw(dom::Canvas *c, int vx, int vy, int vw, int vh);
void endExternalDraw(dom::Canvas *c);

// Non-blocking (try_lock) trim of transient CPU decode/lookup caches
// (PixelLookup + RowCache) under memory pressure. Safe from any thread.
size_t trimTransientCaches(size_t wantBytes);

// Installs the Vita GPU canvas resource backend into canvas2d.
// Drawing remains CPU-backed until individual Canvas2D operations opt into
// GPU execution; this backend owns the texture/FBO and synchronization state.
void install();
void shutdown();

} // namespace vita_canvas_backend
