#pragma once

#include "core/timer_manager.h"
#include "core/signal.h"

#include <chrono>
#include <functional>
#include <string>
#include <string_view>
#include <variant>

class NotificationManager;

// The desktop's one Focus timer. Time is read from the wall clock against the end of the run, so a sleep or a late
// wake-up never makes it drift.
namespace focus_timer {

  using TimePoint = std::chrono::system_clock::time_point;

  inline constexpr std::chrono::minutes kMinLength{5};
  inline constexpr std::chrono::minutes kMaxLength{180};

  struct Idle {
    bool operator==(const Idle&) const = default;
  };
  struct Running {
    TimePoint end;
    std::chrono::seconds length;
    bool operator==(const Running&) const = default;
  };
  struct Paused {
    std::chrono::milliseconds left;
    std::chrono::seconds length;
    bool operator==(const Paused&) const = default;
  };
  using State = std::variant<Idle, Running, Paused>;

  struct Start {
    std::chrono::seconds length;
  };
  struct Pause {};
  struct Resume {};
  struct Reset {};
  // Look at the clock: the run may have ended, or the clock may have been set back.
  struct Sync {};
  using Event = std::variant<Start, Pause, Resume, Reset, Sync>;

  // Keep notifications quiet until then, unless a Focus is on.
  struct Quiet {
    TimePoint until;
    bool operator==(const Quiet&) const = default;
  };
  // End the quiet the timer turned on.
  struct Release {
    bool operator==(const Release&) const = default;
  };
  // The run is over: release, then tell the user.
  struct Finish {
    std::chrono::seconds length;
    bool operator==(const Finish&) const = default;
  };
  using Effect = std::variant<std::monostate, Quiet, Release, Finish>;

  struct Step {
    State state;
    Effect effect;
  };

  [[nodiscard]] Step transition(const State& state, const Event& event, TimePoint now);

  // The saved form, empty when idle. A value that cannot be read is idle.
  [[nodiscard]] std::string store(const State& state);
  [[nodiscard]] State load(std::string_view saved);

} // namespace focus_timer

class FocusTimer {
public:
  // `endQuiet` ends the Focus that is on; it is only called while that Focus is the timer's own.
  FocusTimer(
      NotificationManager& notifications, std::function<void()> endQuiet,
      std::function<focus_timer::TimePoint()> clock = std::chrono::system_clock::now
  );

  void apply(const focus_timer::Event& event);
  // The saved state of the last session. An end that passed meanwhile is told now.
  void restore(std::string_view saved);

  [[nodiscard]] const focus_timer::State& state() const noexcept { return m_state; }
  [[nodiscard]] focus_timer::TimePoint now() const { return m_clock(); }
  // Emitted after the state changed; the owner saves store(state()).
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }

private:
  void perform(const focus_timer::Effect& effect);
  void releaseQuiet();
  void arm();

  NotificationManager& m_notifications;
  std::function<void()> m_endQuiet;
  std::function<focus_timer::TimePoint()> m_clock;
  focus_timer::State m_state;
  Timer m_timer;
  Signal<> m_changed;
};
