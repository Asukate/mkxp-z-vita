#pragma once
#include "achievement_toast.h"
#include "art_loader.h"
#include "hero_fade.h"
#include "image.h"
#include "ui.h"
#include <array>
#include <atomic>
#include <chrono>
#include <list>
#include <ft2build.h>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>
#include FT_FREETYPE_H
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

namespace hardrpg {
class GameKeyboard;
// The menu and keyboard buttons in the left border, for a game drawn from
// x = gameX: an image from 0,0 as wide as the buttons need.
void drawGameButtons(Image &, int gameX, bool keyboardOpen, bool menuLit);
// The fast-forward double chevron in the right border (or top-right corner),
// matching the style of the menu and keyboard buttons.
void drawFastForwardBadge(Image &, int gameX);
class View {
public:
  static constexpr int width = 960, height = 544;
  enum class Output { Frame, Layers };
  explicit View(const std::string &font, Output output = Output::Frame);
  ~View();
  View(const View &) = delete;
  std::vector<uint8_t> pixels;
  void draw(const UI &);
  void splash(const std::string &png);
  void save(const std::string &png) const;
  // True while a home screen crossfade is still running.
  bool animating() const;
  // The home screen as quads: images (or solid colours) placed on screen.
  // The Vita draws them with the GPU; otherwise draw() composites them here.
  struct Quad {
    const Image *image = nullptr; // null: a solid colour
    float x = 0, y = 0, w = 0, h = 0;
    float alpha = 1, bright = 1, radius = 0;
    std::array<int, 3> color{{0, 0, 0}};
    int clipTop = 0, clipBottom = height; // rows outside are not drawn
    int clipLeft = 0, clipRight = width;  // and columns
  };
  std::vector<Quad> scene;
  // Single-pass GPU home background (hero crossfade + analytic scrims + ruby
  // edge tints) drawn opaque without blending to cut SGX543 full-screen overdraw.
  struct HomeBackground {
    bool active = false;
    const Image *hero0 = nullptr; // heroFading
    const Image *hero1 = nullptr; // heroShown
    float fade = 1.0f;
    float glowAlpha = 0.0f;
    float scrimV = 0.0f;
    float scrimH = 0.0f;
    float gridDim = 0.0f;
    bool tint = true;
  };
  HomeBackground homeBg;
  // The in-game performance overlay: a narrow rounded column with a headline
  // (the frame rate), then each row as a small caption (skipped when name is
  // empty) over its value, one line per '\n'. tone: 0 plain, 1 good, 2
  // warning, 3 bad. Drawn again only when its text changes.
  struct StatRow {
    std::string name, value;
    int tone = 0;
  };
  // framed false: text only, for a dark border beside the game.
  const Image &statsPanel(const std::string &headline, int tone, const std::vector<StatRow> &rows, int width,
                          bool framed = true);
  // The in-game keyboard (keyboard_view.cpp), drawn again only when what
  // it shows changes: the glass panel with its keys for the current page
  // and modifiers, the larger copy of a held key, and the menu and keyboard
  // buttons in the left border (drawGameButtons: no font needed).
  const Image &keyboardPanel(const GameKeyboard &);
  const Image &keyPreview(const std::string &text, int w, int h);
  // A drawn touch button of the control profile (front modes 1 and 3) for
  // the MV/MZ runtime: the same dark box with a light top line and label
  // that launcher/vita_controls.rb draws in RGSS games.
  const Image &touchButton(const std::string &text, int w, int h);
  // The achievement popup's card (AchievementToasts::width x height).
  const Image &achievementToast(const AchievementToasts::Toast &);
  bool gpu = false;      // the presenter draws scene; pixels hold nothing
  // Drawn over a running game: sheets keep a see-through background and
  // pixels start transparent (premultiplied alpha).
  bool overlay = false;
  bool pendingLoads = false; // art still decoding (the splash waits for it)
  bool coversToMake = false; // generated covers still to draw, one a frame
  // Ends a running crossfade at once (snapshots and tests).
  void settle() { heroFade.stop(); }
  // Preloads the CJK fallback font into memory on a background core so the
  // first Japanese or Chinese title never stalls a launcher frame.
  void preloadCjk();
  // Incrementally warms printable ASCII glyphs for the launcher's UI sizes
  // during splash/idle time so opening Details or Filters has zero cold-glyph spikes.
  // Returns true while more glyphs remain to warm.
  bool warmGlyphs(int budget);
  // Whether the picture loader is running (the list view stops it).
  bool artLoaderActive() const { return bool(loader); }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
  struct DrawProfile {
    double receiveArt = 0, homeList = 0, hero = 0, cards = 0, caption = 0;
    double details = 0, detailsAch = 0, toolbar = 0, panels = 0, hints = 0;
    double genCover = 0, trimArt = 0;
    int layersRebuilt = 0, glyphsRendered = 0;
    std::string rebuiltNames;
  };
  mutable DrawProfile drawProfile;
#endif

private:
  using Color = std::array<int, 3>;
  std::string fontData;
  FT_Library library = nullptr;
  FT_Face face = nullptr;
  // Rajdhani Bold for titles on the home screen; falls back to the body font.
  std::string displayData;
  FT_Face display = nullptr;
  // Japanese and Chinese characters the other fonts lack: WenQuanYi Micro Hei,
  // read into memory on first use (reading glyphs from app0: as needed stalls
  // the first Japanese or Chinese screens for seconds).
  std::string cjkData;
  FT_Face cjk = nullptr;
  bool cjkTried = false;
  std::string cjkPreloadData;
  std::atomic<bool> cjkPreloadDone{false};
#ifdef __vita__
  SceUID cjkPreloadThread = -1;
#endif
  FT_Face cjkFace();
  int faceSize[3] = {0, 0, 0};
  std::unordered_map<int, int> ascenderCache;
  int ascenderFor(int size, bool alt);
  std::string assets;
  // The picture above the "What's new" text (ui/news-banner.png), loaded once.
  Image newsBanner;
  bool newsBannerTried = false;
  // Everything draws into this surface: the frame, or a cover being built.
  uint8_t *surface = nullptr;
  int surfaceW = width, surfaceH = height;
  struct Art {
    Image cover, hero, logo, label, labelSelected;
    // Loaded means looked for: the image stays empty when there is no art.
    bool coverLoaded = false, heroLoaded = false, shotsLoaded = false;
    bool hasShots = false; // known from cover/info scan so detailsLayer builds once
    bool labelReady = false, labelSelectedReady = false;
    std::vector<Image> shots; // screenshot thumbnails, for the details panel
    Image viewed;             // one screenshot, large, for the viewer
    int viewedShot = 0;       // which one (1-4), 0 none
    bool generate = false; // no cover art: draw one here (FreeType is not thread-safe)
    std::string generatedPath; // where the loader caches it
    std::string info;          // downloaded facts (info.json), parsed by facts()
    uint64_t used = 0;     // the last frame that drew this game
    std::string labelKey;
  };
  std::unique_ptr<ArtLoader> loader;
  uint64_t frameNumber = 0;
  std::vector<std::string> heroOrder; // decoded backgrounds, oldest first
  bool blurShown = false;             // the blur preference the art was loaded with
  // Text and icons, drawn on the CPU only when their content changes.
  struct Layer {
    Image image;
    std::string key;
  };
  Layer topLayer, toolbarLayer, captionLayer, detailsLayer, progressLayer, buttonsLayer, viewerLayer, hintsLayer, counterLayer, panelLayer, messageLayer, addLayer, frameLayer;
  struct CaptionEntry {
    Image image;
    uint64_t used = 0;
  };
  std::map<std::string, CaptionEntry> captionCache;
  Image scrimV, scrimH, tint, band, glow;
  // The tint's two visible ends (top 70 px, bottom 56 px): drawn as strips,
  // the GPU does not shade the clear middle of the screen.
  Image tintTop, tintBottom;
  // Backgrounds with no transparent pixels need nothing drawn under them.
  bool opaque(const Image *img);
  Image vitaBack; // the console's outline, for the rear pad page
  // The shoulder buttons of the console drawing (vita-640), cut out of it in
  // ruby: drawn over L or R, they light the button's own shape. x, y place
  // each in the drawing's pixels.
  Image shoulderGlow[2];
  int shoulderX[2] = {0, 0}, shoulderY[2] = {0, 0};
  const Image &shoulder(int side, int &x, int &y);
  Layer statsLayer, previewLayer, toastLayer;
  std::map<std::string, Layer> touchButtonCache;
  std::list<std::pair<std::string, Image>> keyboardImages; // newest first
  void centredLabel(float cx, float cy, const std::string &text, int size);
  const Image *heroShown = nullptr, *heroFading = nullptr;
  std::string heroKey;
  int loadBudget = 0;
  bool beginLayer(Layer &, const std::string &key, int w, int h);
  void endLayer();
  void buildHome(const UI &);
  void composite();
  std::map<std::string, Art> art;
  std::map<std::string, Image> icons;
  HeroFade heroFade;
  const Image &icon(const std::string &name);
  // distance: how far from the selection; nearer art loads first.
  Art &artFor(const UI &, const Entry &, double distance, bool needHero = false);
  void receiveArt(const UI &u);
  void trimArt();
  void blit(const Image &, int x, int y, int alpha = 255);
  void blitScaled(const Image &, double x, double y, double w, double h, int alpha = 255, int brightness = 256, int radius = 0);
  void rect(int x, int y, int w, int h, Color, int alpha, int radius = 0);
  int measure(const std::string &, int size, bool display = false);
  // Button tokens in text ("<cross>", "<l>"): their width, and drawing one.
  int tokenWidth(const void *token, int size);
  void drawToken(const void *token, int x, int y, int size, int alpha);
  // Draws text with its top-left at x,y; align -1 left, 0 centre, 1 right.
  void label(int x, int y, const std::string &, int size, Color, int alpha = 255, bool display = false, int align = -1, int maxWidth = 0);
  struct Hint {
    const char *glyph; // a ui/ icon, or plain text drawn as a key badge
    std::string text;
    Button button;
  };
  void ensureStrips();
  void topBar(const UI &, int focus);
  void hintBar(const UI &, const std::vector<Hint> &left, const std::vector<Hint> &right, const std::string &counter);
  // Every screen other than home: a header, rows and notes (sheet_view.cpp).
  void buildSheet(const UI &);
  std::vector<std::string> wrap(const std::string &, int size, int width, bool display = false);
  std::map<std::string, Layer> rowCache;
  Layer headerLayer, notesLayer, bodyLayer, supportLayer;
  // The achievements page (sheet_view.cpp): the header with the game's cover
  // and progress, and the list of rows with their icons, scrolled by
  // UI::achievementScroll. Icons are read when their row first shows.
  void achievementList(const UI &);
  // The Storage page (storage_page.cpp): a card per device, then the games.
  void storageList(const UI &);
  Layer storageCards[3];
  const Image &achievementIcon(const std::string &path);
  std::map<std::string, Image> achievementIcons;
  Image achievementCover;
  std::string achievementCoverKey;
  Layer achievementHeader;
  // The cheats number editor's panel: one layer redrawn as the value
  // changes (a cached layer per value ran the Vita out of video memory).
  Layer cheatEditLayer;
  // The welcome guide (welcome.cpp): the screen, and one slide as a layer.
  void buildWelcome(const UI &);
  const Image &welcomeSlide(const UI &, int slide);
  void welcomeMotion(const UI &, int slide, double ox, double alpha, double clock, bool behind);
  std::map<std::string, Layer> welcomeCache;
  std::map<std::string, int> welcomeExtra; // where a slide's moving part sits
  void homePanels(const UI &, const std::vector<size_t> &list);
  // The list view: each game's name as a small layer, made when its row is
  // first shown and forgotten once many rows have scrolled away.
  struct ListRow {
    Layer layer;
    uint64_t used = 0;
    bool cut = false; // the name did not fit and ends in "..."
  };
  // The selected row's name, when cut, slides along to show the rest: the
  // whole name as one layer, and when that row was selected.
  Layer marqueeLayer;
  std::string marqueeId;
  std::chrono::steady_clock::time_point marqueeStart;
  bool marqueeMoving = false;
  uint64_t marqueeFrame = 0; // the last frame that showed it
  std::map<std::string, ListRow> listNames;
  Layer listAddLayer, listTagLayers[formatLast + 1];
  void buildList(const UI &, const std::vector<size_t> &list, int target);
  template <class AddQuad>
  bool marquee(const std::string &id, const std::string &name, int maxW, int x, double y, int h, AddQuad &&quad);
  // Forgets every picture and stops the picture loader (the list view).
  void dropArt();
  void homeHints(const UI &, const std::vector<size_t> &list);
  struct Glyph {
    int left, top, advance, width, height;
    std::vector<uint8_t> mask;
  };
  std::unordered_map<uint64_t, Glyph> glyphCache;
  size_t glyphBytes = 0;
  // A character's glyph: from the body (0) or display (1) font, else the CJK
  // font (2), else a question mark.
  struct GlyphRef {
    int font = -1;
    FT_UInt index = 0;
  };
  GlyphRef asciiRef[2][128];
  std::unordered_map<uint64_t, GlyphRef> charRefCache;
  GlyphRef glyphFor(uint32_t c, bool alt);
  const Glyph &glyph(int size, GlyphRef ref);
  size_t warmIconCursor = 0;
  size_t warmCursor = 0;
};
} // namespace hardrpg
