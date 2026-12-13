#pragma once

#include "dbus/upower/upower_service.h"

#include <cmath>
#include <cstdint>
#include <optional>

namespace control_center {

  // UPower reports the battery-side rate (not the wall adapter rating). Do not
  // reuse stale watts or times across a full/paused/unknown state transition.
  struct BatteryReading {
    std::optional<int> percent;
    std::optional<double> watts;
    std::optional<std::int64_t> seconds;
  };

  inline BatteryReading batteryReading(const UPowerState& state, bool capped) {
    BatteryReading result;
    if (!state.isPresent) {
      return result;
    }
    if (std::isfinite(state.percentage) && state.percentage >= 0 && state.percentage <= 100) {
      result.percent = static_cast<int>(std::lround(state.percentage));
    }
    const bool charging = state.state == BatteryState::Charging;
    if (!charging && state.state != BatteryState::Discharging) {
      return result;
    }
    if (std::isfinite(state.energyRate) && state.energyRate > 0) {
      result.watts = state.energyRate;
    }
    const auto remaining = charging ? state.timeToFull : state.timeToEmpty;
    if (remaining > 0 && !(charging && capped)) {
      result.seconds = remaining;
    }
    return result;
  }

  inline bool chargeCapped(const UPowerDeviceInfo* battery) {
    if (battery == nullptr) {
      return false;
    }
    const auto& limit = battery->chargeLimit;
    return limit.effectiveEnd.value_or(limit.enabled ? limit.configuredEnd.value_or(100) : 100) < 100;
  }

} // namespace control_center
