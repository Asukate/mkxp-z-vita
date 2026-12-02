#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace hardrpg {
// On-disk limit for a quick-save thumbnail.
constexpr int rescuePreviewWidth = 256, rescuePreviewHeight = 192;

// A premultiplied RGBA bitmap for the launcher's CPU canvas. Pixels are
// stored row by row, four bytes each, alpha last.
struct Image {
  int width = 0, height = 0;
  std::vector<uint8_t> rgba;
  // Optional Bayer-dithered RGB565 pixels for opaque GPU-only art on Vita
  // (half upload time, half VRAM, half GPU texture bandwidth).
  std::vector<uint16_t> rgb565;
  // True when every pixel has alpha == 255 (computed during decode/transform).
  bool opaque = false;
  // Bilinear filtering by default; false (GL_NEAREST) for 1:1 pixel-aligned
  // UI layers and 960x544 heroes to avoid 4-tap texture fetches on SGX543.
  bool linear = true;
  // Identifies these pixels for a GPU texture cache; touch() after changing them.
  uint64_t id = next();
  void touch() { id = next(); }
  // Converts an opaque RGBA image to ordered-dithered RGB565; when dropRgba is
  // true, frees the RGBA buffer (for Vita GPU-only hero/cover textures).
  void toDitheredRgb565(bool dropRgba = false);
  static uint64_t next() {
    // Images are also decoded on the art loader's thread.
    static std::atomic<uint64_t> counter{0};
    return ++counter;
  }
  bool empty() const { return width <= 0 || height <= 0; }
  // Reads a PNG, JPEG or WebP file; returns an empty image when the file is
  // missing or broken.
  static Image load(const std::string &path);
  static Image decode(const std::vector<uint8_t> &bytes);
  // Writes the pixels as a JPEG (alpha is dropped: for opaque art only).
  bool saveJpeg(const std::string &path, int quality = 90) const;
  // A raw premultiplied copy with a small header, for cached art with alpha.
  bool saveRaw(const std::string &path) const;
  static Image loadRaw(const std::string &path, int maxWidth = 4096, int maxHeight = 4096);
  // A transparent w x h image.
  static Image blank(int w, int h);
  // A bilinear (or box, when shrinking a lot) resize to exactly w x h.
  Image resized(int w, int h) const;
  // A strong blur (three box passes), used to hide adult artwork.
  Image blurred(int radius) const;
  // Scales to cover w x h (cropping the overflow), as a CSS cover would.
  Image cover(int w, int h) const;
};
} // namespace hardrpg
