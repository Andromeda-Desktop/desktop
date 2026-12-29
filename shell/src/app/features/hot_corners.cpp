#include "shell/hot_corners/hot_corners.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "bar/bar_settings.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dock/dock_settings.h"
#include "shell/bar/bar.h"
#include "shell/hot_corners/hot_corners_settings.h"
#include "shell/panel/panel_manager.h"
#include "shell/switcher/window_switcher.h"

#include <memory>
#include <optional>
#include <string>

namespace {

  constexpr Logger kLog("app");

  class HotCornersFeature final : public shell_features::Feature {
  public:
    explicit HotCornersFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_bar(services.get<Bar>()),
          m_panels(services.get<PanelManager>()), m_platform(services.get<CompositorPlatform>()),
          m_windowSwitcher(services.get<WindowSwitcher>()) {}

    void start() override {
      m_hotCorners.emplace(
          HotCorners::Hooks{
              .runCommand =
                  [](const std::string& command) {
                    if (!process::runShell(command)) {
                      kLog.warn("command failed to launch: {}", Private{command});
                    }
                  },
              .triggerAction =
                  [this](const std::string& action, wl_output* output) {
                    if (action == "launcher") {
                      m_panels.togglePanel("launcher", PanelOpenRequest{.output = output});
                    } else if (action == "control_center") {
                      m_panels.togglePanel("control-center", PanelOpenRequest{.output = output});
                    } else if (action == "overview") {
                      (void)m_platform.toggleOverview();
                    } else if (action == "window_switcher") {
                      m_windowSwitcher.show(output);
                    }
                  },
              .layerForOutput = [this](wl_output* output) { return m_bar.highestLayerForOutput(output); },
          }
      );
      m_hotCorners->initialize(m_services.get<ShellWaylandConnection>(), &m_config, &m_services.get<RenderContext>());
      m_config.addReloadCallback(
          // The corners sit on the layer of the bar in that place.
          [](const ConfigChangeSet& change) {
            return change.changed<HotCornersConfig>()
                || change.changed<BarSettings>()
                || change.changed<DockSettings>();
          },
          [this] {
            if (m_hotCorners.has_value()) {
              m_hotCorners->onConfigReload();
            }
          },
          "hot-corners"
      );
    }

    void outputsChanged() override {
      if (m_hotCorners.has_value()) {
        m_hotCorners->onOutputChange();
      }
    }

    void cornerPointer(const PointerEvent& event) override {
      if (m_hotCorners.has_value()) {
        (void)m_hotCorners->onPointerEvent(event);
      }
    }

    void stop() override { m_hotCorners.reset(); }

  private:
    ShellServices& m_services;
    ConfigService& m_config;
    Bar& m_bar;
    PanelManager& m_panels;
    CompositorPlatform& m_platform;
    WindowSwitcher& m_windowSwitcher;
    std::optional<HotCorners> m_hotCorners;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> hot_corners(ShellServices& services) {
    return std::make_unique<HotCornersFeature>(services);
  }

} // namespace shell_features
