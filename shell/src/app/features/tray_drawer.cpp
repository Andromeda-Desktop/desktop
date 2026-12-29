#include "shell/bar/widgets/tray_drawer_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"

namespace shell_features {

  std::unique_ptr<Feature> tray_drawer(ShellServices& services) {
    return panelFeature("tray-drawer", [&services] {
      return std::make_unique<TrayDrawerPanel>(services.find<TrayService>(), &services.get<ConfigService>());
    });
  }

} // namespace shell_features
