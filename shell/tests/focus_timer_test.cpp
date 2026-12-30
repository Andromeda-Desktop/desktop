// The Focus timer: every state with every event, the saved form, and the quiet it keeps.
#include "notification/focus_timer.h"
#include "notification/notification_manager.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

  using namespace std::chrono_literals;
  using focus_timer::Event;
  using focus_timer::Finish;
  using focus_timer::Idle;
  using focus_timer::Paused;
  using focus_timer::Quiet;
  using focus_timer::Release;
  using focus_timer::Running;
  using focus_timer::State;
  using Time = focus_timer::TimePoint;

  bool check(bool condition, const std::string& message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << '\n';
    }
    return condition;
  }

  struct Case {
    const char* name;
    State from;
    Event event;
    State to;
    focus_timer::Effect effect;
  };

  bool table() {
    const Time now{std::chrono::milliseconds{1'700'000'000'500}};
    const Running running{.end = now + 600s, .length = 1500s};
    const Paused paused{.left = 600'000ms, .length = 1500s};
    const std::vector<Case> cases{
        {"idle start", Idle{}, focus_timer::Start{1500s}, Running{now + 1500s, 1500s}, Quiet{now + 1500s}},
        {"idle pause", Idle{}, focus_timer::Pause{}, Idle{}, {}},
        {"idle resume", Idle{}, focus_timer::Resume{}, Idle{}, {}},
        {"idle reset", Idle{}, focus_timer::Reset{}, Idle{}, {}},
        {"idle sync", Idle{}, focus_timer::Sync{}, Idle{}, {}},
        {"running start", running, focus_timer::Start{300s}, running, {}},
        {"running pause", running, focus_timer::Pause{}, paused, Release{}},
        {"running resume", running, focus_timer::Resume{}, running, {}},
        {"running reset", running, focus_timer::Reset{}, running, {}},
        {"running sync", running, focus_timer::Sync{}, running, {}},
        {"paused start", paused, focus_timer::Start{300s}, paused, {}},
        {"paused pause", paused, focus_timer::Pause{}, paused, {}},
        {"paused resume", paused, focus_timer::Resume{}, running, Quiet{now + 600s}},
        {"paused reset", paused, focus_timer::Reset{}, Idle{}, Release{}},
        {"paused sync", paused, focus_timer::Sync{}, paused, {}},
    };

    bool ok = true;
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (const Case& c : cases) {
      const focus_timer::Step step = focus_timer::transition(c.from, c.event, now);
      ok &= check(step.state == c.to, std::string(c.name) + ": state");
      ok &= check(step.effect == c.effect, std::string(c.name) + ": effect");
      pairs.emplace_back(c.from.index(), c.event.index());
    }
    std::ranges::sort(pairs);
    pairs.erase(std::ranges::unique(pairs).begin(), pairs.end());
    ok &= check(
        pairs.size() == std::variant_size_v<State> * std::variant_size_v<Event>, "the table has every state and event"
    );

    const Running over{.end = now, .length = 1500s};
    for (const Event& event : {Event{focus_timer::Sync{}}, Event{focus_timer::Pause{}}}) {
      const auto step = focus_timer::transition(over, event, now);
      ok &= check(step.state == State{Idle{}}, "a run at its end is idle");
      ok &= check(step.effect == focus_timer::Effect{Finish{1500s}}, "a run at its end finishes");
    }
    const auto slept = focus_timer::transition(running, focus_timer::Sync{}, now + 24h);
    ok &= check(slept.effect == focus_timer::Effect{Finish{1500s}}, "an end that passed in a sleep finishes");

    const auto back = focus_timer::transition(running, focus_timer::Sync{}, now - 2h);
    ok &= check(
        back.state == State{Running{now - 2h + 1500s, 1500s}}, "a clock set back leaves no more than the length"
    );
    const auto pausedBack = focus_timer::transition(running, focus_timer::Pause{}, now - 2h);
    ok &= check(pausedBack.state == State{Paused{1'500'000ms, 1500s}}, "a pause after it keeps no more either");
    return ok;
  }

  bool saved() {
    const Time end{std::chrono::milliseconds{1'700'000'000'123}};
    bool ok = true;
    for (const State& state : {State{Idle{}}, State{Running{end, 300s}}, State{Paused{1ms, 10800s}}}) {
      ok &= check(focus_timer::load(focus_timer::store(state)) == state, "a saved state is read back");
    }
    for (const char* damaged :
         {"", "running", "running 1", "running x 1500", "running 1700000000000 1500 2", "running 1700000000000 299",
          "running 1700000000000 10860", "running 1700000000000 1501", "running -1 1500",
          "running 99999999999999999999 1500", "paused 0 1500", "paused -5 1500", "paused 1500001 1500",
          "paused 1000 0", "stopped 1000 1500", " running 1700000000000 1500", "running 1700000000000  1500"}) {
      ok &= check(focus_timer::load(damaged) == State{Idle{}}, std::string("damaged is idle: '") + damaged + "'");
    }
    return ok;
  }

  // A timer on a clock the test moves, its quiet ended the way the application ends one.
  struct Fixture {
    NotificationManager notifications;
    Time now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    FocusTimer timer{notifications, [this] { notifications.endFocus(); }, [this] { return now; }};

    [[nodiscard]] std::string quietBy() const {
      const auto& active = notifications.focus().active();
      return active.has_value() ? active->startedBy : "";
    }
    [[nodiscard]] std::size_t notices() const { return notifications.all().size(); }
  };

  bool quiet() {
    bool ok = true;
    {
      Fixture f;
      int changes = 0;
      const auto connection = f.timer.changed().connect([&changes] { ++changes; });
      f.timer.apply(focus_timer::Start{1500s});
      ok &= check(f.quietBy() == "timer", "a run keeps notifications quiet");
      ok &= check(f.notifications.focus().active()->focusId == "dnd", "with Do Not Disturb");
      f.timer.apply(focus_timer::Pause{});
      ok &= check(f.quietBy().empty(), "a pause ends the quiet");
      f.timer.apply(focus_timer::Resume{});
      ok &= check(f.quietBy() == "timer", "going on brings it back");
      f.now += 1500s;
      f.timer.apply(focus_timer::Sync{});
      ok &= check(f.quietBy().empty(), "the end ends the quiet");
      ok &= check(f.notices() == 1, "the end sends one notice");
      f.timer.apply(focus_timer::Sync{});
      ok &= check(f.notices() == 1, "and only one");
      ok &= check(changes == 4, "each change is announced once");
    }
    {
      Fixture f;
      (void)f.notifications.startFocus("work", std::nullopt, "user");
      f.timer.apply(focus_timer::Start{300s});
      ok &= check(f.quietBy() == "user", "the user's Focus is not replaced");
      f.timer.apply(focus_timer::Pause{});
      f.timer.apply(focus_timer::Reset{});
      ok &= check(f.quietBy() == "user", "nor ended");
    }
    {
      Fixture f;
      f.timer.apply(focus_timer::Start{300s});
      f.notifications.endFocus();
      f.now += 10s;
      f.timer.apply(focus_timer::Sync{});
      ok &= check(f.quietBy().empty(), "a quiet ended by hand stays ended");
      ok &= check(std::holds_alternative<Running>(f.timer.state()), "and the timer runs on");
    }
    {
      Fixture f;
      f.timer.apply(focus_timer::Start{300s});
      const std::string running = focus_timer::store(f.timer.state());

      Fixture restarted;
      restarted.timer.restore(running);
      ok &= check(focus_timer::store(restarted.timer.state()) == running, "a restart keeps the end");
      ok &= check(restarted.quietBy().empty(), "a restart turns no quiet on by itself");

      Fixture late;
      late.now += 301s;
      int changes = 0;
      const auto connection = late.timer.changed().connect([&changes] { ++changes; });
      late.timer.restore(running);
      ok &= check(std::holds_alternative<Idle>(late.timer.state()), "an end passed meanwhile is idle");
      ok &= check(late.notices() == 1, "and tells it once");
      ok &= check(changes == 1, "and is saved");
      Fixture again;
      again.timer.restore(focus_timer::store(late.timer.state()));
      ok &= check(again.notices() == 0, "not again after the next restart");

      f.timer.apply(focus_timer::Pause{});
      Fixture paused;
      paused.timer.restore(focus_timer::store(f.timer.state()));
      ok &= check(paused.timer.state() == f.timer.state(), "a restart keeps a pause");

      Fixture damaged;
      int rewrites = 0;
      const auto rewritten = damaged.timer.changed().connect([&rewrites] { ++rewrites; });
      damaged.timer.restore("running soon");
      ok &= check(std::holds_alternative<Idle>(damaged.timer.state()), "a damaged value is idle");
      ok &= check(damaged.notices() == 0 && rewrites == 1, "silently, and is saved over");
    }
    return ok;
  }

} // namespace

TEST_MAIN(focus_timer) {
  bool ok = table();
  ok &= saved();
  ok &= quiet();
  return ok ? 0 : 1;
}
