#include "canvas_backing.h"
#include <cstdio>

int main() {
    std::vector<uint8_t> pixels(256u * 256u * 4u);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i % 17);
    const auto original = pixels;
    std::vector<uint8_t> compressed;
    const size_t limit = pixels.size() / 2;
    if (!canvas_backing::compress(pixels.data(), pixels.size(), limit, compressed) ||
        compressed.capacity() > limit || pixels != original) return 1;
    std::vector<uint8_t> restored(pixels.size());
    uLongf size = restored.size();
    if (uncompress(restored.data(), &size, compressed.data(), compressed.size()) != Z_OK ||
        size != pixels.size() || restored != pixels) return 2;
    uint32_t random = 123456789;
    for (auto &p : pixels) {
        random ^= random << 13; random ^= random >> 17; random ^= random << 5;
        p = static_cast<uint8_t>(random);
    }
    const auto noisy = pixels, previous = compressed;
    if (canvas_backing::compress(pixels.data(), pixels.size(), limit, compressed) ||
        pixels != noisy || compressed != previous) return 3;
    // Existing unbounded callers keep their exact round-trip behavior.
    if (!canvas_backing::compress(pixels.data(), pixels.size(), 0, compressed)) return 4;
    size = restored.size();
    if (uncompress(restored.data(), &size, compressed.data(), compressed.size()) != Z_OK ||
        restored != pixels) return 5;
    std::puts("canvas backing: exact round trip; bounded incompressible fallback preserves input/output");
    return 0;
}
