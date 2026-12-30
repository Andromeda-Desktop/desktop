// The Focus card: what it shows in each state, when that changes next and what a press does.
#include "notification/notification_manager.h"
#include "shell/desktop/cards/focus_card.h"
#include "shell/desktop/cards/focus_card_model.h"
#include "tests/test_main.h"

#include <iostream>
#include <string>

namespace {

  using namespace std::chrono_literals;
  using desktop_cards::focusCard;
  using desktop_cards::FocusCardData;
  using desktop_cards::focusNextChange;
  using desktop_cards::FocusPhase;
  using focus_timer::Idle;
  using focus_timer::Paused;
  using focus_timer::Running;
  using focus_timer::State;

  bool check(bool condition, const std::string& message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
  }

  bool shows(const FocusCardData& card, FocusPhase phase, const std::string& time, int lit, const std::string& name) {
    return check(
        card.phase == phase && card.time == time && card.lit == lit,
        name + ": got " + card.time + ", " + std::to_string(card.lit) + " ticks"
    );
  }

} // namespace

TEST_MAIN(focus_card_model) {
  // 23:50:00 UTC, so that a run crosses midnight.
  const focus_timer::TimePoint now{std::chrono::seconds{1'774'741'800}};
  bool ok = true;

  ok &= shows(focusCard(Idle{}, 1500s, now), FocusPhase::Idle, "25:00", 0, "idle");
  ok &= shows(focusCard(Idle{}, 3900s, now), FocusPhase::Idle, "1:05:00", 0, "idle over an hour");
  ok &= check(focusCard(Idle{}, 3900s, now).hours, "an hour length is marked");

  const auto run = [now](std::chrono::milliseconds left, std::chrono::seconds length) {
    return State{Running{now + left, length}};
  };
  ok &= shows(focusCard(run(1500s, 1500s), 1500s, now), FocusPhase::Running, "25:00", 60, "just started");
  ok &= shows(focusCard(run(1104s, 1500s), 1500s, now), FocusPhase::Running, "18:24", 44, "the mockup's moment");
  ok &= shows(focusCard(run(1103'001ms, 1500s), 1500s, now), FocusPhase::Running, "18:24", 44, "within the second");
  ok &= shows(focusCard(run(1s, 1500s), 1500s, now), FocusPhase::Running, "0:01", 1, "the last second");
  ok &= shows(focusCard(run(0s, 1500s), 1500s, now), FocusPhase::Running, "0:00", 0, "at the end");
  ok &= shows(focusCard(run(-1h, 1500s), 1500s, now), FocusPhase::Running, "0:00", 0, "past the end");
  ok &= shows(focusCard(run(3600s, 10800s), 1500s, now), FocusPhase::Running, "1:00:00", 20, "a long run");
  ok &= shows(focusCard(run(3599s, 10800s), 1500s, now), FocusPhase::Running, "59:59", 20, "under an hour again");
  ok &= shows(focusCard(run(20min, 1500s), 600s, now), FocusPhase::Running, "20:00", 48, "a run keeps its length");
  ok &= shows(focusCard(run(2h, 1500s), 1500s, now), FocusPhase::Running, "25:00", 60, "a clock set back");
  ok &= shows(focusCard(run(1200s, 1500s), 1500s, now + 15min), FocusPhase::Running, "5:00", 12, "after midnight");
  const State paused{Paused{1104s, 1500s}};
  ok &= shows(focusCard(paused, 300s, now + 24h), FocusPhase::Paused, "18:24", 44, "paused stands still");

  for (const State& state : {State{Idle{}}, run(1104s, 1500s), paused}) {
    const State restarted = focus_timer::load(focus_timer::store(state));
    ok &= check(focusCard(restarted, 1500s, now) == focusCard(state, 1500s, now), "a restart shows the same");
  }

  ok &= check(!focusNextChange(Idle{}, now).has_value(), "idle never changes by the clock");
  ok &= check(!focusNextChange(paused, now).has_value(), "nor does a pause");
  ok &= check(!focusNextChange(run(0s, 1500s), now).has_value(), "nor a run that is over");
  ok &= check(focusNextChange(run(1104s, 1500s), now) == 1000ms, "a whole second to the next");
  ok &= check(focusNextChange(run(1103'250ms, 1500s), now) == 250ms, "on the second of the end");
  ok &= check(focusNextChange(run(2h, 1500s), now) == 1000ms, "one second when the clock was set back");

  const auto pressed = [](const State& state) { return desktop_cards::focusPress(state, 600s); };
  ok &= check(std::holds_alternative<focus_timer::Start>(pressed(Idle{})), "a press starts");
  ok &= check(std::get<focus_timer::Start>(pressed(Idle{})).length == 600s, "with the widget's length");
  ok &= check(std::holds_alternative<focus_timer::Pause>(pressed(run(1s, 1500s))), "a press pauses a run");
  ok &= check(std::holds_alternative<focus_timer::Resume>(pressed(paused)), "a press goes on");

  // A gallery sample watches nothing: the timer's changes reach only a card of the desktop.
  NotificationManager notifications;
  FocusTimer timer(notifications, [] {});
  for (const bool sample : {false, true}) {
    desktop_cards::FocusCard card(timer, 1500s);
    if (sample) {
      card.showSample();
    }
    card.create();
    int updates = 0;
    card.setUpdateCallback([&updates] { ++updates; });
    // A round trip from idle: start, pause, reset.
    timer.apply(focus_timer::Start{1500s});
    timer.apply(focus_timer::Pause{});
    timer.apply(focus_timer::Reset{});
    ok &= check(updates == (sample ? 0 : 3), sample ? "a sample follows the timer" : "a card misses the timer");
  }

  ok &= check(desktop_cards::focusLength(25) == 1500s, "minutes");
  ok &= check(desktop_cards::focusLength(0) == 300s, "no shorter than 5 minutes");
  ok &= check(desktop_cards::focusLength(-4) == 300s, "nor negative");
  ok &= check(desktop_cards::focusLength(1'000'000'000'000) == 10800s, "no longer than 180 minutes");

  float previous = desktop_cards::focusGlowAlpha(0.0F);
  for (int distance = 1; distance <= 100; ++distance) {
    const float alpha = desktop_cards::focusGlowAlpha(static_cast<float>(distance));
    ok &= check(alpha <= previous && alpha >= 0.0F, "the glow only fades outwards");
    previous = alpha;
  }
  ok &= check(previous == 0.0F, "the glow ends");
  return ok ? 0 : 1;
}
