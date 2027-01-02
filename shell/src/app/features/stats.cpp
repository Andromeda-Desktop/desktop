#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "capture/screen_recorder.h"
#include "capture/screenshot_service.h"
#include "cli/schema_msg.h"
#include "compositors/andromeda/andromeda_games.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/timer_manager.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "ipc/ipc_service.h"
#include "render/render_context.h"
#include "shell/activity/activity_window.h"
#include "shell/control_center/battery_reading.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"
#include "shell/stats/game_view.h"
#include "shell/stats/stats_card.h"
#include "shell/stats/stats_panel.h"
#include "system/activity_monitor.h"
#include "system/battery_impact.h"
#include "system/cgroup_stats.h"
#include "system/game_tools.h"
#include "system/system_monitor_service.h"
#include "system/window_rules_service.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using compositors::andromeda::AndromedaGames;

namespace {

  // The computer's numbers and the open game: the card under the stats pill, the view around a fullscreen game, and the
  // frame limits the games keep.
  class StatsFeature final : public shell_features::Feature {
  public:
    explicit StatsFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()),
          m_platform(services.get<CompositorPlatform>()) {}

    void registerPanels(PanelManager& panels) override {
      if (compositors::isAndromeda()) {
        startGames();
        m_services.offer(*m_games);
      }
      panels.registerPanel("stats", [this] {
        auto panel = makePanel();
        m_panel = panel.get();
        return panel;
      });
    }

    void start() override {
      if (auto* const rules = m_services.find<WindowRulesService>(); m_games != nullptr && rules != nullptr) {
        m_rulesHeard = rules->addListener([this] { gamesChanged(); });
      }
    }

    void registerIpc(IpcService& ipc) override {
      ipc.bind(noctalia::cli::msg::statsCardStatus, [this](const std::string&) { return describe(); });
      ipc.bind(noctalia::cli::msg::gameTools, [this](const std::string&) -> std::string {
        toggleTools();
        return "ok\n";
      });
    }

    bool pointer(const PointerEvent& event) override { return m_view.onPointerEvent(event); }
    bool key(wl_surface* focus, const KeyboardEvent& event) override {
      if (!m_view.ownsSurface(focus)) {
        return false;
      }
      (void)m_view.onKeyboardEvent(event);
      return true;
    }
    void setLocked(bool locked) override {
      if (locked) {
        m_view.hide();
      }
    }
    void outputsChanged() override { m_view.onOutputChange(); }
    void stop() override {
      if (auto* const rules = m_services.find<WindowRulesService>(); m_rulesHeard && rules != nullptr) {
        rules->removeListener(*m_rulesHeard);
      }
      m_rulesHeard.reset();
    }

  private:
    void startGames();
    void gamesChanged();
    [[nodiscard]] GamePart::Hooks gameHooks();
    [[nodiscard]] std::unique_ptr<StatsPanel> makePanel();
    void watchApps(bool on);
    [[nodiscard]] std::vector<StatsPanel::App> busiest() const;
    void openActivity();
    // Closes the card, or the view around the game, and does `what` once it is off the screen.
    void afterCard(std::function<void()> what);
    void toggleTools();
    [[nodiscard]] std::string describe() const;

    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    CompositorPlatform& m_platform;
    std::unique_ptr<AndromedaGames> m_games;
    GameView m_view;
    std::optional<int> m_rulesHeard; // the listener of the rules a game's own choices are kept in
    Timer m_afterCard;             // what the card asked for, once it is gone
    StatsPanel* m_panel = nullptr; // the panel manager owns it; null until first opened
  };

  void StatsFeature::startGames() {
    const auto kept = [&config = m_config](std::string_view key) {
      return config.stateStringArray("games", key).value_or({});
    };
    const auto keep = [&config = m_config](std::string_view key, const std::vector<std::string>& values) {
      (void)config.setStateStringArray("games", key, values);
    };
    m_games = std::make_unique<AndromedaGames>(
        m_platform.andromedaRuntime(),
        AndromedaGames::Limits{
            .load = [kept](const std::string& appId) { return game_tools::keptLimit(kept("frame_limits"), appId); },
            .save =
                [kept, keep](const std::string& appId, const std::string& limit) {
                  keep("frame_limits", game_tools::keepLimit(kept("frame_limits"), appId, limit));
                },
            .usual = [&config = m_config]() -> std::optional<std::string> {
              auto usual = config.stateString("games", "usual_limit");
              return usual && !usual->empty() ? usual : std::nullopt;
            },
            .played =
                [kept, keep](const AndromedaGames::Game& game) {
                  const auto before = kept("played");
                  if (auto now = game_tools::keepPlayed(before, game.appId, game.title); now != before) {
                    keep("played", now);
                  }
                },
        }
    );
    auto& settings = m_services.get<SettingsWindow>();
    settings.setGameLimitsChanged([this] { m_games->applyLimits(); });
    settings.setGameLimitHeld([this]() -> std::optional<std::pair<std::string, double>> {
      if (auto held = m_games->held()) {
        return std::pair{std::move(held->title), held->limit};
      }
      return std::nullopt;
    });
    (void)m_games->listen([this] { gamesChanged(); });
    m_view.initialize(
        {.wayland = &m_services.get<ShellWaylandConnection>(),
         .renderContext = &m_services.get<RenderContext>(),
         .config = &m_config,
         .platform = &m_platform,
         .monitor = m_services.find<SystemMonitorService>()},
        gameHooks()
    );
  }

  void StatsFeature::gamesChanged() {
    if (m_panels.isOpenPanel("stats")) {
      m_panels.requestUpdateOnly();
    }
    m_view.onGamesChanged();
  }

  GamePart::Hooks StatsFeature::gameHooks() {
    return {
        .games = m_games.get(),
        .audio = m_services.find<PipeWireService>(),
        .screenshot =
            [this] {
              afterCard([this] {
                m_services.get<ScreenshotService>().captureFullscreen(
                    ScreenshotService::outputOptionsFromConfig(m_config.config())
                );
              });
            },
        .record =
            [this] {
              afterCard([this] {
                if (auto* const recorder = m_services.find<ScreenRecorder>(); recorder != nullptr) {
                  (void)recorder->toggle(); // it says itself what went wrong
                }
              });
            },
        .recording =
            [this] {
              const auto* const recorder = m_services.find<ScreenRecorder>();
              return recorder != nullptr && recorder->active();
            },
        .closeWindow =
            [this](const std::string& id) {
              m_panels.closePanelById("stats");
              m_view.closeSoon();
              (void)m_platform.commandWindow(id, CompositorPlatform::WindowCommand::Close);
            },
        // Not until the compositor has answered: a change made before would drop what the rule already says.
        .rule = [this](const std::string& appId) -> std::optional<WindowRuleSettings> {
          const auto* const rules = m_services.find<WindowRulesService>();
          if (rules == nullptr || !rules->ready()) {
            return std::nullopt;
          }
          return rules->own(appId);
        },
        .setRule =
            [this](const std::string& appId, const WindowRuleSettings& rule, std::function<void(std::string)> failed) {
              if (auto* const rules = m_services.find<WindowRulesService>(); rules != nullptr) {
                rules->set(appId, rule, std::move(failed));
              }
            },
        .watchApps = [this](bool on) { watchApps(on); },
        // A fifth of the whole processor is three cores of sixteen: enough to be felt in a game.
        .busyApp = [this](int pid) -> std::string {
          const auto* const monitor = m_services.find<ActivityMonitor>();
          if (monitor == nullptr || pid <= 0) {
            return {};
          }
          const ActivityRow* row = stats_card::busiestBeside(monitor->activity().rows(), unitForPid(pid), 20.0);
          return row != nullptr ? identityFor(*row).name : std::string();
        },
    };
  }

  std::unique_ptr<StatsPanel> StatsFeature::makePanel() {
    return std::make_unique<StatsPanel>(
        m_services.find<SystemMonitorService>(),
        StatsPanel::Hooks{
            .watchApps = [this](bool on) { watchApps(on); },
            .busiest = [this] { return busiest(); },
            .profiles = [this] { return m_services.find<PowerProfilesService>(); },
            .batteryDraw = [this]() -> std::optional<double> {
              const auto* const service = m_services.find<UPowerService>();
              if (service == nullptr || !service->state().onBattery) {
                return std::nullopt;
              }
              return control_center::batteryReading(service->state(), false).watts;
            },
            .openActivity = [this] { openActivity(); },
        },
        gameHooks()
    );
  }

  void StatsFeature::watchApps(bool on) {
    if (auto* const monitor = m_services.find<ActivityMonitor>(); monitor != nullptr) {
      on ? monitor->retain() : monitor->release();
    }
  }

  std::vector<StatsPanel::App> StatsFeature::busiest() const {
    std::vector<StatsPanel::App> apps;
    const auto* const monitor = m_services.find<ActivityMonitor>();
    if (monitor == nullptr) {
      return apps;
    }
    for (const ActivityRow* row : stats_card::mostMemory(monitor->activity().rows(), 3)) {
      const RowIdentity identity = identityFor(*row);
      apps.push_back(
          {.name = identity.name, .icon = identity.icon, .isApp = !row->appId.empty(), .cpuPercent = row->cpuPercent,
           .memoryBytes = row->memoryBytes}
      );
    }
    return apps;
  }

  void StatsFeature::openActivity() {
    auto& window = m_services.get<ActivityWindow>();
    m_panels.openWindowFromInput(true, window.isOpen(), [&window](std::string token) { window.open({}, token); });
  }

  void StatsFeature::afterCard(std::function<void()> what) {
    m_panels.closePanelById("stats");
    m_view.closeSoon();
    // The compositor may still fade the card out when the panel is done with it.
    constexpr std::chrono::milliseconds kLook{30};
    constexpr int kStill = 12; // and the game grows back to its size
    constexpr int kMostLooks = 40;
    m_afterCard.startRepeating(kLook, [this, what = std::move(what), still = 0, looks = 0]() mutable {
      still = m_panels.isOpen() || m_panels.isPanelTransitionActive() ? 0 : still + 1;
      // A panel that was opened meanwhile stays: what was asked for comes now or it comes as a surprise.
      if (still < kStill && ++looks < kMostLooks) {
        return;
      }
      const auto run = std::move(what);
      m_afterCard.stop();
      run();
    });
  }

  void StatsFeature::toggleTools() {
    if (m_view.isActive()) {
      m_view.hide();
      return;
    }
    if (!m_view.show()) {
      m_panels.togglePanel("stats");
    }
  }

  std::string StatsFeature::describe() const {
    if (m_view.isActive()) {
      return m_view.describe();
    }
    return (m_panels.isOpenPanel("stats") && m_panel != nullptr ? m_panel->describe() : "none") + "\n";
  }

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> stats(ShellServices& services) { return std::make_unique<StatsFeature>(services); }

} // namespace shell_features
