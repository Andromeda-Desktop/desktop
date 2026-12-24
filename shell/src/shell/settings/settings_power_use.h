#pragma once

#include "shell/settings/settings_content_power.h"

#include <cstdint>
#include <memory>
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
  // A value over what it is.
  [[nodiscard]] std::unique_ptr<Flex> figure(std::string value, std::string caption, float scale);

  // Last 24 hours or 10 days, for the heading over the charts.
  [[nodiscard]] std::unique_ptr<Node> rangePicker(const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);
  // The level over the range, the screen's hours beside the apps, then the time since unplugged.
  void add(Flex& content, const SettingsPowerContext& ctx, const UPowerDeviceInfo& battery);

} // namespace settings::power_use
