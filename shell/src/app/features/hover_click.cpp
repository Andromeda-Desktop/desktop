#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "shell/hover_click/hover_click_panel.h"

namespace {

  class HoverClickFeature final : public shell_features::Feature {
  public:
    explicit HoverClickFeature(ShellServices& services)
        : m_wayland(services.get<ShellWaylandConnection>()), m_config(services.get<ConfigService>()),
          m_panel(services.get<CompositorPlatform>(), m_wayland, m_config, services.get<RenderContext>()) {}

    void start() override {
      m_config.addReloadCallback(
          // Its size and text; the compositor turns it on, and it follows its output while on.
          [this](const ConfigChangeSet& change) {
            return change.changed<AccessibilityConfig>()
                || change.changed<LookSettings>()
                || change.changed<LocaleSettings>()
                || m_wayland.hoverClick().enabled;
          },
          [this] { m_panel.sync(); }, "hover-click-panel"
      );
      m_wayland.setHoverClickCallback([this] { m_panel.sync(); });
    }

    bool pointer(const PointerEvent& event) override { return m_panel.pointer(event); }
    void outputsChanged() override { m_panel.sync(); }

  private:
    ShellWaylandConnection& m_wayland;
    ConfigService& m_config;
    HoverClickPanel m_panel;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> hover_click(ShellServices& services) {
    return std::make_unique<HoverClickFeature>(services);
  }

} // namespace shell_features
