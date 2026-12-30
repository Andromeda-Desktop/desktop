#include "shell/settings/settings_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "tests/test_main.h"

#include <array>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  bool ok = true;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "settings_choices_test: {}", message);
      ok = false;
    }
  }

} // namespace

TEST_MAIN(settings_choices) {
  using namespace settings;
  constexpr std::array<double, 3> offered{60.0, 300.0, 600.0};
  expect(choiceValues(offered, 300.0) == std::vector<double>({60.0, 300.0, 600.0}), "an offered value adds nothing");
  expect(
      choiceValues(offered, 90.0) == std::vector<double>({60.0, 90.0, 300.0, 600.0}),
      "a stored other value is offered in its place"
  );

  const std::vector<WallpaperTransition> all = WallpaperConfig{}.transitions;
  const std::vector<WallpaperTransition> two{WallpaperTransition::Disc, WallpaperTransition::Fade};
  expect(transitionChoice(all) == kTransitionRandom, "every effect reads as random");
  expect(transitionChoice({}) == kTransitionNone, "no effect reads as none");
  expect(transitionChoice({WallpaperTransition::Fade}) == "fade", "one effect reads as itself");
  expect(transitionChoice(two) == kTransitionSeveral, "a subset reads as several");

  expect(transitionChoice({}) == kTransitionNone && transitionKeys(kTransitionNone, two).empty(), "none writes none");
  expect(transitionKeys("fade", two) == std::vector<std::string>({"fade"}), "one effect writes that one");
  expect(transitionKeys(kTransitionRandom, two).size() == all.size(), "random writes every effect");
  expect(transitionKeys(kTransitionSeveral, two) == std::vector<std::string>({"disc", "fade"}), "several keeps them");

  return ok ? 0 : 1;
}
