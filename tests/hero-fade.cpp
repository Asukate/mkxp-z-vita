// The home background crossfade clock (src/native_launcher/hero_fade.h):
// the old picture stays in full through the slow frames that swap and upload
// the new one, and the fade then runs its full length instead of jumping to
// the new picture. Usage: hero-fade [WORK_DIR]
#include "native_launcher/hero_fade.h"
#include <cstdio>
#include <cstdlib>
using namespace hardrpg;
using std::chrono::milliseconds;

namespace {
int failures = 0;
void check(bool ok, const char *what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  const auto t0 = HeroFade::Clock::time_point{} + milliseconds(1000);
  {
    HeroFade f;
    check(f.step(t0) == 1 && !f.animating(), "no fade shows the current picture");
  }
  {
    // The swap frame (it uploads the new picture) took 900 ms on the Vita.
    HeroFade f;
    f.begin();
    check(f.animating(), "a new fade asks for frames");
    check(f.step(t0) == 0, "the swap frame shows the old picture");
    check(f.animating(), "a slow swap frame does not end the fade");
    check(f.step(t0 + milliseconds(900)) == 0, "the frame after the swap still shows the old picture");
    auto c = t0 + milliseconds(900);
    double mid = f.step(c + milliseconds(160));
    check(mid > 0.4 && mid < 0.6, "the fade is halfway after half its time");
    check(f.animating(), "a fade in progress asks for frames");
    check(f.animating(), "a fade past its time asks for the frame that ends it");
    check(f.step(c + milliseconds(320)) == 1, "the fade ends on the new picture");
    check(!f.animating(), "a finished fade asks for no frames");
    check(f.step(c + milliseconds(400)) == 1, "after the fade the new picture stays");
  }
  {
    HeroFade f;
    f.begin();
    f.step(t0);
    f.stop();
    check(f.step(t0) == 1 && !f.animating(), "stop ends a fade at once");
  }
  if (failures)
    return EXIT_FAILURE;
  std::printf("hero-fade: all checks passed\n");
  return EXIT_SUCCESS;
}
