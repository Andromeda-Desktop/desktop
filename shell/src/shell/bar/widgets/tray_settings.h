#pragma once

#include "bar/bar_settings.h"
#include "shell/bar/widgets/tray_widget_definition.h"
#include "system/tray_identifier.h"

#include <optional>

class ConfigService;

namespace tray {

  // Canonical settings for the singleton drawer and menu surfaces. Bar-embedded
  // tray widgets resolve their own, possibly differently named, entries.
  struct ResolvedTrayOptions {
    TrayWidget::Options options;
    std::optional<float> drawerItemSize;
  };

  [[nodiscard]] ResolvedTrayOptions
  resolvedTrayOptions(const ConfigService& config, const TrayWidgetDefinitionContext& context = {});
  [[nodiscard]] WidgetBarCapsuleSpec resolvedTrayCapsuleSpec(const ConfigService& config, const BarConfig& bar);

} // namespace tray
