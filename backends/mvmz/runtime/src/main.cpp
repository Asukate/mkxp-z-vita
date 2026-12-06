// main.cpp - host spike runner.
//
// Boots the game scripts on QuickJS with the DOM/canvas shim and renders
// the CPU rasterizer's canvas output through GLES2. Goal for this phase:
// reach Scene_Title with the title graphic visible.

#include "jsbridge.h"
#include "host_fs.h"
#include "canvas2d.h"
#include "dom_shim.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unistd.h>

#include <SDL2/SDL.h>
#include <cstdio>

extern "C" {
#include "quickjs.h"
}

static dom::Window g_win;
static JSRuntime *g_rt = nullptr;
static JSContext *g_ctx = nullptr;
static SDL_Window *g_sdlWin = nullptr;
static SDL_Renderer *g_sdlRenderer = nullptr;
static SDL_Texture *g_gameTex = nullptr;
static int g_texW = 0, g_texH = 0;
// per-canvas cached texture so multiple DOM canvases don't clobber each other
static std::unordered_map<dom::Canvas *, SDL_Texture *> g_canvasTex;

static void initSDL() {
    g_sdlRenderer = SDL_CreateRenderer(g_sdlWin, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_sdlRenderer) {
        g_sdlRenderer = SDL_CreateRenderer(g_sdlWin, -1, 0);
    }
}

static void uploadCanvas(dom::Canvas *c) {
    if (!c->dirty) return;
    SDL_Texture *tex = nullptr;
    auto it = g_canvasTex.find(c);
    if (it != g_canvasTex.end()) tex = it->second;
    // recreate when the canvas size changed (GameCanvas starts at 1x1 and
    // resizes to 816x624 after appendChild)
    if (tex) {
        int tw = 0, th = 0;
        SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th);
        if (tw != c->width || th != c->height) {
            SDL_DestroyTexture(tex);
            g_canvasTex.erase(c);
            tex = nullptr;
        }
    }
    if (!tex) {
        tex = SDL_CreateTexture(g_sdlRenderer, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING,
                                c->width, c->height);
        if (!tex) return;
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        g_canvasTex[c] = tex;
    }
    SDL_UpdateTexture(tex, nullptr, c->pixels.data(), c->width * 4);
    c->dirty = false;
}

static void renderCanvas(dom::Canvas *c) {
    uploadCanvas(c);
    auto it = g_canvasTex.find(c);
    if (it == g_canvasTex.end()) return;
    SDL_Rect dst = {c->offsetX, c->offsetY, c->width, c->height};
    SDL_RenderCopy(g_sdlRenderer, it->second, nullptr, &dst);
}

// ---- boot -----------------------------------------------------------------

static bool loadScript(const std::string &path) {
    jsbridge::BootResult r = jsbridge::evalFile(g_ctx, path);
    if (!r.ok) {
        printf("[boot] ERROR in %s: %s\n", path.c_str(), r.error.c_str());
        return false;
    }
    return true;
}

static bool bootGame(const std::string &root) {
    host::hostimpl::setGameRoot(root);
    canvas2d::init();
    canvas2d::loadFont("GameFont", root + "/fonts/Eczar-Regular.ttf");

    g_rt = JS_NewRuntime();
    g_ctx = JS_NewContext(g_rt);
    g_win.gameRoot = root;
    jsbridge::install(g_ctx, &g_win);

    // engine polyfills: RegExp.$1 statics used by YEP plugins
    {
        FILE *pf = fopen("polyfills.js", "rb");
        if (!pf) {
            char exePath[4096];
            ssize_t n = readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
            if (n > 0) {
                exePath[n] = '\0';
                std::string dir = exePath;
                dir = dir.substr(0, dir.find_last_of('/'));
                pf = fopen((dir + "/polyfills.js").c_str(), "rb");
            }
        }
        if (pf) {
            fseek(pf, 0, SEEK_END);
            long sz = ftell(pf);
            fseek(pf, 0, SEEK_SET);
            std::vector<char> buf(sz + 1);
            if (sz > 0 && fread(buf.data(), 1, sz, pf) == (size_t)sz) {
                buf[sz] = '\0';
                JS_Eval(g_ctx, buf.data(), sz, "polyfills.js", JS_EVAL_TYPE_GLOBAL);
            }
            fclose(pf);
        }
    }

    const std::string jsDir = root + "/js";
    // plugins.js must be first: it defines $plugins, which PluginManager.setup
    // (called from main.js) iterates to load enabled plugins via script tags.
    const char *scripts[] = {
        "plugins.js",
        "libs/pixi.js",
        "libs/pixi-tilemap.js",
        "libs/pixi-picture.js",
        "libs/fpsmeter.js",
        "libs/lz-string.js",
        "libs/iphone-inline-video.browser.js",
        "rpg_core.js",
        "rpg_managers.js",
        "rpg_objects.js",
        "rpg_scenes.js",
        "rpg_sprites.js",
        "rpg_windows.js",
    };
    for (const char *s : scripts) {
        if (!loadScript(jsDir + "/" + s)) return false;
    }

    // Same engine-side helpers as the Vita boot (FH_HELPERS=path).
    if (const char *helpers = getenv("FH_HELPERS"))
        if (!loadScript(helpers)) return false;

    // main.js sets window.onload -> SceneManager.run(Scene_Boot)
    if (!loadScript(jsDir + "/main.js")) return false;
    printf("[boot] main.js loaded, firing onload\n");
    fflush(stdout);

    // Native stock MV methods, as on the Vita (FH_NATIVES=path to mv_natives.js).
    if (const char *natives = getenv("FH_NATIVES"))
        if (!loadScript(natives)) return false;

    // Scripted profiler, as on the Vita (FH_PROFILE_HOOKS=path). It reads
    // and writes ux0:/data/... relative to the working directory.
    if (const char *hooks = getenv("FH_PROFILE_HOOKS"))
        if (!loadScript(hooks)) return false;

    // main.js sets window.onload -> SceneManager.run(Scene_Boot)
    jsbridge::fireOnload(g_ctx);
    return true;
}

int main(int argc, char **argv) {
    std::string root = (argc > 1) ? argv[1]
                                  : "game/www";

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("[sdl] init failed: %s\n", SDL_GetError());
        return 1;
    }
    g_sdlWin = SDL_CreateWindow("VitaRuntime spike - Fear & Hunger",
                                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                816, 624, SDL_WINDOW_SHOWN);
    SDL_SetWindowMinimumSize(g_sdlWin, 816, 624);
    if (!g_sdlWin) {
        printf("[sdl] window failed: %s\n", SDL_GetError());
        return 1;
    }
    initSDL();

    if (!bootGame(root)) {
        printf("[boot] failed; entering error loop (close window to exit)\n");
    }

    // map SDL scancodes to browser keyCodes the engine's keyMapper expects
    static const std::unordered_map<SDL_Scancode, int> kKeyMap = {
        {SDL_SCANCODE_RETURN, 13},  {SDL_SCANCODE_SPACE, 32},
        {SDL_SCANCODE_ESCAPE, 27},  {SDL_SCANCODE_LEFT, 37},
        {SDL_SCANCODE_UP, 38},      {SDL_SCANCODE_RIGHT, 39},
        {SDL_SCANCODE_DOWN, 40},    {SDL_SCANCODE_Z, 90},
        {SDL_SCANCODE_X, 88},       {SDL_SCANCODE_Q, 81},
        {SDL_SCANCODE_W, 87},       {SDL_SCANCODE_TAB, 9},
        {SDL_SCANCODE_LSHIFT, 16},  {SDL_SCANCODE_RSHIFT, 16},
        {SDL_SCANCODE_LCTRL, 17},   {SDL_SCANCODE_RCTRL, 17},
        {SDL_SCANCODE_LALT, 18},    {SDL_SCANCODE_RALT, 18},
        {SDL_SCANCODE_PAGEUP, 33},  {SDL_SCANCODE_PAGEDOWN, 34},
        {SDL_SCANCODE_F2, 113},     {SDL_SCANCODE_F3, 114},
        {SDL_SCANCODE_F4, 115},     {SDL_SCANCODE_F9, 120},
    };

    bool running = true;
    uint32_t lastTicks = SDL_GetTicks();
    int shotIdx = 0;
    // --auto-shot N: dump GameCanvas every N frames (host-side debugging)
    int autoShot = 0;
    if (argc > 2 && strncmp(argv[2], "--auto-shot", 11) == 0)
        autoShot = argc > 3 ? atoi(argv[3]) : 600;
    uint32_t frameCount = 0;
    // FH_KEYSCRIPT="450:x,470:x,600:x" — frame-accurate key injection so the
    // game can be driven without window focus (debug/repro harness).
    struct KeyEvt { uint32_t frame; SDL_Scancode sc; bool down; };
    static std::vector<KeyEvt> script;
    {
        const char *ks = getenv("FH_KEYSCRIPT");
        if (ks) {
            std::string s = ks;
            size_t pos = 0;
            while (pos < s.size()) {
                size_t comma = s.find(',', pos);
                if (comma == std::string::npos) comma = s.size();
                std::string item = s.substr(pos, comma - pos);
                size_t colon = item.find(':');
                if (colon != std::string::npos) {
                    uint32_t fr = (uint32_t)atoi(item.substr(0, colon).c_str());
                    SDL_Scancode sc = SDL_GetScancodeFromName(item.substr(colon + 1).c_str());
                    if (sc != SDL_SCANCODE_UNKNOWN) {
                        script.push_back({fr, sc, true});
                        script.push_back({fr + 3, sc, false});
                    }
                }
                pos = comma + 1;
            }
        }
    }
    bool fastPace = getenv("FH_FAST") != nullptr;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) {
                // F10: dump the GameCanvas framebuffer as raw RGBA
                if (ev.type == SDL_KEYDOWN &&
                    ev.key.keysym.scancode == SDL_SCANCODE_F10) {
                    for (dom::Canvas *c : g_win.doc.allCanvases) {
                        if (c->width == 816 && c->height == 624) {
                            char path[128];
                            snprintf(path, sizeof(path),
                                     "shot%02d.raw", shotIdx++);
                            FILE *f = fopen(path, "wb");
                            if (f) {
                                fwrite(c->pixels.data(), 4,
                                       c->width * c->height, f);
                                fclose(f);
                                printf("[shot] wrote %s (%dx%d)\n",
                                       path, c->width, c->height);
                            }
                        }
                    }
                }
                auto it = kKeyMap.find(ev.key.keysym.scancode);
                if (it != kKeyMap.end() && g_ctx) {
                    jsbridge::dispatchKeyEvent(g_ctx,
                        ev.type == SDL_KEYDOWN, it->second);
                }
            }
        }

        for (const KeyEvt &ke : script) {
            if (ke.frame == frameCount && g_ctx)
                jsbridge::dispatchKeyEvent(g_ctx, ke.down, kKeyMap.at(ke.sc));
        }
        // drive one JS frame per loop iteration; the engine's fluid
        // timestep accumulator handles logic pacing internally.
        // Host CPU rasterization is expensive (~10M px/frame in software),
        // so render at ~30fps and let the accumulator run 2 logic ticks.
        uint32_t before = SDL_GetTicks();
        if (g_ctx) jsbridge::frame(g_ctx);

        // present DOM-attached canvases EVERY frame: upload when dirty,
        // otherwise blit the cached texture. Per-canvas textures keep
        // GameCanvas and UpperCanvas independent (no shared-texture
        // clobbering, no flicker on pixi skip frames).
        SDL_SetRenderDrawColor(g_sdlRenderer, 0, 0, 0, 255);
        SDL_RenderClear(g_sdlRenderer);
        static int canvasDbg = 0;
        canvasDbg++;
        if (canvasDbg % 300 == 0) {
            printf("[canvas] %zu canvases:", g_win.doc.allCanvases.size());
            for (dom::Canvas *c : g_win.doc.allCanvases) {
                printf(" %s=%dx%d%s", c->id.empty() ? "?" : c->id.c_str(),
                       c->width, c->height, c->dirty ? "*" : "");
            }
            printf("\n");
            for (dom::Canvas *c : g_win.doc.allCanvases) {
                if (c->attachedToDOM) {
                    uint64_t sum = 0, nonzero = 0;
                    for (auto &p : c->pixels) {
                        sum += p.r + p.g + p.b + p.a;
                        if (p.a > 0) nonzero++;
                    }
                    printf("[canvas] %s sum=%llu nonzero=%llu dirty=%d\n",
                           c->id.c_str(), (unsigned long long)sum,
                           (unsigned long long)nonzero, c->dirty);
                }
            }
            fflush(stdout);
        }
        for (dom::Canvas *c : g_win.doc.allCanvases) {
            if (!c->attachedToDOM || c->width <= 0 || c->height <= 0) continue;
            renderCanvas(c);
        }
        SDL_RenderPresent(g_sdlRenderer);

        // pace to 30fps host rendering
        uint32_t after = SDL_GetTicks();
        uint32_t elapsed = after - before;
        if (!fastPace && elapsed < 32) {
            SDL_Delay(32 - elapsed);
        }
        frameCount++;
        if (autoShot && (frameCount % autoShot) == 0) {
            dom::Canvas *best = nullptr;
            for (dom::Canvas *c : g_win.doc.allCanvases) {
                if (c->id == "GameCanvas") { best = c; break; }
                if (!best || c->width * c->height > best->width * best->height)
                    best = c;
            }
            if (best) {
                char path[128];
                snprintf(path, sizeof(path), "shot%02d.raw", shotIdx++);
                FILE *f = fopen(path, "wb");
                if (f) {
                    fwrite(best->pixels.data(), 4,
                           best->width * best->height, f);
                    fclose(f);
                    printf("[auto-shot] wrote %s (%dx%d) frame=%u\n",
                           path, best->width, best->height, frameCount);
                }
            }
        }
    }

    if (g_ctx) JS_FreeContext(g_ctx);
    if (g_rt) JS_FreeRuntime(g_rt);
    SDL_DestroyWindow(g_sdlWin);
    SDL_Quit();
    return 0;
}
