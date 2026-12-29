#include "shell/calendar_panel/timer_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"

namespace shell_features {

  std::unique_ptr<Feature> timer(ShellServices& services) {
    return panelFeature("timer", [&services] {
      return std::make_unique<TimerPanel>(
          services.get<ConfigService>(), services.get<CountdownService>(), &services.get<CalendarService>()
      );
    });
  }

} // namespace shell_features
