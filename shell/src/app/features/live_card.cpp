#include "shell/live_activity/live_panel.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "cli/schema_msg.h"
#include "dbus/mpris/mpris_service.h"
#include "ipc/ipc_service.h"
#include "shell/bar/bar.h"
#include "shell/live_activity/left_behind.h"
#include "shell/panel/panel_manager.h"

namespace {

  class LiveCardFeature final : public shell_features::Feature {
  public:
    explicit LiveCardFeature(ShellServices& services) : m_services(services) { services.offer(m_left); }

    void registerPanels(PanelManager& panels) override {
      panels.registerPanel("live", [this] {
        auto panel = std::make_unique<LivePanel>(
            LiveFaces::Services{
                .activities = &m_services.get<LiveActivities>(),
                .left = &m_left,
                .mpris = m_services.find<MprisService>(),
                .weather = &m_services.get<WeatherService>(),
                .calendar = &m_services.get<CalendarService>(),
                .notifications = &m_services.get<NotificationManager>(),
                .clipboard = &m_services.get<ClipboardService>(),
            },
            m_services.get<ConfigService>(), m_services.get<CompositorPlatform>()
        );
        m_panel = panel.get();
        return panel;
      });
    }

    void start() override {
      m_left.start(m_services.get<DirectoryWatcher>(), m_services.get<NotificationManager>());
      mediaChanged();
    }

    void mediaChanged() override {
      if (const MprisService* mpris = m_services.find<MprisService>(); mpris != nullptr) {
        m_left.setSong(mpris->activePlayer());
      }
    }

    void registerIpc(IpcService& ipc) override {
      ipc.bind(noctalia::cli::msg::liveCardStatus, [this](const std::string&) -> std::string {
        const bool open = m_panel != nullptr && m_services.get<PanelManager>().isOpenPanel("live");
        return (open ? m_panel->describe() : "none") + "\n";
      });
    }

  private:
    ShellServices& m_services;
    LeftBehind m_left{[this] {
      m_services.get<Bar>().refresh();
      m_services.get<PanelManager>().refreshPanel("live");
    }};
    LivePanel* m_panel = nullptr; // the panel manager owns it; null until first opened
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> live_card(ShellServices& services) { return std::make_unique<LiveCardFeature>(services); }

} // namespace shell_features
