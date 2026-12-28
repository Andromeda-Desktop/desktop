#include "time/clock_text.h"

#include <cctype>

namespace clock_text {

  std::optional<std::string> normalizedClock(std::string_view value) {
    if (value.size() != 5 || value[2] != ':') {
      return std::nullopt;
    }
    if (!std::isdigit(static_cast<unsigned char>(value[0]))
        || !std::isdigit(static_cast<unsigned char>(value[1]))
        || !std::isdigit(static_cast<unsigned char>(value[3]))
        || !std::isdigit(static_cast<unsigned char>(value[4]))) {
      return std::nullopt;
    }
    const int hour = (value[0] - '0') * 10 + (value[1] - '0');
    const int minute = (value[3] - '0') * 10 + (value[4] - '0');
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
      return std::nullopt;
    }
    return std::string(value);
  }

} // namespace clock_text
