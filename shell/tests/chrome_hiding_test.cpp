#include "shell/chrome_hiding.h"

#include <array>
#include <print>

using namespace shell;

namespace {
  int failures = 0;
  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "FAIL: {}", what);
      ++failures;
    }
  }
} // namespace

int main() {
  for (int bits = 0; bits < 32; ++bits) {
    const ChromeHidingFacts facts{
        .covered = (bits & 1) != 0, .pointerInside = (bits & 2) != 0, .held = (bits & 4) != 0,
        .overview = (bits & 8) != 0, .peeking = (bits & 16) != 0,
    };
    const bool wanted = bits >= 2;
    expect(chromeShown(ChromeHiding::Never, facts), "Never always shows");
    expect(chromeShown(ChromeHiding::WhenCovered, facts) == (wanted || !facts.covered), "WhenCovered follows the window");
    expect(chromeShown(ChromeHiding::Always, facts) == wanted, "Always shows only on demand");
  }

  // A 1920 wide screen with three islands and a centred window that reaches the top edge.
  const ChromeRect left{8, 8, 300, 32};
  const ChromeRect center{860, 8, 200, 32};
  const ChromeRect right{1612, 8, 300, 32};
  const std::array centred{ChromeRect{600, 0, 720, 900}};
  expect(!chromeCovered(left, centred), "left island stays beside a centred window");
  expect(chromeCovered(center, centred), "center island hides under it");
  expect(!chromeCovered(right, centred), "right island stays beside a centred window");
  const std::array below{ChromeRect{0, 40, 1920, 1040}};
  expect(!chromeCovered(left, below), "a window that only touches the island does not cover it");
  expect(!chromeCovered(left, {}), "no windows, nothing covered");
  const std::array unsized{ChromeRect{0, 0, 0, 0}};
  expect(!chromeCovered(left, unsized), "a window of unknown size covers nothing");
  return failures == 0 ? 0 : 1;
}
