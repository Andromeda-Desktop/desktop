#include "app/stats_feature.h"

#include "capture/screen_recorder.h"
#include "capture/screenshot_service.h"
#include "cli/schema_msg.h"
#include "compositors/andromeda/andromeda_games.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "ipc/ipc_service.h"
#include "shell/control_center/battery_reading.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"
#include "shell/stats/stats_card.h"
#include "shell/stats/stats_panel.h"
#include "system/activity_monitor.h"
#include "system/battery_impact.h"
#include "system/cgroup_stats.h"
#include "system/game_tools.h"
#include "system/window_rules_service.h"

#include <chrono>
#include <optional>
#include <utility>
#include <vector>

using compositors::andromeda::AndromedaGames;

StatsFeature::StatsFeature(Services services) : m_services(std::move(services)) {}

StatsFeature::~StatsFeature() = default;

void StatsFeature::start() {
  if (compositors::isAndromeda()) {
    startGames();
  }
  m_services.panels.registerPanel("stats", [this] {
    auto panel = makePanel();
    m_panel = panel.get();
    return panel;
  });
}

void StatsFeature::useWindowRules(WindowRulesService& rules) {
  m_rules = &rules;
  (void)rules.addListener([this] {
    if (m_services.panels.isOpenPanel("stats")) {
      m_services.panels.requestUpdateOnly();
    }
    m_view.onGamesChanged();
  });
}

void StatsFeature::startGames() {
  ConfigService& config = m_services.config;
  const auto kept = [&config](std::string_view key) { return config.stateStringArray("games", key).value_or({}); };
  const auto keep = [&config](std::string_view key, const std::vector<std::string>& values) {
    (void)config.setStateStringArray("games", key, values);
  };
  m_games = std::make_unique<AndromedaGames>(
      m_services.platform.andromedaRuntime(),
      AndromedaGames::Limits{
          .load = [kept](const std::string& appId) { return game_tools::keptLimit(kept("frame_limits"), appId); },
          .save =
              [kept, keep](const std::string& appId, const std::string& limit) {
                keep("frame_limits", game_tools::keepLimit(kept("frame_limits"), appId, limit));
              },
          .usual = [&config]() -> std::optional<std::string> {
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
  m_services.settingsWindow.setGameLimitsChanged([this] { m_games->applyLimits(); });
  m_services.settingsWindow.setGameLimitHeld([this]() -> std::optional<std::pair<std::string, double>> {
    if (auto held = m_games->held()) {
      return std::pair{std::move(held->title), held->limit};
    }
    return std::nullopt;
  });
  (void)m_games->listen([this] {
    if (m_services.panels.isOpenPanel("stats")) {
      m_services.panels.requestUpdateOnly();
    }
    m_view.onGamesChanged();
  });
  m_view.initialize(
      {.wayland = &m_services.wayland,
       .renderContext = &m_services.renderContext,
       .config = &config,
       .platform = &m_services.platform,
       .monitor = m_services.systemMonitor()},
      gameHooks()
  );
}

GamePart::Hooks StatsFeature::gameHooks() {
  return {
      .games = m_games.get(),
      .audio = m_services.pipewire(),
      .screenshot =
          [this] {
            afterCard([this] {
              m_services.screenshots.captureFullscreen(
                  ScreenshotService::outputOptionsFromConfig(m_services.config.config())
              );
            });
          },
      .record =
          [this] {
            afterCard([this] {
              if (ScreenRecorder* const recorder = m_services.recorder(); recorder != nullptr) {
                (void)recorder->toggle(); // it says itself what went wrong
              }
            });
          },
      .recording =
          [this] {
            const ScreenRecorder* const recorder = m_services.recorder();
            return recorder != nullptr && recorder->active();
          },
      .closeWindow =
          [this](const std::string& id) {
            m_services.panels.closePanelById("stats");
            m_view.closeSoon();
            (void)m_services.platform.commandWindow(id, CompositorPlatform::WindowCommand::Close);
          },
      // Not until the compositor has answered: a change made before would drop what the rule already says.
      .rule = [this](const std::string& appId) -> std::optional<WindowRuleSettings> {
        if (m_rules == nullptr || !m_rules->ready()) {
          return std::nullopt;
        }
        return m_rules->own(appId);
      },
      .setRule =
          [this](const std::string& appId, const WindowRuleSettings& rule, std::function<void(std::string)> failed) {
            if (m_rules != nullptr) {
              m_rules->set(appId, rule, std::move(failed));
            }
          },
      .watchApps =
          [this](bool on) {
            if (ActivityMonitor* const monitor = m_services.activityMonitor(); monitor != nullptr) {
              on ? monitor->retain() : monitor->release();
            }
          },
      // A fifth of the whole processor is three cores of sixteen: enough to be felt in a game.
      .busyApp = [this](int pid) -> std::string {
        const ActivityMonitor* const monitor = m_services.activityMonitor();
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
      m_services.systemMonitor(),
      StatsPanel::Hooks{
          .watchApps =
              [this](bool on) {
                if (ActivityMonitor* const monitor = m_services.activityMonitor(); monitor != nullptr) {
                  on ? monitor->retain() : monitor->release();
                }
              },
          .busiest =
              [this] {
                std::vector<StatsPanel::App> apps;
                const ActivityMonitor* const monitor = m_services.activityMonitor();
                if (monitor == nullptr) {
                  return apps;
                }
                for (const ActivityRow* row : stats_card::mostMemory(monitor->activity().rows(), 3)) {
                  const RowIdentity identity = identityFor(*row);
                  apps.push_back(
                      {.name = identity.name,
                       .icon = identity.icon,
                       .cpuPercent = row->cpuPercent,
                       .memoryBytes = row->memoryBytes}
                  );
                }
                return apps;
              },
          .profiles = m_services.powerProfiles,
          .batteryDraw = [this]() -> std::optional<double> {
            const UPowerService* const service = m_services.upower();
            if (service == nullptr || !service->state().onBattery) {
              return std::nullopt;
            }
            return control_center::batteryReading(service->state(), false).watts;
          },
          .openActivity = m_services.openActivity,
      },
      gameHooks()
  );
}

void StatsFeature::afterCard(std::function<void()> what) {
  m_services.panels.closePanelById("stats");
  m_view.closeSoon();
  // The compositor may still fade the card out when the panel is done with it.
  constexpr std::chrono::milliseconds kLook{30};
  constexpr int kStill = 12; // and the game grows back to its size
  constexpr int kMostLooks = 40;
  m_afterCard.startRepeating(kLook, [this, what = std::move(what), still = 0, looks = 0]() mutable {
    still = m_services.panels.isOpen() || m_services.panels.isPanelTransitionActive() ? 0 : still + 1;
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
    m_services.panels.togglePanel("stats");
  }
}

std::string StatsFeature::describe() const {
  if (m_view.isActive()) {
    return m_view.describe();
  }
  return (m_services.panels.isOpenPanel("stats") && m_panel != nullptr ? m_panel->describe() : "none") + "\n";
}

void StatsFeature::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::statsCardStatus, [this](const std::string&) { return describe(); });
  ipc.bind(noctalia::cli::msg::gameTools, [this](const std::string&) -> std::string {
    toggleTools();
    return "ok\n";
  });
}
