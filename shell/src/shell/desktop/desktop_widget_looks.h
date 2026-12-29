#pragma once

#include "config/widget_setting_value.h"

#include <string>
#include <string_view>
#include <unordered_map>

namespace desktop_widgets {

  // Some widgets (volume, button, label) came as cards after they had looks of their own to set. One saved with such a
  // look keeps it; every other is a card. True for the types that are always a card or never one: those do not ask.
  [[nodiscard]] bool
  drawsCard(std::string_view type, const std::unordered_map<std::string, WidgetSettingValue>& settings);
  // A setting only the older look of the type has.
  [[nodiscard]] bool isOlderLook(std::string_view type, std::string_view key);

} // namespace desktop_widgets
