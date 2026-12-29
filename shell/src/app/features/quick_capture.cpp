#include "shell/quick_capture/quick_capture_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"

namespace shell_features {

  std::unique_ptr<Feature> quick_capture(ShellServices& services) {
    return panelFeature("quick-capture", [&services] {
      return std::make_unique<QuickCapturePanel>(services.get<NotesService>(), services.get<ConfigService>());
    });
  }

} // namespace shell_features
