#pragma once

#include "dbus/network/network_display.h"
#include "dbus/network/network_lock_client.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "shell/auth/auth_column.h"

#include <cmath>
#include <format>

// The battery part of the auth column status. At battery.warning_threshold and below without a charger the island
// warns: the shell's low-battery notification does not show over the lock screen.
inline void fillBatteryStatus(AuthColumn::Status& status, const UPowerState& battery, int warningThreshold) {
  if (!battery.isPresent) {
    return;
  }
  const auto percent = std::lround(battery.percentage);
  status.batteryGlyph = batteryGlyphName(battery.percentage, battery.state);
  status.batteryText = std::format("{}%", percent);
  if (warningThreshold > 0 && !battery.pluggedIn() && percent <= warningThreshold) {
    status.batteryLow = i18n::tr("lockscreen.battery-low", "percent", percent);
  }
}

// The battery and network part of the auth column status, shared by the lock process and greeter mode.
[[nodiscard]] inline AuthColumn::Status
authStatusFrom(const UPowerService* upower, const NetworkLockClient* network, int batteryWarningThreshold) {
  AuthColumn::Status status;
  if (upower != nullptr) {
    fillBatteryStatus(status, upower->state(), batteryWarningThreshold);
  }
  if (network != nullptr && network->hasState()) {
    status.networkGlyph = network_display::glyphForState(network->state());
  }
  return status;
}
