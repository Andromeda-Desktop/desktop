#pragma once

#include "bar/bar_settings.h"
#include "config/accessibility_settings.h"
#include "dock/dock_panel.h"
#include "dock/dock_settings.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace shell::dock {

  // The bar names a Focus leaves on screen; nullopt: every configured bar.
  using FocusBars = std::optional<std::vector<std::string>>;

  // The bar that holds the dock on `output`: the first on screen that can (dock_panel.h). None while the dock has its
  // own row.
  [[nodiscard]] inline std::optional<std::string>
  panelHolding(const Config& config, const WaylandOutput& output, const FocusBars& focusBars) {
    const float uiScale = accessibilitySettings(config).uiScale;
    const DockSettings dock = dockForOutput(dockSettings(config), output, uiScale);
    for (const BarConfig& bar : bars(config)) {
      const bool onScreen = !focusBars.has_value() || std::ranges::contains(*focusBars, bar.name);
      if (onScreen && dock_panel::shown(dock, barForOutput(bar, output, uiScale))) {
        return bar.name;
      }
    }
    return std::nullopt;
  }

} // namespace shell::dock
