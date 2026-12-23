#pragma once

#include "config/config_types.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The idle times of the Battery and Power page, read from and written to the idle rules.
namespace settings::idle_times {

  enum class Kind : std::uint8_t { ScreenOff, Sleep, Lock, Dim };
  enum class Source : std::uint8_t { Battery, Ac, Both };

  // Seconds of input silence after which `kind` first runs on `source` (Battery or Ac); 0 = never.
  [[nodiscard]] double read(std::span<const IdleBehaviorConfig> rules, Kind kind, Source source);

  // The rules with `kind` set on `source`; 0 = never. Rules are only added, switched or retimed.
  [[nodiscard]] std::vector<IdleBehaviorConfig>
  write(std::vector<IdleBehaviorConfig> rules, Kind kind, Source source, double seconds);

  [[nodiscard]] bool dims(std::span<const IdleBehaviorConfig> rules, bool hasBattery);
  // Turning dimming on brings back the stored dim rules with their times.
  [[nodiscard]] std::vector<IdleBehaviorConfig>
  setDim(std::vector<IdleBehaviorConfig> rules, bool on, bool hasBattery);

  // The command rules that run.
  [[nodiscard]] std::size_t customRuleCount(std::span<const IdleBehaviorConfig> rules);

} // namespace settings::idle_times
