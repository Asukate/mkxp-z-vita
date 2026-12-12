#pragma once

#include <cstdint>
#include <functional>

namespace hardrpg {
using PresentWmv = std::function<void(uint8_t *, int, int)>;
void showWmv(const char *filename, int volume, bool skippable, const PresentWmv &present);
}
