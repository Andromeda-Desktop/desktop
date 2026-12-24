// The Windows taskbar's Start button: its place follows the bar's width alone, and the strip keeps room for eight apps.

#include "shell/bar/bar_fixed_start.h"

#include <cstdlib>
#include <print>

namespace {

  void expect(bool condition, const char* what) {
    if (!condition) {
      std::println(stderr, "bar_fixed_start: FAIL: {}", what);
      std::exit(1);
    }
  }

} // namespace

int main() {
  using namespace bar_fixed_start;
  constexpr float kCompact = 3.0F * 44.0F;            // Start, search and Task View as cells
  constexpr float kPill = 2.0F * 44.0F + 204.0F;      // search as a 200 pill

  expect(layout(900, kCompact, 1).places == 0 && !layout(900, kCompact, 1).dot && layout(900, kCompact, 1).start == 12.0F,
         "900: Start leads");
  expect(layout(1024, kCompact, 1).places == 0 && layout(1024, kCompact, 1).dot && layout(1024, kCompact, 1).start == 68.0F,
         "1024: one symbol");
  expect(layout(1280, kCompact, 1).places == 2 && layout(1280, kCompact, 1).start == 356.0F, "1280: two places");
  expect(layout(1366, kCompact, 1).places == 2, "1366: two places");
  expect(layout(1600, kCompact, 1).places == 3 && layout(1600, kCompact, 1).start == 524.0F, "1600: three places");
  expect(layout(1920, kPill, 1).places == 4 && layout(1920, kPill, 1).start == 692.0F, "1920: four places");
  expect(layout(2560, kPill, 1).start == 958.0F, "2560: Start where eight apps are centred");

  // The interface size scales every part together.
  expect(layout(3200, 2 * kCompact, 2).places == 3 && layout(3200, 2 * kCompact, 2).start == 1048.0F, "scale 2");

  for (float width = 1024; width <= 5120; width += 1) {
    const float heads = compactSearch(width, 1) ? kCompact : kPill;
    const Layout at = layout(width, heads, 1);
    expect(at.start >= kLead, "Start stays on the bar");
    expect(at.start >= kLead + static_cast<float>(at.places) * (kPlace + kGap) - 0.5F || at.places == 0,
           "the places end before Start");
    if (at.places > 0 || at.dot) {
      expect(width - at.start - heads - kStatusRoom >= kAppRoom - 1.0F, "eight apps fit after Start");
    }
  }
  expect(compactSearch(1600, 1) && !compactSearch(1920, 1) && compactSearch(1920, 1.25F), "search pill");
  return 0;
}
