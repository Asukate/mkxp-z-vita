#include "view.h"
#include <algorithm>
#include <png.h>

namespace hardrpg {
constexpr int View::width;
constexpr int View::height;
View::View(const std::string &font, Output output)
    : pixels(output == Output::Frame ? width * height * 4 : 0, 255),
      fontData(readFile(font, 4194304)) {
  if (FT_Init_FreeType(&library) ||
      FT_New_Memory_Face(library,
                         reinterpret_cast<const FT_Byte *>(fontData.data()),
                         fontData.size(), 0, &face)) {
    if (library)
      FT_Done_FreeType(library);
    library = nullptr;
    throw std::runtime_error("Cannot open launcher font");
  }
  surface = pixels.data();
  // Home screen assets live next to the font: app0:/ on the Vita, or the
  // launcher folder for the desktop preview.
  auto slash = font.find_last_of('/');
  std::string dir = slash == std::string::npos ? "" : font.substr(0, slash + 1);
  for (auto candidate : {dir, std::string("launcher/")}) {
    if (assets.empty() && !Image::load(candidate + "ui/gear-35.png").empty())
      assets = candidate;
  }
  try {
    displayData = readFile(assets + "font-display.ttf", 4194304);
    if (FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte *>(displayData.data()),
                           displayData.size(), 0, &display))
      display = nullptr;
  } catch (const std::exception &) {
    display = nullptr;
  }
}
View::~View() {
#ifdef __vita__
  if (cjkPreloadThread >= 0) {
    sceKernelWaitThreadEnd(cjkPreloadThread, nullptr, nullptr);
    sceKernelDeleteThread(cjkPreloadThread);
    cjkPreloadThread = -1;
  }
#endif
  if (cjk)
    FT_Done_Face(cjk);
  if (display)
    FT_Done_Face(display);
  if (face)
    FT_Done_Face(face);
  if (library)
    FT_Done_FreeType(library);
}
void View::preloadCjk() {
#ifdef __vita__
  if (overlay || cjkTried || cjkPreloadThread >= 0)
    return;
  View *self = this;
  // Core 1 is free during launcher startup while GL/shaders initialize on Core 0
  // and LibraryScan/ArtLoader run on Core 2, so the 4.5 MB font finishes well
  // before the first library frame shows.
  cjkPreloadThread = sceKernelCreateThread(
      "hardrpg_cjk_preload",
      [](SceSize, void *arg) -> int {
        View *v = *static_cast<View **>(arg);
        for (auto path : {v->assets + "font-cjk.ttf", std::string("assets/wqymicrohei.ttf")}) {
          try {
            auto data = readFile(path, 16u * 1024 * 1024);
            if (!data.empty()) {
              v->cjkPreloadData = std::move(data);
              break;
            }
          } catch (const std::exception &) {
          }
        }
        v->cjkPreloadDone.store(true, std::memory_order_release);
        return sceKernelExitThread(0);
      },
      0x10000100 - 1, 128 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_1, nullptr);
  if (cjkPreloadThread >= 0 && sceKernelStartThread(cjkPreloadThread, sizeof self, &self) < 0) {
    sceKernelDeleteThread(cjkPreloadThread);
    cjkPreloadThread = -1;
  }
#endif
}
FT_Face View::cjkFace() {
  if (!cjkTried) {
    cjkTried = true;
    auto openMemory = [&](std::string &&data) {
      if (data.empty())
        return false;
      cjkData = std::move(data);
      if (!FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte *>(cjkData.data()),
                              cjkData.size(), 0, &cjk))
        return true;
      cjk = nullptr;
      cjkData.clear();
      return false;
    };
#ifdef __vita__
    if (!overlay && cjkPreloadThread >= 0) {
      sceKernelWaitThreadEnd(cjkPreloadThread, nullptr, nullptr);
      sceKernelDeleteThread(cjkPreloadThread);
      cjkPreloadThread = -1;
      if (cjkPreloadDone.load(std::memory_order_acquire) && openMemory(std::move(cjkPreloadData)))
        return cjk;
      cjkPreloadData.clear();
    }
#endif
    for (auto path : {assets + "font-cjk.ttf", std::string("assets/wqymicrohei.ttf")}) {
      if (cjk)
        break;
      // Over a running game the heap may have no 4.5 MB block left, so read
      // from the file as glyphs are needed. In the standalone launcher keep
      // the font in memory so Japanese and Chinese titles never stall on disk.
      if (overlay) {
        if (!FT_New_Face(library, path.c_str(), 0, &cjk))
          break;
        cjk = nullptr;
      }
      try {
        if (openMemory(readFile(path, 16u * 1024 * 1024)))
          break;
      } catch (const std::exception &) {
      }
      if (!overlay) {
        if (!FT_New_Face(library, path.c_str(), 0, &cjk))
          break;
        cjk = nullptr;
      }
    }
  }
  return cjk;
}
int View::ascenderFor(int size, bool alt) {
  int font = alt && display ? 1 : 0;
  int k = size * 4 + font;
  auto found = ascenderCache.find(k);
  if (found != ascenderCache.end())
    return found->second;
  FT_Face f = font ? display : face;
  if (faceSize[font] != size) {
    FT_Set_Pixel_Sizes(f, 0, size);
    faceSize[font] = size;
  }
  int asc = int(f->size->metrics.ascender >> 6);
  ascenderCache[k] = asc;
  return asc;
}
View::GlyphRef View::glyphFor(uint32_t c, bool alt) {
  int slot = alt && display ? 1 : 0;
  if (c < 128) {
    GlyphRef &cached = asciiRef[slot][c];
    if (cached.font >= 0)
      return cached;
    FT_Face f = slot ? display : face;
    FT_UInt index = FT_Get_Char_Index(f, c);
    cached = {slot, index ? index : FT_Get_Char_Index(f, '?')};
    return cached;
  }
  uint64_t ck = (uint64_t(slot) << 32) | c;
  auto found = charRefCache.find(ck);
  if (found != charRefCache.end())
    return found->second;
  FT_Face f = slot ? display : face;
  GlyphRef ref;
  if (FT_UInt index = FT_Get_Char_Index(f, c))
    ref = {slot, index};
  else if (FT_Face fallback = cjkFace()) {
    if (FT_UInt index = FT_Get_Char_Index(fallback, c))
      ref = {2, index};
    else
      ref = {slot, FT_Get_Char_Index(f, '?')};
  } else
    ref = {slot, FT_Get_Char_Index(f, '?')};
  if (charRefCache.size() > 8192)
    charRefCache.clear();
  return charRefCache.emplace(ck, ref).first->second;
}
const View::Glyph &View::glyph(int size, GlyphRef ref) {
  uint64_t key = (uint64_t(size * 4 + ref.font) << 32) | uint64_t(ref.index);
  auto found = glyphCache.find(key);
  if (found != glyphCache.end())
    return found->second;
  FT_Face f = ref.font == 2 ? cjk : ref.font == 1 ? display : face;
  FT_UInt index = ref.index;
  if (faceSize[ref.font] != size) {
    FT_Set_Pixel_Sizes(f, 0, size);
    faceSize[ref.font] = size;
  }
  if (FT_Load_Glyph(f, index, FT_LOAD_RENDER))
    throw std::runtime_error("Cannot render launcher glyph");
  auto &b = f->glyph->bitmap;
  Glyph g{f->glyph->bitmap_left,
          f->glyph->bitmap_top,
          int(f->glyph->advance.x >> 6),
          int(b.width),
          int(b.rows),
          {}};
  g.mask.resize(g.width * g.height);
  for (int r = 0; r < g.height; ++r)
    std::copy_n(b.buffer +
                    (b.pitch < 0 ? g.height - 1 - r : r) * std::abs(b.pitch),
                g.width, g.mask.data() + r * g.width);
  glyphBytes += g.mask.size();
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  ++drawProfile.glyphsRendered;
#endif
  return glyphCache.emplace(key, std::move(g)).first->second;
}
bool View::warmGlyphs(int budget) {
  // Preload small UI icons first so opening Filters or switching to Grid/List
  // never hits app0: disk on Core 0.
  static const char *const preloadIcons[] = {
      "view-grid-31", "view-list-31", "view-carousel-31",
      "sort-recent-24", "sort-name-24", "sort-time-24",
      "star-24", "star-24:ruby", "plus-31", "search-31", "filter-31",
      "emblem-40", "wordmark-25", "info-35", "gear-35",
      "btn-cross-26", "btn-circle-26", "btn-square-26", "btn-triangle-26",
      "btn-cross@30", "btn-triangle@30"};
  constexpr size_t iconCount = sizeof(preloadIcons) / sizeof(preloadIcons[0]);
  if (warmIconCursor < iconCount) {
    int iconBudget = std::max(1, budget / 4);
    int loaded = 0;
    while (warmIconCursor < iconCount && loaded < iconBudget) {
      const char *name = preloadIcons[warmIconCursor++];
      if (icons.find(name) == icons.end()) {
        icon(name);
        ++loaded;
      }
    }
    return true;
  }
  // Standard launcher UI font sizes (size, alt/display), prioritized by home/filter/grid usage.
  static const int spec[][2] = {
      {15, 0}, {13, 0}, {13, 1}, {12, 0}, {11, 0}, {18, 1}, {23, 1},
      {26, 1}, {30, 1}, {19, 0}, {20, 0}, {14, 0}, {16, 0}, {17, 0}, {40, 1}};
  constexpr size_t specCount = sizeof(spec) / sizeof(spec[0]);
  constexpr size_t charCount = 95; // ASCII 32..126
  const size_t total = specCount * charCount;
  if (warmCursor >= total)
    return false;
  int done = 0;
  while (warmCursor < total && done < budget) {
    const size_t si = warmCursor / charCount;
    const uint32_t ch = uint32_t(32 + (warmCursor % charCount));
    ++warmCursor;
    const int sz = spec[si][0];
    const bool alt = spec[si][1] != 0;
    const auto ref = glyphFor(ch, alt);
    const uint64_t key = (uint64_t(sz * 4 + ref.font) << 32) | uint64_t(ref.index);
    if (glyphCache.find(key) == glyphCache.end()) {
      glyph(sz, ref);
      ++done;
    }
  }
  return warmCursor < total;
}
void View::draw(const UI &u) {
  homeBg = HomeBackground{};
  surface = pixels.data();
  surfaceW = width;
  surfaceH = height;
  marqueeMoving = false; // only the list's selected name moves
  // Every screen but home is a sheet in the home screen's style.
  if (u.welcome.active)
    buildWelcome(u);
  else if (u.homeActive())
    buildHome(u);
  else
    buildSheet(u);
  if (!gpu) {
    if (overlay)
      std::fill(pixels.begin(), pixels.end(), 0);
    composite();
  }
}
void View::splash(const std::string &path) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_file(&image, path.c_str()))
    throw std::runtime_error("Splash artwork could not be displayed.");
  if (image.width != width || image.height != height) {
    png_image_free(&image);
    throw std::runtime_error("Splash artwork dimensions differ.");
  }
  image.format = PNG_FORMAT_RGBA;
  if (!png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr)) {
    png_image_free(&image);
    throw std::runtime_error("Splash artwork could not be displayed.");
  }
  png_image_free(&image);
}
void View::save(const std::string &path) const {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = width;
  image.height = height;
  image.format = PNG_FORMAT_RGBA;
  if (!png_image_write_to_file(&image, path.c_str(), 0, pixels.data(), 0,
                               nullptr))
    throw std::runtime_error("Cannot write launcher preview");
}
const Image &View::statsPanel(const std::string &headline, int tone, const std::vector<StatRow> &rows, int width,
                              bool framed) {
  std::string key = headline + "|" + std::to_string(tone) + "|" + std::to_string(width) + (framed ? "|f" : "|t");
  for (auto &r : rows)
    key += "|" + r.name + "=" + r.value + "/" + std::to_string(r.tone);
  const int captionH = 13, lineH = 15, gap = 4, top = 32;
  struct Line { std::string text; bool caption; int tone; };
  std::vector<Line> lines;
  for (auto &r : rows) {
    if (!r.name.empty())
      lines.push_back({r.name, true, 0});
    size_t start = 0;
    for (;;) {
      size_t end = r.value.find('\n', start);
      lines.push_back({r.value.substr(start, end == std::string::npos ? std::string::npos : end - start), false, r.tone});
      if (end == std::string::npos)
        break;
      start = end + 1;
    }
  }
  int height = top + (lines.empty() ? 0 : 6);
  for (size_t i = 0; i < lines.size(); ++i)
    height += lines[i].caption ? captionH + (i ? gap : 0) : lineH;
  if (beginLayer(statsLayer, key, width, height)) {
    const Color tones[] = {{236, 236, 238}, {92, 214, 140}, {244, 190, 72}, {232, 68, 90}};
    if (framed) {
      rect(0, 0, width, height, {10, 10, 12}, 196, 10);
      rect(0, 0, width, height, {255, 255, 255}, 16, 10);
      rect(1, 1, width - 2, height - 2, {10, 10, 12}, 150, 9);
    }
    label(9, 5, headline, 22, tones[std::max(0, std::min(3, tone))], 255, true, -1, width - 18);
    int y = top;
    for (size_t i = 0; i < lines.size(); ++i) {
      const Line &l = lines[i];
      if (l.caption) {
        y += i ? gap : 0;
        label(9, y, l.text, 10, {150, 150, 158}, 255, false, -1, width - 18);
        y += captionH;
      } else {
        label(9, y, l.text, 13, tones[std::max(0, std::min(3, l.tone))], 255, false, -1, width - 18);
        y += lineH;
      }
    }
    endLayer();
  }
  return statsLayer.image;
}
} // namespace hardrpg
