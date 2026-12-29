#include "shell/large_text/large_text.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "compositors/settings_control.h"
#include "dbus/session_bus.h"

namespace {

  class LargeTextFeature final : public shell_features::Feature {
  public:
    explicit LargeTextFeature(ShellServices& services)
        : m_services(services), m_wayland(services.get<ShellWaylandConnection>()),
          m_text(
              m_wayland, services.get<ConfigService>(), services.get<RenderContext>(), services.get<AccessibilityBus>()
          ) {}

    void start() override {
      m_wayland.setLargeTextCallbacks(
          [this](const ShellWaylandConnection::LargeTextRequest& request) { m_text.show(request); },
          [this] { m_text.end(); }
      );
    }

    void compositorSettings(const SettingsControl& settings) override {
      if (SessionBus* bus = m_services.find<SessionBus>(); bus != nullptr) {
        m_text.setPointerSize(settings.value("input.cursor.size"));
        m_text.setEnabled(bus->connection(), settings.value("input.accessibility.large_text") == "true");
      }
    }

  private:
    ShellServices& m_services;
    ShellWaylandConnection& m_wayland;
    LargeText m_text;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> large_text(ShellServices& services) { return std::make_unique<LargeTextFeature>(services); }

} // namespace shell_features
