#include "shell/display_mode/display_mode_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"

namespace shell_features {

  std::unique_ptr<Feature> display_mode(ShellServices& services) {
    return panelFeature("display-mode", [&services] {
      return std::make_unique<DisplayModePanel>(services.get<ShellWaylandConnection>());
    });
  }

} // namespace shell_features
