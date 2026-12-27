#pragma once

#include "util/string_utils.h"

#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>

// A setting's number as its field shows and reads it.
namespace settings {

  [[nodiscard]] inline std::string formatSliderValue(double value, bool integerValue) {
    if (integerValue) {
      return std::format("{}", static_cast<int>(std::llround(value)));
    }
    return StringUtils::formatFixedDotDecimal(value, 2);
  }

  [[nodiscard]] inline std::optional<double> parseDoubleInput(std::string_view text) {
    return StringUtils::parseDotDecimal<double>(text);
  }

} // namespace settings
