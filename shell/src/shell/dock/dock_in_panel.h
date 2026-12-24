#pragma once

#include "config/config_service.h"
#include "config/dock_panel.h"

#include <optional>
#include <string>

namespace shell::dock {

  // The bar that holds the dock on `output`: the first that can (dock_panel.h). None while the dock has its own row.
  [[nodiscard]] inline std::optional<std::string> panelHolding(const Config& config, const WaylandOutput& output) {
    const float uiScale = config.accessibility.uiScale;
    const DockConfig dock = ConfigService::resolveForOutput(config.dock, output, uiScale);
    for (const BarConfig& bar : config.bars) {
      if (dock_panel::shown(dock, ConfigService::resolveForOutput(bar, output, uiScale))) {
        return bar.name;
      }
    }
    return std::nullopt;
  }

} // namespace shell::dock
