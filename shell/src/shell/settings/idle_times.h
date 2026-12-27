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

  // The command rules that run.
  [[nodiscard]] std::size_t customRuleCount(std::span<const IdleBehavior> rules);

} // namespace settings::idle_times
