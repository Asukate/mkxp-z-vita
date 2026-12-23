// Desktop preview and fixture driver for the production native model/view.
#include "runtime.h"
#include "launcher_audio.h"
#include <cstdlib>
#include "view.h"
#include "release.h"
#include <SDL.h>
#include <png.h>
#include <iostream>
#include <sstream>
#include <chrono>
#include <ctime>
#include <set>
#include <thread>
#include <ft2build.h>
#include FT_FREETYPE_H

namespace {
using namespace hardrpg;
Json array() { return Json(std::initializer_list<Json>{}); }
Json object() { return Json(std::initializer_list<Json::pair_type>{}); }
std::string field(const Json &v, const std::string &key,
                  const std::string &fallback = "") {
  auto i = v.as_object().find(key);
  return i == v.as_object().end() ? fallback : i->second.as_string();
}
Button button(const std::string &b) {
  const char *names[] = {"none",   "up",       "down", "cross", "circle",
                         "square", "triangle", "left", "right", "start",
                         "select", "l",        "r",    "paths"};
  const Button buttons[] = {Button::None,     Button::Up,     Button::Down,
                            Button::Cross,    Button::Circle, Button::Square,
                            Button::Triangle, Button::Left,   Button::Right,
                            Button::Start,    Button::Select, Button::L,
                            Button::R,        Button::Paths};
  for (int i = 0; i < 14; ++i)
    if (b == names[i])
      return buttons[i];
  throw std::runtime_error("Unknown preview action");
}
Json listing(const std::vector<Entry> &list, const Paths &paths) {
  auto out = array();
  for (auto &e : list) {
    auto item = object();
    auto &o = item.as_object();
    o["name"] = e.name;
    o["kind"] = e.kind == Kind::Game  ? "game"
                : e.kind == Kind::Zip ? "zip"
                                      : "folder";
    o["path"] = e.node.path();
    o["inner"] = e.node.inner;
    o["config"] = key(e.node.identity(paths));
    o["rgss"] = e.version <= 3 ? e.version : 0;
    if (e.version == 4 || e.version == formatMV || e.version == formatMZ || e.version == formatPC98) {
      o["format"] = e.version;
      o["backend"] = engineFor(e.version)->id;
    }
    if (comingSoon(e.version))
      o["format"] = e.version;
    out.as_array().push_back(item);
  }
  return out;
}
Json commands(Model &m, const Json &script) {
  auto out = array();
  for (auto &cmd : script.as_array()) {
    auto result = object();
    try {
      auto op = field(cmd, "op"), path = field(cmd, "path");
      bool zip = field(cmd, "kind") == "zip";
      Node node;
      if (!path.empty())
        node = Node::fromPath(m.paths, path, zip, field(cmd, "inner"));
      auto cancel = field(cmd, "cancel");
      auto progress = [&](uint64_t, uint64_t) {
        if (cancel == "yes")
          throw Cancelled("ZIP preparation cancelled.");
      };
      auto scan = [&](size_t, const std::string &) {
        if (cancel == "yes")
          throw Cancelled("Folder scan cancelled.");
      };
      if (op == "list")
        result = listing(path.empty() ? m.list : entries(node), m.paths);
      else if (op == "game") {
        Entry e;
        if (!game(node, e))
          throw std::runtime_error("Not a game");
        result = listing({e}, m.paths);
      } else if (op == "launch") {
        Entry e;
        if (!game(node, e))
          throw std::runtime_error("Not a game");
        m.unpackZips = field(cmd, "unpack") != "no";
        m.backendAvailable = field(cmd, "runtime") == "missing"
            ? std::function<bool(const Engine &)>([](const Engine &) { return false; })
            : std::function<bool(const Engine &)>{};
        result = m.launch(e, progress);
      } else if (op == "add")
        result = Json::integer_type(m.addFolder(path, scan));
      else if (op == "add-search")
        result = Json::integer_type(m.addSearchFolder(path, scan));
      else if (op == "remove-search") {
        m.removeSearchFolder(path);
        result = true;
      } else if (op == "refresh") {
        m.refresh();
        result = listing(m.list, m.paths);
      } else if (op == "search-folders") {
        result = array();
        for (auto &p : m.searchFolders())
          result.as_array().push_back(p);
      } else if (op == "set-rtp") {
        m.setRtp(field(cmd, "pack"), path);
        result = m.rtpPaths();
      } else if (op == "rtp-status")
        result = m.rtpStatus(field(cmd, "pack"));
      else if (op == "display")
        result = m.display();
      else if (op == "set-display") {
        m.changeDisplay(field(cmd, "key"), cmd.as_object().at("value"));
        result = m.display();
      } else if (op == "error") {
        result = array();
        for (auto &s : m.takeError())
          result.as_array().push_back(s);
      } else if (op == "rename") {
        Entry e;
        if (!game(node, e)) {
          if (!zip)
            throw std::runtime_error("Not a game");
          e = {path, Kind::Zip, node};
        }
        m.setDisplayName(e, field(cmd, "name"));
        result = listing(m.list, m.paths);
      } else if (op == "tr") {
        // A text as the launcher shows it in a language, "{}" filled with "args".
        int lang = languageFromCode(field(cmd, "language"));
        if (lang < 0)
          throw std::runtime_error("Unknown language");
        setLanguage(lang);
        auto text = field(cmd, "text");
        auto found = cmd.as_object().find("args");
        if (found == cmd.as_object().end())
          result = tr(text);
        else {
          std::vector<std::string> args;
          for (auto &a : found->second.as_array())
            args.push_back(a.as_string());
          std::string out = tr(text);
          for (auto &a : args) {
            auto at = out.find("{}");
            if (at != std::string::npos)
              out.replace(at, 2, a);
          }
          result = out;
        }
        setLanguage(English);
      } else
        throw std::runtime_error("Unknown native model command");
    } catch (const MissingRtp &e) {
      result.as_object()["error"] = e.what();
      result.as_object()["pack"] = e.pack;
    } catch (const MissingLaunchKey &e) {
      result.as_object()["error"] = e.what();
      result.as_object()["missingKeyGame"] = e.game;
      result.as_object()["missingKeyFolder"] = e.folder;
    } catch (const std::exception &e) {
      result = object();
      result.as_object()["error"] = e.what();
    }
    out.as_array().push_back(result);
  }
  return out;
}
// Every translation, and the characters in them that a launcher font lacks.
// A character the fallback font has is not missing: the launcher draws it
// from there.
Json strings(const std::vector<std::string> &fonts, const std::string &fallbackFont) {
  auto out = object();
  auto &o = out.as_object();
  FT_Library library;
  if (FT_Init_FreeType(&library))
    throw std::runtime_error("Cannot start FreeType");
  std::vector<FT_Face> faces;
  for (auto &path : fonts) {
    FT_Face face;
    if (FT_New_Face(library, path.c_str(), 0, &face))
      throw std::runtime_error("Cannot open font " + path);
    faces.push_back(face);
  }
  FT_Face fallback = nullptr;
  if (!fallbackFont.empty() && FT_New_Face(library, fallbackFont.c_str(), 0, &fallback))
    throw std::runtime_error("Cannot open font " + fallbackFont);
  auto missing = array();
  std::set<uint32_t> reported;
  for (int lang = 0; lang < languageCount; ++lang) {
    auto table = object();
    for (auto &t : translations(lang)) {
      table.as_object()[t.first] = t.second;
      const auto &s = t.second;
      for (size_t i = 0; i < s.size();) {
        unsigned char b = s[i];
        int n = b < 0x80 ? 0 : b >= 0xf0 ? 3 : b >= 0xe0 ? 2 : 1;
        uint32_t c = n ? b & (0x3f >> n) : b;
        ++i;
        for (int k = 0; k < n && i < s.size(); ++k, ++i)
          c = (c << 6) | (static_cast<unsigned char>(s[i]) & 63);
        for (size_t f = 0; f < faces.size(); ++f)
          if (!FT_Get_Char_Index(faces[f], c) && !(fallback && c >= 0x80 && FT_Get_Char_Index(fallback, c)) &&
              reported.insert(c * 8 + f).second) {
            auto m = object();
            m.as_object()["font"] = fonts[f];
            m.as_object()["character"] = Json::integer_type(c);
            m.as_object()["text"] = s;
            missing.as_array().push_back(m);
          }
      }
    }
    o[languageCode(lang)] = table;
  }
  o["missingGlyphs"] = missing;
  o["rows"] = Json::integer_type(translations(English).size());
  for (auto face : faces)
    FT_Done_Face(face);
  if (fallback)
    FT_Done_Face(fallback);
  FT_Done_FreeType(library);
  return out;
}
void preview(UI &ui, View &view, const std::string &sfx) {
  if (SDL_Init(SDL_INIT_VIDEO))
    throw std::runtime_error(SDL_GetError());
  // Sounds play only here, in the interactive preview; scripted runs stay
  // silent and only record what would have played.
  LauncherAudio audio;
  if (audio.start(sfx)) {
    auto record = ui.sound;
    ui.sound = [&audio, record](Sound s) {
      audio.play(s);
      if (record)
        record(s);
    };
  }
  std::string themeWanted, themeAsked;
  uint32_t themeSince = 0, themeListedAt = 0;
  audio.search(ui.model.paths.at("cache/themes"), ui.rtpFolders());
  auto followTheme = [&] {
    audio.setLevels(ui.effectsVolume, ui.musicVolume);
    auto folder = ui.themeFolder();
    uint32_t now = SDL_GetTicks();
    if (folder != themeWanted) {
      themeWanted = folder;
      themeSince = now;
      if (!themeAsked.empty() && themeAsked != folder) {
        audio.theme("");
        themeAsked.clear();
      }
    }
    if (themeWanted != themeAsked && !themeWanted.empty() && now - themeSince >= 350 && !ui.animating()) {
      audio.theme(themeWanted);
      themeAsked = themeWanted;
    }
    audio.nearby(ui.themeNearby());
    if (now - themeListedAt >= 2000 || !themeListedAt) {
      themeListedAt = now | 1;
      audio.prepare(ui.themeSources());
    }
  };
  SDL_Window *window = SDL_CreateWindow("HardRPG native launcher preview",
                                        SDL_WINDOWPOS_CENTERED,
                                        SDL_WINDOWPOS_CENTERED, 960, 544, 0);
  if (!window) {
    SDL_Quit();
    throw std::runtime_error(SDL_GetError());
  }
  SDL_Surface *frame =
      SDL_CreateRGBSurfaceFrom(view.pixels.data(), 960, 544, 32, 960 * 4, 0xff,
                               0xff00, 0xff0000, 0xff000000);
  if (!frame) {
    SDL_DestroyWindow(window);
    SDL_Quit();
    throw std::runtime_error(SDL_GetError());
  }
  auto draw = [&] {
    std::time_t now = std::time(nullptr);
    char clock[8];
    std::strftime(clock, sizeof clock, "%H:%M", std::localtime(&now));
    ui.clockText = clock;
    view.draw(ui);
    SDL_BlitSurface(frame, nullptr, SDL_GetWindowSurface(window), nullptr);
    SDL_UpdateWindowSurface(window);
  };
  draw();
  bool quit = false;
  ui.progressPump = [&] {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_QUIT)
        quit = true;
      if (quit || (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))
        throw Cancelled("Preparation cancelled.");
    }
    draw();
  };
  uint32_t lastTick = SDL_GetTicks();
  while (!quit && !ui.exitRequested && !ui.launchRequested) {
    SDL_Event e;
    bool moving = ui.animating() || view.animating();
    followTheme();
    if (!SDL_WaitEventTimeout(&e, moving ? 16 : 50)) {
      uint32_t now = SDL_GetTicks();
      if (moving) {
        ui.tick((now - lastTick) / 1000.0);
        draw();
      }
      lastTick = now;
      continue;
    }
    lastTick = SDL_GetTicks();
    if (e.type == SDL_QUIT)
      quit = true;
    // The mouse stands in for the front touch screen.
    if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP ||
        (e.type == SDL_MOUSEMOTION && (e.motion.state & SDL_BUTTON_LMASK))) {
      int state = e.type == SDL_MOUSEBUTTONDOWN ? 0 : e.type == SDL_MOUSEMOTION ? 1 : 2;
      int x = state == 1 ? e.motion.x : e.button.x, y = state == 1 ? e.motion.y : e.button.y;
      if (ui.homeActive() || state == 2) {
        if (ui.homeActive())
          ui.homePointer(state, x, y, SDL_GetTicks());
        else
          ui.touch(x, y);
        while (ui.service()) {
        }
        draw();
      }
      continue;
    }
    if (e.type == SDL_KEYDOWN) {
      Button b = Button::None;
      switch (e.key.keysym.sym) {
      case SDLK_UP:
        b = Button::Up;
        break;
      case SDLK_DOWN:
        b = Button::Down;
        break;
      case SDLK_RETURN:
        b = Button::Cross;
        break;
      case SDLK_ESCAPE:
        b = Button::Circle;
        break;
      case SDLK_SPACE:
        b = Button::Square;
        break;
      case SDLK_r:
        b = Button::Triangle;
        break;
      case SDLK_LEFT:
        b = Button::Left;
        break;
      case SDLK_RIGHT:
        b = Button::Right;
        break;
      case SDLK_f:
        b = Button::Select;
        break;
      case SDLK_q:
        b = Button::L;
        break;
      case SDLK_e:
        b = Button::R;
        break;
      case SDLK_TAB:
        b = Button::Start;
        break;
      }
      ui.action(b);
      while (ui.service()) {
      }
      draw();
    }
  }
  SDL_FreeSurface(frame);
  SDL_DestroyWindow(window);
  SDL_Quit();
}
} // namespace
int main(int argc, char **argv) {
  try {
    if (argc > 1 && std::string(argv[1]) == "--boot-check") {
      std::cout << (nativeLauncherRequested(argc - 1, argv + 1) ? "true"
                                                                : "false")
                << "\n";
      return 0;
    }
    if (argc > 1 && std::string(argv[1]) == "--runtime-smoke") {
      if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER |
                   SDL_INIT_EVENTS))
        throw std::runtime_error(SDL_GetError());
      SDL_AddTimer(
          1000,
          [](Uint32, void *) -> Uint32 {
            SDL_Event event{};
            event.type = SDL_QUIT;
            SDL_PushEvent(&event);
            return 0;
          },
          nullptr);
      int rc = runNativeLauncher(true);
      SDL_Quit();
      return rc;
    }
    hardrpg::Paths paths;
    std::string font = "assets/liberation.ttf", sfx = "launcher/sfx", snapshot, script, actions, releaseFixture,
                rename, search, text, inGame, cheatReplies;
    bool saveStates = false;
    bool edit = false, settle = false, returning = false, quickStart = false, offerNews = false;
    // The welcome guide shows only with "--welcome auto" (as on a first
    // start); other runs go straight to home without marking it seen.
    std::string welcome = "skip", languageArg;
    std::vector<std::string> stringFonts;
    std::string stringFallback;
    bool interactive = false, storageSet = false;
    int battery = 78;
    for (int i = 1; i < argc; ++i) {
      std::string arg = argv[i];
      if (arg == "--interactive") {
        interactive = true;
        continue;
      }
      if (i + 1 == argc)
        throw std::runtime_error("Missing option value");
      std::string value = argv[++i];
      if (arg == "--search")
        search = value;
      else if (arg == "--root")
        paths.root = value;
      else if (arg == "--storage") {
        if (!storageSet)
          paths.storage.clear();
        storageSet = true;
        paths.storage.push_back(value);
      } else if (arg == "--font")
        font = value;
      else if (arg == "--sfx")
        sfx = value;
      else if (arg == "--release-fixture")
        releaseFixture = value;
      else if (arg == "--offer-news")
        offerNews = value == "1";
      else if (arg == "--snapshot")
        snapshot = value;
      else if (arg == "--commands")
        script = value;
      else if (arg == "--actions")
        actions = value;
      else if (arg == "--stats-preview") {
        // The in-game performance overlay's panels, for looking at them.
        hardrpg::View v(font);
        std::fill(v.pixels.begin(), v.pixels.end(), 90);
        std::vector<hardrpg::View::StatRow> rows = {
            {"", "25 / 41 ms", 2},
            {"CPU", "100%\n444 MHz", 3},
            {"GPU", "222 MHz\n108/112 MB", 2},
            {"Memory", "108/112 MB\nfree 23 MB", 2},
            {"Battery", "100%  13h12\n31.4 \xc2\xb0" "C", 0},
            {"Power draw", "\xe2\x89\x88 1.35 W", 0}};
        int y = 10;
        for (int level : {1, 2, 3}) {
          std::vector<hardrpg::View::StatRow> shown(rows.begin(), rows.begin() + (level == 1 ? 0 : level == 2 ? 1 : 6));
          const auto &img = v.statsPanel(level == 3 ? "38 FPS" : "60 FPS", level == 3 ? 2 : 1, shown, 104);
          for (int r = 0; r < img.height; ++r)
            for (int c = 0; c < img.width; ++c) {
              const uint8_t *src = &img.rgba[(size_t(r) * img.width + c) * 4];
              uint8_t *dst = &v.pixels[(size_t(y + r) * 960 + 10 + c) * 4];
              for (int k = 0; k < 3; ++k)
                dst[k] = uint8_t(src[k] + dst[k] * (255 - src[3]) / 255);
              dst[3] = 255;
            }
          y += img.height + 12;
        }
        v.save(value);
        std::puts("{}");
        return 0;
      } else if (arg == "--toast-script") {
        // The achievement popup over a game screenshot, run by the same code
        // as the Vita (achievement_toast.h): a JSON file with "background"
        // (a 960x544 PNG), "toasts" [{name, description, icon}], "touches"
        // [{t, x, y, down}] and "frames" [{t, out}]. Prints where the card
        // was at each frame; frames with "out" are written as PNG, the glass
        // made as the game layer makes it (half, quarter, stretched back).
        auto spec = json5pp::parse(hardrpg::readFile(value, 1 << 20));
        auto &o = spec.as_object();
        auto text = [](const Json &v, const char *name) {
          auto it = v.as_object().find(name);
          return it != v.as_object().end() && it->second.is_string() ? it->second.as_string() : std::string();
        };
        auto number = [](const Json &v, const char *name) {
          auto it = v.as_object().find(name);
          return it != v.as_object().end() && it->second.is_number() ? it->second.as_number() : 0.0;
        };
        hardrpg::View v(font);
        hardrpg::AchievementToasts toasts;
        for (auto &t : o["toasts"].as_array())
          toasts.push({text(t, "name"), text(t, "description"), text(t, "icon")});
        hardrpg::Image background = hardrpg::Image::load(text(spec, "background"));
        if (background.width != 960 || background.height != 544)
          background = background.cover(960, 544);
        hardrpg::Image glass = background.resized(480, 272).resized(240, 136).resized(960, 544);
        struct Touch {
          uint64_t t;
          int x, y;
          bool down;
        };
        std::vector<Touch> touches;
        if (o.count("touches"))
          for (auto &t : o["touches"].as_array())
            touches.push_back({uint64_t(number(t, "t")), int(number(t, "x")), int(number(t, "y")),
                               t.as_object().count("down") && t.as_object().at("down").as_boolean()});
        auto frames = o["frames"].as_array();
        uint64_t end = 0;
        for (auto &f : frames)
          end = std::max(end, uint64_t(number(f, "t")));
        auto out = array();
        bool down = false, wasDown = false;
        int fx = 0, fy = 0;
        size_t nextTouch = 0, nextFrame = 0;
        for (uint64_t t = 0; t <= end; ++t) {
          // A frame every 16 ms, and at each asked time.
          bool asked = nextFrame < frames.size() && uint64_t(number(frames[nextFrame], "t")) == t;
          if (t % 16 && !asked)
            continue;
          while (nextTouch < touches.size() && touches[nextTouch].t <= t) {
            down = touches[nextTouch].down;
            fx = touches[nextTouch].x, fy = touches[nextTouch].y;
            ++nextTouch;
          }
          if (down || wasDown)
            toasts.touch(down, down && !wasDown, fx, fy, t);
          else
            toasts.update(t);
          wasDown = down;
          while (nextFrame < frames.size() && uint64_t(number(frames[nextFrame], "t")) == t) {
            auto &f = frames[nextFrame++];
            auto row = object();
            auto &r = row.as_object();
            r["t"] = Json::integer_type(t);
            r["active"] = toasts.active();
            r["holding"] = toasts.holding();
            if (toasts.active()) {
              auto p = toasts.placement(t);
              r["name"] = toasts.current().name;
              r["x"] = Json::integer_type(std::lround(p.x));
              r["y"] = Json::integer_type(std::lround(p.y));
              r["alpha"] = std::round(p.alpha * 100) / 100;
            }
            out.as_array().push_back(row);
            auto path = text(f, "out");
            if (path.empty())
              continue;
            std::vector<uint8_t> pixels = background.rgba;
            if (toasts.active()) {
              auto p = toasts.placement(t);
              const auto &card = v.achievementToast(toasts.current());
              const int x0 = int(std::lround(p.x)), y0 = int(std::lround(p.y));
              const float r = 16, w = float(card.width), h = float(card.height);
              for (int y = std::max(0, y0); y < std::min(544, y0 + card.height); ++y)
                for (int x = std::max(0, x0); x < std::min(960, x0 + card.width); ++x) {
                  // The glass: blurred game inside the rounded card.
                  float px = x - x0 + 0.5f, py = y - y0 + 0.5f;
                  float qx = std::fabs(px - w / 2) - (w / 2 - r), qy = std::fabs(py - h / 2) - (h / 2 - r);
                  float d = std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - r;
                  float cover = std::max(0.f, std::min(1.f, 0.5f - d));
                  uint8_t *dst = &pixels[(size_t(y) * 960 + x) * 4];
                  const uint8_t *g = &glass.rgba[(size_t(y) * 960 + x) * 4];
                  for (int k = 0; k < 3; ++k)
                    dst[k] = uint8_t(dst[k] + (g[k] - dst[k]) * cover);
                  const uint8_t *src = &card.rgba[(size_t(y - y0) * card.width + (x - x0)) * 4];
                  float a = p.alpha;
                  for (int k = 0; k < 3; ++k)
                    dst[k] = uint8_t(std::min(255.f, src[k] * a + dst[k] * (1 - src[3] / 255.f * a)));
                }
            }
            png_image image{};
            image.version = PNG_IMAGE_VERSION;
            image.width = 960;
            image.height = 544;
            image.format = PNG_FORMAT_RGBA;
            png_image_write_to_file(&image, path.c_str(), 0, pixels.data(), 0, nullptr);
          }
        }
        auto result = object();
        result.as_object()["frames"] = out;
        std::cout << result.stringify() << "\n";
        return 0;
      } else if (arg == "--save-states")
        saveStates = value == "1";
      else if (arg == "--in-game")
        inGame = value; // the running game's settings key, as the engine has it
      else if (arg == "--cheat-replies")
        cheatReplies = value; // a JSON array: the script's answers, in order
      else if (arg == "--battery")
        battery = std::stoi(value);
      else if (arg == "--rename") {
        rename = value;
        edit = true;
      } else if (arg == "--text")
        text = value;
      else if (arg == "--welcome")
        welcome = value;
      else if (arg == "--language")
        languageArg = value;
      else if (arg == "--strings")
        stringFonts.push_back(value);
      else if (arg == "--strings-fallback")
        stringFallback = value;
      else if (arg == "--quick-start")
        quickStart = value == "yes"; // as the Vita: the saved library first
      else if (arg == "--returning") {
        settle = true;
        returning = value == "yes";
      }
      else
        throw std::runtime_error("Unknown preview option");
    }
    if (!stringFonts.empty()) {
      std::cout << strings(stringFonts, stringFallback).stringify() << "\n";
      return 0;
    }
    if (!script.empty()) {
      hardrpg::Model model(paths);
      model.unpackZips = true;
      std::cout << commands(model,
                            json5pp::parse(hardrpg::readFile(script, 1048576)))
                       .stringify()
                << "\n";
      return 0;
    }
    hardrpg::UI ui(paths, !quickStart);
    {
      std::time_t now = std::time(nullptr);
      ui.clockOffset = int(std::localtime(&now)->tm_gmtoff);
    }
    bool fromSnapshot = false;
    if (quickStart) {
      fromSnapshot = ui.showSnapshot();
      if (!fromSnapshot)
        ui.scanLibrary();
    }
    const unsigned scanFrom = ui.model.generation;
    ui.model.unpackZips = !std::getenv("HARDRPG_NO_UNPACK");
    std::vector<std::string> sounds;
    ui.sound = [&](Sound s) { sounds.push_back(soundName(s)); };
    if (settle) {
      // As the Vita does at boot: "yes" after a game handed back, "no" after
      // a fresh start.
      ui.model.settleActivity(returning);
      ui.loadHome();
    }
    // As the Vita does once the library shows (there on a worker thread).
    ui.syncReturnedGame();
    ui.batteryPercent = battery;
    if (welcome != "auto")
      ui.welcome.active = false;
    if (!languageArg.empty()) {
      // For this run only; the preferences keep their language.
      int lang = languageFromCode(languageArg);
      if (lang < 0)
        throw std::runtime_error("Unknown language");
      setLanguage(lang);
    }
    if (!text.empty())
      ui.enterText = [&](const std::string &, const std::string &, std::string &out) {
        out = text;
        return text != "--cancel";
      };
    if (edit)
      ui.editName = [&](const std::string &, std::string &out) {
        out = rename;
        return rename != "--cancel";
      };
    ui.search(search);
    // A stand-in for the game's cheat script: answers in turn, and each
    // request is reported back as "cmd:row".
    std::vector<std::string> cheatAnswers, cheatCalls;
    size_t cheatNext = 0;
    if (!cheatReplies.empty()) {
      auto answers = json5pp::parse(readFile(cheatReplies, 1 << 20)); // kept: the loop reads into it
      for (auto &r : answers.as_array())
        cheatAnswers.push_back(r.is_null() ? std::string() : r.stringify());
      ui.cheat = [&](const char *cmd, int row, std::string &reply) {
        cheatCalls.push_back(std::string(cmd) + ":" + std::to_string(row));
        if (cheatNext >= cheatAnswers.size() || cheatAnswers[cheatNext].empty()) {
          ++cheatNext;
          return false;
        }
        reply = cheatAnswers[cheatNext++];
        return true;
      };
    }
    if (!inGame.empty()) {
      Entry playing;
      if (!ui.model.activeGame(playing, inGame))
        throw std::runtime_error("No running game with that settings key");
      ui.saveStates = saveStates; // the MV/MZ runtime keeps save states
      ui.openInGame(playing);
    }
    // As the launcher loop does once on the home screen after an update.
    if(offerNews)ui.offerNews();
    if(!releaseFixture.empty())ui.offerRelease(newerRelease(readFile(releaseFixture,262144),HARDRPG_VERSION_TAG));
    hardrpg::View view(font);
    view.overlay = !inGame.empty();
    std::istringstream stream(actions);
    std::string action;
    while (std::getline(stream, action, ','))
      if (!action.empty()) {
        if (action.find("touch:") == 0) {
          int x, y;
          if (std::sscanf(action.c_str(), "touch:%d:%d", &x, &y) == 2)
            ui.touch(x, y);
        } else if (action.find("drag:") == 0) {
          // drag:x1:x2:y  a horizontal swipe on the front screen, 200 ms long.
          int x1, x2, y;
          if (std::sscanf(action.c_str(), "drag:%d:%d:%d", &x1, &x2, &y) == 3) {
            ui.homePointer(0, x1, y, 0);
            for (int step = 1; step <= 10; ++step)
              ui.homePointer(1, x1 + (x2 - x1) * step / 10, y, step * 20);
            ui.homePointer(2, x2, y, 200);
          }
        } else if (action.find("vdrag:") == 0) {
          // vdrag:x:y1:y2  a vertical swipe on the front screen, 200 ms long.
          int x, y1, y2;
          if (std::sscanf(action.c_str(), "vdrag:%d:%d:%d", &x, &y1, &y2) == 3) {
            ui.homePointer(0, x, y1, 0);
            for (int step = 1; step <= 10; ++step)
              ui.homePointer(1, x, y1 + (y2 - y1) * step / 10, step * 20);
            ui.homePointer(2, x, y2, 200);
          }
        } else if (action.find("sample:") == 0) {
          // sample:BUTTONS:LX:LY:RX:RY[:FX:FY]  what the controls test would read
          // from the Vita: a button bit mask, sticks, and one front touch.
          unsigned buttons;
          int lx, ly, rx, ry;
          float fx = -1, fy = -1;
          if (std::sscanf(action.c_str(), "sample:%u:%d:%d:%d:%d:%f:%f", &buttons, &lx, &ly, &rx, &ry, &fx, &fy) >= 5) {
            ui.controlsSample.buttons = uint16_t(buttons);
            ui.controlsSample.lx = lx, ui.controlsSample.ly = ly, ui.controlsSample.rx = rx, ui.controlsSample.ry = ry;
            if (fx >= 0)
              ui.controlsSample.front = {{0, fx, fy}};
          }
        } else if (action == "adopt-scan") {
          // The Vita's background scan finishing: read the library again into
          // a model of its own and hand it over.
          hardrpg::Model fresh(ui.model.paths, false);
          fresh.refresh();
          ui.adoptScan(fresh, scanFrom);
        } else if (action.find("sleep:") == 0) {
          // sleep:MS  draw, then let MS of real time pass (timed animations).
          view.draw(ui);
          std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(action.c_str() + 6)));
        } else if (action.find("steam-fixtures:") == 0) {
          // steam-fixtures:DIR  answer downloads from files instead of the
          // network: each URL's file is named by its last path part (query
          // dropped); storesearch answers with DIR/storesearch.json. Missing
          // files fail as offline does.
          auto dir = action.substr(15);
          hardrpg::ArtFetch::setTransport([dir](const std::string &url, const std::string &, std::string &out) {
            auto path = url.substr(0, url.find('?'));
            auto name = path.substr(path.find_last_of('/') + 1);
            if (url.find("/api/storesearch/") != std::string::npos)
              name = "storesearch.json";
            else if (url.find("steamcommunity.com/achievements/") != std::string::npos)
              name = "page-" + name + ".html";
            try {
              out = hardrpg::readFile(dir + "/" + name, 16 * 1024 * 1024);
              return true;
            } catch (const std::exception &) {
              return false;
            }
          });
        } else if (action == "fetch-achievements") {
          ui.fetchAchievementsAutomatically();
        } else if (action == "wait-achievements") {
          // Let the achievement lookups finish (up to a minute).
          for (int i = 0; i < 600 && (ui.achievementFetch || !ui.achievementQueue.empty()); ++i) {
            ui.pollAchievements();
            if (ui.achievementFetch)
              std::this_thread::sleep_for(std::chrono::milliseconds(100));
          }
        } else if (action == "measure-new-sizes") {
          // As the home loop does once the player has settled.
          ui.measureNewSizes();
        } else if (action == "wait-sizes") {
          // Let the games' sizes be measured (up to ten seconds).
          for (int i = 0; i < 2000 && ui.storageUsage.running(); ++i) {
            ui.pollSizes();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
          }
          ui.pollSizes();
        } else if (action == "wait-art") {
          // Let an artwork download finish (up to two minutes).
          for (int i = 0; i < 1200 && ui.artFetch && ui.artFetch->running() && ui.home.panel != Home::Artwork; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            ui.pollArt();
          }
          ui.pollArt();
        } else if (action == "draw") {
          // Draw as the device would, until artwork has loaded, so what the
          // view tells the UI (screenshot count, touch boxes) is known.
          for (int frame = 0; frame < 600 && ui.animating(); ++frame)
            ui.tick(1 / 60.0);
          view.draw(ui);
          auto start = std::chrono::steady_clock::now();
          while (view.pendingLoads && std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            view.draw(ui);
          }
          view.draw(ui);
        } else if (action.find("scroll:") == 0)
          ui.scroll(std::stoi(action.substr(7)));
        else if (action == "loadexec-fail")
          ui.launchFailed(-2139086818, "app0:/easyrpg.self");
        else
          ui.action(button(action));
      }
    for (int i = 0; i < 400 && (ui.rtpPending >= 0 || ui.rtpCheck || ui.service()); ++i)
      if (!ui.service())
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for (int frame = 0; frame < 600 && ui.animating(); ++frame)
      ui.tick(1 / 60.0);
    {
      std::time_t now = std::time(nullptr);
      char clock[8];
      std::strftime(clock, sizeof clock, "%H:%M", std::localtime(&now));
      ui.clockText = clock;
    }
    if (!snapshot.empty()) {
      // Let artwork finish loading on its thread, then end fades.
      view.draw(ui);
      auto start = std::chrono::steady_clock::now();
      while (view.pendingLoads && std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        view.draw(ui);
      }
      view.settle();
      view.draw(ui);
      view.save(snapshot);
    }
    if (interactive)
      preview(ui, view, sfx);
    auto state = object();
    state.as_object()["entries"] = listing(ui.model.list, paths);
    std::vector<Entry> visible;
    for (auto index : ui.visible())
      visible.push_back(ui.model.list[index]);
    state.as_object()["visibleEntries"] = listing(visible, paths);
    {
      // Home: its games in the order shown, and where the focus is.
      std::vector<Entry> shown;
      for (auto index : ui.homeList())
        shown.push_back(ui.model.list[index]);
      auto &o = state.as_object();
      o["homeEntries"] = listing(shown, paths);
      o["homeActive"] = ui.homeActive();
      o["homeTarget"] = ui.home.target;
      o["homeZone"] = int(ui.home.zone);
      o["homePanel"] = int(ui.home.panel);
      o["homeGrid"] = ui.home.grid();
      o["homeView"] = ui.home.view;
      o["gridScroll"] = ui.gridScroll;
      o["startView"] = ui.startView;
      o["listScroll"] = ui.listScroll;
      o["homeDetails"] = ui.home.details;
      o["homeShotFocus"] = ui.home.shotFocus;
      o["homeAchievementFocus"] = ui.home.achievementFocus;
      if (auto *entry = ui.home.details ? ui.homeEntry() : nullptr) {
        const auto &progress = ui.detailsAchievements(*entry);
        if (progress.available) {
          auto counts = object();
          counts.as_object()["earned"] = Json::integer_type(progress.earned);
          counts.as_object()["total"] = Json::integer_type(progress.total);
          counts.as_object()["percent"] = Json::integer_type(progress.percent());
          o["homeAchievementProgress"] = counts;
        }
      }
      o["homeViewing"] = ui.home.viewing;
      o["shotsShown"] = ui.shotsShown;
      o["homeSort"] = ui.home.sort;
      o["homeDirection"] = ui.home.direction;
      o["blurAdult"] = ui.blurAdult;
      o["menuSounds"] = ui.menuSounds;
      o["themeMusic"] = ui.themeMusic;
      o["menuSoundVolume"] = ui.effectsVolume;
      o["musicVolume"] = ui.musicVolume;
      o["themeFolder"] = ui.themeFolder();
      auto played = array();
      for (auto &name : sounds)
        played.as_array().push_back(name);
      o["sounds"] = played;
    }
    state.as_object()["query"] = ui.query;
    state.as_object()["engineFilter"] = ui.engineFilter;
    auto errors = array();
    for (auto &record : ui.errors) {
      auto e = object();
      e.as_object()["game"] = record.game;
      e.as_object()["timestamp"] = record.timestamp;
      errors.as_array().push_back(e);
    }
    state.as_object()["errors"] = errors;
    state.as_object()["message"] = ui.message;
    state.as_object()["launchRequested"] = ui.launchRequested;
    state.as_object()["launchFormat"] = ui.launchFormat;
    state.as_object()["launchExecutable"] = ui.launchExecutable;
    state.as_object()["launchingName"] = ui.launchingName;
    state.as_object()["preparationLabel"] = ui.preparationLabel;
    state.as_object()["rtpSelected"] = ui.rtpSelected;
    state.as_object()["missingRtp"] = ui.missingRtp;
    state.as_object()["missingKeyGame"] = ui.missingKeyGame;
    state.as_object()["missingKeyFolder"] = ui.missingKeyFolder;
    state.as_object()["page"] = int(ui.page);
    if (ui.page == Page::Achievements) {
      auto rows = array();
      for (const auto &achievement : ui.achievements.entries) {
        auto row = object();
        const bool concealed = achievement.concealed();
        if (!concealed)
          row.as_object()["id"] = achievement.id;
        row.as_object()["name"] = concealed ? std::string(tr("Hidden achievement")) : achievement.name;
        row.as_object()["description"] = concealed ? "" : achievement.description;
        row.as_object()["unlocked"] = achievement.unlocked;
        if (achievement.unlockedAt)
          row.as_object()["unlockedAt"] = Json::integer_type(achievement.unlockedAt);
        if (!achievement.icon.empty())
          row.as_object()["icon"] = achievement.icon;
        rows.as_array().push_back(row);
      }
      state.as_object()["achievements"] = rows;
      state.as_object()["achievementScroll"] = ui.achievementScroll;
      state.as_object()["achievementTotal"] = Json::integer_type(ui.achievements.total);
    }
    state.as_object()["inGame"] = ui.inGame;
    state.as_object()["inGameExit"] = int(ui.inGameExit);
    state.as_object()["inGameChanged"] = ui.inGameChanged;
    {
      auto calls = array();
      for (auto &c : cheatCalls)
        calls.as_array().push_back(c);
      state.as_object()["cheatCalls"] = calls;
      auto rows = array();
      for (auto &c : ui.cheatRows) {
        auto r = object();
        r.as_object()["k"] = c.kind;
        r.as_object()["l"] = c.label;
        r.as_object()["v"] = c.value;
        r.as_object()["on"] = c.on;
        rows.as_array().push_back(r);
      }
      state.as_object()["cheatRows"] = rows;
      state.as_object()["cheatTitle"] = ui.cheatTitle;
      state.as_object()["cheatEditRow"] = ui.cheatEditRow;
      state.as_object()["cheatEditValue"] = std::to_string(ui.cheatEditValue); // exact, even past 2^53
      state.as_object()["cheatEditText"] = ui.cheatEditRow >= 0 ? ui.cheatEditText() : std::string();
    }
    state.as_object()["display"] = ui.displayValues;
    state.as_object()["releaseLines"] = int(ui.releaseReport.size());
    state.as_object()["releaseScroll"] = ui.releaseScroll;
    state.as_object()["releaseTag"] = ui.releaseNotice.tag;
    state.as_object()["releaseIsNews"] = ui.releaseIsNews;
    state.as_object()["releaseIsSupport"] = ui.releaseIsSupport;
    state.as_object()["newsSeen"] = ui.newsSeen;
    state.as_object()["controls"] = ui.controls.json();
    state.as_object()["controlsTesting"] = ui.controlsTesting;
    state.as_object()["controlsPad"] = ui.controlsPad;
    state.as_object()["controlsAdvanced"] = ui.controlsAdvanced;
    state.as_object()["controlPicking"] = ui.controlPicking;
    state.as_object()["gameOptions"] = ui.gameOptions;
    state.as_object()["configuredGame"] = ui.gameOptions ? ui.gameEntry.name : "";
    state.as_object()["gameConfigKey"] = ui.gameOptions ? key(ui.gameEntry.node.identity(paths)) : "";
    state.as_object()["gameSettings"] = ui.gameOptions ? ui.model.gameSettings(ui.gameEntry) : object();
    state.as_object()["setting"] = ui.setting;
    {
      auto rows = array();
      if (ui.page == Page::Remove)
        rows.as_array().push_back(ui.removePath(ui.removeQuestions[ui.removeStep]));
      state.as_object()["removeQuestion"] = rows;
    }
    state.as_object()["settingFirst"] = ui.settingFirst;
    state.as_object()["automaticUpdates"] = ui.automaticUpdates;
    state.as_object()["focus"] = int(ui.focus);
    {
      // Storage: the games by size, and what the page's cards show; bytes as text, exact past
      // the 32 bits a JSON integer has here.
      auto storage = object();
      auto rows = array();
      for (auto &r : ui.storageRows()) {
        auto j = object();
        const auto size = ui.gameSize(ui.model.list[r.index]);
        j.as_object()["name"] = ui.model.list[r.index].name;
        j.as_object()["files"] = std::to_string(size.files);
        j.as_object()["unpacked"] = std::to_string(size.unpacked);
        rows.as_array().push_back(j);
      }
      storage.as_object()["games"] = rows;
      storage.as_object()["total"] = std::to_string(ui.gamesBytes());
      storage.as_object()["data"] = std::to_string(ui.storageData);
      storage.as_object()["running"] = ui.storageUsage.running();
      auto devices = array();
      for (auto &d : ui.storageDevices) {
        auto j = object();
        j.as_object()["root"] = d.root;
        j.as_object()["games"] = std::to_string(ui.gamesBytes(d.root));
        j.as_object()["known"] = d.capacity > 0 && d.free >= 0 && d.free <= d.capacity;
        devices.as_array().push_back(j);
      }
      storage.as_object()["devices"] = devices;
      state.as_object()["storage"] = storage;
    }
    state.as_object()["errorScroll"] = ui.errorScroll;
    state.as_object()["errorLines"] = int(ui.errorReport.size());
    state.as_object()["fromSnapshot"] = fromSnapshot;
    state.as_object()["exitRequested"] = ui.exitRequested;
    state.as_object()["browserOpen"] = bool(ui.browser);
    state.as_object()["browserPath"] = ui.browser ? ui.browser->path : "";
    state.as_object()["language"] = std::string(languageCode(language()));
    state.as_object()["welcomeActive"] = ui.welcome.active;
    state.as_object()["welcomeSlide"] = ui.welcome.slide;
    state.as_object()["welcomeSeen"] = ui.welcomeSeen;
    state.as_object()["autoGameInfo"] = ui.autoGameInfo;
    state.as_object()["confirmButton"] = std::string(confirmButtonCode(confirmButton()));
    {
      // Save backups: the pages' state and what is on disk for the open game.
      auto saves = object();
      auto &o = saves.as_object();
      o["key"] = ui.backupKey;
      o["installed"] = ui.backupGame.installed;
      o["keep"] = ui.backupKeep;
      o["question"] = int(ui.saveQuestion);
      o["slotIndex"] = ui.slotIndex;
      o["adoptFrom"] = ui.adoptFrom;
      auto version = [](const SaveVersion &v) {
        auto j = object();
        j.as_object()["why"] = v.why;
        j.as_object()["saved"] = Json::integer_type(v.saved);
        j.as_object()["size"] = Json::integer_type(v.size);
        j.as_object()["map"] = v.mapName;
        return j;
      };
      auto slots = array();
      for (auto &s : ui.saveSlots) {
        auto j = object();
        j.as_object()["name"] = s.name;
        j.as_object()["number"] = s.number;
        j.as_object()["present"] = s.present;
        j.as_object()["target"] = s.target;
        auto versions = array();
        for (auto &v : s.versions)
          versions.as_array().push_back(version(v));
        j.as_object()["versions"] = versions;
        if (s.present)
          j.as_object()["now"] = version(s.now);
        j.as_object()["last"] = s.last;
        slots.as_array().push_back(j);
      }
      o["slots"] = slots;
      auto shown = array();
      for (auto &v : ui.shownVersions())
        shown.as_array().push_back(version(v));
      o["shown"] = shown;
      auto rows = array();
      for (auto &r : ui.saveRows())
        rows.as_array().push_back(Json::integer_type(int(r.first)));
      o["rows"] = rows;
      auto games = array();
      for (auto &g : ui.backupGames) {
        auto j = object();
        j.as_object()["key"] = g.key;
        j.as_object()["name"] = g.name;
        j.as_object()["installed"] = g.installed;
        j.as_object()["slots"] = g.slots;
        games.as_array().push_back(j);
      }
      o["games"] = games;
      state.as_object()["saves"] = saves;
    }
    std::cout << state.stringify() << "\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
