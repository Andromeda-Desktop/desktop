#include "shell/calendar_panel/calendar_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"
#include "ui/controls/flex.h"

namespace shell_features {

  std::unique_ptr<Feature> calendar(ShellServices& services) {
    return panelFeature("calendar", [&services] {
      return std::make_unique<CalendarPanel>(
          &services.get<ConfigService>(), &services.get<CalendarService>(), &services.get<CompositorPlatform>(),
          &services.get<CountdownService>()
      );
    });
  }

} // namespace shell_features
