#pragma once

#include "quickjs.h"
#include "dom_shim.h"
#include <functional>
#include <string>

// Builds the window/document globals and all DOM classes (Canvas, Context,
// Image, XMLHttpRequest, Audio, fonts) on a QuickJS runtime.
// Boots the game by evaluating js/main.js after defining window.onload.
namespace jsbridge {

struct BootResult {
    bool ok = false;
    std::string error;
};

// Sets up globals on rt; caller then runs the game scripts (main.js).
void install(JSContext *ctx, dom::Window *win);

// Pump native media independently from the RPG Maker update loop. On Vita this
// advances SceAvPlayer and dispatches HTML video loaded/error/ended callbacks.
void pumpNativeMedia(JSContext *ctx);
void shutdownNativeMedia(JSContext *ctx);

// Run one frame: calls requestAnimationFrame callbacks and drives the scene.
void frame(JSContext *ctx);

// Opt-in heap/frame diagnostics; disabled by default. Does not change GC policy.
void setDiagnosticsEnabled(bool enabled);

// Drain queued promise continuations (fetch bodies, audio reader loop).
// Must run every frame or async chains stall silently after resolving.
void pumpJobs(JSContext *ctx);

// Best-effort name of the active RPG Maker scene (for boot/perf telemetry).
// Returns empty when a packed title hides SceneManager in a closure.
std::string currentSceneName(JSContext *ctx);

// Semantic state used by the opt-in hardware autoroute. This reads RPG Maker
// state directly instead of guessing from host-frame timing, so it remains
// deterministic even when a single Vita frame takes seconds.
struct HarnessState {
    std::string scene;
    int mapId = 0;
    int playerX = -1;
    int playerY = -1;
    int playerDirection = 0;
    bool messageBusy = false;
    bool choiceActive = false;
    int choiceOpenness = -1;       // Window_ChoiceList openness, 0..255
    bool choiceContentsVisible = false;
    bool eventRunning = false;
    bool playerCanMove = false;
    bool titleSceneStarted = false;
    int titleCommandOpenness = -1;
    bool videoLoading = false;
    bool videoVisible = false;
    bool selectorReady = false;    // F&H Map010 switch 296
    bool selectorAccepted = false; // F&H Map010 switch 214
    bool introReady = false;       // F&H Map010 switch 295
    bool mercenarySelected = false;// F&H switch 246
    int choiceCount = 0;
    std::string firstChoice;

    // Main map interpreter plus the two Map010 parallel events involved in
    // character creation. These are diagnostics for the autonomous hardware
    // route, not game logic.
    int mapEventId = 0;
    int mapInterpreterIndex = -1;
    int mapInterpreterCode = 0;
    int mapWaitCount = 0;
    std::string mapWaitMode;

    int event1PageIndex = -1;
    int event1InterpreterIndex = -1;
    int event1InterpreterCode = 0;
    int event1WaitCount = 0;
    std::string event1WaitMode;

    int event3PageIndex = -1;
    int event3InterpreterIndex = -1;
    int event3InterpreterCode = 0;
    int event3WaitCount = 0;
    std::string event3WaitMode;
};

HarnessState harnessState(JSContext *ctx);

// Test-harness actions that invoke RPG Maker's own scene/window logic.
bool harnessTitleNewGame(JSContext *ctx);
bool harnessChoose(JSContext *ctx, int index);
bool harnessAdvanceMessage(JSContext *ctx);
bool harnessConfirmName(JSContext *ctx, const std::string &name);
bool harnessSaveSlot(JSContext *ctx, int slot, bool popCurrentScene);
// Test-only accelerator: clear numeric Game_Interpreter wait counters while
// leaving semantic wait modes (message, transfer, video, route, etc.) intact.
int harnessClearNumericWaits(JSContext *ctx);

// Dispatch a DOM keydown/keyup (keyCode per browser). The host input loop
// maps SDL scancodes to browser keyCodes and calls this.
void dispatchKeyEvent(JSContext *ctx, bool isDown, int keyCode);

// Dispatch a genuine printable keypress event (Unicode code point).
void dispatchCharEvent(JSContext *ctx, uint32_t codePoint);

// Dispatch a DOM mouse event ("mousedown", "mousemove", "mouseup") at a point
// of the game picture, u and v from 0 to 1. button: 0 left, 2 right.
void dispatchPointerEvent(JSContext *ctx, const char *type, float u, float v,
                          int button, int buttons);

// Clear RPG Maker Input / TouchInput held state after modal overlays or virtual keyboard close.
void clearGameInput(JSContext *ctx);

// HardRPG in-game menu Cheats bridge -> HardRPGCheats.request(cmd, row).
bool callCheat(JSContext *ctx, const char *cmd, int row, std::string &reply);

// Vita OSK callback exposed to JS as window.__hrpgOpenOsk(title, initial, maxLen, numeric).
using OskCallback = std::function<bool(const std::string &title,
                                       const std::string &initial,
                                       int maxLen,
                                       bool numericOnly,
                                       std::string &out)>;
void setOskCallback(OskCallback cb);

// Triggers the JS OSK adapter (Scene_Name or generic text input) from host UI.
bool triggerOskFromHost(JSContext *ctx);

// Resets MV/MZ frame clocks after a modal pause (menu or OSK) so the game
// does not try to fast-forward ticks for time spent paused.
void resetClockAfterPause(JSContext *ctx);

// HardRPG Crash Rescue hooks into crash_rescue_mvmz.js.
bool callRescueQuickExit(JSContext *ctx);
void callRescueReport(JSContext *ctx, const std::string &errorMsg);

// Background script prefetch during bootGame (bounded lookahead, joined & freed on stop).
void startScriptPrefetch(const std::vector<std::string> &paths);
void appendScriptPrefetch(const std::vector<std::string> &paths);
void stopScriptPrefetch();

// Evaluate a JS file from the game dir (already decrypted by host fs layer).
BootResult evalFile(JSContext *ctx, const std::string &path);

// Trigger window.onload (after all scripts appended).
void fireOnload(JSContext *ctx);

// The last frame's JS time: total, the game's rAF callbacks, promise jobs and
// V8 tasks (the rest is image/XHR/media events and the scene GC).
void lastFrameSplit(uint64_t *totalUs, uint64_t *rafUs, uint64_t *jobsUs);

struct FrameDetailSplit {
    uint64_t totalUs = 0;
    uint64_t rafUs = 0;
    uint64_t jobsUs = 0;
    uint64_t bgAudioUs = 0;
    uint64_t bgImgUs = 0;
    uint64_t xhrUs = 0;
    uint64_t sceneGcUs = 0;
};
FrameDetailSplit lastFrameDetailSplit();

} // namespace jsbridge
