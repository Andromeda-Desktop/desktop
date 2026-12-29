#include "shell/notification_center/notification_center_panel.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "shell/panel/panel_manager.h"

namespace {

  class NotificationCenterFeature final : public shell_features::Feature {
  public:
    explicit NotificationCenterFeature(ShellServices& services) : m_services(services) {}

    void registerPanels(PanelManager& panels) override {
      panels.registerPanel("notification-center", [this] {
        return std::make_unique<NotificationCenterPanel>(
            &m_services.get<NotificationManager>(), &m_services.get<CompositorPlatform>(),
            &m_services.get<ConfigService>(), &m_services.get<ClipboardService>()
        );
      });
      // Keep keybinds saved before the shortcut used the registered panel id.
      panels.setPanelAlias("notifications", "notification-center", {});
    }

  private:
    ShellServices& m_services;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> notification_center(ShellServices& services) {
    return std::make_unique<NotificationCenterFeature>(services);
  }

} // namespace shell_features
