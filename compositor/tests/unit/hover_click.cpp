#include "chrome/hover_click.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <linux/input-event-codes.h>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

using andromeda::HoverChoice;
using andromeda::HoverClick;
using andromeda::HoverHold;
using andromeda::hoverRingFill;
using andromeda::hoverRingNextStep;
using andromeda::hoverRingStart;

namespace {

  constexpr uint64_t kDelay = 1000;

  struct Bench {
    HoverClick hover;
    uint64_t now = 5000;
    std::map<uint32_t, bool> down;
    std::string sent; // "L+ L- " in order
    bool consistent = true;

    Bench() { send(hover.configure(true, static_cast<int>(kDelay))); }

    void send(const HoverClick::Buttons& buttons) {
      for (const auto& button : buttons) {
        consistent = consistent && down[button.code] != button.down;
        down[button.code] = button.down;
        sent += button.code == BTN_LEFT ? "L" : button.code == BTN_RIGHT ? "R" : "?";
        sent += button.down ? "+ " : "- ";
      }
    }
    void move(double x, double y) { hover.moved(x, y, ++now); }
    void wait(uint64_t ms, bool onPanel = false) {
      now += ms;
      send(hover.expired(now, onPanel));
    }
    void rest(double x, double y, bool onPanel = false) {
      hover.setOnPanel(onPanel);
      move(x, y);
      wait(kDelay, onPanel);
    }
    std::string take() { return std::exchange(sent, {}); }
    [[nodiscard]] bool anyDown() const {
      return std::ranges::any_of(down, [](const auto& entry) { return entry.second; });
    }
  };

} // namespace

ANDROMEDA_TEST(aRestClicksOnceAndTheNextNeedsAMove) {
  Bench bench;
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
  bench.move(100, 100);
  bench.wait(kDelay - 1);
  CHECK(bench.take().empty());
  bench.wait(1);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  bench.wait(10 * kDelay);
  bench.move(108, 100);
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
  bench.rest(109, 100);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
}

ANDROMEDA_TEST(jitterKeepsTheCountAndALongerMoveRestartsIt) {
  Bench bench;
  bench.move(100, 100);
  bench.wait(600);
  bench.move(105, 106);
  bench.wait(kDelay - 601);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  bench.move(200, 100);
  bench.wait(600);
  bench.move(209, 100);
  bench.wait(kDelay - 1);
  CHECK(bench.take().empty());
  bench.wait(1);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  for (int i = 0; i < 100; ++i) {
    bench.move(20.0 * i, 0);
    bench.wait(16);
  }
  CHECK(bench.take().empty());
}

ANDROMEDA_TEST(theChosenClickHoldsForOneRestUnlessChosenTwice) {
  Bench bench;
  bench.send(bench.hover.choose(HoverChoice::Right));
  CHECK(!bench.hover.sticky());
  bench.rest(100, 100);
  CHECK_EQ(bench.take(), std::string("R+ R- "));
  CHECK(bench.hover.choice() == HoverChoice::Left);
  bench.send(bench.hover.choose(HoverChoice::Double));
  bench.rest(200, 100);
  CHECK_EQ(bench.take(), std::string("L+ L- L+ L- "));
  bench.send(bench.hover.choose(HoverChoice::Right));
  bench.send(bench.hover.choose(HoverChoice::Right));
  CHECK(bench.hover.sticky());
  bench.rest(300, 100);
  bench.rest(400, 100);
  CHECK_EQ(bench.take(), std::string("R+ R- R+ R- "));
  bench.send(bench.hover.choose(HoverChoice::Left));
  bench.send(bench.hover.choose(HoverChoice::Left));
  CHECK(!bench.hover.sticky());
}

ANDROMEDA_TEST(aDragPressesOnTheFirstRestAndLetsGoOnTheSecond) {
  Bench bench;
  bench.send(bench.hover.choose(HoverChoice::Drag));
  bench.rest(100, 100);
  CHECK_EQ(bench.take(), std::string("L+ "));
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
  CHECK(bench.hover.choice() == HoverChoice::Drag);
  bench.rest(300, 100);
  CHECK_EQ(bench.take(), std::string("L- "));
  CHECK(bench.hover.choice() == HoverChoice::Left);
}

ANDROMEDA_TEST(restingOnThePanelClicksLeftAlsoWhilePaused) {
  Bench bench;
  bench.send(bench.hover.choose(HoverChoice::Right));
  bench.rest(100, 100, true);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  CHECK(bench.hover.choice() == HoverChoice::Right);
  bench.send(bench.hover.togglePause());
  bench.rest(300, 100);
  CHECK(bench.take().empty());
  CHECK(!bench.hover.count());
  bench.rest(100, 100, true);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  bench.send(bench.hover.togglePause());
  bench.rest(300, 100);
  CHECK_EQ(bench.take(), std::string("R+ R- "));
  bench.send(bench.hover.togglePause());
  bench.send(bench.hover.choose(HoverChoice::Double));
  CHECK(!bench.hover.paused());
}

ANDROMEDA_TEST(theLockScreenTakesLeftClicksEvenWhilePaused) {
  Bench bench;
  bench.send(bench.hover.choose(HoverChoice::Drag));
  bench.rest(100, 100);
  bench.take();
  bench.send(bench.hover.setLocked(true));
  CHECK_EQ(bench.take(), std::string("L- "));
  bench.send(bench.hover.togglePause());
  bench.rest(300, 100);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
  bench.send(bench.hover.setLocked(false));
  CHECK(bench.hover.paused());
  bench.rest(500, 100);
  CHECK(bench.take().empty());
}

ANDROMEDA_TEST(somethingElseOnThePointerStopsTheCount) {
  for (const HoverHold hold :
       {HoverHold::Button, HoverHold::Touch, HoverHold::PointerLock, HoverHold::Capture, HoverHold::LargeText}) {
    Bench bench;
    bench.move(100, 100);
    bench.wait(600);
    bench.send(bench.hover.hold(hold, true, ++bench.now));
    bench.move(200, 100);
    bench.wait(10 * kDelay);
    bench.send(bench.hover.hold(hold, false, ++bench.now));
    bench.wait(10 * kDelay);
    CHECK(bench.take().empty());
    bench.rest(300, 100);
    CHECK_EQ(bench.take(), std::string("L+ L- "));
  }
}

ANDROMEDA_TEST(theKeypadMovesThePointerAndTheRestCountsFromItsRelease) {
  Bench bench;
  bench.send(bench.hover.hold(HoverHold::MouseKey, true, ++bench.now));
  bench.move(100, 100);
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
  bench.send(bench.hover.hold(HoverHold::MouseKey, false, ++bench.now));
  bench.wait(kDelay - 1);
  CHECK(bench.take().empty());
  bench.wait(1);
  CHECK_EQ(bench.take(), std::string("L+ L- "));
}

ANDROMEDA_TEST(aWarpCountsNothingUntilTheUserMoves) {
  Bench bench;
  bench.move(100, 100);
  bench.wait(600);
  bench.hover.warped(500, 500);
  bench.wait(10 * kDelay);
  bench.move(503, 500);
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
}

ANDROMEDA_TEST(aDragIsLetGoWhenItCannotEndByItself) {
  using End = HoverClick::Buttons (*)(Bench&);
  const std::array<End, 7> ends{
      [](Bench& b) { return b.hover.configure(false, static_cast<int>(kDelay)); },
      [](Bench& b) { return b.hover.setLocked(true); },
      [](Bench& b) { return b.hover.reset(); },
      [](Bench& b) { return b.hover.shellGone(); },
      [](Bench& b) { return b.hover.togglePause(); },
      [](Bench& b) { return b.hover.choose(HoverChoice::Left); },
      [](Bench& b) { return b.hover.hold(HoverHold::Button, true, ++b.now); },
  };
  for (const End end : ends) {
    Bench bench;
    bench.send(bench.hover.choose(HoverChoice::Drag));
    bench.rest(100, 100);
    bench.take();
    bench.send(end(bench));
    CHECK_EQ(bench.take(), std::string("L- "));
  }
}

ANDROMEDA_TEST(aPanelThatGoesEndsItsCountAndKeepsThePauseAndTheChoice) {
  Bench bench;
  bench.send(bench.hover.choose(HoverChoice::Right));
  bench.move(100, 100);
  bench.wait(600, true);
  bench.hover.panelGone();
  bench.wait(10 * kDelay);
  bench.move(105, 100);
  bench.wait(10 * kDelay);
  CHECK(bench.take().empty());
  bench.rest(200, 100);
  CHECK_EQ(bench.take(), std::string("R+ R- "));

  bench.send(bench.hover.choose(HoverChoice::Right));
  bench.send(bench.hover.togglePause());
  bench.hover.panelGone();
  CHECK(bench.hover.paused());
  CHECK(bench.hover.choice() == HoverChoice::Right);

  bench.send(bench.hover.choose(HoverChoice::Drag));
  bench.rest(300, 100);
  bench.move(400, 100);
  bench.wait(600, true);
  bench.hover.panelGone();
  bench.wait(10 * kDelay);
  CHECK_EQ(bench.take(), std::string("L+ "));
  bench.rest(500, 100);
  CHECK_EQ(bench.take(), std::string("L- "));
}

ANDROMEDA_TEST(theRingShowsFromThirtyPercentAndSteps) {
  CHECK_EQ(hoverRingStart(1000), 300U);
  CHECK_EQ(hoverRingStart(3000), 900U);
  CHECK(hoverRingFill(300, 1000, false) == 0.0);
  CHECK(std::abs(hoverRingFill(650, 1000, false) - 0.5) < 1e-9);
  CHECK(hoverRingFill(1000, 1000, false) == 1.0);
  std::vector<double> fills;
  for (uint64_t at = hoverRingStart(1000); at < 1000; at = hoverRingNextStep(at, 1000)) {
    fills.push_back(hoverRingFill(at, 1000, true));
    CHECK(hoverRingFill(hoverRingNextStep(at, 1000) - 1, 1000, true) == fills.back());
  }
  CHECK(fills == (std::vector<double>{0.25, 0.5, 0.75, 1.0}));
}

// Random use against what a user may count on, checked from the positions and holds alone.
ANDROMEDA_TEST(randomUseNeverClicksWithoutARestOrLeavesAButtonDown) {
  size_t clicks = 0;
  size_t drags = 0;
  bool consistent = true;
  bool rested = true;
  bool onePerRest = true;
  bool held = true;
  bool released = true;

  for (uint32_t seed = 0; seed < 3000; ++seed) {
    std::mt19937 random(seed);
    const auto below = [&random](uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(random); };
    Bench bench;
    uint64_t delay = kDelay;
    double x = 0;
    double y = 0;
    bool enabled = true;
    bool locked = false;
    uint8_t holds = 0;
    uint64_t holdEnd = 0;
    bool spent = true;
    std::vector<std::pair<double, double>> sinceSpent{{0, 0}};
    std::vector<std::pair<uint64_t, std::pair<double, double>>> path{{0, {0, 0}}};

    const auto spend = [&] {
      spent = true;
      sinceSpent = {{x, y}};
    };
    const auto visit = [&](bool byUser) {
      if (byUser && std::ranges::any_of(sinceSpent, [&](const auto& at) {
            return std::hypot(x - at.first, y - at.second) > HoverClick::kRestRadius;
          })) {
        spent = false;
      }
      sinceSpent.emplace_back(x, y);
      path.push_back({bench.now, {x, y}});
    };
    const auto ended = [&](const HoverClick::Buttons& buttons) {
      bench.send(buttons);
      released = released && !bench.anyDown();
    };

    for (int step = 0; step < 400; ++step) {
      ++bench.now;
      switch (below(14)) {
      case 0:
      case 1: {
        const double reach = below(3) == 0 ? 200.0 : 12.0;
        x += reach * (static_cast<double>(below(2001)) / 1000.0 - 1.0);
        y += reach * (static_cast<double>(below(2001)) / 1000.0 - 1.0);
        bench.hover.moved(x, y, bench.now);
        visit(enabled);
        break;
      }
      case 2:
      case 3:
      case 4:
      case 5: {
        bench.now += below(static_cast<uint32_t>(delay) * 2);
        const bool onPanel = !locked && below(5) == 0;
        const bool paused = bench.hover.paused();
        const HoverClick::Buttons buttons = bench.hover.expired(bench.now, onPanel);
        bench.send(buttons);
        if (buttons.empty()) {
          break;
        }
        held = held && holds == 0 && enabled && (!paused || onPanel || locked);
        rested = rested && bench.now >= holdEnd + delay;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
          rested = rested && std::hypot(x - it->second.first, y - it->second.second) <= 2 * HoverClick::kRestRadius;
          if (it->first + delay <= bench.now) {
            break;
          }
        }
        if (buttons.front().down) {
          ++clicks;
          onePerRest = onePerRest && !spent;
          drags += bench.anyDown() ? 1U : 0U;
          spend();
        }
        break;
      }
      case 6: {
        const auto hold = static_cast<HoverHold>(below(6));
        const auto mask = static_cast<uint8_t>(1U << static_cast<uint8_t>(hold));
        const bool on = (holds & mask) == 0;
        holds = static_cast<uint8_t>(holds ^ mask);
        const HoverClick::Buttons buttons = bench.hover.hold(hold, on, bench.now);
        if (on && hold != HoverHold::MouseKey) {
          ended(buttons);
          spend();
        } else {
          bench.send(buttons);
        }
        if (!on && holds == 0) {
          holdEnd = bench.now;
        }
        break;
      }
      case 7: {
        enabled = below(3) != 0;
        delay = 400 + below(3) * 1300;
        const bool wasEnabled = bench.hover.enabled();
        const HoverClick::Buttons buttons = bench.hover.configure(enabled, static_cast<int>(delay));
        if (!enabled) {
          ended(buttons);
        } else {
          bench.send(buttons);
        }
        if (enabled && !wasEnabled) {
          spend();
        }
        break;
      }
      case 8:
        locked = below(2) == 0;
        ended(bench.hover.setLocked(locked));
        spend();
        break;
      case 9:
        if (below(2) == 0) {
          ended(bench.hover.reset());
          holds = 0;
        } else {
          ended(bench.hover.shellGone());
        }
        spend();
        break;
      case 10:
        x += 100;
        bench.hover.warped(x, y);
        visit(false);
        break;
      case 11:
        ended(bench.hover.togglePause());
        break;
      default:
        ended(bench.hover.choose(static_cast<HoverChoice>(below(4))));
        break;
      }
      consistent = consistent && bench.consistent;
    }
  }

  CHECK(consistent);
  CHECK(rested);
  CHECK(onePerRest);
  CHECK(held);
  CHECK(released);
  CHECK(clicks > 1000);
  CHECK(drags > 100);
}

int main() { return RUN_TESTS(); }
