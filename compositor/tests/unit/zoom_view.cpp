#include "output/zoom_view.h"

#include "check.h"

#include <algorithm>
#include <cmath>
#include <random>

using andromeda::ZoomPlacement;
using andromeda::ZoomPointer;
using andromeda::ZoomRect;
using andromeda::ZoomSettings;
using andromeda::ZoomStyle;
using andromeda::ZoomView;

namespace {

  constexpr double kSlack = 1e-6;
  constexpr unsigned kRuns = 3000;

  struct Screen {
    std::mt19937 rng;
    ZoomView view;
    double width = 0;
    double height = 0;
    double factor = 1;
    ZoomStyle style = ZoomStyle::Full;
    ZoomPointer mode = ZoomPointer::Centred;

    explicit Screen(unsigned seed) : rng(seed) {
      width = std::floor(real(320, 3840));
      height = std::floor(real(240, 2160));
      style = static_cast<ZoomStyle>(pick(2));
      mode = static_cast<ZoomPointer>(pick(3));
      factor = real(ZoomSettings::kMinLevel, ZoomSettings::kMaxLevel);
      view.setScreen(width, height);
      view.setMode(style, mode);
      view.setFactor(factor);
      // The view comes from anywhere: a pointer and a few other causes.
      view.movePointer(real(0, width), real(0, height), false);
      for (int step = pick(12); step > 0; --step) {
        act();
      }
    }

    double real(double low, double high) { return std::uniform_real_distribution<double>(low, high)(rng); }
    int pick(int count) { return std::uniform_int_distribution<int>(0, count - 1)(rng); }

    // Also partly or wholly off the screen, and larger than it.
    ZoomRect anyRect() {
      return {
          .x = real(-width / 4, width * 1.25),
          .y = real(-height / 4, height * 1.25),
          .width = real(0, pick(4) == 0 ? width * 1.5 : width / 8),
          .height = real(0, pick(4) == 0 ? height * 1.5 : height / 8),
      };
    }

    // What of the screen's content the view shows.
    double shownWidth() const { return style == ZoomStyle::Lens ? width / 3.0 / factor : width / factor; }
    double shownHeight() const { return style == ZoomStyle::Lens ? height / 3.0 / factor : height / factor; }

    ZoomRect fittingRect() {
      ZoomRect rect{.width = real(1, shownWidth() * 0.9), .height = real(1, shownHeight() * 0.9)};
      rect.x = real(0, width - rect.width);
      rect.y = real(0, height - rect.height);
      return rect;
    }

    void act() {
      switch (pick(6)) {
      case 0:
        view.movePointer(real(0, width), real(0, height), pick(4) == 0);
        break;
      case 1:
        view.warpPointer(real(0, width), real(0, height));
        break;
      case 2:
        view.follow(anyRect());
        break;
      case 3:
        factor = real(ZoomSettings::kMinLevel, ZoomSettings::kMaxLevel);
        view.setFactor(factor);
        break;
      case 4:
        mode = static_cast<ZoomPointer>(pick(3));
        view.setMode(style, mode);
        break;
      default:
        view.follow(fittingRect());
        break;
      }
    }

    [[nodiscard]] ZoomPlacement place() const { return view.place(factor); }
  };

  bool within(const ZoomRect& inner, const ZoomRect& outer) {
    return inner.x >= outer.x - kSlack
        && inner.y >= outer.y - kSlack
        && inner.x + inner.width <= outer.x + outer.width + kSlack
        && inner.y + inner.height <= outer.y + outer.height + kSlack;
  }

  bool same(const ZoomRect& a, const ZoomRect& b) { return within(a, b) && within(b, a); }

} // namespace

ANDROMEDA_TEST(theViewNeverLeavesTheScreen) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    const ZoomRect whole{.width = screen.width, .height = screen.height};
    for (int step = 0; step < 8; ++step) {
      screen.act();
      // Also on the way to the factor asked for.
      for (const double factor : {1.0, (1.0 + screen.factor) / 2.0, screen.factor}) {
        const ZoomPlacement shown = screen.view.place(factor);
        if (!within(shown.source, whole) || !within(shown.dest, whole)) {
          bad = seed;
        }
      }
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(aFollowedRectangleThatFitsIsShown) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    const ZoomRect rect = screen.fittingRect();
    screen.view.follow(rect);
    if (!within(rect, screen.place().source)) {
      bad = seed;
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(aRectangleAlreadyInsideMovesNothing) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    const ZoomPlacement before = screen.place();
    const ZoomRect& source = before.source;
    // Clear of the margin kept around a followed rectangle.
    ZoomRect rect{.width = source.width * screen.real(0.01, 0.5), .height = source.height * screen.real(0.01, 0.5)};
    rect.x = source.x + source.width * 0.13 + screen.real(0, source.width * 0.74 - rect.width);
    rect.y = source.y + source.height * 0.13 + screen.real(0, source.height * 0.74 - rect.height);
    screen.view.follow(rect);
    const ZoomPlacement after = screen.place();
    // A lens beside the pointer is one already; a full view shows the same part.
    if (!same(before.source, after.source) || !same(before.dest, after.dest)) {
      bad = seed;
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(aRectangleLargerThanTheViewShowsItsStart) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    ZoomRect rect{.width = screen.width, .height = screen.shownHeight() / 2};
    rect.y = screen.real(0, screen.height - rect.height);
    screen.view.follow(rect);
    const ZoomPlacement shown = screen.place();
    if (std::abs(shown.source.x - rect.x) > kSlack) {
      bad = seed;
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(thePointerTakesOverAtOnceAndClicksWhatItShows) {
  unsigned hidden = 0;
  unsigned elsewhere = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    screen.view.follow(screen.fittingRect());
    const double x = screen.real(0, screen.width);
    const double y = screen.real(0, screen.height);
    screen.view.movePointer(x, y, false);
    const ZoomPlacement shown = screen.place();
    if (screen.style == ZoomStyle::Full) {
      if (!within({.x = x, .y = y}, shown.source)) {
        hidden = seed;
      }
      continue;
    }
    // The pointer lies in the lens, and what shows under it is what it points at.
    double seenX = x;
    double seenY = y;
    shown.contentAt(seenX, seenY);
    if (!within({.x = x, .y = y}, shown.dest) || std::abs(seenX - x) > kSlack || std::abs(seenY - y) > kSlack) {
      elsewhere = seed;
    }
  }
  CHECK_EQ(hidden, 0U);
  CHECK_EQ(elsewhere, 0U);
}

ANDROMEDA_TEST(aPointerThatStaysPutDoesNotTakeOver) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    const double x = screen.real(0, screen.width);
    const double y = screen.real(0, screen.height);
    screen.view.movePointer(x, y, false);
    screen.view.follow(screen.fittingRect());
    const ZoomPlacement followed = screen.place();
    screen.view.movePointer(x, y, false);
    screen.view.warpPointer(screen.real(0, screen.width), screen.real(0, screen.height));
    const ZoomPlacement after = screen.place();
    const bool heldByPointer = screen.view.followsPointer(); // a lens that showed the rectangle already
    if (!heldByPointer && (!same(followed.source, after.source) || !same(followed.dest, after.dest))) {
      bad = seed;
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(aDeviceThatPointsAtTheScreenKeepsItsContentUnderIt) {
  unsigned bad = 0;
  for (unsigned seed = 1; seed <= kRuns; ++seed) {
    Screen screen(seed);
    const double x = screen.real(0, screen.width);
    const double y = screen.real(0, screen.height);
    screen.view.movePointer(x, y, true);
    double seenX = x;
    double seenY = y;
    screen.place().contentAt(seenX, seenY);
    if (std::abs(seenX - x) > kSlack || std::abs(seenY - y) > kSlack) {
      bad = seed;
    }
  }
  CHECK_EQ(bad, 0U);
}

ANDROMEDA_TEST(theKeysStepTheOneLevel) {
  ZoomSettings settings;
  settings.level = 3.0;
  settings.step(+1);
  CHECK(settings.enabled);
  CHECK_EQ(settings.level, ZoomSettings::kMinLevel);
  settings.step(+1);
  CHECK_EQ(settings.level, 1.563);
  settings.step(-1);
  CHECK_EQ(settings.level, 1.25);
  settings.step(-1);
  CHECK(!settings.enabled);
  CHECK_EQ(settings.factor(), 1.0);
  settings.step(-1);
  CHECK(!settings.enabled);
  settings.enabled = true;
  settings.level = 14.0;
  settings.step(+1);
  CHECK_EQ(settings.level, ZoomSettings::kMaxLevel);
}

int main() { return RUN_TESTS(); }
