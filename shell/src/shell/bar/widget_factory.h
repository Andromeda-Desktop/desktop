#pragma once

#include "shell/bar/bar_services.h"
#include "shell/bar/widget.h"

#include <memory>
#include <string>

struct Config;
namespace compositors::andromeda {
  class AndromedaGames;
}
class ConfigService;
class FileWatcher;
class CompositorPlatform;
class NotificationManager;
class HttpClient;
class IdleInhibitor;
class LockKeysService;
class MprisService;
class ModemManagerService;
class BluetoothService;
class LinkService;
class BrightnessService;
class CalendarService;
class LiveActivities;
class ClipboardService;
class EasyEffectsService;
class RenderContext;
class ScreenshotService;
class INetworkService;
class PipeWireService;
class PipeWireSpectrum;
class PowerProfilesService;
class TrayService;
class SystemMonitorService;
class UPowerService;
class WeatherService;
struct wl_output;
class LeftBehind;
namespace shell::dock {
  struct TrashAccess;
}
namespace shelf {
  class Store;
}
class GammaService;
namespace noctalia::theme {
  class ThemeService;
}
namespace scripting {
  class ScriptApiContext;
}

// The classic widget an island_* component stands for; its [widget.*] config, gestures and IPC type come from there.
[[nodiscard]] inline std::string islandBaseWidgetName(const std::string& name) {
  if (!name.starts_with("island_")) {
    return name;
  }
  return name == "island_app" ? "active_window" : name.substr(7);
}

class WidgetFactory {
public:
  explicit WidgetFactory(const BarServices& services);
  ~WidgetFactory();

  [[nodiscard]] std::unique_ptr<Widget> create(
      const std::string& name, wl_output* output, float contentScale = 1.0F, const std::string& barPosition = "top",
      const std::string& barName = "default", float widgetSpacing = 6.0F, bool enableScroll = true
  ) const;

  // The Files Shelf's held files, or null.
  [[nodiscard]] shelf::Store* shelf() const noexcept { return m_shelf; }

private:
  CompositorPlatform& m_platform;
  ConfigService& m_configService;
  const Config& m_config;
  NotificationManager* m_notifications;
  TrayService* m_tray;
  PipeWireService* m_audio;
  EasyEffectsService* m_easyEffects;
  UPowerService* m_upower;
  SystemMonitorService* m_sysmon;
  compositors::andromeda::AndromedaGames* m_games;
  PowerProfilesService* m_powerProfiles;
  INetworkService* m_network;
  ModemManagerService* m_modem;
  MprisService* m_mpris;
  PipeWireSpectrum* m_audioSpectrum;
  HttpClient* m_httpClient;
  WeatherService* m_weather;
  CalendarService* m_calendar;
  const LiveActivities* m_liveActivities;
  GammaService* m_nightLight;
  BluetoothService* m_bluetooth;
  LinkService* m_link;
  BrightnessService* m_brightness;
  LockKeysService* m_lockKeys;
  ClipboardService* m_clipboard;
  FileWatcher* m_fileWatcher;
  ScreenshotService* m_screenshots;
  RenderContext* m_renderContext = nullptr;
  scripting::ScriptApiContext* m_scriptApi = nullptr;
  SessionBus* m_bus = nullptr;
  AppMenuRegistrar* m_appMenuRegistrar = nullptr;
  shelf::Store* m_shelf = nullptr;
  const shell::dock::TrashAccess* m_trash = nullptr;
  LeftBehind* m_left = nullptr;
};
