#pragma once

#include <stdint.h>
#include <stddef.h>

// Shared runtime types for the hybrid MV runtime.
// Both the host (SDL2) and Vita builds use these.

struct ByteBuffer {
    uint8_t *data = nullptr;
    size_t size = 0;
    void (*freeFn)(void *) = nullptr;
    // Allocated payload length for audio decode output
    size_t capacity = 0;
};
