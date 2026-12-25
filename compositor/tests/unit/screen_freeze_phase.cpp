#include "check.h"
#include "output/screen_freeze_phase.h"

#include <array>
#include <initializer_list>
#include <optional>

using andromeda::FreezeEvent;
using andromeda::FreezePhase;

namespace {

  constexpr std::array kEvents{
      FreezeEvent::ThemeFreeze,
      FreezeEvent::ThemeThaw,
      FreezeEvent::TimedOut,
      FreezeEvent::FrameTaken,
      FreezeEvent::FadeSettled,
      FreezeEvent::StillAsked,
      FreezeEvent::StillReleased,
  };

  using Next = std::optional<FreezePhase>;
  constexpr Next kNone = std::nullopt;

  struct Row {
    FreezePhase from;
    // In kEvents order.
    std::array<Next, kEvents.size()> to;
  };

  using enum FreezePhase;
  constexpr std::array<Row, 9> kTable{{
      // from, freeze, thaw, timed out, frame taken, fade settled, still asked, still released
      {Idle, {ThemeCapturing, kNone, kNone, kNone, kNone, StillCapturing, kNone}},
      {ThemeCapturing, {kNone, kNone, Idle, ThemeHeld, kNone, kNone, kNone}},
      {ThemeRecapturing, {kNone, kNone, ThemeFading, ThemeHeld, kNone, kNone, kNone}},
      {ThemeHeld, {ThemeHeld, ThemeFading, ThemeFading, kNone, kNone, kNone, kNone}},
      {ThemeFading, {ThemeRecapturing, kNone, kNone, kNone, Idle, kNone, kNone}},
      {StillCapturing, {StillCapturingThemeNext, kNone, kNone, StillHeld, kNone, kNone, Idle}},
      {StillCapturingThemeNext, {kNone, StillCapturing, kNone, StillHeldThemeNext, kNone, kNone, ThemeCapturing}},
      {StillHeld, {StillHeldThemeNext, kNone, kNone, kNone, kNone, kNone, Idle}},
      {StillHeldThemeNext, {kNone, StillHeld, kNone, kNone, kNone, kNone, ThemeCapturing}},
  }};

  // The phase after `events`, ignored ones included.
  FreezePhase run(std::initializer_list<FreezeEvent> events) {
    FreezePhase phase = Idle;
    for (const FreezeEvent event : events) {
      phase = andromeda::freezeNext(phase, event).value_or(phase);
    }
    return phase;
  }

} // namespace

ANDROMEDA_TEST(everyPhaseAndEvent) {
  for (const Row& row : kTable) {
    for (std::size_t i = 0; i < kEvents.size(); ++i) {
      const Next next = andromeda::freezeNext(row.from, kEvents[i]);
      CHECK_EQ(next.has_value(), row.to[i].has_value());
      if (next && row.to[i]) {
        CHECK_EQ(static_cast<int>(*next), static_cast<int>(*row.to[i]));
      }
    }
  }
}

ANDROMEDA_TEST(aStillDuringAThemeSwitchWaitsForTheFade) {
  using enum FreezeEvent;
  CHECK(run({ThemeFreeze, StillAsked}) == ThemeCapturing);
  CHECK(run({ThemeFreeze, FrameTaken, StillAsked}) == ThemeHeld);
  CHECK(run({ThemeFreeze, FrameTaken, ThemeThaw, StillAsked}) == ThemeFading);
  CHECK(run({ThemeFreeze, FrameTaken, ThemeThaw, FadeSettled, StillAsked}) == StillCapturing);
}

ANDROMEDA_TEST(aThemeSwitchDuringAStillWaitsForTheStill) {
  using enum FreezeEvent;
  CHECK(run({StillAsked, ThemeFreeze, FrameTaken}) == StillHeldThemeNext);
  CHECK(andromeda::themeFreezeUnanswered(run({StillAsked, ThemeFreeze, FrameTaken})));
  CHECK(run({StillAsked, FrameTaken, ThemeFreeze, StillReleased}) == ThemeCapturing);
  CHECK(run({StillAsked, FrameTaken, ThemeFreeze, StillReleased, FrameTaken}) == ThemeHeld);
  // The shell gave up waiting and applied the theme: nothing is left to freeze.
  CHECK(run({StillAsked, FrameTaken, ThemeFreeze, ThemeThaw, StillReleased}) == Idle);
}

ANDROMEDA_TEST(timersRunOnlyWhileSomethingWaits) {
  for (const Row& row : kTable) {
    const bool theme = row.from == ThemeCapturing || row.from == ThemeRecapturing;
    const bool still = row.from == StillCapturing || row.from == StillCapturingThemeNext;
    CHECK_EQ(andromeda::freezeTimerMs(row.from), theme ? 200 : still ? 2000 : row.from == ThemeHeld ? 1000 : 0);
  }
}

int main() { return RUN_TESTS(); }
