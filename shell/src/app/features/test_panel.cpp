#include "shell/test/test_panel.h"

#include "app/panel_feature.h"

namespace shell_features {

  std::unique_ptr<Feature> test_panel(ShellServices& /*services*/) {
    return panelFeature("test", [] { return std::make_unique<TestPanel>(); });
  }

} // namespace shell_features
