#pragma once
// The Vita buttons as HardRPG's own screens read them. In test builds only
// (HARDRPG_PAD_SCRIPT) it also presses buttons listed in
// ux0:/data/hardrpg/pad-script.txt, for emulator tests where no remote input
// reaches the app. Each line: "<seconds after start> <button>[+<button>...]
// [seconds held]" (held 0.15 s by default); "#" starts a comment. Buttons:
// cross circle square triangle up down left right start select l r.
#ifdef __vita__
#include <psp2/ctrl.h>
#ifdef HARDRPG_PAD_SCRIPT
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <psp2/kernel/processmgr.h>
#include <vector>
#endif

namespace hardrpg {
inline int peekPad(SceCtrlData *pad) {
  int result = sceCtrlPeekBufferPositive(0, pad, 1);
#ifdef HARDRPG_PAD_SCRIPT
  struct Press {
    double at, until;
    uint32_t buttons;
  };
  static std::vector<Press> presses;
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    static const struct {
      const char *name;
      uint32_t mask;
    } names[] = {{"cross", SCE_CTRL_CROSS}, {"circle", SCE_CTRL_CIRCLE}, {"square", SCE_CTRL_SQUARE},
                 {"triangle", SCE_CTRL_TRIANGLE}, {"up", SCE_CTRL_UP}, {"down", SCE_CTRL_DOWN},
                 {"left", SCE_CTRL_LEFT}, {"right", SCE_CTRL_RIGHT}, {"start", SCE_CTRL_START},
                 {"select", SCE_CTRL_SELECT}, {"l", SCE_CTRL_LTRIGGER}, {"r", SCE_CTRL_RTRIGGER}};
    if (FILE *f = std::fopen("ux0:/data/hardrpg/pad-script.txt", "r")) {
      char line[256];
      while (std::fgets(line, sizeof line, f)) {
        if (char *hash = std::strchr(line, '#'))
          *hash = 0;
        char keys[128] = {};
        double at = 0, held = 0.15;
        if (std::sscanf(line, "%lf %127s %lf", &at, keys, &held) < 2)
          continue;
        uint32_t mask = 0;
        for (char *k = std::strtok(keys, "+"); k; k = std::strtok(nullptr, "+"))
          for (auto &n : names)
            if (!std::strcmp(k, n.name))
              mask |= n.mask;
        if (mask)
          presses.push_back({at, at + held, mask});
      }
      std::fclose(f);
    }
  }
  const double now = double(sceKernelGetProcessTimeWide()) / 1e6;
  for (auto &p : presses)
    if (now >= p.at && now < p.until)
      pad->buttons |= p.buttons;
  if (result <= 0 && !presses.empty())
    result = 1;
#endif
  return result;
}
} // namespace hardrpg
#endif
