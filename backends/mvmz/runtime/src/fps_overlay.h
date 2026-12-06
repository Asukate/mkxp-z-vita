#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

// A tiny native HUD, independent of game fonts, Canvas caches and RPG Maker.
namespace fps_overlay {
constexpr int width = 128;
constexpr int height = 24;
using Pixels = std::array<uint8_t, width * height * 4>;

inline const uint8_t *glyph(char c) {
    static constexpr uint8_t digits[10][7] = {
        {14,17,17,17,17,17,14}, {4,12,4,4,4,4,14},
        {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
        {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
        {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14}
    };
    static constexpr uint8_t f[7] = {31,16,16,30,16,16,16};
    static constexpr uint8_t p[7] = {30,17,17,30,16,16,16};
    static constexpr uint8_t s[7] = {15,16,16,14,1,1,30};
    static constexpr uint8_t dot[7] = {0,0,0,0,0,4,4};
    static constexpr uint8_t dash[7] = {0,0,0,14,0,0,0};
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
        case 'F': return f;
        case 'P': return p;
        case 'S': return s;
        case '.': return dot;
        case '-': return dash;
        default: return nullptr;
    }
}

inline void rasterize(float fps, Pixels &pixels) {
    pixels.fill(0);
    for (int i = 3; i < (int)pixels.size(); i += 4) pixels[i] = 192;
    char label[24];
    if (std::isfinite(fps) && fps >= 0)
        std::snprintf(label, sizeof(label), "FPS %.1f", fps > 999.9f ? 999.9f : fps);
    else
        std::snprintf(label, sizeof(label), "FPS --.-");
    for (int i = 0; label[i]; ++i) {
        const uint8_t *rows = glyph(label[i]);
        if (!rows) continue;
        for (int y = 0; y < 7; ++y) for (int x = 0; x < 5; ++x) {
            if (!(rows[y] & (1 << (4 - x)))) continue;
            for (int yy = 0; yy < 2; ++yy) for (int xx = 0; xx < 2; ++xx) {
                const int px = 6 + i * 12 + x * 2 + xx;
                const int py = 5 + y * 2 + yy;
                if (px >= width) continue;
                const int at = (py * width + px) * 4;
                pixels[at] = 100; pixels[at + 1] = 255;
                pixels[at + 2] = 130; pixels[at + 3] = 255;
            }
        }
    }
}
} // namespace fps_overlay
