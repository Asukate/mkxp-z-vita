#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace hardrpg {

// Auto-hiding, vertically draggable left-edge [Menu | Keyboard] dock used when
// a game fills the Vita's 16:9 width (scOffset.x < 64) and has no left border
// for the fixed Menu and Keyboard icons. Matches the MV/MZ backend's dock.
class FloatingDock {
public:
  enum class Action { None, OpenMenu, ToggleKeyboard };

  static constexpr int kBorderThreshold = 64;
  static constexpr int kTabW = 16;
  static constexpr int kTabH = 56;
  static constexpr int kSliceX = 8;
  static constexpr int kSliceW = 52;
  static constexpr int kSliceH = 108;
  static constexpr uint64_t kAutoHideMs = 4500;

  static bool activeFor(int gameX) { return gameX < kBorderThreshold; }

  int y() const { return dockY; }
  bool expanded() const { return isExpanded; }
  bool capturing() const { return isCapturing || suppressRelease; }
  int litHalf() const { return isCapturing ? pressedHalf : 0; }

  void collapse() {
    isExpanded = false;
    isCapturing = false;
    isDragging = false;
    pressedHalf = 0;
  }

  void ensureAboveKeyboard(int keyboardTop) {
    if (dockY + kSliceH > keyboardTop - 8)
      dockY = 16;
  }

  void tickAutoHide(uint64_t nowMs, bool keyboardVisible) {
    if (hideAtMs == 0)
      hideAtMs = nowMs + kAutoHideMs;
    if (keyboardVisible) {
      isExpanded = true;
      hideAtMs = nowMs + kAutoHideMs;
    } else if (isExpanded && !isCapturing && nowMs >= hideAtMs) {
      isExpanded = false;
    }
  }

  // Handles taps on the expanded dock while the on-screen keyboard is open.
  // Returns OpenMenu (top half), ToggleKeyboard (bottom half -> close), or None.
  Action stepWhileKeyboardOpen(bool touching, bool began, int x, int y, uint64_t nowMs) {
    tickAutoHide(nowMs, true);
    if (!touching) {
      suppressRelease = false;
      return Action::None;
    }
    if (!began)
      return Action::None;
    if (x >= 0 && x <= kSliceX + kSliceW + 12 &&
        y >= dockY - 8 && y <= dockY + kSliceH + 8) {
      suppressRelease = true;
      hideAtMs = nowMs + kAutoHideMs;
      if (y < dockY + kSliceH / 2) {
        collapse();
        return Action::OpenMenu;
      }
      isExpanded = false;
      return Action::ToggleKeyboard;
    }
    return Action::None;
  }

  // Handles touch state transitions during gameplay (keyboard closed).
  Action step(bool touching, int x, int y, uint64_t nowMs) {
    tickAutoHide(nowMs, false);
    if (suppressRelease) {
      prevTouching = touching;
      if (!touching)
        suppressRelease = false;
      return Action::None;
    }

    if (touching && !prevTouching) {
      bool hit = false;
      if (isExpanded) {
        hit = (x >= 0 && x <= kSliceX + kSliceW + 12 &&
               y >= dockY - 8 && y <= dockY + kSliceH + 8);
        if (!hit) {
          // Tapping outside the expanded slice tucks it away immediately.
          isExpanded = false;
          pressedHalf = 0;
        }
      } else {
        hit = (x >= 0 && x <= 38 &&
               y >= dockY - 12 && y <= dockY + kTabH + 12);
      }
      if (hit) {
        isCapturing = true;
        isDragging = false;
        pressY = y;
        startY = dockY;
        wasExpandedOnPress = isExpanded;
        hideAtMs = nowMs + kAutoHideMs;
        pressedHalf = isExpanded ? (y < dockY + kSliceH / 2 ? 1 : 2) : 0;
      }
    } else if (touching && isCapturing) {
      const int dy = y - pressY;
      if (!isDragging && std::abs(dy) > 14) {
        isDragging = true;
        isExpanded = true;
        pressedHalf = 0;
      }
      if (isDragging) {
        dockY = std::max(12, std::min(544 - kSliceH - 12, startY + dy));
        hideAtMs = nowMs + kAutoHideMs;
      }
    } else if (!touching && prevTouching && isCapturing) {
      const bool wasDrag = isDragging;
      const bool wasExp = wasExpandedOnPress;
      const int py = pressY;
      isCapturing = false;
      isDragging = false;
      pressedHalf = 0;
      prevTouching = false;
      if (wasDrag) {
        hideAtMs = nowMs + kAutoHideMs;
        return Action::None;
      }
      if (!wasExp) {
        isExpanded = true;
        hideAtMs = nowMs + kAutoHideMs;
        return Action::None;
      }
      isExpanded = false;
      return (py < dockY + kSliceH / 2) ? Action::OpenMenu : Action::ToggleKeyboard;
    }

    prevTouching = touching;
    return Action::None;
  }

  template <typename ImageT>
  static void renderTab(ImageT &tab) {
    tab.width = kTabW;
    tab.height = kTabH;
    tab.rgba.assign(size_t(kTabW) * kTabH * 4, 0);
    fillRounded(tab.rgba, kTabW, kTabH, 0, 0, kTabW, kTabH, 7, false,
                16, 17, 22, 118, 255, 255, 255, 55);
    for (int i = -1; i <= 1; ++i)
      fillRect(tab.rgba, kTabW, kTabH, 6, kTabH / 2 + i * 8 - 1, 3, 3, 240, 242, 248, 175);
    tab.touch();
  }

  // lit: 0 = none, 1 = menu (top), 2 = keyboard (bottom).
  template <typename ImageT>
  static void renderSlice(ImageT &slice, int lit) {
    slice.width = kSliceW;
    slice.height = kSliceH;
    slice.rgba.assign(size_t(kSliceW) * kSliceH * 4, 0);
    fillRounded(slice.rgba, kSliceW, kSliceH, 0, 0, kSliceW, kSliceH, 12, true,
                14, 15, 20, 224, 255, 255, 255, 52);
    if (lit == 1) {
      fillRounded(slice.rgba, kSliceW, kSliceH, 4, 4, kSliceW - 8, kSliceH / 2 - 6, 8, true,
                  218, 42, 62, 210, 0, 0, 0, 0);
    } else if (lit == 2) {
      fillRounded(slice.rgba, kSliceW, kSliceH, 4, kSliceH / 2 + 2, kSliceW - 8, kSliceH / 2 - 6, 8, true,
                  218, 42, 62, 210, 0, 0, 0, 0);
    }
    fillRect(slice.rgba, kSliceW, kSliceH, 10, kSliceH / 2, kSliceW - 20, 1, 255, 255, 255, 36);
    // Top half: Hamburger Menu icon (3 bars).
    fillRect(slice.rgba, kSliceW, kSliceH, 16, 19, 20, 2, 242, 244, 248, 240);
    fillRect(slice.rgba, kSliceW, kSliceH, 16, 26, 20, 2, 242, 244, 248, 240);
    fillRect(slice.rgba, kSliceW, kSliceH, 16, 33, 20, 2, 242, 244, 248, 240);
    // Bottom half: Keyboard icon (frame + keys + spacebar).
    fillRect(slice.rgba, kSliceW, kSliceH, 13, 72, 26, 2, 242, 244, 248, 240);
    fillRect(slice.rgba, kSliceW, kSliceH, 13, 88, 26, 2, 242, 244, 248, 240);
    fillRect(slice.rgba, kSliceW, kSliceH, 13, 72, 2, 18, 242, 244, 248, 240);
    fillRect(slice.rgba, kSliceW, kSliceH, 37, 72, 2, 18, 242, 244, 248, 240);
    for (int k = 0; k < 5; ++k) {
      fillRect(slice.rgba, kSliceW, kSliceH, 17 + k * 4, 76, 2, 2, 242, 244, 248, 225);
      fillRect(slice.rgba, kSliceW, kSliceH, 17 + k * 4, 80, 2, 2, 242, 244, 248, 225);
    }
    fillRect(slice.rgba, kSliceW, kSliceH, 20, 84, 12, 2, 242, 244, 248, 235);
    slice.touch();
  }

private:
  int dockY = 16;
  bool isExpanded = true;
  uint64_t hideAtMs = 0;
  bool isCapturing = false;
  bool isDragging = false;
  bool wasExpandedOnPress = false;
  bool prevTouching = false;
  bool suppressRelease = false;
  int pressY = 0;
  int startY = 16;
  int pressedHalf = 0;

  static void setPremulPx(std::vector<uint8_t> &rgba, int imgW, int imgH, int x, int y,
                          uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= imgW || y >= imgH || a == 0)
      return;
    uint8_t *p = &rgba[(size_t(y) * imgW + x) * 4];
    const float fa = a / 255.f;
    const float inv = 1.f - fa;
    p[0] = uint8_t(std::min(255.f, r * fa + p[0] * inv + 0.5f));
    p[1] = uint8_t(std::min(255.f, g * fa + p[1] * inv + 0.5f));
    p[2] = uint8_t(std::min(255.f, b * fa + p[2] * inv + 0.5f));
    p[3] = uint8_t(std::min(255.f, a + p[3] * inv + 0.5f));
  }

  static void fillRect(std::vector<uint8_t> &rgba, int imgW, int imgH, int x0, int y0, int w, int h,
                       uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (int yy = y0; yy < y0 + h; ++yy)
      for (int xx = x0; xx < x0 + w; ++xx)
        setPremulPx(rgba, imgW, imgH, xx, yy, r, g, b, a);
  }

  static void fillRounded(std::vector<uint8_t> &rgba, int imgW, int imgH, int x0, int y0, int w, int h, int rad,
                          bool roundLeft, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                          uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba) {
    for (int dy = 0; dy < h; ++dy) {
      for (int dx = 0; dx < w; ++dx) {
        bool inCorner = false;
        float cx = 0.f, cy = 0.f;
        if (roundLeft && dx < rad && dy < rad) { cx = float(rad); cy = float(rad); inCorner = true; }
        else if (dx >= w - rad && dy < rad) { cx = float(w - rad - 1); cy = float(rad); inCorner = true; }
        else if (roundLeft && dx < rad && dy >= h - rad) { cx = float(rad); cy = float(h - rad - 1); inCorner = true; }
        else if (dx >= w - rad && dy >= h - rad) { cx = float(w - rad - 1); cy = float(h - rad - 1); inCorner = true; }

        float cov = 1.f;
        bool border = false;
        if (inCorner) {
          const float vx = dx - cx;
          const float vy = dy - cy;
          const float dist = std::sqrt(vx * vx + vy * vy);
          cov = std::max(0.f, std::min(1.f, float(rad) + 0.5f - dist));
          border = (dist >= float(rad) - 1.15f && cov > 0.f);
        } else {
          border = (dy == 0 || dy == h - 1 || dx == w - 1 || (roundLeft && dx == 0));
        }
        if (cov <= 0.f)
          continue;
        setPremulPx(rgba, imgW, imgH, x0 + dx, y0 + dy, r, g, b, uint8_t(a * cov + 0.5f));
        if (border && ba > 0)
          setPremulPx(rgba, imgW, imgH, x0 + dx, y0 + dy, br, bg, bb, uint8_t(ba * cov + 0.5f));
      }
    }
  }
};

} // namespace hardrpg
