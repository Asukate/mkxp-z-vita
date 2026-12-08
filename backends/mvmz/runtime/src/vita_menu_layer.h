#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <psp2/ctrl.h>

namespace vita_menu {

struct Settings {
    bool fixedAspectRatio = true;
    bool integerScalingActive = false;
    int smoothScaling = 5;       // 0 nearest, 1 smooth/bilinear, 5 sharp
    int performanceMetrics = 0;  // 0 off .. 3 full stats
    bool fastForward = true;
    int audioBoost = 100;        // 100..400 percent
    bool crashRescue = true;
    bool powerSaving = false;    // CPU speed: the Vita's default clocks
    bool powerLog = false;       // write ux0:/data/hardrpg/power-log.txt
};

// CPU speed: full speed (444 MHz) or the Vita's default clocks. From the
// in-game menu the change is noted in the power log.
void applyPowerSaving(bool powerSaving, bool fromMenu);
// The power log (ux0:/data/hardrpg/power-log.txt, see src/display/vita-stats.h).
void startPowerLog(const std::string &engine, const std::string &game, bool powerSaving);
void countPowerLogFrame();

struct MappedInput {
    // Active browser keyCodes currently held by the control profile.
    std::vector<int> keyCodes;
    bool fastForward = false;
    // Mouse pointer from the profile (front touch, rear trackpad or right
    // stick), in game picture coordinates 0..1, and its two buttons.
    bool pointer = false;
    float px = 0.5f, py = 0.5f;
    bool mouseLeft = false, mouseRight = false;
};

// Where the game picture sits on the 960x544 screen.
struct GameRect {
    float x = 0.f, y = 0.f, w = 960.f, h = 544.f;
};

// Reads ux0:/data/hardrpg/launcher-config.json merged with config/<key>.json.
Settings loadSettings(const std::string &gameKey);
Settings parseSettingsJson(const std::string &json);

// Per-game control profile (ux0:/data/hardrpg/controls/<key>.json).
void loadControlProfile(const std::string &gameKey);
bool customControlsEnabled();
// game: front touch contacts are mapped into the game picture (except for the
// invisible zone modes, which cover the whole screen), like the RGSS engine.
MappedInput pollMappedControls(const SceCtrlData &pad, bool frontTouch, bool rearTouch,
                               const GameRect *game = nullptr);
// True when the profile moves the pointer without a finger on it (rear
// trackpad or right stick), so a cursor must be drawn.
bool pointerCursorWanted();
// True when the profile reads the front touch screen itself.
bool profileUsesFrontTouch();
// Moves the profile pointer (stick / rear pad) to u, v in the game picture.
void syncPointer(float u, float v);
// Front touch, Android style (hardrpg::TouchGesture): feed every finger in
// game-picture coordinates (0..1) each frame. down = left button at x, y;
// cancel = a two-finger tap ended this frame; active = a touch is going on.
struct TouchPoint { int id; float x, y; };
struct TouchTap { bool down = false, cancel = false, active = false; float x = 0, y = 0; };
TouchTap frontTouchGesture(uint64_t ms, const TouchPoint *points, int count, bool reset);
void resetControls();

// Fast-forward controller (L+R tap or mapped Fast Forward button).
void setFastForwardAllowed(bool allowed);
bool updateFastForward(bool l, bool r, bool startOrSelect, bool mappedFf);
bool fastForwardActive();

// Border icons (Menu + Keyboard), Fast Forward badge, and Performance Metrics panel.
void updateBorderIcons(int gameX, bool menuLit);
void updateStatsPanel(int metricsLevel, int gameX, double fps, double frameMs, double jsMs);
void hideStatsPanel();
void drawOverlays(const float proj[16], int gameX, bool ffActive);
void releaseOverlays();
// Mouse cursor drawn at (x, y) on the 960x544 screen by drawOverlays. It
// fades out 2 s after the last move or press (pressed: a mouse button held).
void setPointerCursor(bool shown, int x, int y, bool pressed = false);
// The profile's drawn touch buttons (front modes 1 and 3) over the game picture.
void updateTouchButtons(const GameRect &game);

// Hit-test front touch (960x544 space) against the left-border icons or
// fullscreen auto-hiding vertical edge slice.
enum class OverlayAction { None, OpenMenu, OpenKeyboard };
OverlayAction handleOverlayTouch(int gameX, bool touching, int x, int y, uint64_t nowUs);
void collapseFloatingDock();
// True while a front touch belongs to the border icons or the floating dock.
bool overlayTouchCaptured();
bool menuIconTouched(int gameX, int x, int y);
bool keyboardIconTouched(int gameX, int x, int y);

// HardRPG's custom frosted-glass virtual keyboard (hardrpg::GameKeyboard).
struct KeyboardStep {
    bool capturing = false;
    std::vector<int> keyCodes;
    char typedChar = 0;
    bool menuWanted = false;
};
void toggleKeyboard(int gameX);
void closeKeyboard();
bool keyboardVisible();
bool keyboardCapturing();
KeyboardStep stepKeyboard(const SceCtrlData &pad, int gameX);

// Runs the modal HardRPG in-game menu over the paused game using GPU quads.
// Returns true if the user selected "Back to library", false on Resume.
bool runModalMenu(
    const std::string &gameKey,
    const float proj[16],
    const std::function<void()> &repaintGame,
    const std::function<bool(const char *cmd, int row, std::string &reply)> &cheatCb,
    const std::function<void(const Settings &)> &onSettingsChanged);

} // namespace vita_menu
