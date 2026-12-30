#include "util/chrome_hiding.h"
#include "tests/test_main.h"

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

TEST_MAIN(chrome_hiding) {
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

  // From a workspace where the bar is shown to one where a window covers it: it stays for the look and leaves once. A
  // piece that is hidden waits for the look.
  {
    ChromeLook look;
    bool stays = chromeShown(ChromeHiding::WhenCovered, {.covered = false});
    bool waits = false;
    int moves = 0;
    const auto update = [&] {
      for (bool* piece : {&stays, &waits}) {
        const bool now = chromeShown(ChromeHiding::WhenCovered, {.covered = true, .peeking = look.holds(*piece)});
        moves += now != *piece ? 1 : 0;
        *piece = now;
      }
    };
    expect(!look.begin(), "no look without a change");
    look.due();
    update();
    expect(stays && !waits, "a change keeps what is shown and brings nothing yet");
    look.due();
    expect(look.begin(), "the look starts after the change");
    update();
    expect(stays && waits, "the look shows both");
    expect(!look.begin(), "one look for a run of changes");
    expect(look.end(), "the look ends");
    update();
    expect(!stays && !waits, "both leave after it");
    expect(moves == 3, "nothing leaves twice");
    expect(!look.end(), "it ends once");
    look.start();
    look.due();
    expect(look.end() && look.holds(true) && !look.holds(false), "a change during a look keeps what it shows");
  }

  // A dock from 400 to 800 along its edge.
  const auto holds = [](bool held, BarPointer event, float at) {
    return barPointerHoldsDock(held, event, at, 400.0F, 400.0F);
  };
  expect(holds(false, BarPointer::Enter, 400.0F), "coming onto the bar along the dock crosses its place");
  expect(!holds(false, BarPointer::Enter, 399.0F) && !holds(false, BarPointer::Enter, 800.0F), "but not past its ends");
  expect(!holds(false, BarPointer::Move, 600.0F), "a pointer that moves along the bar does not bring it");
  expect(holds(true, BarPointer::Move, 600.0F), "and it keeps what it brought");
  expect(!holds(true, BarPointer::Move, 900.0F), "until it is past the dock");
  expect(!holds(true, BarPointer::Press, 600.0F), "a press is for the bar");
  expect(!holds(true, BarPointer::Leave, 600.0F), "the pointer went elsewhere");
  return failures == 0 ? 0 : 1;
}
