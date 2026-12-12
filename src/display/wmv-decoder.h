#pragma once

#include <cstdint>

namespace hardrpg {

// Keep FFmpeg's types private to the translation unit built with 32-bit enums.
// The caller supplies the game's virtual file and owns graphics, audio and time.
struct WmvSink {
    virtual int read(uint8_t *dst, int bytes) = 0;
    virtual bool cancelled() = 0;
    virtual int elapsedMs() = 0; // zero until the first picture starts the clock
    virtual void wait(int ms) = 0;
    virtual void picture(uint8_t *rgba, int width, int height) = 0;
    virtual void sound(const int16_t *stereo, int frames) = 0; // 48 kHz
};

struct WmvResult {
    int pictures = 0, dropped = 0, samples = 0;
    bool skipped = false;
    const char *error = nullptr;
};

WmvResult playWmv(WmvSink &sink);
}
