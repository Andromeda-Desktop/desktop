#pragma once

#include "config/config_types.h"
#include "widgets/placed_widgets.h"

#include <vector>

namespace desktop_widgets {

  class WidgetLayout;

  // The layout as the free-position editor sees it: the shown widgets, each at its grid box.
  [[nodiscard]] std::vector<DesktopWidgetState> editorWidgets(const WidgetLayout& layout);

  // Applies what the editor changed against `base` through the layout, then rewrites both to what the layout holds.
  // Rotation and flip are dropped. True when the layout changed.
  bool applyEditorWidgets(
      WidgetLayout& layout, std::vector<DesktopWidgetState>& base, std::vector<DesktopWidgetState>& edited
  );

} // namespace desktop_widgets
