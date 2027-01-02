#pragma once

#include "idle/idle_settings.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The idle times of the Battery and Power page, read from and written to the idle rules.
namespace settings::idle_times {

  enum class Kind : std::uint8_t { ScreenOff, Sleep, Lock, Dim };
  enum class Source : std::uint8_t { Battery, Ac, Both };

  // Seconds of input silence after which `kind` first runs on `source` (Battery or Ac); 0 = never.
  [[nodiscard]] double read(std::span<const IdleBehavior> rules, Kind kind, Source source);

  // The rules with `kind` set on `source`; 0 = never. Rules are only added, switched or retimed.
  [[nodiscard]] std::vector<IdleBehavior>
  write(std::vector<IdleBehavior> rules, Kind kind, Source source, double seconds);

  [[nodiscard]] bool dims(std::span<const IdleBehavior> rules, bool hasBattery);
  // Turning dimming on brings back the stored dim rules with their times.
  [[nodiscard]] std::vector<IdleBehavior>
  setDim(std::vector<IdleBehavior> rules, bool on, bool hasBattery);

  // What else locks the session, and how long a locked one plays its screensaver.
  struct LockRules {
    bool afterScreenOff = false;
    bool beforeSleep = false;
    double saverSeconds = 0.0;
  };

  // Seconds after the last input until each step really happens on a source; 0 = it never does.
  struct Away {
    double dim = 0.0;
    double screenOff = 0.0;
    double lock = 0.0;
    double sleep = 0.0;
  };
  [[nodiscard]] Away away(std::span<const IdleBehavior> rules, Source source, const LockRules& locks);

  // The command rules that run.
  [[nodiscard]] std::size_t customRuleCount(std::span<const IdleBehavior> rules);

} // namespace settings::idle_times
