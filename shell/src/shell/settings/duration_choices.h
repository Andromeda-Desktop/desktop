#pragma once

#include "shell/settings/settings_registry.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace settings {

  // The "time.units" key and count of the largest unit that holds `seconds` whole.
  [[nodiscard]] std::pair<std::string_view, long> durationUnit(std::int64_t seconds);
  [[nodiscard]] std::string durationLabel(std::int64_t seconds);

  // A select over a stored integer counting units of `secondsPerUnit` seconds; zero reads `zeroLabel`.
  [[nodiscard]] SelectSetting durationSelect(
      std::span<const double> offered, std::int64_t stored, std::int64_t secondsPerUnit, const std::string& zeroLabel
  );

} // namespace settings
