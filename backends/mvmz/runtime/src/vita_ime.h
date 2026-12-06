#pragma once

#include <functional>
#include <string>

namespace vita_ime {

// Opens the PS Vita system on-screen keyboard (SceImeDialog) modally.
// Calls `repaint()` before each vglSwapBuffers(GL_TRUE) while the dialog runs.
// Returns true and writes UTF-8 text into `out` when accepted (Enter),
// false when cancelled or unavailable.
bool open(const std::string &title,
          const std::string &initial,
          int maxLen,
          bool numericOnly,
          const std::function<void()> &repaint,
          std::string &out);

bool isActive();

} // namespace vita_ime
