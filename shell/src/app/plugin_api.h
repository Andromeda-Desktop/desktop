#pragma once

class CompositorPlatform;
class ConfigService;
class DesktopWidgetsController;
class PanelManager;
class PluginIdleWatches;
class PluginLayerHost;
class Wallpaper;
class WaylandConnection;
struct CalendarSnapshot;

namespace noctalia::theme {
  class ThemeService;
}
namespace scripting {
  class ScriptApiContext;
}

// What plugin scripts see of the desktop (settings, displays, theme, calendar) and what they may ask of it. Scripts run
// on worker threads and read the copies this keeps.
class PluginApi {
public:
  struct Services {
    scripting::ScriptApiContext& scripts;
    ConfigService& config;
    const noctalia::theme::ThemeService& theme;
    const WaylandConnection& wayland;
    const CompositorPlatform& platform;
    Wallpaper& wallpaper;
    DesktopWidgetsController& desktopWidgets;
    PanelManager& panels;
    PluginIdleWatches& idleWatches;
    PluginLayerHost& layers;
  };

  explicit PluginApi(Services services) : m_services(services) {}

  // The settings, before anything of a plugin loads.
  void start();
  // The displays and what scripts may ask for, before the theme is applied.
  void connect();
  // The theme's values, once it is applied; follows them from then on.
  void followTheme();
  void onThemeResolved();
  // Displays or their wallpapers changed. Does nothing before connect().
  void syncOutputs();
  void setCalendar(const CalendarSnapshot& snapshot);

private:
  void syncWallpaperDirectory();
  void syncTimeFormats();
  void connectWallpaper();

  Services m_services;
  bool m_connected = false;
};
