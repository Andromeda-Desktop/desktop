// The Windows taskbar's Start button: its place follows the bar's width alone, and the strip keeps room for eight apps.

#include "shell/bar/bar_fixed_start.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <print>
#include <string>
#include <vector>

namespace {

  void expect(bool condition, const char* what) {
    if (!condition) {
      std::println(stderr, "bar_fixed_start: FAIL: {}", what);
      std::exit(1);
    }
  }

} // namespace

TEST_MAIN(bar_fixed_start) {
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
  // Only the layout's own row holds Start still: a bar the user rearranged stays centred.
  using Lane = std::vector<std::string>;
  const Lane center{"start", "search_pill", "task_view", "windows_taskbar"};
  const Lane own{std::string(kBeforeStart)};
  expect(applies(own, center), "the layout's own row");
  expect(applies(Lane{std::string(kStats), std::string(kBeforeStart)}, center), "the row with its stats");
  expect(!applies(Lane{std::string(kBeforeStart), std::string(kStats)}, center), "the stats moved behind the live places");
  expect(!applies(Lane{std::string(kStats)}, center), "only the stats left of Start");
  expect(!applies(Lane{}, center), "nothing left of Start");
  expect(!applies(Lane{std::string(kBeforeStart), "media"}, center), "something added left of Start");
  expect(!applies(own, Lane{"windows_taskbar", "start"}), "Start moved behind the apps");
  expect(!applies(own, Lane{"start"}), "no app strip");
  expect(compactSearch(1600, 1) && !compactSearch(1920, 1) && compactSearch(1920, 1.25F), "search pill");
  return 0;
}
