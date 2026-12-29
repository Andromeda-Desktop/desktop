#pragma once

#include "config/panel_placement.h"

#include <cstdint>
#include <string>

struct Config;

struct ShellPanelConfig {
  PanelPlacement controlCenterPlacement = PanelPlacement::Floating;
  std::string launcherPosition = "center";
  std::int32_t floatingOffset = 8; // logical px gap between a floating/detached panel and the bar edge
  bool openNearClickControlCenter = true;

  bool operator==(const ShellPanelConfig&) const = default;
};

// The [shell.panel] settings in a loaded config. A reload or a write of any setting ends the reference: do not store
// it.
[[nodiscard]] const ShellPanelConfig& panelSettings(const Config& config);
