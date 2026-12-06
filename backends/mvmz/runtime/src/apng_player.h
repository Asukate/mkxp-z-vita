#pragma once
// Native APNG frame player (see apng_player.cpp).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dom { struct Canvas; }

namespace apng {

struct Info {
    int width = 0, height = 0;
    std::vector<int> delays;   // per frame, ms (UPNG rounding)
};

struct Timings {
    double inflate = 0, unpack = 0, expand = 0, blend = 0, put = 0;   // ms (unpack includes inflate)
    int steps = 0;
    int partial = 0;   // the put covered only the changed region
};
const Timings &lastTimings();

// Attach an APNG to a canvas. False when the file is not an APNG this player
// handles (the caller falls back to the JS decoder).
bool load(dom::Canvas *c, const uint8_t *png, size_t len, Info *info);
// Draw frame k (composited from the frames before it) into the canvas, or
// into target (a canvas of the same size) when given.
bool show(dom::Canvas *c, int k, dom::Canvas *target = nullptr);
// The canvas is going away.
void forget(const dom::Canvas *c);

} // namespace apng
