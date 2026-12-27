#pragma once

#include "countdown/countdown.h"

#include <chrono>
#include <cstdint>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

// org.andromeda.Shell1.LockTimers, D-Bus type a(usyxxxx): id, name, state, total, left, and the end on both clocks, in ms.
// The times are of this boot, so the lock process counts down by itself.
namespace lock_timer_wire {

  using Timer = sdbus::
      Struct<std::uint32_t, std::string, std::uint8_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t>;
  inline constexpr auto kProperty = "LockTimers";
  inline constexpr auto kStop = "StopTimer";
  inline constexpr auto kAddMinute = "AddTimerMinute";
  inline constexpr auto kPause = "PauseTimer";
  inline constexpr auto kResume = "ResumeTimer";
  inline constexpr auto kStart = "StartTimer"; // ms and a name; answers its id, 0 when it set none

  [[nodiscard]] inline std::vector<Timer> encode(const std::vector<countdown::Item>& timers) {
    std::vector<Timer> out;
    out.reserve(timers.size());
    for (const countdown::Item& t : timers) {
      out.emplace_back(
          t.id, t.name, static_cast<std::uint8_t>(t.state), t.total.count(), t.left.count(), t.end.boot.count(),
          t.end.wall.count()
      );
    }
    return out;
  }

  // A state this build does not know (a newer shell) leaves the timer out.
  [[nodiscard]] inline std::vector<countdown::Item> decode(const std::vector<Timer>& wire) {
    using std::chrono::milliseconds;
    std::vector<countdown::Item> out;
    out.reserve(wire.size());
    for (const Timer& w : wire) {
      if (w.get<2>() > static_cast<std::uint8_t>(countdown::State::Done) || w.get<3>() <= 0) {
        continue;
      }
      out.push_back({
          .id = w.get<0>(),
          .name = w.get<1>(),
          .state = static_cast<countdown::State>(w.get<2>()),
          .total = milliseconds(w.get<3>()),
          .left = milliseconds(w.get<4>()),
          .end = {.boot = milliseconds(w.get<5>()), .wall = milliseconds(w.get<6>())},
      });
    }
    return out;
  }

} // namespace lock_timer_wire
