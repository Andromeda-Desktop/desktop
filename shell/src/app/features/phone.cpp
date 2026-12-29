#include "shell/phone/phone_panel.h"

#include "app/panel_feature.h"
#include "app/shell_services.h"

namespace shell_features {

  std::unique_ptr<Feature> phone(ShellServices& services) {
    return panelFeature("phone", [&services] { return std::make_unique<PhonePanel>(services.find<LinkService>()); });
  }

} // namespace shell_features
