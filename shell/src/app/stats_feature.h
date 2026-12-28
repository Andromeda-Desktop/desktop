#pragma once

#include "core/timer_manager.h"
#include "shell/stats/game_view.h"

#include <functional>
#include <memory>
#include <string>

class ActivityMonitor;
class CompositorPlatform;
class ConfigService;
class IpcService;
class PanelManager;
class PipeWireService;
class PowerProfilesService;
class RenderContext;
class ScreenRecorder;
class ScreenshotService;
class SettingsWindow;
class StatsPanel;
class SystemMonitorService;
class UPowerService;
class WaylandConnection;
class WindowRulesService;

namespace compositors::andromeda {
  class AndromedaGames;
}

// The computer's numbers and the open game: the card under the stats pill, the view around a fullscreen game, and the
// frame limits the games keep.
class StatsFeature {
public:
  struct Services {
    ConfigService& config;
    PanelManager& panels;
    CompositorPlatform& platform;
    WaylandConnection& wayland;
    RenderContext& renderContext;
    SettingsWindow& settingsWindow;
    ScreenshotService& screenshots;
    // What the bus or the hardware may not offer: null then.
    std::function<SystemMonitorService*()> systemMonitor;
    std::function<ActivityMonitor*()> activityMonitor; // makes it when it is first asked for
    std::function<PipeWireService*()> pipewire;
    std::function<ScreenRecorder*()> recorder;
    std::function<PowerProfilesService*()> powerProfiles;
    std::function<UPowerService*()> upower;
    std::function<void()> openActivity;
  };

  explicit StatsFeature(Services services);
  ~StatsFeature();
  StatsFeature(const StatsFeature&) = delete;
  StatsFeature& operator=(const StatsFeature&) = delete;

  // Once the services are up, before the bar.
  void start();
  // The rules a game's own choices are kept in; they come with the bar.
  void useWindowRules(WindowRulesService& rules);
  void registerIpc(IpcService& ipc);
  [[nodiscard]] GameView& gameView() noexcept { return m_view; }
  // Null on other compositors.
  [[nodiscard]] compositors::andromeda::AndromedaGames* games() const noexcept { return m_games.get(); }

private:
  void startGames();
  [[nodiscard]] GamePart::Hooks gameHooks();
  [[nodiscard]] std::unique_ptr<StatsPanel> makePanel();
  // Closes the card, or the view around the game, and does `what` once it is off the screen.
  void afterCard(std::function<void()> what);
  void toggleTools();
  [[nodiscard]] std::string describe() const;

  Services m_services;
  std::unique_ptr<compositors::andromeda::AndromedaGames> m_games;
  WindowRulesService* m_rules = nullptr;
  GameView m_view;
  Timer m_afterCard;             // what the card asked for, once it is gone
  StatsPanel* m_panel = nullptr; // the panel manager owns it; null until first opened
};
