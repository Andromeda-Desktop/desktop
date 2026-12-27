#pragma once

#include "shell/settings/settings_content_power.h"

#include <cstdint>
#include <optional>
#include <string>

class Flex;
class Node;
struct UPowerDeviceInfo;

// What the battery did: its history from UPower and the compositor's logs, as charts and figures.
namespace settings::power_use {

  // Asks for the history and the logs, a few minutes apart at most; the page is rebuilt when they arrive.
  void fetch(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);

  // Empty while the history has none.
  [[nodiscard]] std::string lastFullCharge();
  [[nodiscard]] std::string averageDraw();

  [[nodiscard]] std::string hoursMinutes(std::int64_t seconds);
  // The clock time of a moment of today, else its day too.
  [[nodiscard]] std::string momentText(std::int64_t when);

  struct ScreenHours {
    std::int64_t on = 0;
    std::int64_t idle = 0;
  };
  // When the charger was pulled, from the history; nothing on power.
  [[nodiscard]] std::optional<std::int64_t>
  unpluggedSince(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);
  // The screen since the charger was pulled; nothing on power or while the history has none.
  [[nodiscard]] std::optional<ScreenHours>
  screenSinceUnplugged(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);

  // The level over the chosen range, then what used the battery in it.
  void addUse(Flex& content, const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);
  // The screen's hours over that range, and the time since unplugged or full.
  void addHistory(Flex& content, const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);

} // namespace settings::power_use
