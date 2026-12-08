#pragma once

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
};

// Reads ux0:/data/hardrpg/launcher-config.json merged with config/<key>.json.
Settings loadSettings(const std::string &gameKey);
Settings parseSettingsJson(const std::string &json);

// Per-game control profile (ux0:/data/hardrpg/controls/<key>.json).
void loadControlProfile(const std::string &gameKey);
bool customControlsEnabled();
MappedInput pollMappedControls(const SceCtrlData &pad, bool frontTouch, bool rearTouch);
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

// Hit-test front touch (960x544 space) against the left-border icons or
// fullscreen auto-hiding vertical edge slice.
enum class OverlayAction { None, OpenMenu, OpenKeyboard };
OverlayAction handleOverlayTouch(int gameX, bool touching, int x, int y, uint64_t nowUs);
void collapseFloatingDock();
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
