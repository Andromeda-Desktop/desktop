#pragma once

#include "shell/control_center/shortcut_services.h"

#include <functional>
#include <string>

class AccountsService;
class BluetoothAgent;
class BluetoothService;
class BrightnessService;
class CalendarService;
class ClipboardService;
class CompositorPlatform;
class ConfigService;
class DependencyService;
class EasyEffectsService;
class FileWatcher;
class HttpClient;
class IdleInhibitor;
class INetworkService;
class IpcService;
class LinkService;
class QuickShareService;
class ModemManagerService;
class MprisService;
class NetworkSecretAgent;
class NmHotspot;
class ScreenRecorder;
class NotificationManager;
class PeopleService;
class PipeWireService;
class PipeWireSpectrum;
class PowerProfilesService;
class ScreenTimeService;
class SessionGuard;
class SoftwareUpdateService;
class SystemMonitorService;
class ThumbnailService;
class UPowerService;
class Wallpaper;
class WeatherService;
class GammaService;

namespace noctalia::theme {
  class ThemeService;
}
namespace scripting {
  class ScriptApiContext;
}

struct ControlCenterServices {
  NotificationManager* notifications = nullptr;
  PipeWireService* audio = nullptr;
  EasyEffectsService* easyEffects = nullptr;
  MprisService* mpris = nullptr;
  ConfigService* config = nullptr;
  HttpClient* httpClient = nullptr;
  WeatherService* weather = nullptr;
  PipeWireSpectrum* spectrum = nullptr;
  UPowerService* upower = nullptr;
  PowerProfilesService* powerProfiles = nullptr;
  INetworkService* network = nullptr;
  NmHotspot* hotspot = nullptr;
  LinkService* link = nullptr;
  QuickShareService* quickShare = nullptr;
  ScreenRecorder* screenRecorder = nullptr;
  ModemManagerService* modem = nullptr;
  NetworkSecretAgent* networkSecrets = nullptr;
  BluetoothService* bluetooth = nullptr;
  BluetoothAgent* bluetoothAgent = nullptr;
  BrightnessService* brightness = nullptr;
  SystemMonitorService* sysmon = nullptr;
  ScreenTimeService* screenTime = nullptr;
  GammaService* nightLight = nullptr;
  noctalia::theme::ThemeService* theme = nullptr;
  IdleInhibitor* idleInhibitor = nullptr;
  RotationLock* rotationLock = nullptr;
  DependencyService* dependencies = nullptr;
  CompositorPlatform* platform = nullptr;
  IpcService* ipc = nullptr;
  Wallpaper* wallpaper = nullptr;
  CalendarService* calendar = nullptr;
  scripting::ScriptApiContext* scriptApi = nullptr;
  FileWatcher* fileWatcher = nullptr;
  ClipboardService* clipboard = nullptr;
  AccountsService* accounts = nullptr;
  ThumbnailService* thumbnails = nullptr;
  SessionGuard* sessionGuard = nullptr;
  PeopleService* people = nullptr;
  // Switches to a person of `people`; asks first during a call.
  std::function<void(const std::string& login, const std::string& name)> switchUser;
  // Explicit power-menu click only; never passed to shortcut or IPC handlers.
  std::function<void()> requestFirmwareReboot;
  // Created on first call (D-Bus activates Update1), so the power menu asks only when it opens.
  std::function<SoftwareUpdateService*()> softwareUpdates;
  std::function<void(std::string)> showToast;

  [[nodiscard]] ShortcutServices shortcutServices() const {
    return {
        .network = network,
        .hotspot = hotspot,
        .link = link,
        .screenRecorder = screenRecorder,
        .bluetooth = bluetooth,
        .nightLight = nightLight,
        .theme = theme,
        .notifications = notifications,
        .idleInhibitor = idleInhibitor,
        .rotationLock = rotationLock,
        .audio = audio,
        .powerProfiles = powerProfiles,
        .mpris = mpris,
        .weather = weather,
        .config = config,
        .dependencies = dependencies,
        .platform = platform,
        .ipc = ipc,
        .scriptApi = scriptApi,
        .fileWatcher = fileWatcher,
        .httpClient = httpClient,
        .clipboard = clipboard,
    };
  }
};
