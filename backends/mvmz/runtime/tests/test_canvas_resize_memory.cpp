#include "canvas2d.h"
#include "dom_shim.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

namespace {
struct alignas(std::max_align_t) Header { size_t bytes; };
size_t liveBytes = 0, allocationLimit = std::numeric_limits<size_t>::max();
}

// Exercise the actual resize under a constrained peak, without depending on
// host overcommit or the host allocator's fragmentation pattern.
void *operator new(size_t bytes) {
    if (bytes > allocationLimit || liveBytes > allocationLimit - bytes)
        throw std::bad_alloc();
    auto *h = static_cast<Header *>(std::malloc(sizeof(Header) + bytes));
    if (!h) throw std::bad_alloc();
    h->bytes = bytes; liveBytes += bytes; return h + 1;
}
void operator delete(void *ptr) noexcept {
    if (!ptr) return;
    auto *h = static_cast<Header *>(ptr) - 1;
    liveBytes -= h->bytes; std::free(h);
}
void *operator new[](size_t bytes) { return ::operator new(bytes); }
void operator delete[](void *ptr) noexcept { ::operator delete(ptr); }
void operator delete(void *ptr, size_t) noexcept { ::operator delete(ptr); }
void operator delete[](void *ptr, size_t) noexcept { ::operator delete(ptr); }

int main() {
    dom::Canvas canvas;
    canvas2d::createCanvas(&canvas, 1024, 1024);
    canvas.pixels[0] = {255, 127, 63, 255};
    const size_t oldBytes = canvas.pixels.capacity() * sizeof(dom::RGBA);
    const size_t newBytes = 1280u * 1024u * sizeof(dom::RGBA);
    const size_t baseline = liveBytes - oldBytes;
    // Enough space for the final canvas, but not both old and new buffers.
    allocationLimit = baseline + newBytes + 128u * 1024u;
    try { canvas2d::createCanvas(&canvas, 1280, 1024); }
    catch (const std::bad_alloc &) {
        std::fprintf(stderr, "resize exceeded final-buffer allocation budget\n");
        return 1;
    }
    allocationLimit = std::numeric_limits<size_t>::max();
    if (canvas.width != 1280 || canvas.height != 1024 ||
        canvas.pixels.size() != 1280u * 1024u) return 2;
    for (const auto &p : canvas.pixels)
        if (p.r || p.g || p.b || p.a) return 3;
    canvas2d::createCanvas(&canvas, 64, 64);
    if (canvas.pixels.size() != 4096) return 4;
    std::puts("canvas resize: cleared contents and bounded peak allocation passed");
    return 0;
}
