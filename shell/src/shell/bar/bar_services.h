#pragma once

namespace compositors::andromeda {
  class AndromedaGames;
}
class AppMenuRegistrar;
class BarEyeFeed;
class BluetoothService;
class LeftBehind;
class LinkService;
class BrightnessService;
class CalendarService;
class ClipboardService;
class CompositorPlatform;
class ConfigService;
class EasyEffectsService;
class FileWatcher;
class HttpClient;
class IdleInhibitor;
class INetworkService;
class LiveActivities;
class LockKeysService;
class ModemManagerService;
class MprisService;
class NotificationManager;
class PipeWireService;
class PipeWireSpectrum;
class PowerProfilesService;
class RenderContext;
class ScreenshotSwitch;
class SystemMonitorService;
class TrayService;
class UPowerService;
class WeatherService;
class GammaService;

namespace noctalia::theme {
  class ThemeService;
}
namespace shell::dock {
  struct TrashAccess;
}
namespace shelf {
  class Store;
}
namespace scripting {
  class ScriptApiContext;
}

class SessionBus;

struct BarServices {
  CompositorPlatform& platform;
  ConfigService& config;
  NotificationManager* notifications = nullptr;
  TrayService* tray = nullptr;
  PipeWireService* audio = nullptr;
  EasyEffectsService* easyEffects = nullptr;
  UPowerService* upower = nullptr;
  SystemMonitorService* sysmon = nullptr;
  compositors::andromeda::AndromedaGames* games = nullptr;
  PowerProfilesService* powerProfiles = nullptr;
  INetworkService* network = nullptr;
  ModemManagerService* modem = nullptr;
  IdleInhibitor* idleInhibitor = nullptr;
  MprisService* mpris = nullptr;
  PipeWireSpectrum* audioSpectrum = nullptr;
  HttpClient* httpClient = nullptr;
  WeatherService* weather = nullptr;
  CalendarService* calendar = nullptr;
  // Everything running now, for the live places.
  const LiveActivities* liveActivities = nullptr;
  RenderContext* renderContext = nullptr;
  // Shared off-thread icon decode; null in tests (widgets then decode in place).
  GammaService* nightLight = nullptr;
  noctalia::theme::ThemeService* theme = nullptr;
  BluetoothService* bluetooth = nullptr;
  LinkService* link = nullptr;
  BrightnessService* brightness = nullptr;
  LockKeysService* lockKeys = nullptr;
  ClipboardService* clipboard = nullptr;
  FileWatcher* fileWatcher = nullptr;
  ScreenshotSwitch* screenshots = nullptr;
  scripting::ScriptApiContext* scriptApi = nullptr;
  // Session bus for widgets that read other apps' D-Bus objects (the macOS-layout app menus).
  SessionBus* bus = nullptr;
  // X11 apps' menu bars (com.canonical.AppMenu.Registrar).
  AppMenuRegistrar* appMenuRegistrar = nullptr;
  // The Files Shelf's held files.
  shelf::Store* shelf = nullptr;
  // The dock's Trash, for the bar that holds the dock.
  const shell::dock::TrashAccess* trash = nullptr;
  // The code, download and file the user left a moment ago.
  LeftBehind* left = nullptr;
  // What the eye of Show Desktop hears of.
  BarEyeFeed* eyeFeed = nullptr;
};
