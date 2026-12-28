#pragma once

#include "config/config_types.h"
#include "widgets/placed_widgets.h"

#include <cstdint>
#include <string_view>
#include <vector>

// Shared layout snapshot for desktop and lockscreen widget editors, in free positions.
struct DesktopWidgetsEditorSnapshot {
  bool enabled = true;
  std::int32_t schemaVersion = 2;
  DesktopWidgetsGridState grid;
  std::vector<DesktopWidgetState> widgets;

  bool operator==(const DesktopWidgetsEditorSnapshot&) const = default;
};

struct DesktopWidgetsEditorProfile {
  std::string_view logSection;
  std::string_view layerNamespace;
  std::string_view widgetIdPrefix;
  std::string_view titleKey;
  bool showLockscreenLoginPreview = false;
  // The desktop grid has no rotated or mirrored widgets.
  bool rotatesAndFlips = true;

  [[nodiscard]] static DesktopWidgetsEditorProfile desktop();
  [[nodiscard]] static DesktopWidgetsEditorProfile lockscreen();
};

[[nodiscard]] inline DesktopWidgetsEditorSnapshot
toDesktopWidgetsEditorSnapshot(const LockscreenWidgetsConfig& config) {
  return DesktopWidgetsEditorSnapshot{
      .enabled = config.enabled,
      .schemaVersion = config.schemaVersion,
      .grid = config.grid,
      .widgets = config.widgets,
  };
}

[[nodiscard]] inline LockscreenWidgetsConfig
fromDesktopWidgetsEditorSnapshot(const DesktopWidgetsEditorSnapshot& snapshot) {
  return LockscreenWidgetsConfig{
      .enabled = snapshot.enabled,
      .schemaVersion = snapshot.schemaVersion,
      .grid = snapshot.grid,
      .widgets = snapshot.widgets,
  };
}
