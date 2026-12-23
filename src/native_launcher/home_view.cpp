// Drawing for the home screen (see home.cpp for its state and input).
//
// The screen is a list of quads: background art, scrims, covers and small
// text layers. Moving things (covers, fades, slides) are only quad positions
// and alphas, so the Vita's GPU draws them every frame for free. Text and
// icons are drawn on the CPU into layers, and only when their content changes.
#include "home_layout.h"
#include "i18n.h"
#include "release.h"
#include "util/json5pp.hpp"
#include "view.h"
#include <algorithm>
#include <functional>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hardrpg {
using namespace homeLayout;
namespace {
constexpr const char *homeVersion = HARDRPG_VERSION;
using Color = std::array<int, 3>;
const Color white{255, 255, 255}, ink{7, 7, 7}, muted{169, 169, 173}, faint{111, 111, 117},
    ruby{224, 35, 63}, rubyHi{255, 77, 99};
// First letters of up to two significant words, for generated covers.
std::string initials(const std::string &name) {
  std::string out, word;
  auto flush = [&] {
    std::string l = lower(word);
    if (!word.empty() && l != "the" && l != "of" && l != "a" && out.size() < 2)
      out += char(std::toupper(static_cast<unsigned char>(word[0])));
    word.clear();
  };
  for (char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c)))
      word += c;
    else
      flush();
  }
  flush();
  return out.empty() ? "?" : out;
}
std::string playtime(int64_t seconds, bool suffix = true) {
  if (seconds <= 0)
    return suffix ? tr("Not played yet") : "-";
  int64_t minutes = seconds / 60;
  char buf[40];
  if (minutes < 60)
    std::snprintf(buf, sizeof buf, "%lld min", (long long)std::max<int64_t>(1, minutes));
  else
    std::snprintf(buf, sizeof buf, "%lld h %02lld min", (long long)(minutes / 60), (long long)(minutes % 60));
  return suffix ? trf("{} played", {buf}) : buf;
}
std::string lastPlayed(int64_t when) {
  if (!when)
    return tr("Never");
  int64_t days = (int64_t(std::time(nullptr)) - when) / 86400;
  if (days <= 0)
    return tr("Today");
  if (days == 1)
    return tr("Yesterday");
  if (days < 7)
    return trf("{} days ago", {std::to_string(days)});
  if (days < 14)
    return tr("Last week");
  if (days < 60)
    return trf("{} weeks ago", {std::to_string(days / 7)});
  return trf("{} months ago", {std::to_string(days / 30)});
}
// Short names for the engine tabs, so more engines fit in the toolbar.
const char *engineTab(int version) {
  static const char *names[] = {"All", "XP", "VX", "Ace", "2k/2k3", "MV", "MZ", "Dante 98"};
  return version >= 0 && version <= formatLast ? tr(names[version]) : "?";
}
const char *engineName(int version) {
  static const char *names[] = {"Collection", "XP", "VX", "VX Ace", "2000/2003", "MV", "MZ", "Dante 98"};
  return tr(version >= 0 && version <= formatLast ? names[version] : "Game");
}
// Exact division by 255 for 0 <= x <= 65535 without ARM software idiv.
inline int div255(int x) { return (x + 1 + (x >> 8)) >> 8; }
inline void over(uint8_t *d, int r, int g, int b, int a) {
  if (d[3] == 0) {
    d[0] = uint8_t(r);
    d[1] = uint8_t(g);
    d[2] = uint8_t(b);
    d[3] = uint8_t(a);
    return;
  }
  const int inv = 255 - a;
  // Premultiplied source over a premultiplied destination (opaque or not).
  d[0] = uint8_t(r + div255(d[0] * inv + 127));
  d[1] = uint8_t(g + div255(d[1] * inv + 127));
  d[2] = uint8_t(b + div255(d[2] * inv + 127));
  d[3] = uint8_t(a + div255(d[3] * inv + 127));
}
// A one-pixel-wide (or tall) gradient image, stretched by the quad.
Image strip(int w, int h, const std::function<std::array<int, 4>(double)> &at) {
  Image img = Image::blank(w, h);
  int n = std::max(w, h);
  for (int i = 0; i < n; ++i) {
    auto c = at(n > 1 ? double(i) / (n - 1) : 0);
    uint8_t *p = &img.rgba[size_t(i) * 4];
    p[3] = c[3];
    for (int k = 0; k < 3; ++k)
      p[k] = c[k] * c[3] / 255;
  }
  return img;
}
// Crisp anti-aliased PlayStation button icons rendered directly at any pixel
// size from the same 24x24 vector proportions as launcher/art/icons/btn-*.svg.
Image renderButtonIcon(const std::string &kind, int size) {
  Image img = Image::blank(size, size);
  const double s = size / 24.0;
  auto segDist = [](double px, double py, double x0, double y0, double x1, double y1) {
    const double dx = x1 - x0, dy = y1 - y0, len = dx * dx + dy * dy;
    double t = len > 0 ? ((px - x0) * dx + (py - y0) * dy) / len : 0.0;
    t = std::max(0.0, std::min(1.0, t));
    return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
  };
  auto clamp01 = [](double v) { return std::max(0.0, std::min(1.0, v)); };
  for (int row = 0; row < size; ++row) {
    const double py = (row + 0.5) / s;
    uint8_t *d = &img.rgba[size_t(row) * size * 4];
    for (int col = 0; col < size; ++col, d += 4) {
      const double px = (col + 0.5) / s;
      const double r = std::hypot(px - 12.0, py - 12.0);
      // Dark translucent disc (r=11, alpha=0.5) and crisp translucent ring (alpha=0.45).
      const double fill = clamp01((11.0 - r) * s + 0.5);
      if (fill > 0)
        over(d, 0, 0, 0, int(128 * fill + 0.5));
      const double rim = clamp01((0.5 - std::fabs(r - 11.0)) * s + 0.5);
      if (rim > 0) {
        int a = int(115 * rim + 0.5);
        over(d, a, a, a, a);
      }
      double dist = 1e9, halfW = 0.9;
      if (kind == "cross") {
        dist = std::min(segDist(px, py, 8.2, 8.2, 15.8, 15.8), segDist(px, py, 15.8, 8.2, 8.2, 15.8));
        halfW = 1.0;
      } else if (kind == "circle") {
        dist = std::fabs(r - 5.0);
        halfW = 0.95;
      } else if (kind == "square") {
        dist = std::min(std::min(segDist(px, py, 7.6, 7.6, 16.4, 7.6), segDist(px, py, 16.4, 7.6, 16.4, 16.4)),
                        std::min(segDist(px, py, 16.4, 16.4, 7.6, 16.4), segDist(px, py, 7.6, 16.4, 7.6, 7.6)));
        halfW = 0.9;
      } else if (kind == "triangle") {
        dist = std::min(segDist(px, py, 12.0, 7.2, 17.0, 15.9),
                        std::min(segDist(px, py, 17.0, 15.9, 7.0, 15.9), segDist(px, py, 7.0, 15.9, 12.0, 7.2)));
        halfW = 0.9;
      }
      const double cov = clamp01((halfW - dist) * s + 0.5);
      if (cov > 0) {
        int a = int(255 * cov + 0.5);
        over(d, a, a, a, a);
      }
    }
  }
  img.touch();
  return img;
}
} // namespace

// Whether the next frame would look different. A busy loader alone is not
// a reason: the screen is drawn again when a picture is ready, so it does
// not redraw every frame while covers and backgrounds load.
bool View::animating() const {
  return marqueeMoving || coversToMake || (loader && loader->ready()) ||
         heroFade.animating();
}

const Image &View::icon(const std::string &name) {
  auto found = icons.find(name);
  if (found != icons.end())
    return found->second;
  if (name.compare(0, 4, "btn-") == 0) {
    auto sep = name.find_last_of("-@");
    if (sep != std::string::npos && sep > 4) {
      std::string kind = name.substr(4, sep - 4);
      int sz = std::atoi(name.c_str() + sep + 1);
      if ((kind == "cross" || kind == "circle" || kind == "square" || kind == "triangle") && sz >= 8 && sz <= 128)
        return icons.emplace(name, renderButtonIcon(kind, sz)).first->second;
    }
  }
  // "name:ruby" is the white icon recoloured ruby.
  auto colon = name.find(':');
  Image img = Image::load(assets + "ui/" + name.substr(0, colon) + ".png");
  if (colon != std::string::npos)
    for (size_t i = 0; i < img.rgba.size(); i += 4) {
      img.rgba[i + 1] = img.rgba[i + 1] * 77 / 255;
      img.rgba[i + 2] = img.rgba[i + 2] * 99 / 255;
    }
  return icons.emplace(name, std::move(img)).first->second;
}

View::Art &View::artFor(const UI &u, const Entry &e, double distance, bool needHero) {
  auto id = u.entryKey(e);
  Art &a = art[id];
  a.used = frameNumber;
  int fw = (int(cardW * focusScale) + 7) & ~7, fh = int(cardH * focusScale);
  if (a.generate) {
    // A generated cover: dark card, large initials, a ruby rule and the name.
    if (loadBudget <= 0) {
      pendingLoads = coversToMake = true;
      return a;
    }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    auto genStart = std::chrono::steady_clock::now();
#endif
    --loadBudget;
    a.generate = false;
    a.cover = Image::blank(fw, fh);
    uint8_t *saved = surface;
    int sw = surfaceW, sh = surfaceH;
    surface = a.cover.rgba.data();
    surfaceW = fw;
    surfaceH = fh;
    rect(0, 0, fw, fh, {28, 28, 31}, 255);
    label(18, 16, initials(e.name), 76, {236, 236, 238}, 255, false);
    rect(18, fh - 74, 40, 4, ruby, 255);
    label(18, fh - 60, e.name, 19, {190, 190, 194}, 255, false, -1, fw - 32);
    surface = saved;
    surfaceW = sw;
    surfaceH = sh;
    a.cover.opaque = true;
    a.cover.touch();
    loader->store(a.generatedPath, a.cover);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    drawProfile.genCover += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - genStart).count();
#endif
  }
  bool wantCover = !a.coverLoaded, wantHero = needHero && !a.heroLoaded;
  if (!wantCover && !wantHero)
    return a;
  ArtLoader::Request r;
  r.key = id;
  r.root = u.model.paths.at("art/");
  r.names = u.artFolders(e);
  r.cache = u.model.paths.at("cache/art/");
  r.title = e.name;
  r.blurAdult = u.blurAdult;
  if (wantCover) {
    r.width = fw;
    r.height = fh;
    if (e.kind != Kind::Folder && !u.cachedAchievements.count(id)) {
      r.achRoot = u.model.paths.at("achievements");
      if (e.kind == Kind::Game && !e.node.archive)
        r.achGameJson = e.node.path() + "/hardrpg-achievements.json";
      Paths pathsCopy = u.model.paths;
      Entry entryCopy = e;
      r.achLoader = [pathsCopy, entryCopy]() -> GameAchievements {
        Entry game;
        if (configurableGame(entryCopy, game))
          return gameAchievements(pathsCopy, game);
        return {};
      };
    }
    loader->want(r, distance);
  }
  if (wantHero) {
    r.achLoader = nullptr;
    r.hero = true;
    r.width = width;
    r.height = height;
    loader->want(r, -1);
  }
  return a;
}

// Takes what the loader finished since the last frame.
void View::receiveArt(const UI &u) {
  ArtLoader::Result r;
  while (loader->take(r)) {
    if (r.achLoaded && !r.cancelled)
      u.cachedAchievements[r.key] = std::move(r.achievements);
    if (r.achOnly)
      continue;
    auto found = art.find(r.key);
    if (found == art.end() || r.cancelled)
      continue;
    Art &a = found->second;
    if (r.shots && r.shot) {
      if (!r.pictures.empty()) {
        a.viewed = std::move(r.pictures[0]);
        a.viewedShot = r.shot;
      }
      continue;
    }
    if (r.shots) {
      a.shotsLoaded = true;
      a.shots = std::move(r.pictures);
      a.hasShots = !a.shots.empty();
      continue;
    }
    if (!r.hero) {
      a.coverLoaded = true;
      a.hasShots = r.hasShots;
      a.generate = r.cover.empty();
      a.generatedPath = r.generatedPath;
      a.info = std::move(r.info);
      if (r.theme.empty())
        u.customThemes.erase(r.key);
      else
        u.customThemes[r.key] = r.theme;
      a.cover = std::move(r.cover);
      a.logo = std::move(r.logo);
      continue;
    }
    a.heroLoaded = true;
    a.hero = std::move(r.background);
    if (a.hero.empty())
      continue;
    // Backgrounds are 2 MB each: keep only the last few.
    heroOrder.erase(std::remove(heroOrder.begin(), heroOrder.end(), r.key), heroOrder.end());
    heroOrder.push_back(r.key);
    for (size_t k = 0; heroOrder.size() > 3 && k < heroOrder.size();) {
      auto old = art.find(heroOrder[k]);
      if (old != art.end() && (&old->second.hero == heroShown || &old->second.hero == heroFading)) {
        ++k;
        continue;
      }
      if (old != art.end()) {
        old->second.hero = Image{};
        old->second.heroLoaded = false;
      }
      heroOrder.erase(heroOrder.begin() + k);
    }
  }
}

// Forgets the games drawn longest ago once there are many; never one on screen.
void View::trimArt() {
  if (art.size() <= 64)
    return;
  std::vector<std::pair<uint64_t, std::string>> old;
  for (auto &kv : art)
    if (kv.second.used != frameNumber && &kv.second.hero != heroShown && &kv.second.hero != heroFading)
      old.push_back({kv.second.used, kv.first});
  std::sort(old.begin(), old.end());
  for (size_t k = 0; k < old.size() && art.size() > 48; ++k) {
    heroOrder.erase(std::remove(heroOrder.begin(), heroOrder.end(), old[k].second), heroOrder.end());
    art.erase(old[k].second);
  }
}

void View::rect(int x, int y, int w, int h, Color c, int alpha, int radius) {
  int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(surfaceW, x + w), y1 = std::min(surfaceH, y + h);
  if (x0 >= x1 || y0 >= y1 || alpha <= 0)
    return;
  const int pr = div255(c[0] * alpha), pg = div255(c[1] * alpha), pb = div255(c[2] * alpha);
  const uint32_t opaquePx = uint32_t(c[0]) | (uint32_t(c[1]) << 8) | (uint32_t(c[2]) << 16) | 0xff000000u;
  const uint32_t alphaPx = uint32_t(pr) | (uint32_t(pg) << 8) | (uint32_t(pb) << 16) | (uint32_t(alpha) << 24);
  auto fillSpan = [&](uint8_t *d, int count) {
    if (alpha >= 255) {
      uint32_t *p = reinterpret_cast<uint32_t *>(d);
      for (int i = 0; i < count; ++i)
        p[i] = opaquePx;
    } else {
      for (int i = 0; i < count; ++i, d += 4) {
        if (d[3] == 0)
          *reinterpret_cast<uint32_t *>(d) = alphaPx;
        else
          over(d, pr, pg, pb, alpha);
      }
    }
  };
  if (radius <= 0) {
    const int span = x1 - x0;
    for (int row = y0; row < y1; ++row)
      fillSpan(&surface[(size_t(row) * surfaceW + x0) * 4], span);
    return;
  }
  const int lx = x + radius, rx = x + w - radius;
  const int ty = y + radius, by = y + h - radius;
  const int midX0 = std::max(x0, lx), midX1 = std::min(x1, rx);
  for (int row = y0; row < y1; ++row) {
    uint8_t *rowPtr = &surface[size_t(row) * surfaceW * 4];
    if (row >= ty && row < by) {
      fillSpan(rowPtr + size_t(x0) * 4, x1 - x0);
      continue;
    }
    const int cy = row < ty ? ty : by - 1;
    const double dy = double(row - cy);
    const double dy2 = dy * dy;
    // Left corner
    const int leftEnd = std::min(x1, lx);
    for (int col = x0; col < leftEnd; ++col) {
      double dx = double(col - lx);
      double cover = std::max(0.0, std::min(1.0, radius + 0.5 - std::sqrt(dx * dx + dy2)));
      int a = int(alpha * cover);
      if (a >= 255)
        *reinterpret_cast<uint32_t *>(rowPtr + size_t(col) * 4) = opaquePx;
      else if (a > 0)
        over(rowPtr + size_t(col) * 4, div255(c[0] * a), div255(c[1] * a), div255(c[2] * a), a);
    }
    // Middle span (no corner math)
    if (midX0 < midX1)
      fillSpan(rowPtr + size_t(midX0) * 4, midX1 - midX0);
    // Right corner
    const int rightStart = std::max(x0, rx);
    for (int col = rightStart; col < x1; ++col) {
      double dx = double(col - (rx - 1));
      double cover = std::max(0.0, std::min(1.0, radius + 0.5 - std::sqrt(dx * dx + dy2)));
      int a = int(alpha * cover);
      if (a >= 255)
        *reinterpret_cast<uint32_t *>(rowPtr + size_t(col) * 4) = opaquePx;
      else if (a > 0)
        over(rowPtr + size_t(col) * 4, div255(c[0] * a), div255(c[1] * a), div255(c[2] * a), a);
    }
  }
}

void View::blit(const Image &img, int x, int y, int alpha) {
  if (img.empty() || img.rgba.size() < size_t(img.width) * img.height * 4)
    return;
  for (int row = std::max(0, -y); row < img.height && y + row < surfaceH; ++row) {
    int start = std::max(0, -x), end = std::min(img.width, surfaceW - x);
    const uint8_t *s = &img.rgba[(size_t(row) * img.width + start) * 4];
    uint8_t *d = &surface[(size_t(y + row) * surfaceW + x + start) * 4];
    for (int col = start; col < end; ++col, s += 4, d += 4) {
      int a = s[3] * alpha / 255;
      if (a)
        over(d, s[0] * alpha / 255, s[1] * alpha / 255, s[2] * alpha / 255, a);
    }
  }
}

void View::blitScaled(const Image &img, double fx, double fy, double fw, double fh, int alpha, int brightness, int radius) {
  if (img.empty() || fw < 1 || fh < 1 || img.rgba.size() < size_t(img.width) * img.height * 4)
    return;
  int x = int(std::lround(fx)), y = int(std::lround(fy)), w = int(std::lround(fw)), h = int(std::lround(fh));
  int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(surfaceW, x + w), y1 = std::min(surfaceH, y + h);
  if (x0 >= x1 || y0 >= y1)
    return;
  int64_t stepX = (int64_t(img.width) << 16) / w, stepY = (int64_t(img.height) << 16) / h;
  int scale = alpha * brightness / 256; // colour multiplier out of 255
  for (int row = y0; row < y1; ++row) {
    int64_t syf = (row - y) * stepY + stepY / 2 - 32768;
    int sy0 = std::max(0, std::min(img.height - 1, int(syf >> 16)));
    int sy1 = std::min(img.height - 1, sy0 + 1);
    int wy = syf < 0 ? 0 : (sy0 == sy1 ? 0 : int((syf & 0xffff) >> 8));
    const uint8_t *src0 = &img.rgba[size_t(sy0) * img.width * 4];
    const uint8_t *src1 = &img.rgba[size_t(sy1) * img.width * 4];
    uint8_t *d = &surface[(size_t(row) * surfaceW + x0) * 4];
    bool cornerRow = radius && (row < y + radius || row >= y + h - radius);
    int64_t sxf = (x0 - x) * stepX + stepX / 2 - 32768;
    for (int col = x0; col < x1; ++col, d += 4, sxf += stepX) {
      int sx0 = std::max(0, std::min(img.width - 1, int(sxf >> 16)));
      int sx1 = std::min(img.width - 1, sx0 + 1);
      int wx = sxf < 0 ? 0 : (sx0 == sx1 ? 0 : int((sxf & 0xffff) >> 8));
      const uint8_t *p00 = src0 + sx0 * 4, *p10 = src0 + sx1 * 4;
      const uint8_t *p01 = src1 + sx0 * 4, *p11 = src1 + sx1 * 4;
      const int w00 = (256 - wx) * (256 - wy), w10 = wx * (256 - wy), w01 = (256 - wx) * wy, w11 = wx * wy;
      int sr = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 32768) >> 16;
      int sg = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 32768) >> 16;
      int sb = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 32768) >> 16;
      int sa = (p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11 + 32768) >> 16;
      int a = sa * alpha / 255, k = scale;
      if (cornerRow && (col < x + radius || col >= x + w - radius)) {
        int cx = col < x + radius ? x + radius : x + w - radius - 1;
        int cy = row < y + radius ? y + radius : y + h - radius - 1;
        double cover = std::max(0.0, std::min(1.0, radius + 0.5 - std::hypot(col - cx, row - cy)));
        a = int(a * cover);
        k = int(k * cover);
      }
      if (a)
        over(d, std::min(255, sr * k / 255), std::min(255, sg * k / 255), std::min(255, sb * k / 255), a);
    }
  }
}

namespace {
uint32_t decode(const std::string &s, size_t &i) {
  unsigned char b = s[i];
  if (b < 128) {
    ++i;
    return b;
  }
  int n = b >= 0xf0 ? 3 : b >= 0xe0 ? 2 : 1;
  uint32_t c = b & (0x3f >> n);
  ++i;
  for (int k = 0; k < n && i < s.size(); ++k, ++i)
    c = (c << 6) | (static_cast<unsigned char>(s[i]) & 63);
  return c;
}
} // namespace

// Button tokens in text: "<cross>" draws the Cross icon, "<l>" an L badge.
namespace {
struct ButtonToken {
  const char *name, *icon, *badge;
};
const ButtonToken buttonTokens[] = {
    {"cross", "btn-cross-26", nullptr},   {"circle", "btn-circle-26", nullptr}, {"square", "btn-square-26", nullptr},
    {"triangle", "btn-triangle-26", nullptr}, {"start", nullptr, "START"},     {"select", nullptr, "SELECT"},
    {"l", nullptr, "L"},                  {"r", nullptr, "R"},                  {"up", nullptr, "\xe2\x86\x91"},
    {"down", nullptr, "\xe2\x86\x93"},   {"left", nullptr, "\xe2\x86\x90"},   {"right", nullptr, "\xe2\x86\x92"},
    {"rs", nullptr, "RS"},
    // A Vita button itself (the game controls pages): never exchanged.
    {"vcross", "btn-cross-26", nullptr}, {"vcircle", "btn-circle-26", nullptr},
};
// The token starting at s[i], or null; len is its length with the brackets.
const ButtonToken *buttonToken(const std::string &s, size_t i, size_t &len) {
  if (s[i] != '<')
    return nullptr;
  auto end = s.find('>', i);
  if (end == std::string::npos || end - i > 10)
    return nullptr;
  for (auto &t : buttonTokens)
    if (s.compare(i + 1, end - i - 1, t.name) == 0 && std::strlen(t.name) == end - i - 1) {
      len = end - i + 1;
      return &t;
    }
  return nullptr;
}
} // namespace

int View::tokenWidth(const void *token, int size) {
  auto &t = *static_cast<const ButtonToken *>(token);
  if (t.icon)
    return size + 6;
  return measure(t.badge, std::max(9, size * 2 / 3)) + 12;
}

void View::drawToken(const void *token, int x, int y, int size, int alpha) {
  auto &t = *static_cast<const ButtonToken *>(token);
  int line = size + size / 5; // about the height of a line of text
  if (t.icon) {
    // "<cross>" is the confirm button and "<circle>" the back button.
    std::string name = t.name[0] == 'v' ? t.name + 1 : t.name;
    if (confirmIsCircle() && (name == "cross" || name == "circle") && t.name[0] != 'v')
      name = name == "cross" ? "circle" : "cross";
    blit(icon("btn-" + name + "@" + std::to_string(size + 2)), x + 1, y + (line - size - 2) / 2, alpha);
    return;
  }
  int small = std::max(9, size * 2 / 3), w = tokenWidth(token, size) - 4, h = small + 8;
  int top = y + (line - h) / 2;
  rect(x + 1, top, w, h, {255, 255, 255}, 90 * alpha / 255, 4);
  rect(x + 2, top + 1, w - 2, h - 2, {12, 12, 14}, alpha, 3);
  label(x + 1 + w / 2, top + 3, t.badge, small, {222, 222, 224}, alpha, false, 0);
}

int View::measure(const std::string &s, int size, bool alt) {
  int pen = 0;
  for (size_t i = 0; i < s.size();) {
    size_t len;
    if (auto *t = buttonToken(s, i, len)) {
      pen += tokenWidth(t, size);
      i += len;
      continue;
    }
    pen += glyph(size, glyphFor(decode(s, i), alt)).advance;
  }
  return pen;
}

void View::label(int x, int y, const std::string &s, int size, Color color, int alpha, bool alt, int align, int maxWidth) {
  /* Japanese and Chinese screens use far more distinct glyphs than the Latin ones; a smaller
   * cache emptied itself mid-screen and redrew every glyph each frame. */
  if (glyphBytes > 6 * 1024 * 1024 || glyphCache.size() > 8192) {
    glyphCache.clear();
    glyphBytes = 0;
  }
  std::string str = s;
  int w = measure(str, size, alt);
  if (maxWidth > 0 && w > maxWidth) {
    // Trim on character/token boundaries in O(N) and add an ellipsis.
    const int ellW = measure("...", size, alt);
    const int budget = maxWidth - ellW;
    int acc = 0;
    size_t cut = 0;
    for (size_t i = 0; i < str.size();) {
      size_t next = i, len;
      int adv = 0;
      if (auto *t = buttonToken(str, i, len)) {
        adv = tokenWidth(t, size);
        next = i + len;
      } else {
        adv = glyph(size, glyphFor(decode(str, next), alt)).advance;
      }
      if (acc + adv > budget)
        break;
      acc += adv;
      cut = next;
      i = next;
    }
    str.resize(cut);
    str += "...";
    w = acc + ellW;
  }
  int asc = ascenderFor(size, alt);
  int pen = align < 0 ? x : align == 0 ? x - w / 2 : x - w;
  int baseline = y + asc;
  for (size_t i = 0; i < str.size();) {
    size_t len;
    if (auto *t = buttonToken(str, i, len)) {
      drawToken(t, pen, y, size, alpha);
      pen += tokenWidth(t, size);
      i += len;
      continue;
    }
    const auto &g = glyph(size, glyphFor(decode(str, i), alt));
    int gx = pen + g.left, gy = baseline - g.top;
    const int r0 = std::max(0, -gy), r1 = std::min(g.height, surfaceH - gy);
    const int c0 = std::max(0, -gx), c1 = std::min(g.width, surfaceW - gx);
    for (int row = r0; row < r1; ++row) {
      const uint8_t *m = &g.mask[size_t(row) * g.width + c0];
      uint8_t *dst = &surface[(size_t(gy + row) * surfaceW + gx + c0) * 4];
      for (int col = c0; col < c1; ++col, ++m, dst += 4) {
        int a = alpha == 255 ? *m : div255(*m * alpha);
        if (!a)
          continue;
        over(dst, div255(color[0] * a), div255(color[1] * a), div255(color[2] * a), a);
      }
    }
    pen += g.advance;
  }
}

// Layers: redraw into a transparent image only when the key changes.
bool View::beginLayer(Layer &layer, const std::string &plainKey, int w, int h) {
  // Button icons in a layer follow the confirm button, so it is part of the key.
  const std::string circleKey = confirmIsCircle() ? plainKey + "\x01O" : std::string();
  const std::string &key = circleKey.empty() ? plainKey : circleKey;
  if (layer.key == key && layer.image.width == w && layer.image.height == h)
    return false;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  ++drawProfile.layersRebuilt;
  const char *lname = &layer == &topLayer ? "top" : &layer == &toolbarLayer ? "tool" : &layer == &captionLayer ? "cap"
                    : &layer == &detailsLayer ? "det" : &layer == &progressLayer ? "prog" : &layer == &buttonsLayer ? "btn"
                    : &layer == &viewerLayer ? "view" : &layer == &hintsLayer ? "hint" : &layer == &panelLayer ? "pan"
                    : &layer == &messageLayer ? "msg" : &layer == &addLayer ? "add" : &layer == &frameLayer ? "frm" : "oth";
  if (!drawProfile.rebuiltNames.empty())
    drawProfile.rebuiltNames += ',';
  drawProfile.rebuiltNames += lname;
#endif
  layer.key = key;
  if (layer.image.width != w || layer.image.height != h)
    layer.image = Image::blank(w, h);
  else
    std::memset(layer.image.rgba.data(), 0, layer.image.rgba.size());
  layer.image.linear = false;
  layer.image.touch();
  surface = layer.image.rgba.data();
  surfaceW = w;
  surfaceH = h;
  return true;
}
void View::endLayer() {
  surface = pixels.data();
  surfaceW = width;
  surfaceH = height;
}

void View::dropArt() {
  art.clear();
  heroOrder.clear();
  heroShown = heroFading = nullptr;
  heroKey.clear();
  heroFade.stop();
  loader.reset();
}

void View::buildHome(const UI &u) {
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile = DrawProfile{};
  auto profMark = [] { return std::chrono::steady_clock::now(); };
  auto profMs = [](std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
  };
  auto t0 = profMark();
#endif
  scene.clear();
  ++frameNumber;
  marqueeMoving = false;
  // The list view draws no pictures: none are kept, and nothing loads them.
  const bool simple = u.home.list();
  if (simple) {
    if (loader || !art.empty())
      dropArt();
  } else {
    if (!loader)
      loader.reset(new ArtLoader);
    loader->beginFrame();
    receiveArt(u);
  }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.receiveArt = profMs(t0);
#endif
  // The blur preference changed: load every picture again.
  if (!simple && blurShown != u.blurAdult) {
    blurShown = u.blurAdult;
    for (auto &kv : art)
      u.artUpdated.push_back(kv.first);
  }
  // Downloaded art: forget what was decoded so the new pictures load. The
  // list keeps the names for when another view is shown.
  for (auto &k : simple ? std::vector<std::string>{} : u.artUpdated) {
    auto found = art.find(k);
    if (found != art.end()) {
      if (&found->second.hero == heroShown || &found->second.hero == heroFading) {
        heroShown = heroFading = nullptr;
        heroKey.clear();
      }
      heroOrder.erase(std::remove(heroOrder.begin(), heroOrder.end(), k), heroOrder.end());
      art.erase(found);
    }
    loader->rescan(k);
  }
  if (!simple)
    u.artUpdated.clear();
  loadBudget = 1;
  pendingLoads = coversToMake = false;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  auto tList = profMark();
#endif
  auto list = u.homeList();
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.homeList = profMs(tList);
#endif
  int count = int(list.size());
  int target = std::min(u.home.target, count);
  const Entry *current = target < count ? &u.model.list[list[target]] : nullptr;
  bool settled = std::fabs(u.home.position - u.home.target) < 0.05 && !u.home.dragging;
  double details = u.home.list() ? 0 : u.home.detailsAmount, side = u.home.sideAmount;
  auto quad = [&](const Image *img, double x, double y, double w, double h, double alpha = 1, double bright = 1, double radius = 0) {
    Quad q;
    q.image = img;
    q.x = float(x), q.y = float(y), q.w = float(w), q.h = float(h);
    q.alpha = float(alpha), q.bright = float(bright), q.radius = float(radius);
    scene.push_back(q);
    return &scene.back();
  };
  auto solid = [&](Color c, double x, double y, double w, double h, double alpha, double radius = 0) {
    auto *q = quad(nullptr, x, y, w, h, alpha, 1, radius);
    q->color = c;
    return q;
  };
  auto layerQuad = [&](const Layer &l, double x, double y, double alpha = 1) {
    if (!l.image.empty() && alpha > 0.004)
      quad(&l.image, x, y, l.image.width, l.image.height, alpha);
  };

  ensureStrips();

#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  auto tHero = profMark();
#endif
  // Background: the focused game's art, swapped only once the carousel settles.
  // On the GPU path, the entire background stack (ink, hero crossfade, glow,
  // vertical/horizontal scrims, grid dim, and top/bottom ruby tints) renders in
  // one opaque full-screen pass with GL_BLEND off.
  size_t inkAt = scene.size();
  if (!gpu)
    solid(ink, 0, 0, width, height, 1);
  bool showHero = u.home.view == Home::Carousel || (u.home.grid() && u.home.details);
  std::string wantHero = !showHero || !current ? "" : u.entryKey(*current);
  if (!simple && settled && wantHero != heroKey) {
    const Image *next = nullptr;
    bool ready = true;
    if (!wantHero.empty()) {
      auto &a = artFor(u, *current, 0, true);
      ready = a.heroLoaded;
      next = a.hero.empty() ? nullptr : &a.hero;
    }
    if (!ready)
      pendingLoads = true;
    if (ready) {
      heroFading = heroShown;
      heroShown = next;
      heroKey = wantHero;
      heroFade.begin();
    }
  }
  double fade = heroFade.step(std::chrono::steady_clock::now());
  if (fade >= 1)
    heroFading = nullptr;
  if (gpu) {
    homeBg.active = true;
    homeBg.hero0 = heroFading;
    homeBg.hero1 = heroShown;
    homeBg.fade = float(fade);
    homeBg.glowAlpha = (!heroFading && (!heroShown || fade < 1)) ? float(1 - (heroShown ? fade : 0)) : 0.0f;
    if (u.home.grid()) {
      homeBg.gridDim = float(0.82 * (1 - details));
      homeBg.scrimH = details > 0.004 ? float(details) : 0.0f;
      homeBg.scrimV = 0.0f;
    } else if (simple) {
      homeBg.scrimV = homeBg.scrimH = homeBg.gridDim = 0.0f;
    } else {
      homeBg.scrimV = float(1 - details);
      homeBg.scrimH = float(details);
      homeBg.gridDim = 0.0f;
    }
    homeBg.tint = true;
  } else {
    // Under an opaque background shown in full the plain colour is never seen.
    if (!heroFading && heroShown && fade >= 1 && opaque(heroShown))
      scene[inkAt].alpha = 0;
    if (heroFading)
      quad(heroFading, 0, 0, width, height, 1);
    else if (!heroShown || fade < 1)
      quad(&glow, 0, 0, width, height * 0.75, 1 - (heroShown ? fade : 0));
    if (heroShown)
      quad(heroShown, 0, 0, width, height, fade);
    if (u.home.grid()) {
      solid(ink, 0, 0, width, height, 0.82 * (1 - details));
      if (details > 0.004)
        quad(&scrimH, 0, 0, width, height, details);
    } else if (simple) {
      // Nothing: the plain colour and the glow are the whole background.
    } else {
      quad(&scrimV, 0, 0, width, height, 1 - details);
      quad(&scrimH, 0, 0, width, height, details);
    }
    quad(&tintTop, 0, 0, width, 70, 1);
    quad(&tintBottom, 0, height - 56, width, 56, 1);
  }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.hero = profMs(tHero);
  auto tCards = profMark();
#endif

  if (simple) {
    buildList(u, list, target);
  } else if (!u.home.grid()) {
    // Carousel: farther cards first so nearer ones overlap them.
    std::vector<std::pair<double, int>> order;
    for (int i = std::max(0, int(std::floor(u.home.position)) - 4); i <= std::min(count, int(std::ceil(u.home.position)) + 4); ++i)
      order.push_back({std::fabs(i - u.home.position), i});
    std::sort(order.rbegin(), order.rend());
    for (auto &o : order) {
      int i = o.second;
      auto r = card(i, u.home.position, details, side);
      if (r.x > width || r.x + r.w < 0)
        continue;
      if (u.home.panel == Home::Filter && r.x >= panelX && r.y >= panelY && r.y + r.h <= hintsY)
        continue;
      // In details the cards right of the focused one fade away under the panel.
      double alpha = details > 0 && i > u.home.position + 0.5 ? 1 - details : 1;
      if (alpha <= 0.004)
        continue;
      if (i == count) {
        if (beginLayer(addLayer, std::string("add|") + languageCode(language()), 216, 120)) {
          addLayer.image.linear = true;
          rect(81, 0, 54, 54, white, 26, 27);
          blit(icon("plus-31"), 93, 12);
          label(108, 70, tr("Add games"), 17, {207, 207, 211}, 255, false, 0, 210);
          endLayer();
        }
        solid(white, r.x, r.y, r.w, r.h, 0.05 * alpha, 8);
        double k = r.w / 216.0;
        quad(&addLayer.image, r.x, r.y + r.h / 2 - 40 * k, 216 * k, 120 * k, alpha);
        continue;
      }
      auto &a = artFor(u, u.model.list[list[i]], o.first);
      solid({0, 0, 0}, r.x + 4, r.y + r.h - 4, r.w - 8, 10, 0.28 * alpha, 5);
      if (a.cover.empty())
        solid({28, 28, 31}, r.x, r.y, r.w, r.h, alpha, 8);
      else
        quad(&a.cover, r.x, r.y, r.w, r.h, alpha, 0.78 + 0.22 * r.nearness, 8);
    }
    // The ruby mark under the focused card, and the caption.
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    drawProfile.cards = profMs(tCards);
    auto tCap = profMark();
#endif
    if (details < 1) {
      auto r = card(target, u.home.position, details, side);
      double fadeOut = 1 - details;
      solid(ruby, r.x + r.w / 2 - 22, r.y + r.h + 7, 44, 3, fadeOut, 1);
      std::string title = current ? current->name : tr("Add games");
      bool fav = current && u.favourites.count(u.entryKey(*current));
      std::string sub = tr("Scan a folder on your memory card");
      if (current) {
        auto a = u.activity.find(u.entryKey(*current));
        sub = current->kind == Kind::Folder ? tr("Collection")
              : comingSoon(current->version) ? trf("RPG Maker {}: support is coming soon", {engineName(current->version)})
                                             : playtime(a == u.activity.end() ? 0 : a->second.seconds);
      }
      int maxW = side > 0.5 ? 440 : 860;
      // Cache recent captions (up to 24) so scrolling back and forth costs zero
      // CPU rasterization and zero GPU texture uploads.
      std::string key = title + "|" + sub + "|" + std::to_string(fav) + "|" + std::to_string(maxW);
      auto &ce = captionCache[key];
      ce.used = frameNumber;
      if (ce.image.empty()) {
        int tw = std::min(maxW, measure(title, 30, true)) + (fav ? 26 : 0);
        int lw = (std::max(tw, measure(sub, 15)) + 11) & ~7;
        Layer tmp;
        beginLayer(tmp, key, lw, 62);
        int tx = (lw - tw) / 2;
        if (fav)
          blitScaled(icon("star-24:ruby"), tx, 5, 21, 21);
        label(tx + (fav ? 26 : 0) + 1, 2, title, 30, {0, 0, 0}, 170, true, -1, maxW);
        label(tx + (fav ? 26 : 0), 0, title, 30, white, 255, true, -1, maxW);
        label(lw / 2, 37, sub, 15, muted, 255, false, 0);
        endLayer();
        ce.image = std::move(tmp.image);
        if (captionCache.size() > 24) {
          auto oldest = captionCache.begin();
          for (auto it = captionCache.begin(); it != captionCache.end(); ++it)
            if (it->first != key && it->second.used < oldest->second.used)
              oldest = it;
          if (oldest->first != key)
            captionCache.erase(oldest);
        }
      }
      double cx = 480 + (sideShelfX - 480) * side;
      if (!ce.image.empty() && fadeOut > 0.004)
        quad(&ce.image, std::floor(cx - ce.image.width / 2.0 + 0.5), captionY, ce.image.width, ce.image.height, fadeOut);
    }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    drawProfile.caption = profMs(tCap);
#endif
  } else {
    // Grid: five columns; unselected cards sit back, the selected card rises
    // above its neighbours with deep 3D shadows and a luminous highlight rim.
    int maxScroll = u.gridMaxScroll(count);
    u.gridScroll = std::max(0, std::min(u.gridScroll, maxScroll));
    const int clipTop = barY + barH, clipBottom = hintsY - 4;
    const double gridAlpha = 1.0 - details;
    auto drawCard = [&](int i, bool sel) {
      int x = gridX + (i % gridCols) * (cardW + gridGapX), y = gridTop + (i / gridCols) * gridRowH - u.gridScroll;
      if (!sel && (gridAlpha <= 0.004 || y + cardH + gridLabel < clipTop || y > clipBottom))
        return;
      if (sel && details <= 0.004 && (y + cardH + gridLabel + 24 < clipTop || y - 36 > clipBottom))
        return;
      double lift = sel ? u.home.gridLift : 0.0;
      double grow = 1.0 + 0.15 * lift;
      double liftY = 10.0 * lift;
      double w = cardW * grow, h = cardH * grow;
      double gx = x - (w - cardW) / 2.0, gy = y - (h - cardH) / 2.0 - liftY;
      double cardAlpha = sel ? 1.0 : gridAlpha;
      if (sel && details > 0.001) {
        auto dr = card(0, 0, 1.0, 0);
        gx += (dr.x - gx) * details;
        gy += (dr.y - gy) * details;
        w += (dr.w - w) * details;
        h += (dr.h - h) * details;
      }
      size_t first = scene.size();
      if (sel) {
        // Layered 3D cast shadows expanding downward as the card lifts off the grid.
        double sFade = lift * (1.0 - details);
        if (sFade > 0.004) {
          solid({0, 0, 0}, gx - 12 * lift, gy + 18 * lift, w + 24 * lift, h + 14 * lift, 0.28 * sFade, 18);
          solid({0, 0, 0}, gx - 5 * lift, gy + 13 * lift, w + 10 * lift, h + 8 * lift, 0.44 * sFade, 13);
          solid({0, 0, 0}, gx + 2, gy + 8 * lift, w - 4, h + 4 * lift, 0.36 * sFade, 10);
          // Luminous ruby elevation glow + crisp highlight frame.
          solid(ruby, gx - 5, gy - 5, w + 10, h + 10, 0.26 * sFade, 13);
          solid(rubyHi, gx - 2.5, gy - 2.5, w + 5, h + 5, 0.94 * sFade, 10);
        }
        if (details > 0.004)
          solid({0, 0, 0}, gx + 4, gy + h - 4, w - 8, 10, 0.28 * details, 5);
      } else {
        solid({0, 0, 0}, gx + 3, gy + h - 3, w - 6, 8, 0.24 * cardAlpha, 5);
      }
      if (i == count) {
        if (beginLayer(addLayer, std::string("add|") + languageCode(language()), 216, 120)) {
          addLayer.image.linear = true;
          rect(81, 0, 54, 54, white, 26, 27);
          blit(icon("plus-31"), 93, 12);
          label(108, 70, tr("Add games"), 17, {207, 207, 211}, 255, false, 0, 210);
          endLayer();
        }
        solid(white, gx, gy, w, h, (sel ? 0.11 : 0.05) * cardAlpha, 8);
        double k = w / 216.0;
        quad(&addLayer.image, gx, gy + h / 2 - 40 * k, 216 * k, 120 * k, cardAlpha);
      } else {
        auto &e = u.model.list[list[i]];
        auto &a = artFor(u, e, std::abs(i - target));
        if (a.cover.empty())
          solid({28, 28, 31}, gx, gy, w, h, cardAlpha, 8);
        else
          quad(&a.cover, gx, gy, w, h, cardAlpha, sel ? 1.0 : 0.72, 8);
        if (sel && lift * (1.0 - details) > 0.01)
          solid(white, gx + 6, gy + 1, w - 12, 2, 0.34 * lift * (1.0 - details), 1);
        // Each name is a small cached label, built lazily for the variant shown
        // (selected or unselected), cutting newly-scrolled grid row work in half.
        if (gridAlpha > 0.01) {
          bool fav = u.favourites.count(u.entryKey(e));
          std::string key = e.name + "|" + std::to_string(fav);
          if (a.labelKey != key) {
            a.labelKey = key;
            a.labelReady = a.labelSelectedReady = false;
          }
          bool &ready = sel ? a.labelSelectedReady : a.labelReady;
          if (!ready) {
            ready = true;
            Layer l;
            beginLayer(l, key, (cardW + 7) & ~7, gridLabel + 6);
            if (fav)
              blitScaled(icon("star-24:ruby"), 0, 3, 13, 13);
            label(fav ? 16 : 0, 2, e.name, 13, sel ? white : muted, 255, sel, -1, cardW - (fav ? 16 : 0));
            endLayer();
            (sel ? a.labelSelected : a.label) = std::move(l.image);
          }
          const Image &lbl = sel ? a.labelSelected : a.label;
          double ly = sel ? gy + h + 5 : double(y + cardH + 4);
          double lx = sel ? gx + (w - cardW) / 2.0 : double(x);
          quad(&lbl, lx, ly, lbl.width, lbl.height, gridAlpha);
          if (sel)
            solid(ruby, lx, ly + gridLabel + 2, 34, 2, gridAlpha);
        }
      }
      if (!(sel && details > 0.01))
        for (size_t k = first; k < scene.size(); ++k) {
          scene[k].clipTop = clipTop;
          scene[k].clipBottom = clipBottom;
        }
    };
    for (int i = 0; i <= count; ++i)
      if (i != target)
        drawCard(i, false);
    if (maxScroll > 0 && gridAlpha > 0.01) {
      double trackH = clipBottom - clipTop - 16;
      double totalH = (count / gridCols + 1) * gridRowH + 16;
      double thumbH = std::max(28.0, trackH * (hintsY - gridTop) / std::max(1.0, totalH));
      double thumbY = clipTop + 8 + (trackH - thumbH) * u.gridScroll / std::max(1, maxScroll);
      solid(white, width - 14, clipTop + 8, 3, trackH, 0.09 * gridAlpha, 1);
      solid(white, width - 14, thumbY, 3, thumbH, 0.45 * gridAlpha, 1);
    }
    if (target >= 0 && target <= count)
      drawCard(target, true);
  }

  // Details panel, sliding in from the right over the darkened art.
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  if (simple || u.home.grid())
    drawProfile.cards = profMs(tCards);
  auto tDet = profMark();
#endif
  if (details > 0.01 && current) {
    auto &a = artFor(u, *current, 0);
    // Screenshots, four across along the bottom of the panel.
    if (!a.shotsLoaded) {
      ArtLoader::Request r;
      r.key = u.entryKey(*current);
      r.shots = true;
      r.root = u.model.paths.at("art/");
      r.names = u.artFolders(*current);
      r.cache = u.model.paths.at("cache/art/");
      r.width = shotW;
      r.height = shotH;
      r.blurAdult = u.blurAdult;
      loader->want(r, -1);
    }
    auto act = u.activity.find(u.entryKey(*current));
    Activity stat = act == u.activity.end() ? Activity{} : act->second;
    bool fav = u.favourites.count(u.entryKey(*current));
    const int64_t bytes = u.gameSize(*current).total();
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    auto tAch = profMark();
#endif
    const auto &progress = u.detailsAchievements(*current, !loader);
    if (loader && !u.cachedAchievements.count(u.entryKey(*current))) {
      ArtLoader::Request r;
      r.key = u.entryKey(*current);
      r.achOnly = true;
      r.achRoot = u.model.paths.at("achievements");
      if (current->kind == Kind::Game && !current->node.archive)
        r.achGameJson = current->node.path() + "/hardrpg-achievements.json";
      Paths pathsCopy = u.model.paths;
      Entry entryCopy = *current;
      r.achLoader = [pathsCopy, entryCopy]() -> GameAchievements {
        Entry game;
        if (configurableGame(entryCopy, game))
          return gameAchievements(pathsCopy, game);
        return {};
      };
      loader->want(r, -2);
    }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    drawProfile.detailsAch = profMs(tAch);
#endif
    const bool hasShots = !a.shots.empty() || a.hasShots;
    const int progressTop = progressY(hasShots);
    const int detH = std::max(1, (progress.available ? progressTop - 6 : !hasShots ? detailsBottom : shotY - 12) - detailsY);
    std::string key = u.entryKey(*current) + "|" + std::to_string(fav) + "|" + std::to_string(stat.seconds) + "|" +
                      std::to_string(stat.last) + "|" + std::to_string(bytes) + "|" + std::to_string(a.logo.id) + "|" + a.info + "|" +
                      std::to_string(int(hasShots)) + "|" + std::to_string(progress.available) + "|" + languageCode(language());
    if (beginLayer(detailsLayer, key, width - detailsX - 16, detH)) {
      int w = width - detailsX - 40;
      // Facts downloaded with the artwork, blended from several sources.
      std::string released, developer, publisher, genres, description, sources, heading = current->name;
      if (!a.info.empty())
        try {
          auto info = json5pp::parse(a.info);
          auto text = [&](const char *name) {
            auto &o = info.as_object();
            auto it = o.find(name);
            return it != o.end() && it->second.is_string() ? it->second.as_string() : std::string();
          };
          released = text("released");
          developer = text("developer");
          publisher = text("publisher");
          genres = text("genres");
          description = text("description");
          sources = text("sources");
          // A DLsite work found by its product code: its own title, in
          // Japanese when the launcher is, otherwise in English.
          auto ja = text("titleJa"), en = text("titleEn");
          auto title = language() == Japanese ? (ja.empty() ? en : ja) : (en.empty() ? ja : en);
          if (!title.empty())
            heading = title;
        } catch (...) {
        }
      int y = 0;
      if (!a.logo.empty()) {
        blit(a.logo, 0, y);
        y += a.logo.height + 8;
      } else {
        label(0, y, heading, 40, white, 255, true, -1, w);
        y += 52;
      }
      // Engine, year and studio on one line, then genres.
      std::string line = current->version == formatPC98 ? std::string(engineName(current->version))
                                                         : std::string("RPG Maker ") + engineName(current->version);
      for (auto *part : {&released, &developer})
        if (!part->empty())
          line += "  \xc2\xb7  " + *part;
      label(0, y, line, 15, muted, 255, false, -1, w - (fav ? 110 : 0));
      if (fav) {
        int fx = std::min(w - 110, measure(line, 15)) + 16;
        blitScaled(icon("star-24:ruby"), fx, y + 1, 16, 16);
        label(fx + 20, y, tr("Favourite"), 15, rubyHi);
      }
      y += 22;
      std::string credits = genres;
      if (!publisher.empty() && publisher != developer)
        credits += (credits.empty() ? "" : "  \xc2\xb7  ") + trf("Published by {}", {publisher});
      if (!credits.empty()) {
        label(0, y, credits, 13, faint, 255, false, -1, w);
        y += 20;
      }
      y += 12;
      struct Fact {
        std::string value, name;
      } facts[] = {{playtime(stat.seconds, false), tr("Play time")},
                   {lastPlayed(stat.last), tr("Last played")},
                   {current->kind == Kind::Zip ? "ZIP" : tr(current->kind == Kind::Folder ? "Collection" : "Folder"), tr("Source")},
                   // The engine is named above; its place shows the size once known.
                   bytes >= 0 ? Fact{sizeText(bytes), tr("Size")} : Fact{engineName(current->version), tr("Engine")}};
      int fx = 0;
      for (auto &f : facts) {
        label(fx, y, f.value, 23, white, 255, true);
        label(fx, y + 29, f.name, 12, faint);
        fx += std::max(110, measure(f.value, 23, true) + 34);
      }
      y += 58;
      // The folder line sits above the screenshots, or at the bottom.
      int by = (progress.available ? progressTop - 6 : !hasShots ? detailsBottom : shotY - 12) - detailsY;
      if (!description.empty()) {
        auto lines = wrap(description, 15, w);
        int room = std::max(0, (by - 28 - y) / 20);
        for (int i = 0; i < int(lines.size()) && i < room; ++i) {
          auto text = lines[i];
          if (i == room - 1 && i + 1 < int(lines.size()))
            text += "...";
          label(0, y + i * 20, text, 15, {208, 208, 212}, 255, false, -1, w);
        }
      }
      label(0, by - 20, sources.empty() ? current->node.path() : current->node.path() + "  \xc2\xb7  " + trf("details from {}", {sources}), 12, faint,
            255, false, -1, w);
      endLayer();
    }
    layerQuad(detailsLayer, std::floor(detailsX + (1 - details) * 24 + 0.5), detailsY, details);
    if (progress.available) {
      const auto earned = std::to_string(progress.earned);
      const auto total = std::to_string(progress.total);
      const auto percent = std::to_string(progress.percent());
      std::string progressKey = earned + "|" + total + "|" + languageCode(language());
      const int x = detailsX + int((1 - details) * 24);
      if (beginLayer(progressLayer, progressKey, progressW, progressH)) {
        rect(0, 0, progressW, progressH, {31, 31, 37}, 255, 6);
        const int y = progress.total ? 6 : 12;
        label(14, y, tr("Achievements"), 19, white);
        const auto summary = progress.total ? earned + "/" + total + "  \xc2\xb7  " + percent + "%"
                                            : trf("{} unlocked", {earned});
        label(progressW - 34, y + 1, summary, 17, white, 255, false, 1);
        label(progressW - 13, y - 1, "\xe2\x80\xba", 21, white, 255, false, 1);
        if (progress.total) {
          const int barW = progressW - 28;
          rect(14, 35, barW, 4, {72, 72, 79}, 255, 2);
          const int fill = int(barW * progress.earned / progress.total);
          if (fill > 0)
            rect(14, 35, fill, 4, rubyHi, 255, 2);
        }
        endLayer();
      }
      layerQuad(progressLayer, x, progressTop, details);
      // Focused: the launcher's selection look, a faint ruby tint over it.
      if (u.home.achievementFocus)
        solid(ruby, x, progressTop, progressW, progressH, 0.3 * details, 6);
    }
    // Play and Options, under the cover.
    if (beginLayer(buttonsLayer, std::string("buttons|") + languageCode(language()), optionsX + optionsW - playX, buttonH)) {
      int ox = optionsX - playX, iy = (buttonH - 30) / 2;
      rect(0, 0, playW, buttonH, ruby, 255, 7);
      blit(icon(confirmGlyph("btn-cross@30")), 12, iy);
      label(50, (buttonH - 22) / 2, tr("Play"), 20, white, 255, false, -1, playW - 56);
      rect(ox, 0, optionsW, buttonH, white, 31, 7);
      blit(icon("btn-triangle@30"), ox + 12, iy);
      label(ox + 50, (buttonH - 22) / 2, tr("Options"), 20, white, 255, false, -1, optionsW - 56);
      endLayer();
    }
    layerQuad(buttonsLayer, playX, std::floor(playY + (1 - details) * 16 + 0.5), details);
    // The screenshots; the focused one is ringed. Each opens full screen.
    u.shotsShown = int(std::min<size_t>(4, a.shots.size()));
    for (int i = 0; i < u.shotsShown; ++i) {
      int sx = detailsX + int((1 - details) * 24) + i * (shotW + shotGap);
      u.shotHit[i][0] = sx, u.shotHit[i][1] = shotY, u.shotHit[i][2] = shotW, u.shotHit[i][3] = shotH;
      if (u.home.shotFocus == i)
        solid(ruby, sx - 3, shotY - 3, shotW + 6, shotH + 6, details, 6);
      Quad q;
      q.image = &a.shots[size_t(i)];
      q.x = float(sx);
      q.y = float(shotY);
      q.w = float(shotW), q.h = float(shotH), q.alpha = float(details), q.radius = 4;
      scene.push_back(q);
    }
  } else
    u.shotsShown = 0;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.details = profMs(tDet);
  auto tTool = profMark();
#endif

  // Top bar: brand on the left; About, clock, battery and settings on the right.
  topBar(u, u.home.zone == Home::Top ? u.home.topFocus : -1);

  // Toolbar: view switch and Add games on the left, engine tabs centred,
  // search and filter on the right.
  if (details < 0.99) {
    auto tabs = u.engineTabs();
    bool filtered = u.home.hiddenEngines || u.home.favouritesOnly || u.home.unplayedOnly || u.home.sort != Home::Recent || u.home.direction != 1;
    auto bar = [&](int item) { return u.home.zone == Home::Toolbar && u.home.toolbarFocus == item; };
    const double barAlpha = 1 - details;
    // Draw toolbar focus pills and active-filter dot as GPU quads so moving
    // focus or toggling filters never rebuilds/re-uploads the 960x50 toolbar.
    if (bar(0))
      solid(white, viewX, barY, barIcon, barH, (40.0 / 255.0) * barAlpha, 25);
    solid(white, addX, barY, addW, barH, ((bar(1) ? 56.0 : 28.0) / 255.0) * barAlpha, 25);
    if (bar(2))
      solid(white, searchX, barY, barIcon, barH, (40.0 / 255.0) * barAlpha, 25);
    if (bar(3) || u.home.panel == Home::Filter)
      solid(white, filterX, barY, barIcon, barH, (40.0 / 255.0) * barAlpha, 25);
    std::string key = std::string(languageCode(language())) + "|" + std::to_string(u.home.view) + "|" + std::to_string(u.engineFilter);
    for (int t : tabs)
      key += "," + std::to_string(t);
    if (beginLayer(toolbarLayer, key, width, barH)) {
      // The view the button switches to: carousel, grid, list, round again.
      static const char *const nextIcon[] = {"view-grid-31", "view-list-31", "view-carousel-31"};
      blit(icon(nextIcon[u.home.view]), viewX + 10, 10);
      blit(icon("plus-31"), addX + 13, 10);
      // The button holds "Add games"; a language too long for it says "Add".
      std::string addText = tr("Add games");
      if (measure(addText, 19) > addW - 58)
        addText = tr("Add");
      label(addX + 51, 14, addText, 19, {238, 238, 240}, 255, false, -1, addW - 58);
      // Tabs size to their names and sit between Add games and search. When
      // more engines exist than fit, a window of them slides to keep the
      // selected one in view, with a fade at the cut edge.
      const int left = addX + addW + 40, right = searchX - 40;
      std::vector<int> widths;
      size_t selected = 0;
      for (size_t i = 0; i < tabs.size(); ++i) {
        widths.push_back(measure(engineTab(tabs[i]), 23, true) + tabPad);
        if (tabs[i] == u.engineFilter)
          selected = i;
      }
      size_t first = 0, last = tabs.size();
      auto span = [&](size_t a, size_t b) {
        int w = 0;
        for (size_t i = a; i < b; ++i)
          w += widths[i];
        return w;
      };
      while (span(first, last) > right - left) {
        // Drop from whichever end is farther from the selected tab.
        if (selected - first > last - 1 - selected)
          ++first;
        else
          --last;
      }
      int total = span(first, last);
      int x = (left + right) / 2 - total / 2;
      u.tabHit.clear();
      label(x - 24, 16, "L", 13, faint);
      for (size_t i = first; i < last; ++i) {
        bool on = tabs[i] == u.engineFilter;
        if (on)
          rect(x + 3, 5, widths[i] - 6, tabH, white, 33, 20);
        label(x + widths[i] / 2, 10, engineTab(tabs[i]), 23, on ? white : muted, 255, true, 0);
        u.tabHit.push_back({x, widths[i], tabs[i]});
        x += widths[i];
      }
      if (first > 0)
        label(x - total - 40, 12, "\xe2\x80\xb9", 19, muted);
      if (last < tabs.size())
        label(x + 30, 12, "\xe2\x80\xba", 19, muted);
      label(x + 13, 16, "R", 13, faint);
      blit(icon("search-31"), searchX + 10, 10);
      blit(icon("filter-31"), filterX + 10, 10);
      endLayer();
    } else {
      // Keep touch in step with the drawn tabs.
      if (u.tabHit.empty())
        toolbarLayer.key.clear();
    }
    layerQuad(toolbarLayer, 0, barY, barAlpha);
    if (filtered)
      solid(rubyHi, filterX + 35, barY + 8, 9, 9, barAlpha, 4);
  }

  if (u.showFrameTime) {
    if (beginLayer(frameLayer, u.frameText, 420, 22)) {
      rect(0, 0, 420, 22, {0, 0, 0}, 160, 6);
      label(8, 3, u.frameText.empty() ? tr("Measuring...") : u.frameText, 13, {120, 230, 160});
      endLayer();
    }
    layerQuad(frameLayer, 270, 20);
  }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.toolbar = profMs(tTool);
  auto tPan = profMark();
#endif
  homePanels(u, list);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.panels = profMs(tPan);
#endif
  // A screenshot full screen over everything but the hints.
  if (u.home.viewing >= 0 && current) {
    auto &a = artFor(u, *current, 0);
    int n = u.home.viewing + 1;
    if (a.viewedShot != n) {
      ArtLoader::Request r;
      r.key = u.entryKey(*current);
      r.shots = true;
      r.shot = n;
      r.root = u.model.paths.at("art/");
      r.names = u.artFolders(*current);
      r.cache = u.model.paths.at("cache/art/");
      r.width = width - 40;
      r.height = hintsY - 24;
      r.blurAdult = u.blurAdult;
      loader->want(r, -2);
    }
    solid({0, 0, 0}, 0, 0, width, height, 0.97);
    if (a.viewedShot == n && !a.viewed.empty()) {
      double w = a.viewed.width, h = a.viewed.height;
      quad(&a.viewed, (width - w) / 2, (hintsY - h) / 2, w, h, 1, 1, 6);
    }
    // Arrows at the sides when there is more than one.
    if (u.shotsShown > 1) {
      if (beginLayer(viewerLayer, "viewer-arrows", width, 60)) {
        label(30, 10, "<", 40, white, 200, true, 0);
        label(width - 30, 10, ">", 40, white, 200, true, 0);
        endLayer();
      }
      layerQuad(viewerLayer, 0, hintsY / 2 - 30);
    }
  }
  quad(&band, 0, hintsY - 4, width, height - (hintsY - 4), 1);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  auto tHints = profMark();
#endif
  homeHints(u, list);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  drawProfile.hints = profMs(tHints);
#endif

  if (!u.message.empty()) {
    if (beginLayer(messageLayer, u.message, width, 40)) {
      int w = std::min(880, measure(u.message, 15) + 34);
      rect(480 - w / 2, 0, w, 36, {22, 22, 24}, 245, 18);
      label(480, 9, u.message, 15, {230, 230, 232}, 255, false, 0, 860);
      endLayer();
    }
    layerQuad(messageLayer, 0, 116);
  }
  if (!u.launchingName.empty()) {
    solid({0, 0, 0}, 0, 0, width, height, 0.8);
    if (beginLayer(messageLayer, "launch|" + u.launchingName + "|" + u.preparationLabel, width, 90)) {
      label(480, 0, trf("Starting {}", {u.launchingName}), 28, white, 255, true, 0, 900);
      label(480, 44, u.preparationLabel.empty() ? tr("Loading") : u.preparationLabel, 16, muted, 255, false, 0, 900);
      endLayer();
    }
    layerQuad(messageLayer, 0, 232);
    if (u.preparationFraction >= 0) {
      solid(white, 280, 318, 400, 6, 0.14, 3);
      solid(ruby, 280, 318, 400 * std::min(1.0, u.preparationFraction), 6, 1, 3);
    }
  }
  if (loader) {
    pendingLoads = pendingLoads || loader->busy();
    trimArt();
  }
}

// The selected name slides left after a second, holds at its end, then goes
// back; three times, then it rests cut, so an idle screen stops redrawing.
// Only the quad moves: the whole name is drawn once. Returns false while the
// cut name is shown instead.
template <class AddQuad>
bool View::marquee(const std::string &id, const std::string &name, int maxW, int x, double y, int h, AddQuad &&quad) {
  const double delay = 1.0, speed = 45, hold = 1.5, rest = 0.8;
  auto now = std::chrono::steady_clock::now();
  // Selected again (or anew): it starts over.
  if (marqueeId != id || marqueeFrame + 1 != frameNumber) {
    marqueeId = id;
    marqueeStart = now;
  }
  marqueeFrame = frameNumber;
  std::string key = name + "|" + languageCode(language());
  if (marqueeLayer.key != key) {
    int full = std::min(2040, measure(name, 19));
    beginLayer(marqueeLayer, key, full + 4, h);
    label(0, 2, name, 19, white, 255, false, -1, full + 4);
    endLayer();
  }
  double travel = std::max(0, marqueeLayer.image.width - 4 - maxW);
  double cycle = delay + travel / speed + hold + rest;
  double t = std::chrono::duration<double>(now - marqueeStart).count();
  marqueeMoving = t < 3 * cycle;
  if (!marqueeMoving)
    return false;
  t = std::fmod(t, cycle);
  if (t < delay || t >= cycle - rest)
    return false;
  double offset = std::min(travel, (t - delay) * speed);
  auto *q = quad(&marqueeLayer.image, x - offset, y, marqueeLayer.image.width, h, 1, 1);
  q->clipLeft = x;
  q->clipRight = x + maxW;
  return true;
}

void View::buildList(const UI &u, const std::vector<size_t> &list, int target) {
  // Rows are quads: moving the selection only moves a highlight, and a name
  // is drawn once, when its row first shows.
  int count = int(list.size()), total = count + 1; // the last row adds games
  int maxScroll = std::max(0, (total - listRows) * listRowH);
  // The UI keeps the selection in view (UI::followList); a drag scrolls freely.
  u.listScroll = std::max(0, std::min(u.listScroll, maxScroll));
  auto quad = [&](const Image *img, double x, double y, double w, double h, double alpha = 1, double bright = 1, double radius = 0) {
    Quad q;
    q.image = img;
    q.x = float(x), q.y = float(y), q.w = float(w), q.h = float(h);
    q.alpha = float(alpha), q.bright = float(bright), q.radius = float(radius);
    q.clipTop = listTop;
    q.clipBottom = listBottom;
    scene.push_back(q);
    return &scene.back();
  };
  const int nameX = listX + 16, tagRight = listX + listW - 14, nameH = 26;
  const std::string lang = languageCode(language());
  int first = u.listScroll / listRowH, last = std::min(total - 1, (u.listScroll + listRows * listRowH) / listRowH);
  for (int i = first; i <= last; ++i) {
    double y = listTop + i * listRowH - u.listScroll;
    bool sel = i == target;
    if (sel) {
      quad(nullptr, listX, y + 2, listW, listRowH - 4, 0.3, 1, 6)->color = ruby;
    }
    if (i == count) {
      if (beginLayer(listAddLayer, "add|" + lang, 300, nameH)) {
        blitScaled(icon("plus-31"), 0, 3, 20, 20);
        label(30, 2, tr("Add games"), 19, white);
        endLayer();
      }
      quad(&listAddLayer.image, nameX, y + (listRowH - nameH) / 2.0, listAddLayer.image.width, nameH, 1, sel ? 1 : 0.7);
      continue;
    }
    auto &e = u.model.list[list[size_t(i)]];
    auto id = u.entryKey(e);
    bool fav = u.favourites.count(id);
    // The engine, small and right-aligned, from five shared layers.
    int v = e.version >= 0 && e.version <= formatLast ? e.version : 0;
    Layer &tag = listTagLayers[v];
    // MV and MZ games say they cannot run yet.
    std::string tagText = !v ? std::string(tr("Collection"))
                        : comingSoon(v) ? trf("{}, coming soon", {engineName(v)})
                                        : std::string(engineName(v));
    if (beginLayer(tag, lang, measure(tagText, 14) + 4, 20)) {
      label(0, 1, tagText, 14, comingSoon(v) ? rubyHi : faint);
      endLayer();
    }
    quad(&tag.image, tagRight - tag.image.width, y + (listRowH - 20) / 2.0, tag.image.width, 20);
    // A favourite's star sits in the margin left of the row, so every name
    // starts in the same place.
    if (fav) {
      const Image &star = icon("star-24:ruby");
      quad(&star, listX - 24, y + (listRowH - 18) / 2.0, 18, 18);
    }
    // What it takes on the card, once measured.
    const int64_t bytes = u.gameSize(e).total();
    if (bytes >= 0) {
      const std::string text = sizeText(bytes);
      auto &size = listNames["size|" + text];
      size.used = frameNumber;
      if (beginLayer(size.layer, text, measure(text, 14) + 4, 20)) {
        label(0, 1, text, 14, muted);
        endLayer();
      }
      quad(&size.layer.image, listSizeRight - size.layer.image.width, y + (listRowH - 20) / 2.0, size.layer.image.width, 20);
    }
    // The name.
    int maxW = listSizeRight - 80 - nameX;
    auto &row = listNames[id];
    row.used = frameNumber;
    std::string key = e.name + "|" + lang;
    if (row.layer.key != key) {
      int full = measure(e.name, 19);
      row.cut = full > maxW;
      beginLayer(row.layer, key, std::min(maxW, full) + 4, nameH);
      label(0, 2, e.name, 19, white, 255, false, -1, maxW);
      endLayer();
    }
    double ny = y + (listRowH - nameH) / 2.0;
    if (sel && row.cut && marquee(id, e.name, maxW, nameX, ny, nameH, quad))
      continue;
    quad(&row.layer.image, nameX, ny, row.layer.image.width, nameH, 1, sel ? 1 : 0.72);
  }
  // A thin scroll bar when there are more rows than fit.
  if (total > listRows) {
    double trackH = listRows * listRowH, thumbH = std::max(24.0, trackH * listRows / total);
    double thumbY = listTop + (trackH - thumbH) * u.listScroll / std::max(1, maxScroll);
    quad(nullptr, listX + listW + 10, listTop, 3, trackH, 0.08, 1, 1)->color = white;
    quad(nullptr, listX + listW + 10, thumbY, 3, thumbH, 0.45, 1, 1)->color = white;
  }
  // Names not drawn this frame are forgotten once there are many.
  if (listNames.size() > 90)
    for (auto it = listNames.begin(); it != listNames.end();)
      it = it->second.used == frameNumber ? std::next(it) : listNames.erase(it);
}

void View::homePanels(const UI &u, const std::vector<size_t> &list) {
  auto layerQuad = [&](const Layer &l, double x, double y) {
    Quad q;
    q.image = &l.image;
    q.x = float(x), q.y = float(y), q.w = float(l.image.width), q.h = float(l.image.height);
    scene.push_back(q);
  };
  if (u.home.panel == Home::Artwork) {
    // The artwork chooser covers the screen below the top bar: a row per
    // kind of picture, each source's version side by side.
    Quad dim;
    dim.y = float(topHeight), dim.w = float(width), dim.h = float(hintsY - topHeight), dim.alpha = 0.97f;
    dim.color = {12, 12, 14};
    scene.push_back(dim);
    std::string key = "artwork|" + u.artChoices.key + "|" + std::to_string(u.artRow) + "|" + languageCode(language());
    for (int k = 0; k < 3; ++k)
      key += "|" + std::to_string(u.artPick[k]);
    if (beginLayer(panelLayer, key, width, hintsY - topHeight)) {
      label(30, 12, tr("Choose artwork"), 26, white, 255, true);
      label(30 + measure(tr("Choose artwork"), 26, true) + 14, 20, u.artChoices.name, 15, muted, 255, false, -1, 560);
      const char *rowNames[] = {"Cover", "Background", "Logo"};
      for (int k = 0; k < 3; ++k) {
        auto &o = u.artChoices.options[k];
        int x, y, w, h;
        pickerSlot(k, 0, x, y, w, h);
        y -= topHeight;
        label(30, y + h / 2 - 9, tr(rowNames[k]), 17, u.artRow == k ? white : muted, 255, true, -1, pickerX - 38);
        if (u.artRow == k)
          rect(30, y + h / 2 + 14, 24, 3, ruby, 255, 1);
        if (o.empty())
          label(x, y + h / 2 - 8, tr("Nothing found"), 14, faint);
        for (int i = 0; i < int(o.size()); ++i) {
          pickerSlot(k, i, x, y, w, h);
          y -= topHeight;
          bool picked = u.artPick[k] == i;
          if (picked)
            rect(x - 4, y - 4, w + 8, h + 8, white, u.artRow == k ? 230 : 110, 9);
          label(x + w / 2, y + h + 4, tr(o[i].source), 12, picked ? white : muted, 255, false, 0);
        }
      }
      endLayer();
    }
    // Thumbnails are quads over the frame rings drawn in the layer.
    layerQuad(panelLayer, 0, topHeight);
    for (int k = 0; k < 3; ++k)
      for (int i = 0; i < int(u.artChoices.options[k].size()); ++i) {
        auto &t = u.artChoices.options[k][i].thumb;
        int x, y, w, h;
        pickerSlot(k, i, x, y, w, h);
        Quad q;
        q.image = &t;
        q.radius = 6;
        if (k == 2 && !t.empty()) {
          // Logos keep their shape, centred in the slot.
          double s = std::min(double(w) / t.width, double(h) / t.height);
          q.w = float(t.width * s), q.h = float(t.height * s);
          q.x = float(x + (w - q.w) / 2), q.y = float(y + (h - q.h) / 2), q.radius = 0;
          Quad back;
          back.x = float(x), back.y = float(y), back.w = float(w), back.h = float(h), back.alpha = 0.06f, back.radius = 6;
          back.color = {255, 255, 255};
          scene.push_back(back);
        } else
          q.x = float(x), q.y = float(y), q.w = float(w), q.h = float(h);
        scene.push_back(q);
      }
    return;
  }
  if (u.home.panel == Home::Options) {
    auto *e = u.homeEntry();
    if (!e)
      return;
    bool fav = u.favourites.count(u.entryKey(*e));
    const int mh = 30 + 5 * menuRowH + 8;
    // Background and cursor highlight are GPU quads so Up/Down never redraws the layer.
    Quad bg;
    bg.x = float(menuX), bg.y = float(menuY), bg.w = float(menuW), bg.h = float(mh);
    bg.color = {22, 22, 24}, bg.alpha = 248.0f / 255.0f, bg.radius = 12;
    scene.push_back(bg);
    Quad hi;
    hi.x = float(menuX + 6), hi.y = float(menuY + 30 + u.home.panelFocus * menuRowH);
    hi.w = float(menuW - 12), hi.h = float(menuRowH - 4);
    hi.color = white, hi.alpha = 30.0f / 255.0f, hi.radius = 8;
    scene.push_back(hi);
    std::string key = "options|" + u.entryKey(*e) + "|" + std::to_string(fav) + "|" + languageCode(language());
    if (beginLayer(panelLayer, key, (menuW + 7) & ~7, mh)) {
      label(14, 9, e->name, 12, faint, 255, false, -1, menuW - 28);
      const char *rows[] = {fav ? "Remove from favourites" : "Add to favourites", "Change artwork and info", "Game info for all games",
                            "Game settings", "Rename"};
      for (int i = 0; i < 5; ++i) {
        int y = 30 + i * menuRowH;
        if (i == 0)
          blitScaled(icon(fav ? "star-24:ruby" : "star-24"), 18, y + 12, 17, 17);
        label(44, y + 11, tr(rows[i]), 16, {228, 228, 230}, 255, false, -1, menuW - 56);
      }
      endLayer();
    }
    layerQuad(panelLayer, menuX, menuY);
    return;
  }
  if (u.home.panel != Home::Filter)
    return;
  // Filter: a half-width panel under its icon, running down to the hints.
  int64_t shownBytes = 0;
  for (auto i : list)
    shownBytes += std::max<int64_t>(0, u.gameSize(u.model.list[i]).total());
  int favs = 0, unplayed = 0, perEngine[formatLast + 1] = {};
  for (auto &e : u.model.list) {
    auto k = u.entryKey(e);
    favs += u.favourites.count(k) ? 1 : 0;
    auto a = u.activity.find(k);
    unplayed += a == u.activity.end() || !a->second.seconds;
    if (e.version >= 0 && e.version <= formatLast)
      ++perEngine[e.version];
  }
  // Cursor focus is drawn as a GPU quad under the text layer so navigating
  // filter tiles never rebuilds or re-uploads the 470x382 panel.
  std::string key = "filter|" + std::to_string(list.size()) + "|" + std::to_string(u.home.hiddenEngines) + "|" + std::to_string(u.home.favouritesOnly) + "|" +
                    std::to_string(u.home.unplayedOnly) + "|" + std::to_string(u.home.sort) + "|" + std::to_string(u.home.direction) + "|" +
                    std::to_string(favs) + "|" + std::to_string(unplayed) + "|" + std::to_string(shownBytes) + "|" + languageCode(language());
  int ph = hintsY - panelY;
  if (beginLayer(panelLayer, key, (panelW + 7) & ~7, ph)) {
    int x = 18, y = 10, inner = panelW - 36;
    label(x, y, tr("Filter"), 26, white, 255, true);
    label(x, y + 28, trf("Showing {} of {} games", {std::to_string(list.size()), std::to_string(u.model.list.size())}) +
                             (shownBytes ? "  \xc2\xb7  " + sizeText(shownBytes) : std::string()),
          13, muted);
    const int reset = u.filterRows() - 1;
    auto focusBox = [&](int row, int rx, int ry, int rw, int rh) {
      u.filterHit[row][0] = panelX + rx;
      u.filterHit[row][1] = panelY + ry;
      u.filterHit[row][2] = rw;
      u.filterHit[row][3] = rh;
    };
    bool any = u.home.hiddenEngines || u.home.favouritesOnly || u.home.unplayedOnly || u.home.sort != Home::Recent || u.home.direction != 1;
    rect(x + inner - 84, y + 2, 84, 40, white, 26, 8);
    focusBox(reset, x + inner - 84, y + 2, 84, 40);
    label(x + inner - 42, y + 12, tr("Reset"), 15, any ? white : faint, 255, false, 0, 80);
    auto section = [&](int sy, const char *english) {
      const char *name = tr(english);
      label(x, sy, name, 12, faint);
      int nw = measure(name, 12);
      rect(x + nw + 8, sy + 8, inner - nw - 8, 1, white, 20);
    };
    auto tile = [&](int row, int tx, int ty, int tw, bool on, bool off, const std::string &title, const std::string &sub, const char *iconName) {
      rect(tx, ty, tw, 42, white, 15, 9);
      focusBox(row, tx, ty, tw, 42);
      // Chosen: a ruby dot in the corner (a sort shows its direction instead).
      if (on && !iconName)
        rect(tx + tw - 13, ty + 6, 7, 7, ruby, 255, 4);
      int lx = tx + 12;
      if (iconName) {
        blit(icon(iconName), tx + 10, ty + 9, on ? 255 : 150);
        lx = tx + 42;
      }
      // Narrow tiles (and tiles with an icon) put the small line under the title.
      bool stacked = !sub.empty() && (iconName || tw < 200);
      label(lx, ty + (stacked ? tw < 120 ? 5 : 4 : 10), title, tw < 120 ? 16 : 18, on ? white : off ? faint : Color{207, 207, 211}, 255, true, -1,
            tx + tw - lx - (!sub.empty() && !stacked ? measure(sub, 11) + 16 : iconName ? 6 : 16));
      if (!sub.empty() && !stacked)
        label(tx + tw - 10, ty + 19, sub, 11, faint, 255, false, 1);
      if (stacked)
        label(lx, ty + 24, sub, 11, iconName ? Color{208, 208, 212} : faint, 255, false, -1, tx + tw - lx - 4);
    };
    int sy = y + 50;
    section(sy, "Order by");
    const char *sortNames[] = {"Last played", "Name", "Play time", "Size"};
    const char *sortIcons[] = {"sort-recent-24", "sort-name-24", "sort-time-24", "sort-size-24"};
    const char *down[] = {"Newest first", "A to Z", "Most first", "Largest first"},
               *up[] = {"Oldest first", "Z to A", "Least first", "Smallest first"};
    // Sorts two across, engines four across (smaller names, two lines).
    int tw2 = (inner - 6) / 2, tw4 = (inner - 18) / 4;
    for (int i = 0; i < Home::SortCount; ++i) {
      bool on = u.home.sort == i;
      tile(filterEngineCount + 2 + i, x + (i % 2) * (tw2 + 6), sy + 18 + (i / 2) * 46, tw2, on, false, tr(sortNames[i]),
           on ? std::string(u.home.direction > 0 ? "\xe2\x86\x93 " : "\xe2\x86\x91 ") + tr(u.home.direction > 0 ? down[i] : up[i]) : "", sortIcons[i]);
    }
    sy += 116;
    section(sy, "Engines");
    // XP, VX, VX Ace, 2000/2003 / MV, MZ, Dante 98.
    for (int i = 0; i < filterEngineCount; ++i) {
      int f = filterEngineFormat(i), n = perEngine[f];
      bool hidden = u.home.hiddenEngines & (1u << f);
      tile(i, x + (i % 4) * (tw4 + 6), sy + 18 + (i / 4) * 46, tw4, !hidden, hidden, engineName(f),
           n == 1 ? std::string(tr("1 game")) : trf("{} games", {std::to_string(n)}), nullptr);
    }
    sy += 26 + (filterEngineCount + 3) / 4 * 46;
    section(sy, "Only show");
    tile(filterEngineCount, x, sy + 18, tw2, u.home.favouritesOnly, false, std::string("     ") + tr("Favourites"),
         favs == 1 ? std::string(tr("1 game")) : trf("{} games", {std::to_string(favs)}), nullptr);
    blitScaled(icon("star-24:ruby"), x + 12, sy + 31, 16, 16);
    tile(filterEngineCount + 1, x + tw2 + 6, sy + 18, tw2, u.home.unplayedOnly, false, tr("Not played"),
         unplayed == 1 ? std::string(tr("1 game")) : trf("{} games", {std::to_string(unplayed)}), nullptr);
    endLayer();
  }
  Quad shade;
  shade.x = panelX - 3, shade.y = panelY, shade.w = 3, shade.h = float(ph), shade.alpha = 0.47f;
  scene.push_back(shade);
  Quad bg;
  bg.x = float(panelX), bg.y = float(panelY), bg.w = float(panelW), bg.h = float(ph);
  bg.color = {14, 14, 16}, bg.alpha = 1.0f;
  scene.push_back(bg);
  if (u.home.panelFocus >= 0 && u.home.panelFocus < u.filterRows()) {
    const auto &r = u.filterHit[u.home.panelFocus];
    if (r[2] > 0 && r[3] > 0) {
      Quad hi;
      hi.x = float(r[0]), hi.y = float(r[1]), hi.w = float(r[2]), hi.h = float(r[3]);
      hi.color = ruby, hi.alpha = 77.0f / 255.0f, hi.radius = 8;
      scene.push_back(hi);
    }
  }
  layerQuad(panelLayer, panelX, panelY);
}

void View::homeHints(const UI &u, const std::vector<size_t> &list) {
  std::vector<Hint> left, right;
  bool add = u.home.target >= int(list.size());
  if (u.home.panel == Home::Artwork) {
    if (u.lastArtRow())
      left = {{"btn-cross-26", tr("Save"), Button::Cross}, {"btn-circle-26", tr("Keep current"), Button::Circle}};
    else
      left = {{"btn-cross-26", tr("Next"), Button::Cross}, {"btn-triangle-26", tr("Save"), Button::Triangle},
              {"btn-circle-26", tr("Keep current"), Button::Circle}};
    right = {{nullptr, tr("Pick with the D-pad or a tap"), Button::None}};
  } else if (u.home.panel != Home::NoPanel) {
    left = {{"btn-cross-26", tr("Select"), Button::Cross}, {"btn-circle-26", tr("Close"), Button::Circle}};
  } else if (u.home.viewing >= 0) {
    left = {{"btn-circle-26", tr("Close"), Button::Circle}};
    if (u.shotsShown > 1)
      right = {{"L R", tr("More screenshots"), Button::R}};
    hintBar(u, left, right, std::to_string(u.home.viewing + 1) + "|" + std::to_string(std::max(1, u.shotsShown)));
    return;
  } else if (u.home.details) {
    const bool hasProgress = u.home.target < int(list.size()) &&
                             u.detailsAchievements(u.model.list[list[u.home.target]], !loader).available;
    if (u.home.shotFocus >= 0) {
      left = {{"btn-cross-26", tr("View"), Button::Cross}, {"btn-circle-26", tr("Back"), Button::Circle}};
      right = {{nullptr, tr(hasProgress ? "Up: achievements" : "Up: game details"), Button::None}};
    } else if (u.home.achievementFocus && hasProgress) {
      left = {{"btn-cross-26", tr("Open"), Button::Cross}, {"btn-circle-26", tr("Back"), Button::Circle}};
      right = {{nullptr, tr(u.shotsShown ? "Down: screenshots" : "Up: game details"), Button::None}};
    } else {
      left = {{"btn-cross-26", tr("Play"), Button::Cross}, {"btn-circle-26", tr("Back"), Button::Circle}, {"btn-triangle-26", tr("Options"), Button::Triangle}};
      right = {{nullptr, tr(hasProgress ? "Down: achievements" : u.shotsShown ? "Down: screenshots" : "Other games"), Button::None}};
    }
  } else {
    left = {{"btn-cross-26", tr(add ? "Add games" : u.home.list() ? "Play" : "Details"), Button::Cross}};
    if (!add)
      left.push_back({"btn-triangle-26", tr("Options"), Button::Triangle});
    right = {{"L R", tr("Engine"), Button::R}, {"SELECT", tr("Search"), Button::Select}};
  }
  std::string counter = u.home.panel == Home::NoPanel ? (add ? "+" : std::to_string(u.home.target + 1)) + "|" + std::to_string(list.size()) : "";
  hintBar(u, left, right, counter);
}

// Strip gradients shared by every screen, built once and stretched by quads.
bool View::opaque(const Image *img) {
  return img && !img->empty() && img->opaque;
}

void View::ensureStrips() {
  if (!scrimV.empty())
    return;
  {
    scrimV = strip(1, height, [](double t) {
      double b = 1 - t; // 0 at the bottom
      double a = b < 0.09 ? 1.0 : b < 0.42 ? 1.0 - 0.45 * (b - 0.09) / 0.33 : b < 0.70 ? 0.55 - 0.2 * (b - 0.42) / 0.28 : 0.35 + 0.35 * (b - 0.70) / 0.30;
      return std::array<int, 4>{{7, 7, 7, int(a * 255)}};
    });
    scrimH = strip(width, 1, [](double t) {
      double a = t < 0.36 ? 0.45 + 0.35 * t / 0.36 : 0.8 + 0.13 * (t - 0.36) / 0.64;
      return std::array<int, 4>{{7, 7, 7, int(a * 255)}};
    });
    tint = strip(1, height, [](double t) {
      double y = t * height;
      int a = y < 70 ? int((70 - y) * 82 / 70) : y >= height - 56 ? int((y - (height - 56)) * 72 / 56) : 0;
      return std::array<int, 4>{{150, 14, 38, a}};
    });
    tintTop = strip(1, 70, [](double t) { return std::array<int, 4>{{150, 14, 38, int((1 - t) * 82)}}; });
    tintBottom = strip(1, 56, [](double t) { return std::array<int, 4>{{150, 14, 38, int(t * 72)}}; });
    band = strip(1, 64, [](double t) { return std::array<int, 4>{{7, 7, 7, int(std::min(1.0, t * 1.6) * 205)}}; });
    glow = Image::blank(64, 36);
    for (int y = 0; y < 36; ++y)
      for (int x = 0; x < 64; ++x) {
        double dx = (x - 32) / 32.0, dy = (y - 12) / 24.0;
        int a = int(std::max(0.0, 1 - std::sqrt(dx * dx + dy * dy)) * 34);
        uint8_t *p = &glow.rgba[(size_t(y) * 64 + x) * 4];
        p[0] = p[1] = p[2] = a;
        p[3] = a;
      }
  }
}

// The top bar: brand, About, clock, battery and settings. focus rings the
// About icon (0) or the gear (1).
void View::topBar(const UI &u, int focus) {
  {
    bool topFocus = focus >= 0;
    std::string key = u.clockText + "|" + std::to_string(u.batteryPercent) + "|" + std::to_string(focus) + "|" +
                      std::to_string(overlay);
    if (beginLayer(topLayer, key, width, topHeight)) {
      blit(icon("emblem-40"), 16, 11);
      blit(icon("wordmark-25"), 64, 19);
      label(64 + icon("wordmark-25").width + 7, 29, homeVersion, 12, faint);
      if (topFocus)
        rect(focus ? gearX : aboutX, topIconY, topIcon, topIcon, white, 36, 27);
      // Over a running game the About and settings buttons do nothing.
      if (!overlay)
        blit(icon("info-35"), aboutX + 12, topIconY + 12);
      int right = gearX - 8;
      if (u.batteryPercent >= 0) {
        int bx = right - 52, by = 18;
        rect(bx, by, 46, 26, {230, 230, 232}, 255, 5);
        rect(bx + 1, by + 1, 44, 24, {20, 20, 22}, 255, 4);
        rect(bx + 3, by + 3, 40 * u.batteryPercent / 100, 20, u.batteryPercent > 20 ? Color{31, 138, 98} : ruby, 255, 3);
        rect(bx + 47, by + 9, 3, 8, {230, 230, 232}, 255, 1);
        label(bx + 23, by + 4, std::to_string(u.batteryPercent), 15, white, 255, false, 0);
        right = bx - 12;
      }
      if (!u.clockText.empty())
        label(right, 16, u.clockText, 24, {232, 232, 234}, 255, false, 1);
      if (!overlay)
        blit(icon("gear-35"), gearX + 12, topIconY + 12);
      endLayer();
    }
    Quad q;
    q.image = &topLayer.image;
    q.w = float(width), q.h = float(topHeight);
    scene.push_back(q);
  }

}

// The hint bar along the bottom: button glyphs with what they do (each one
// tappable), extra notes on the right and a position counter in the middle.
// The counter lives in its own tiny layer so scrolling Left/Right never
// redraws or re-uploads the full 960x42 hint bar.
void View::hintBar(const UI &u, const std::vector<Hint> &left, const std::vector<Hint> &right, const std::string &counter) {
  std::string key;
  for (auto &h : left)
    key += "|" + h.text;
  key += "||";
  for (auto &h : right)
    key += "|" + h.text;
  if (beginLayer(hintsLayer, key, width, height - hintsY)) {
    u.hintHit.clear();
    int x = 14;
    for (auto &h : left) {
      blit(icon(confirmGlyph(h.glyph)), x, 8);
      label(x + 32, 12, h.text, 15, {214, 214, 216});
      int w = 32 + measure(h.text, 15) + 18;
      u.hintHit.push_back({x - 4, w, h.button});
      x += w;
    }
    int rx = width - 14;
    for (auto it = right.rbegin(); it != right.rend(); ++it) {
      int tw = measure(it->text, 15);
      rx -= tw;
      label(rx, 12, it->text, 15, {214, 214, 216});
      if (it->glyph) {
        std::string badge = it->glyph;
        int bw = measure(badge, 11) + 13;
        rx -= bw + 8;
        rect(rx, 10, bw, 21, white, 90, 4);
        rect(rx + 1, 11, bw - 2, 19, {12, 12, 14}, 255, 3);
        label(rx + bw / 2, 13, badge, 11, {222, 222, 224}, 255, false, 0);
        u.hintHit.push_back({rx - 4, bw + tw + 16, it->button});
      }
      rx -= 18;
    }
    endLayer();
  }
  Quad q;
  q.image = &hintsLayer.image;
  q.x = 0, q.y = float(hintsY), q.w = float(width), q.h = float(height - hintsY);
  scene.push_back(q);
  if (!counter.empty()) {
    auto sep = counter.find('|');
    std::string pos = counter.substr(0, sep), total = " / " + counter.substr(sep + 1);
    if (counterLayer.key != counter) {
      int pw = measure(pos, 15), tw = measure(total, 15);
      int cw = ((pw + tw + 15) & ~7);
      beginLayer(counterLayer, counter, std::max(32, cw), 26);
      int sx = (counterLayer.image.width - (pw + tw)) / 2;
      label(sx, 2, pos, 15, {232, 232, 234});
      label(sx + pw, 2, total, 15, faint);
      endLayer();
    }
    Quad cq;
    cq.image = &counterLayer.image;
    cq.x = float(480 - counterLayer.image.width / 2);
    cq.y = float(hintsY + 10);
    cq.w = float(counterLayer.image.width);
    cq.h = float(counterLayer.image.height);
    scene.push_back(cq);
  }
}


// Desktop and snapshots: draw the scene on the CPU, as the GPU would.
void View::composite() {
  surface = pixels.data();
  surfaceW = width;
  surfaceH = height;
  for (auto &q : scene) {
    // Clip by drawing into a window of rows.
    int top = std::max(0, q.clipTop), bottom = std::min(height, q.clipBottom);
    if (top >= bottom)
      continue;
    surface = pixels.data() + size_t(top) * width * 4;
    surfaceH = bottom - top;
    // Columns outside the clip are put back as they were after drawing.
    int left = std::max(0, q.clipLeft), right = std::min(width, q.clipRight);
    if (left >= right)
      continue;
    std::vector<uint8_t> keep;
    bool columns = left > 0 || right < width;
    if (columns)
      keep.assign(surface, surface + size_t(surfaceH) * width * 4);
    if (q.image)
      blitScaled(*q.image, q.x, q.y - top, q.w, q.h, int(q.alpha * 255 + 0.5f), int(q.bright * 256 + 0.5f), int(q.radius));
    else
      rect(int(std::lround(q.x)), int(std::lround(q.y)) - top, int(std::lround(q.w)), int(std::lround(q.h)), q.color,
           int(q.alpha * 255 + 0.5f), int(q.radius));
    if (columns)
      for (int row = 0; row < surfaceH; ++row) {
        uint8_t *d = surface + size_t(row) * width * 4;
        const uint8_t *s = keep.data() + size_t(row) * width * 4;
        std::copy(s, s + left * 4, d);
        std::copy(s + right * 4, s + width * 4, d + right * 4);
      }
  }
  surface = pixels.data();
  surfaceH = height;
}
} // namespace hardrpg
