#pragma once
#ifdef __vita__
#include <psp2/power.h>

namespace hardrpg {
// Full speed (CPU 444 MHz, bus 222, GPU 222, crossbar 166) is the fastest
// mode Sony lets games use. Power saving puts back the Vita's defaults for an
// app (333 / 166 / 111 / 111), as the Performance and speed setting
// "CPU speed" asks. An overclocking plugin with its own clock for the app
// (PSVshell manual mode) can still override either.
inline void applyClocks(bool powerSaving) {
    scePowerSetArmClockFrequency(powerSaving ? 333 : 444);
    scePowerSetBusClockFrequency(powerSaving ? 166 : 222);
    scePowerSetGpuClockFrequency(powerSaving ? 111 : 222);
    scePowerSetGpuXbarClockFrequency(powerSaving ? 111 : 166);
}
} // namespace hardrpg
#endif
