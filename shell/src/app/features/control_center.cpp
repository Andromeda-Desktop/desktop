#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "capture/screen_recorder.h"
#include "session/session_action_runner.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/control_center/control_center_services.h"
#include "shell/osd/toast_overlay.h"
#include "shell/panel/panel_manager.h"
#include "shell/shortcuts/shortcut_services.h"

#include <memory>
#include <string>
#include <utility>

namespace {

  ControlCenterServices controlCenterServices(ShellServices& services) {
    return {
        .notifications = services.find<NotificationManager>(),
        .audio = services.find<PipeWireService>(),
        .easyEffects = services.find<EasyEffectsService>(),
        .mpris = services.find<MprisService>(),
        .config = services.find<ConfigService>(),
        .httpClient = services.find<HttpClient>(),
        .weather = services.find<WeatherService>(),
        .spectrum = services.find<PipeWireSpectrum>(),
        .upower = services.find<UPowerService>(),
        .powerProfiles = services.find<PowerProfilesService>(),
        .network = services.find<INetworkService>(),
        .hotspot = services.find<NmHotspot>(),
        .link = services.find<LinkService>(),
        .quickShare = services.find<QuickShareService>(),
        .screenRecorder = services.find<ScreenRecorder>(),
        .modem = services.find<ModemManagerService>(),
        .networkSecrets = services.find<NetworkSecretAgent>(),
        .bluetooth = services.find<BluetoothService>(),
        .bluetoothAgent = services.find<BluetoothAgent>(),
        .brightness = services.find<BrightnessService>(),
        .sysmon = services.find<SystemMonitorService>(),
        .screenTime = services.find<ScreenTimeService>(),
        .nightLight = services.find<GammaService>(),
        .theme = services.find<noctalia::theme::ThemeService>(),
        .idleInhibitor = services.find<IdleInhibitor>(),
        .rotationLock = services.find<RotationLock>(),
        .dependencies = services.find<DependencyService>(),
        .platform = services.find<CompositorPlatform>(),
        .ipc = services.find<IpcService>(),
        .wallpaper = services.find<Wallpaper>(),
        .calendar = services.find<CalendarService>(),
        .scriptApi = services.find<scripting::ScriptApiContext>(),
        .fileWatcher = services.find<FileWatcher>(),
        .clipboard = services.find<ClipboardService>(),
        .accounts = services.find<AccountsService>(),
        .thumbnails = services.find<ThumbnailService>(),
        .sessionGuard = services.find<SessionGuard>(),
        .people = services.find<PeopleService>(),
        .switchUser = services.get<UserSwitch>().to,
        .requestFirmwareReboot =
            [&session = services.get<SessionActionRunner>()] { session.requestFirmwareReboot(true); },
        .softwareUpdates = [&services] { return services.find<SoftwareUpdateService>(); },
        .showToast = [&toast = services.get<ToastOverlay>()](std::string text) { toast.show(std::move(text)); },
    };
  }

  class ControlCenterFeature final : public shell_features::Feature {
  public:
    explicit ControlCenterFeature(ShellServices& services) : m_services(services) {}

    void registerPanels(PanelManager& panels) override {
      const ControlCenterServices own = controlCenterServices(m_services);
      m_shortcuts = own.shortcutServices();
      // A plugin's button refreshes only while its panel is open, and the desktop has none.
      m_shortcuts.scriptApi = nullptr;
      m_services.offer(m_shortcuts);
      panels.setPanelAlias("session", "control-center", "session");
      panels.registerPanel("control-center", [own] { return std::make_unique<ControlCenterPanel>(own); });
    }

  private:
    ShellServices& m_services;
    ShortcutServices m_shortcuts; // what the launcher's switches and the desktop's quick buttons act on
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> control_center(ShellServices& services) {
    return std::make_unique<ControlCenterFeature>(services);
  }

} // namespace shell_features
