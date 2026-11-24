#pragma once
// Test builds only (HARDRPG_LAUNCHER_BENCH): drives the home screen by
// itself and writes how long it took to show and to move, then quits.
// Remote input does not reach the launcher, so the bench presses buttons.
//
// ux0:/data/hardrpg/launcher-bench.txt names the mode to test ("list",
// "carousel", "grid", or "stress"); without it the launcher runs as usual.
// The report goes to ux0:/data/hardrpg/launcher-bench-<mode>.txt. The view
// is not saved: the player's preferences stay as they were.
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
#include "ui.h"
#include "view.h"
#include <SDL.h>
#include <algorithm>
#include <cstdio>
#include <malloc.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include "../vita_startup_timer.h"
#include <string>
#include <vector>

namespace hardrpg {
struct PresentProfile {
  double uploadMs = 0, glDrawMs = 0, deleteMs = 0, swapMs = 0;
  int texNew = 0, texSub = 0, texRealloc = 0, texDeleted = 0, quads = 0, texTotal = 0;
  size_t uploadBytes = 0;
};

struct FrameRecord {
  const char *phase = "";
  double deltaMs = 0;    // frame-to-frame wall delta during continuous motion (0 if first after idle)
  double totalMs = 0;    // action + draw + present
  double preLoopMs = 0;  // loop work before action (scan, auto-info, theme, etc.)
  double inputMs = 0;
  double drawMs = 0;
  double presentMs = 0;
  double uploadMs = 0, glDrawMs = 0, swapMs = 0;
  int texNew = 0, texSub = 0, texRealloc = 0, quads = 0;
  size_t uploadBytes = 0;
  int button = 0, target = 0;
  int layersRebuilt = 0, glyphsRendered = 0;
  std::string rebuiltNames, gameName, preDetail;
  View::DrawProfile dp;
};

struct LauncherBench {
  bool on = false;
  bool stressMode = false;
  int view = -1;
  std::string name;
  std::vector<std::pair<std::string, double>> marks; // ms since the process started

  // Classic modes (list / grid / carousel)
  enum Phase { Settle, Moves, Idle, Switch, SwitchLoad, Done } phase = Settle;
  uint32_t phaseAt = 0, nextAt = 0, switchAt = 0;
  int presses = 0, idleRedraws = 0, settleRedraws = 0, switchRedraws = 0;
  std::vector<double> pressFrames, otherFrames;
  double switchFirst = -1, switchReady = -1;
  bool redraw = false;
  bool loaderAtEnd = false;
  int themeAtEnd = 0, userKB = -1, cdramKB = -1, heapKB = -1;
  static constexpr int pressCount = 40, pressGap = 120;

  // Stress mode state machine
  enum StressPhase {
    S_Settle,
    S_CarouselFast,
    S_CarouselBrowse,
    S_DetailsOpenClose,
    S_Filters,
    S_EngineTabs,
    S_TouchFling,
    S_GridScroll,
    S_ListScroll,
    S_Done
  } sPhase = S_Settle;
  int sStep = 0;
  int sSub = 0;
  uint32_t sNextAt = 0;
  int sTouchTick = 0;
  std::vector<FrameRecord> records;

  const char *stressPhaseName(StressPhase p) const {
    switch (p) {
    case S_Settle: return "settle";
    case S_CarouselFast: return "carousel_fast";
    case S_CarouselBrowse: return "carousel_browse";
    case S_DetailsOpenClose: return "details_open_close";
    case S_Filters: return "filters";
    case S_EngineTabs: return "engine_tabs";
    case S_TouchFling: return "touch_fling";
    case S_GridScroll: return "grid_scroll";
    case S_ListScroll: return "list_scroll";
    default: return "done";
    }
  }

  void snapshot(const UI &ui, bool artLoader) {
    loaderAtEnd = artLoader;
    themeAtEnd = int(ui.themeSources().size());
    SceKernelFreeMemorySizeInfo mem{};
    mem.size = sizeof mem;
    if (sceKernelGetFreeMemorySize(&mem) >= 0) {
      userKB = mem.size_user / 1024;
      cdramKB = mem.size_cdram / 1024;
    }
    struct mallinfo mi = mallinfo();
    heapKB = int(mi.uordblks / 1024);
  }

  void load() {
    FILE *f = std::fopen("ux0:/data/hardrpg/launcher-bench.txt", "r");
    if (!f)
      return;
    char word[32] = {};
    if (std::fscanf(f, "%31s", word) == 1) {
      name = word;
      if (name == "stress") {
        stressMode = true;
        view = Home::Carousel;
        on = true;
      } else {
        view = name == "list" ? Home::List : name == "grid" ? Home::Grid : name == "carousel" ? Home::Carousel : -1;
        on = view >= 0;
      }
    }
    std::fclose(f);
  }

  void mark(const char *what) {
    if (on)
      marks.push_back({what, sceKernelGetProcessTimeWide() / 1000.0});
  }

  void apply(UI &ui) {
    if (!on)
      return;
    ui.home.view = view;
    ui.home.position = ui.home.target;
    ui.welcome.active = false;
  }

  void shown() {
    mark("first_frame_shown");
    phase = Settle;
    sPhase = S_Settle;
    phaseAt = sNextAt = SDL_GetTicks();
  }

  Button nextStress(UI &ui, bool artLoader) {
    uint32_t now = SDL_GetTicks();
    if (sPhase == S_Settle) {
      // Wait 2.6 s so background scan + 2s auto-info/achievements trigger during settle.
      if (now - phaseAt >= 2600) {
        sPhase = S_CarouselFast;
        sStep = 0;
        sNextAt = now;
        mark("stress_carousel_fast");
      }
      return Button::None;
    }
    if (sPhase == S_CarouselFast) {
      // 46 Right (full library sweep) + 15 Left at 110 ms (hold-repeat cadence).
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep < 46) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Right;
      }
      if (sStep < 61) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Left;
      }
      if (int32_t(now - sNextAt) >= 400) {
        sPhase = S_CarouselBrowse;
        sStep = 0;
        sNextAt = now;
        mark("stress_carousel_browse");
      }
      return Button::None;
    }
    if (sPhase == S_CarouselBrowse) {
      // 14 slower steps (380 ms apart) so hero backgrounds load & crossfade + themes trigger.
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep < 14) {
        ++sStep;
        sNextAt = now + 380;
        return (sStep <= 7) ? Button::Left : Button::Right;
      }
      if (int32_t(now - sNextAt) >= 500) {
        // Jump to index 0 so DetailsOpenClose hits a predictable diverse set of games.
        ui.home.target = 0;
        ui.home.position = 0;
        redraw = true;
        sPhase = S_DetailsOpenClose;
        sStep = 0;
        sSub = 0;
        sNextAt = now + 300;
        mark("stress_details");
      }
      return Button::None;
    }
    if (sPhase == S_DetailsOpenClose) {
      // Open & close details on 8 games (stepping by 4 games each time across the 47-game list).
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      const int gameCount = 8;
      if (sStep >= gameCount) {
        sPhase = S_Filters;
        sStep = 0;
        sNextAt = now + 200;
        mark("stress_filters");
        return Button::None;
      }
      if (sSub == 0) {
        // Skip folders (collections open immediately instead of details).
        auto *e = ui.homeEntry();
        if (!e || e->kind == Kind::Folder) {
          sNextAt = now + 120;
          return Button::Right;
        }
        sSub = 1;
        sNextAt = now + 650; // let details slide in + shots load
        return Button::Cross;
      }
      if (sSub == 1) {
        sSub = 2;
        sNextAt = now + 450; // let details slide out
        return Button::Circle;
      }
      if (sSub < 6) {
        ++sSub;
        sNextAt = now + 110;
        return Button::Right;
      }
      ++sStep;
      sSub = 0;
      sNextAt = now + 150;
      return Button::None;
    }
    if (sPhase == S_Filters) {
      // Open filter panel, apply sort/engine/fav filters, reset, close.
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      // Sequence of buttons to open Filter (Up -> toolbarFocus=3 -> Cross),
      // navigate & toggle several filters, reset, close.
      static const Button seq[] = {
          Button::Up,     // toolbar (focus defaults to 3 = Filter!)
          Button::Cross,  // open Filter panel (slides shelf left)
          Button::Down,   // move to engine 1 (VX)
          Button::Cross,  // hide VX
          Button::Down,   // move to engine 2 (VX Ace)
          Button::Cross,  // hide VX Ace (big list change!)
          Button::Cross,  // unhide VX Ace
          Button::Up,     // back to VX
          Button::Cross,  // unhide VX
          Button::Up,     // back to XP
          Button::Up,     // wrap to Reset
          Button::Up,     // Play time sort
          Button::Cross,  // sort by Play time
          Button::Up,     // Name sort
          Button::Cross,  // sort by Name A-Z
          Button::Cross,  // sort by Name Z-A
          Button::Up,     // Last played sort
          Button::Cross,  // sort by Recent
          Button::Down,   // Name
          Button::Down,   // Play time
          Button::Down,   // Reset
          Button::Cross,  // Reset all filters
          Button::Circle, // close Filter panel (slides shelf back)
          Button::Down    // return to Shelf
      };
      constexpr int seqLen = int(sizeof(seq) / sizeof(seq[0]));
      if (sStep < seqLen) {
        Button b = seq[sStep++];
        sNextAt = now + (b == Button::Cross || b == Button::Circle ? 320 : 140);
        return b;
      }
      sPhase = S_EngineTabs;
      sStep = 0;
      sNextAt = now + 200;
      mark("stress_tabs");
      return Button::None;
    }
    if (sPhase == S_EngineTabs) {
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep < 10) {
        Button b = (sStep < 5) ? Button::R : Button::L;
        ++sStep;
        sNextAt = now + 320;
        return b;
      }
      // Make sure we are back on All (engineFilter = 0).
      if (ui.engineFilter != 0) {
        ui.engineFilter = 0;
        ui.home.target = 0;
        ui.home.position = 0;
        redraw = true;
      }
      sPhase = S_TouchFling;
      sStep = 0;
      sTouchTick = 0;
      sNextAt = now + 300;
      mark("stress_touch_fling");
      return Button::None;
    }
    if (sPhase == S_TouchFling) {
      // 4 touch flings (2 left-to-right, 2 right-to-left), driven step-by-step at 60Hz.
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep >= 4) {
        ui.setView(Home::Grid, false);
        redraw = true;
        sPhase = S_GridScroll;
        sStep = 0;
        sSub = 0;
        sNextAt = now + 400;
        mark("stress_grid");
        return Button::None;
      }
      bool forward = (sStep < 2);
      int x0 = forward ? 780 : 180;
      int x1 = forward ? 180 : 780;
      const int steps = 10;
      if (sTouchTick == 0) {
        ui.homePointer(0, x0, 300, now);
        ++sTouchTick;
        redraw = true;
      } else if (sTouchTick <= steps) {
        int x = x0 + (x1 - x0) * sTouchTick / steps;
        ui.homePointer(1, x, 300, now);
        ++sTouchTick;
        redraw = true;
      } else {
        ui.homePointer(2, x1, 300, now);
        sTouchTick = 0;
        ++sStep;
        sNextAt = now + 700; // let fling settle
        redraw = true;
      }
      return Button::None;
    }
    if (sPhase == S_GridScroll) {
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep < 14) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Down;
      }
      if (sStep < 24) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Up;
      }
      if (sStep == 24) {
        ++sStep;
        sNextAt = now + 500;
        return Button::Cross; // open details from grid
      }
      if (sStep == 25) {
        ++sStep;
        sNextAt = now + 450;
        return Button::Circle; // close details
      }
      snapshot(ui, artLoader);
      ui.setView(Home::List, false);
      redraw = true;
      sPhase = S_ListScroll;
      sStep = 0;
      sNextAt = now + 300;
      mark("stress_list");
      return Button::None;
    }
    if (sPhase == S_ListScroll) {
      if (int32_t(now - sNextAt) < 0)
        return Button::None;
      if (sStep < 25) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Down;
      }
      if (sStep < 40) {
        ++sStep;
        sNextAt = now + 110;
        return Button::Up;
      }
      sPhase = S_Done;
      mark("stress_done");
      return Button::None;
    }
    return Button::None;
  }

  Button next(UI &ui, bool artLoader) {
    if (!on)
      return Button::None;
    if (stressMode)
      return nextStress(ui, artLoader);
    if (phase == Done)
      return Button::None;
    uint32_t now = SDL_GetTicks();
    if (phase == Settle && now - phaseAt >= 2000) {
      phase = Moves;
      phaseAt = nextAt = now;
    }
    if (phase == Moves && now >= nextAt) {
      nextAt = now + pressGap;
      bool back = presses >= pressCount / 2;
      ++presses;
      if (presses >= pressCount) {
        phase = Idle;
        phaseAt = now + 500;
      }
      if (ui.home.list())
        return back ? Button::Up : Button::Down;
      return back ? Button::Left : Button::Right;
    }
    if (phase == Idle && int32_t(now - phaseAt) >= 3000) {
      snapshot(ui, artLoader);
      if (view == Home::List) {
        phase = Switch;
        switchAt = now;
        ui.setView(Home::Carousel, false);
        redraw = true;
      } else
        phase = Done;
    }
    return Button::None;
  }

  bool takeRedraw() {
    bool r = redraw;
    redraw = false;
    return r;
  }

  void recordStress(const FrameRecord &rec) {
    if (!on || !stressMode)
      return;
    FrameRecord r = rec;
    r.phase = stressPhaseName(sPhase);
    records.push_back(std::move(r));
  }

  void frame(double ms, bool pressed, bool loading) {
    if (!on || stressMode)
      return;
    uint32_t now = SDL_GetTicks();
    if (phase == Settle)
      ++settleRedraws;
    else if (phase == Moves || (phase == Idle && int32_t(now - phaseAt) < 0))
      (pressed ? pressFrames : otherFrames).push_back(ms);
    else if (phase == Idle)
      ++idleRedraws;
    else if (phase == Switch) {
      switchFirst = now - switchAt;
      phase = SwitchLoad;
    } else if (phase == SwitchLoad) {
      ++switchRedraws;
      if (!loading) {
        switchReady = now - switchAt;
        phase = Done;
      } else if (now - switchAt > 15000)
        phase = Done;
    }
  }

  bool done() const { return on && (stressMode ? sPhase == S_Done : phase == Done); }

  static std::string stats(std::vector<double> v) {
    if (v.empty())
      return "none";
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v)
      sum += x;
    int over19 = int(std::count_if(v.begin(), v.end(), [](double x) { return x > 19.5; }));
    int over33 = int(std::count_if(v.begin(), v.end(), [](double x) { return x > 33.5; }));
    char buf[180];
    std::snprintf(buf, sizeof buf, "n=%d mean=%.1f p50=%.1f p95=%.1f max=%.1f ms (>19.5=%d >33.5=%d)",
                  int(v.size()), sum / v.size(), v[v.size() / 2],
                  v[std::min(v.size() - 1, v.size() * 95 / 100)], v.back(), over19, over33);
    return buf;
  }

  void reportStress(FILE *f, const UI &ui) const {
    const char *phases[] = {"settle", "carousel_fast", "carousel_browse", "details_open_close",
                            "filters", "engine_tabs", "touch_fling", "grid_scroll", "list_scroll"};
    int totalDropped = 0, totalAnimated = 0;
    for (const char *ph : phases) {
      std::vector<double> deltas, totals, preLoops, inputs, draws, uploads, glDraws, swaps;
      int texNew = 0, texSub = 0, texRealloc = 0, layers = 0, glyphs = 0;
      double maxRecv = 0, maxList = 0, maxHero = 0, maxCards = 0, maxCap = 0, maxDet = 0, maxAch = 0, maxTool = 0, maxPan = 0, maxHint = 0, maxGen = 0;
      for (const auto &r : records) {
        if (std::string(r.phase) != ph)
          continue;
        if (r.deltaMs > 0) {
          deltas.push_back(r.deltaMs);
          ++totalAnimated;
          if (r.deltaMs > 19.5)
            ++totalDropped;
        }
        totals.push_back(r.totalMs);
        preLoops.push_back(r.preLoopMs);
        inputs.push_back(r.inputMs);
        draws.push_back(r.drawMs);
        uploads.push_back(r.uploadMs);
        glDraws.push_back(r.glDrawMs);
        swaps.push_back(r.swapMs);
        texNew += r.texNew;
        texSub += r.texSub;
        texRealloc += r.texRealloc;
        layers += r.layersRebuilt;
        glyphs += r.glyphsRendered;
        maxRecv = std::max(maxRecv, r.dp.receiveArt);
        maxList = std::max(maxList, r.dp.homeList);
        maxHero = std::max(maxHero, r.dp.hero);
        maxCards = std::max(maxCards, r.dp.cards);
        maxCap = std::max(maxCap, r.dp.caption);
        maxDet = std::max(maxDet, r.dp.details);
        maxAch = std::max(maxAch, r.dp.detailsAch);
        maxTool = std::max(maxTool, r.dp.toolbar);
        maxPan = std::max(maxPan, r.dp.panels);
        maxHint = std::max(maxHint, r.dp.hints);
        maxGen = std::max(maxGen, r.dp.genCover);
      }
      std::fprintf(f, "\n=== PHASE: %s ===\n", ph);
      std::fprintf(f, "  frameDelta (vsync): %s\n", stats(deltas).c_str());
      std::fprintf(f, "  totalFrame (in+dr+pr): %s\n", stats(totals).c_str());
      std::fprintf(f, "  preLoop: %s\n", stats(preLoops).c_str());
      std::fprintf(f, "  input:   %s\n", stats(inputs).c_str());
      std::fprintf(f, "  draw:    %s\n", stats(draws).c_str());
      std::fprintf(f, "  upload:  %s\n", stats(uploads).c_str());
      std::fprintf(f, "  glDraw:  %s\n", stats(glDraws).c_str());
      std::fprintf(f, "  swap:    %s\n", stats(swaps).c_str());
      std::fprintf(f, "  counts: texNew=%d texSub=%d texRealloc=%d layers=%d glyphs=%d\n",
                   texNew, texSub, texRealloc, layers, glyphs);
      std::fprintf(f, "  draw max (ms): recv=%.2f list=%.2f hero=%.2f cards=%.2f cap=%.2f det=%.2f ach=%.2f tool=%.2f pan=%.2f hint=%.2f gen=%.2f\n",
                   maxRecv, maxList, maxHero, maxCards, maxCap, maxDet, maxAch, maxTool, maxPan, maxHint, maxGen);
    }
    std::fprintf(f, "\n=== OVERALL ===\n");
    std::fprintf(f, "animated frames: %d, dropped (>19.5ms): %d (%.2f%%)\n",
                 totalAnimated, totalDropped, totalAnimated ? 100.0 * totalDropped / totalAnimated : 0.0);

    // Top 30 worst frames by max(deltaMs, totalMs, preLoopMs)
    std::vector<size_t> order(records.size());
    for (size_t i = 0; i < order.size(); ++i)
      order[i] = i;
    auto severity = [&](const FrameRecord &r) {
      return std::max({r.deltaMs, r.totalMs, r.preLoopMs});
    };
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      return severity(records[a]) > severity(records[b]);
    });
    std::fprintf(f, "\n=== TOP 30 WORST FRAMES ===\n");
    for (size_t k = 0; k < std::min<size_t>(30, order.size()); ++k) {
      const auto &r = records[order[k]];
      std::fprintf(f,
                   "#%02d [%s] delta=%.1f total=%.1f pre=%.1f%s%s%s in=%.1f dr=%.1f (up=%.1f gl=%.1f sw=%.1f) btn=%d tgt=%d q=%d new=%d sub=%d realloc=%d upKB=%u lay=%d[%s] gly=%d game=%s\n",
                   int(k + 1), r.phase, r.deltaMs, r.totalMs, r.preLoopMs,
                   r.preDetail.empty() ? "" : "[", r.preDetail.c_str(), r.preDetail.empty() ? "" : "]",
                   r.inputMs, r.drawMs,
                   r.uploadMs, r.glDrawMs, r.swapMs, r.button, r.target, r.quads,
                   r.texNew, r.texSub, r.texRealloc, unsigned(r.uploadBytes / 1024),
                   r.layersRebuilt, r.rebuiltNames.c_str(), r.glyphsRendered, r.gameName.c_str());
    }
    (void)ui;
  }

  void report(const UI &ui, const View &view, bool artLoader, bool releaseStarted, bool releaseDeferred, bool gameInfoStarted) {
    std::string path = "ux0:/data/hardrpg/launcher-bench-" + name + ".txt";
    FILE *f = std::fopen(path.c_str(), "w");
    if (!f)
      return;
    std::fprintf(f, "view %s, games %d\n", name.c_str(), int(ui.model.list.size()));
    const char *phases[48];
    uint64_t us[48];
    int n = vitaStartupTimerBenchMarks(phases, us, 48);
    for (int i = 0; i < n; ++i)
      std::fprintf(f, "boot %-28s %9.1f ms\n", phases[i], us[i] / 1000.0);
    for (auto &m : marks)
      std::fprintf(f, "mark %-22s %9.1f ms\n", m.first.c_str(), m.second);
    if (stressMode) {
      reportStress(f, ui);
    } else {
      std::fprintf(f, "redraws while settling (2 s after shown): %d\n", settleRedraws);
      std::fprintf(f, "press frames (%d presses, %d ms apart): %s\n", pressCount, pressGap, stats(pressFrames).c_str());
      std::fprintf(f, "other frames during presses: %s\n", stats(otherFrames).c_str());
      std::fprintf(f, "redraws while idle (3 s): %d\n", idleRedraws);
      std::fprintf(f, "art loader running after idle: %s\n", loaderAtEnd ? "yes" : "no");
      std::fprintf(f, "title music sources to prepare: %d\n", themeAtEnd);
      std::fprintf(f, "release check: %s\n", releaseStarted ? "started" : releaseDeferred ? "deferred (not started)" : "off");
      std::fprintf(f, "game info lookup: %s\n", gameInfoStarted ? "started" : "not started");
      if (switchFirst >= 0)
        std::fprintf(f, "switch to carousel: first frame %.0f ms, pictures ready %.0f ms (%d redraws)\n", switchFirst, switchReady,
                     switchRedraws);
    }
    std::fprintf(f, "\nafter bench: free user memory %d KB, free cdram %d KB, heap in use %d KB\n", userKB, cdramKB, heapKB);
    std::fclose(f);
    (void)view;
    (void)artLoader;
  }
};
} // namespace hardrpg
#endif
