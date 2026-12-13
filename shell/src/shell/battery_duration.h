#pragma once

#include "i18n/i18n.h"

#include <cstdint>
#include <string>

namespace shell {

  inline std::string compactBatteryDuration(std::int64_t seconds) {
    const auto hours = seconds / 3600;
    const auto minutes = (seconds % 3600) / 60;
    std::string hourText = i18n::tr("time.units.hour-compact", "count", hours);
    std::string minuteText = i18n::tr("time.units.minute-compact", "count", minutes);
    if (hours > 0 && minutes > 0) {
      return i18n::tr("time.duration.two-parts", "first", hourText, "second", minuteText);
    }
    if (hours > 0) {
      return hourText;
    }
    if (minutes > 0) {
      return minuteText;
    }
    return i18n::tr("time.duration.less-than-minute");
  }

} // namespace shell
