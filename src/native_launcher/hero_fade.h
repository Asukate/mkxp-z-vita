#pragma once
#include <chrono>

namespace hardrpg {
// The crossfade from one game's background picture to the next. The frame
// that swaps the pictures also uploads the new one to the GPU, and on the
// Vita that frame can take most of a second. A clock started at the swap
// would be spent by then and the next frame would jump straight to the new
// picture, so the clock starts on the frame after the swap; both frames show
// the old picture in full.
struct HeroFade {
  using Clock = std::chrono::steady_clock;
  static constexpr double seconds = 0.32;
  static constexpr int heldFrames = 2;

  bool active = false;
  int frames = 0;
  Clock::time_point start;

  void begin() {
    active = true;
    frames = 0;
  }
  void stop() { active = false; }
  // Called once for each built frame: 0 shows only the old picture, 1 only
  // the new one. The fade is over once this returns 1.
  double step(Clock::time_point now) {
    if (!active)
      return 1;
    if (frames < heldFrames) {
      if (++frames == heldFrames)
        start = now;
      return 0;
    }
    double f = std::chrono::duration<double>(now - start).count() / seconds;
    if (f >= 1) {
      active = false;
      return 1;
    }
    return f;
  }
  // True until a frame has drawn the fade's end: stopping on the clock alone
  // left the last frame drawn a little short of the new picture.
  bool animating() const { return active; }
};
} // namespace hardrpg
