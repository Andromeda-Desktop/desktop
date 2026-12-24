#pragma once

#include "shell/lockscreen/lock_timers.h"

#include <chrono>
#include <cstdint>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <vector>

// org.andromeda.Shell1.LockAlarms, D-Bus type a(usxi): the alarms that ring now, the newest first: id, name, the time
// it was set for in ms since the epoch, and the length of a snooze in minutes (0 = none).
namespace lock_alarm_wire {

  using Alarm = sdbus::Struct<std::uint32_t, std::string, std::int64_t, std::int32_t>;
  inline constexpr auto kProperty = "LockAlarms";
  inline constexpr auto kStop = "StopAlarm";
  inline constexpr auto kSnooze = "SnoozeAlarm";

  [[nodiscard]] inline std::vector<Alarm> encode(const std::vector<LockAlarm>& alarms) {
    std::vector<Alarm> out;
    out.reserve(alarms.size());
    for (const LockAlarm& alarm : alarms) {
      out.emplace_back(alarm.id, alarm.name, alarm.time.count(), alarm.snooze);
    }
    return out;
  }

  [[nodiscard]] inline std::vector<LockAlarm> decode(const std::vector<Alarm>& wire) {
    std::vector<LockAlarm> out;
    out.reserve(wire.size());
    for (const Alarm& alarm : wire) {
      out.push_back({
          .id = alarm.get<0>(),
          .name = alarm.get<1>(),
          .time = std::chrono::milliseconds(alarm.get<2>()),
          .snooze = alarm.get<3>(),
      });
    }
    return out;
  }

} // namespace lock_alarm_wire
