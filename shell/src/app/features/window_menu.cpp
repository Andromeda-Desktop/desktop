#include "shell/window_menu/window_menu.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "render/render_context.h"
#include "shell/settings/settings_window.h"

#include <memory>
#include <optional>
#include <string>

class WindowRulesService;

namespace {

  class WindowMenuFeature final : public shell_features::Feature {
  public:
    explicit WindowMenuFeature(ShellServices& services) : m_services(services) {}

    void start() override {
      m_windowMenu.emplace();
      m_windowMenu->initialize(
          m_services.get<CompositorPlatform>(), &m_services.get<ConfigService>(), &m_services.get<RenderContext>()
      );
      if (WindowRulesService* rules = m_services.find<WindowRulesService>(); rules != nullptr) {
        m_windowMenu->setRules(rules);
        m_windowMenu->setOpenRule([this](const std::string& appId) {
          m_services.get<SettingsWindow>().open("window-rule:" + appId);
        });
      }
    }

    void registerIpc(IpcService& ipc) override {
      if (m_windowMenu.has_value()) {
        m_windowMenu->registerIpc(ipc);
      }
    }

    bool menuPointer(const PointerEvent& event) override {
      return m_windowMenu.has_value() && m_windowMenu->onPointerEvent(event);
    }

    void stop() override { m_windowMenu.reset(); }

  private:
    ShellServices& m_services;
    std::optional<WindowMenu> m_windowMenu;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> window_menu(ShellServices& services) {
    return std::make_unique<WindowMenuFeature>(services);
  }

} // namespace shell_features
