#pragma once
#include "performance-metrics.h"
#include "native_launcher/view.h"
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// What the in-game performance overlay shows beyond the frame rate, read
// from the Vita about once a second: how busy the game's main thread is,
// the CPU and GPU clocks, the game's memory heap and the free main and video
// memory, and the battery (charge, time left, temperature, and the power
// drawn, estimated from how fast the charge falls).
class VitaStats {
public:
    // level: 1 FPS, 2 FPS and frame timing, 3 everything. rgssVersion 1 (XP)
    // games run at 40 fps, so 40 is full speed for them.
    void build(int level, int rgssVersion, const PerformanceMetrics::Reading &frames, std::string &headline,
               int &tone, std::vector<hardrpg::View::StatRow> &rows);
    // The "Full stats" rows below the frame timing: CPU, GPU, memory, battery
    // and power draw. The MV/MZ overlay adds the same rows under its own.
    void appendDeviceRows(std::vector<hardrpg::View::StatRow> &rows);
    // Reads the Vita at most once a second. Without memory it skips the
    // heap and video memory, which only the game's own thread may read.
    void sample(bool memory = true, bool readVram = true);
    // For backends where another thread owns vitaGL: supply VRAM figures
    // sampled on the render thread so appendDeviceRows never calls vglMemFree
    // off-thread.
    void setVram(double usedMB, double totalMB) {
        vramUsed = usedMB;
        vramTotal = totalMB;
        externalVram = true;
    }
    // One line for the power log: clocks, main thread load, battery.
    std::string logLine();
    // The thread whose load the CPU row shows (by default the first caller).
    int thread = -1;

private:
    uint64_t sampledAt = 0, lastRun = 0;
    int cpu = -1, armMHz = 0, gpuMHz = 0;
    double heapUsed = 0, heapTotal = 0, freeRam = 0, vramUsed = 0, vramTotal = 0;
    bool externalVram = false;
    int battery = -1, lifeMinutes = -1, tempTenths = -1, millivolts = 0;
    bool charging = false;
    int milliwatts = -1;
    std::deque<std::pair<uint64_t, int>> charge; // (time, mAh), the last few minutes
    int busMHz = 0, xbarMHz = 0, mAhLeft = -1;
};

// The power log (setting "Power log", off by default): ux0:/data/hardrpg/power-log.txt, rewritten each time a game
// starts. A low-priority thread adds a line every 30 seconds with the clocks,
// the frame rate, how busy the game's main thread is and the battery
// (charge, temperature, voltage, power drawn), so a hot or shut-down Vita can
// be checked afterwards. Call start from the game's main thread.
void vitaPowerLogStart(const char *engine, const std::string &game, bool powerSaving);
// A frame was shown (counts the frame rate between lines).
void vitaPowerLogFrame();
// A line of its own, such as a CPU speed change from the in-game menu.
void vitaPowerLogNote(const std::string &text);
