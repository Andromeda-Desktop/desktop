#pragma once

#include "app/app_poll_sources.h"
#include "core/graphics_recovery.h"
#include "app/greeter_sync.h"
#include "app/lock_before_sleep.h"
#include "app/bluetooth_pairing_notice.h"
#include "app/modules/bluetooth_module.h"
#include "app/modules/mpris_module.h"
#include "app/modules/network_module.h"
#include "app/modules/pipewire_module.h"
#include "app/modules/power_modules.h"
#include "app/modules/ui_modules.h"
#include "app/service_host.h"
#include "calendar/calendar_reminder_monitor.h"
#include "calendar/calendar_service.h"
#include "capture/recording_interface.h"
#include "capture/screenshot_service.h"
#include "compositors/compositor_platform.h"
#include "compositors/mirror_control.h"
#include "compositors/rotation_lock.h"
#include "compositors/workspace_alert_service.h"
#include "config/config_service.h"
#include "core/files/file_watcher.h"
#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "hooks/battery_hook_state.h"
#include "hooks/hook_manager.h"
#include "dbus/andromeda/people_service.h"
#include "idle/away_cameras.h"
#include "idle/away_watch.h"
#include "idle/idle_grace_overlay.h"
#include "idle/idle_inhibitor.h"
#include "idle/idle_manager.h"
#include "idle/presence_watch.h"
#include "idle/refused_sleep.h"
#include "idle/screen_off_lock.h"
#include "idle/plugin_idle_watches.h"
#include "shell/polkit/askpass_broker.h"
#include "shell/polkit/auth_dialog_state.h"
#include "ipc/ipc_service.h"
#include "ipc/pixel_stream_service.h"
#include "launcher/dmenu_ipc.h"
#include "net/http_client.h"
#include "calculator/calculator_service.h"
#include "calendar/note_reminder_monitor.h"
#include "notes/notes_service.h"
#include "notification/focus_timer.h"
#include "notification/focus_triggers.h"
#include "notification/notification_manager.h"
#include "pipewire/hdmi_audio_switch.h"
#include "render/core/async_texture_cache.h"
#include "render/core/shared_texture_cache.h"
#include "render/core/thumbnail_service.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_service_host.h"
#include "scripting/script_api_context.h"
#include "security/secret_service_state.h"
#include "security/secret_store.h"
#include "security/storage_key_provider.h"
#include "shell/bar/bar.h"
#include "shell/control_center/shortcut_services.h"
#include "shell/desktop/desktop_icons.h"
#include "shell/desktop/desktop_widget_services.h"
#include "shell/desktop/desktop_widgets_controller.h"
#include "shell/dock/dock.h"
#include "shell/hot_corners/hot_corners.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/lockscreen/lockscreen_widgets_controller.h"
#include "shell/osd/audio_osd.h"
#include "system/accessibility_bus.h"
#include "shell/osd/brightness_osd.h"
#include "shell/osd/keyboard_backlight_osd.h"
#include "shell/osd/keyboard_layout_osd.h"
#include "shell/osd/lock_keys_osd.h"
#include "shell/osd/media_osd.h"
#include "shell/osd/osd_overlay.h"
#include "shell/osd/toast_overlay.h"
#include "shell/live_activity/came_back.h"
#include "shell/live_activity/left_behind.h"
#include "shell/osk/osk_panel.h"
#include "shell/live_activity/live_activity_island.h"
#include "shell/osd/privacy_osd.h"
#include "shell/osd/screen_flash.h"
#include "shell/panel/panel_manager.h"
#include "shell/plugin_layer/plugin_layer_host.h"
#include "shell/session/session_action_runner.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/speaker_tuning.h"
#include "shell/session/power_overlay.h"
#include "shell/stats/game_view.h"
#include "shell/session/session_guard.h"
#include "shell/switcher/window_switcher.h"
#include "shell/tray/tray_menu.h"
#include "shell/window_menu/window_menu.h"
#include "shell/wallpaper/panel/wallpaper_scanner.h"
#include "shell/wallpaper/wallpaper.h"
#include "shell/wallpaper/wallpaper_depth.h"
#include "shell/activity/activity_window.h"
#include "shell/wallpaper/wallpaper_window.h"
#include "system/container_service.h"
#include "system/desktop_entry.h"
#include "dbus/name_owner_watch.h"
#include "system/activity_actions.h"
#include "system/ambient_brightness.h"
#include "system/dimmed_levels.h"
#include "system/activity_monitor.h"
#include "system/background_activity_monitor.h"
#include "system/window_rules_service.h"
#include "system/background_warning_state.h"
#include "system/battery_warning_monitor.h"
#include "system/dependency_service.h"
#include "system/gamma_service.h"
#include "system/idle_dim.h"
#include "system/location_service.h"
#include "system/lock_keys_service.h"
#include "system/app_opened.h"
#include "system/screen_time_service.h"
#include "system/weather_service.h"
#include "theme/desktop_theme.h"
#include "theme/live_appearance_sync.h"
#include "theme/theme_service.h"
#include "time/time_service.h"
#include "ui/dialogs/color_picker_dialog_popup.h"
#include "ui/dialogs/file_dialog_popup.h"
#include "ui/dialogs/glyph_picker_dialog_popup.h"
#include "ui/dialogs/layer_popup_host.h"
#include "ui/dialogs/search_picker_popup.h"
#include "clipboard/clipboard_service.h"
#include "wayland/text_input_service.h"
#include "compositors/virtual_keyboard_service.h"
#include "compositors/shell_wayland_connection.h"
#include "countdown/countdown_service.h"
#include "alarm/alarm_service.h"
#include "alarm/alarm_wake.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace sdbus {
  class IProxy;
}

class LauncherPanel;
class AccountsService;
class FileManager1;
class BluetoothAgent;
class BluetoothService;
class BrightnessService;
class KeyboardBacklightService;
class DebugService;
class LauncherEntryWatch;
class AccessibilityFollow;
class PictureTextFeatures;
class SpeechFeatures;
class SessionActivityWatch;
class AlarmBusService;
class AndromedaShellService;
class CalendarBusService;
class SystemHealthService;
class SoftwareUpdateService;
class SetupWizardPanel;
class PolkitPanel;
class VpnPromptPanel;
namespace setup {
  class Folder;
  class KeepPrompt;
  class Steps;
}
class AmbientLightService;
class EasyEffectsService;
class INetworkService;
class IwdSecretAgent;
class LogindService;
class PowerConfigService;
class MainLoop;
class ModemManagerService;
class MprisService;
class NetworkSecretAgent;
class NotificationDBusHost;
class PipeWireService;
class WirePlumberMixer;
namespace compositors::andromeda {
  class AndromedaAudioProvider;
  class AndromedaGames;
}
class PipeWireSpectrum;
class PolkitAgent;
class PowerProfilesService;
class ScreenSaverService;
class ClipboardProvider;
class SettingsProvider;
class FilesProvider;
class StoreProvider;
class SessionBus;
class SoundPlayer;
class SystemBus;
class SystemMonitorService;
class TrayService;
class UPowerService;
class UDisksService;
class GlobalShortcutsPortal;
class HoverClickPanel;
class LargeText;
class BackgroundPortal;
class InhibitPortal;
class ScreenRecorder;
class NmHotspot;
class LinkService;
class LockClient;
class QuickShareService;
class SettingsPortal;
class AppMenuRegistrar;
class NotificationPortal;
enum class BluetoothStateChangeOrigin : std::uint8_t;
enum class NetworkChangeOrigin : std::uint8_t;
enum class PowerProfilesChangeOrigin : std::uint8_t;
struct BluetoothState;
struct NetworkState;
struct PowerProfilesState;

class LivePanel;
class StatsPanel;
namespace shelf { class ShelfPanel; }

class Application {
public:
  Application();
  ~Application();

  void run(const std::function<void()>& startupReadyCallback = {});

  // Public for signal handler
  static std::atomic<bool> s_shutdownRequested;
  // The compositor closed the display (a crash or a log out): the process exits with kDisplayLostExitCode.
  static std::atomic<bool> s_displayLost;
  static constexpr int kDisplayLostExitCode = 75;

  bool runShellCommand(const std::string& command);
  void triggerShellAction(const std::string& action, wl_output* output = nullptr);
  // Highest layer-shell layer occupied by any bar on the given output. Hot
  // corners place their trigger surfaces on this layer.
  [[nodiscard]] LayerShellLayer hotCornerLayerForOutput(wl_output* output) const noexcept;

private:
  // Sends a key to the consumer that owns the keyboard-focused surface; false when none owns it.
  bool routeKeyToFocusOwner(const KeyboardEvent& event);
  // Reports processes that start or stop audio to the compositor's QoS.
  void syncAppActivity();
  void refreshSleepInhibitors();
  void initServices();
  // A fullscreen window shows on `output` (any output when null): exact on Andromeda, else from the toplevel list.
  [[nodiscard]] bool fullscreenShown(wl_output* output = nullptr) const;
  // The app id of a fullscreen window on an output's active workspace (compositor fact), else nullopt.
  [[nodiscard]] std::optional<std::string> fullscreenApp() const;
  void syncFullscreenOutputs();
  // Sub-phases of initServices(), called in order.
  void initStyleThemeAndWayland();
  void initWaylandCallbacks();
  void initAuxServicesAndHooks();
  void initSystemBusServices();
  void startAudioServices();
  // A bell or an alert sound: the screen flashes while Flash the Screen on Alerts is on.
  void flashOnAlert();
  void initBrightnessAndPipewire();
  void initEarlySessionBusAndTray();
  void initSessionBusServices();
  ActivityMonitor* ensureActivityMonitor();
  void initActivity();
  void initUi();
  // Sub-phases of initUi(), called in order.
  void initUiRenderSurfacesAndSettings();
  void initLockScreenAndSession();
  void initInputDispatch();
  void initPanelManagerAndPanels();
  // `userInput` is the user's own click or key press: an open Activity window then comes forward. A non-empty
  // `activationToken` is one already minted from that input; it replaces the request `userInput` makes.
  void openActivityWindow(const std::string& rowKey, bool userInput, std::string activationToken = {});
  void initNotificationAndOsd();
  // Safe mode (app/safe_mode.h): its card, and the way back.
  void initSafeMode();
  void showSafeModeCard(); // once per shell, not over the lock screen
  void leaveSafeMode();
  void offerWindowsSpeakerTuning();
  void initBarDockAndLayout();
  void initWidgetControllersAndCallbacks();
  // Single source of truth for surface (re)creation order: (re)builds every
  // per-output layer surface bottom-to-top. Called once after initUi() wiring
  // and on every output change so first-run stacking matches hot reload.
  void reconcileOutputSurfaces();
  void initIpc();
  void writeShellHandoff() const;
  void restoreShellHandoff();
  // (Re)register plugin-backed launcher providers from the enabled plugin set.
  void reloadPluginLauncherProviders();
  // (Re)register config-driven dmenu launcher providers ([shell.launcher.dmenu.entry.*]).
  void reloadDmenuProviders();
  // (Re)register plugin-backed panels from the enabled plugin set.
  void reloadPluginPanels();
  // Re-register plugin-backed [[layer]] entries from the enabled plugin set.
  void reloadPluginLayers();
  // When [plugins].auto_update is on, pull git sources per the configured mode. Run once at
  // startup and on a 6h repeating timer so long-lived sessions pick up new plugin versions.
  void runPluginAutoUpdate();
  void startTrayService();
  void syncNotificationDaemon();
  void installNotificationBusNameWatch();
  // Re-drives the consumers that gave up before the provider appeared or its default collection unlocked.
  [[nodiscard]] security::SecretServiceConsumers secretServiceConsumers();
  void scheduleNotificationShellRefresh();
  void syncLiveActivity();
  void initSpeech();
  void initPictureText();
  // logind's scheduled shutdown: an island live activity with Cancel, and banners at 5 and 1 minute (D3).
  void syncScheduledShutdown();
  Timer m_shutdownWarnTimer;
  void syncPolkitAgent();
  [[nodiscard]] bool polkitAgentActive() const noexcept;
  // The one way to change what the authentication dialog shows.
  void handleAuthDialog(AuthDialogEvent event);
  void syncAuthPanel();
  // Opens a password prompt; the setup wizard it replaces comes back when no prompt or other panel is open.
  void openPromptPanel(const char* panelId);
  void returnSetupWizard();
  // Shows, refreshes or closes the VPN sign-in to match the network agent's pending request.
  void syncVpnPrompt();
  void openBluetoothPage();
  // The one opener of a message's target (docs/app-contracts.md §1).
  void openNoticeTarget(
      FileManager1& files, const NoticeTarget& target, const std::string& activationToken, bool userInput
  );
  void dropPolkitAgent();
  [[nodiscard]] bool likelySupportsInSessionPolkit() const noexcept;
  void syncClipboardService();
  void syncStorageKeyProvider();
  void syncScreenTimeService();
  void refreshWallpaperAccent(bool forSettingsRow = false);
  bool runShellCommandBlocking(const std::string& command);
  bool runIdleAction(const IdleActionRequest& action);
  // A timer keeps the computer from its idle sleep, but not down to an empty battery. An alarm that rings always does.
  [[nodiscard]] bool timerHoldsSleep() const;
  // Runs the idle sleep a timer held back, once nothing holds it and the computer is still idle.
  void sleepAfterTimers();
  // Turns a dark screen on while an alarm or a timer that ended rings, and off again if nobody came.
  void lightScreenForAlarms();
  // Tells the next alarm to what wakes the computer for it.
  void wakeForAlarms();
  bool setOutputPower(bool on);
  // lockscreen.lock_after_screen_off.
  void syncScreenOffLock();
  // Lock helper slots stop under the power-saver profile and on outputs that are off.
  void syncLockStreamPause();
  // The lock clock's depth masks: the service when the helper and its model are installed, and what it makes them for.
  void initWallpaperDepth();
  void syncWallpaperDepth();
  void syncBarUnseen();
  void onIconThemeChanged();
  // Restyles color-scheme icons (FollowsColorScheme themes) with the current palette; reloads them when it changed.
  void updateIconColorScheme();
  // Finest time boundary the currently visible shell UI needs. Drives the time
  // poll source so it can park between boundaries instead of waking every second.
  [[nodiscard]] TimeService::Precision timePrecisionNeeded() const;
  void onGraphicsReset(RenderGraphicsResetStatus status);
  void recoverGraphicsAfterReset();
  void requestAllSurfacesRedraw();
  [[nodiscard]] LockBeforeSleep::Hooks lockBeforeSleepHooks();
  void onSessionSleep(bool sleeping);
  void onUpowerStateChangedForHooks();
  // Battery and network for the lock screen's status island.
  void refreshLockStatus();
  void applyPowerSourceProfile();
  void syncToolkitTheme();
  [[nodiscard]] UPowerService* upower() const noexcept {
    return m_upowerModule != nullptr ? m_upowerModule->service() : nullptr;
  }
  [[nodiscard]] PowerProfilesService* powerProfiles() const noexcept {
    return m_powerProfilesModule != nullptr ? m_powerProfilesModule->service() : nullptr;
  }
  [[nodiscard]] INetworkService* network() const noexcept {
    return m_networkModule != nullptr ? m_networkModule->service() : nullptr;
  }
  [[nodiscard]] NetworkSecretAgent* networkSecretAgent() const noexcept {
    return m_networkModule != nullptr ? m_networkModule->secretAgent() : nullptr;
  }
  [[nodiscard]] BluetoothService* bluetooth() const noexcept {
    return m_bluetoothModule != nullptr ? m_bluetoothModule->service() : nullptr;
  }
  [[nodiscard]] MprisService* mpris() const noexcept {
    return m_mprisModule != nullptr ? m_mprisModule->service() : nullptr;
  }
  [[nodiscard]] PipeWireService* pipewire() const noexcept {
    return m_pipewireModule != nullptr ? m_pipewireModule->service() : nullptr;
  }
  [[nodiscard]] ScreenSaverService* screenSaver() const noexcept {
    return m_screenSaverModule != nullptr ? m_screenSaverModule->service() : nullptr;
  }
  [[nodiscard]] BluetoothAgent* bluetoothAgent() const noexcept {
    return m_bluetoothModule != nullptr ? m_bluetoothModule->agent() : nullptr;
  }
  void onNetworkStateChangedForEvents(const NetworkState& state, NetworkChangeOrigin origin);
  void onBluetoothStateChangedForEvents(const BluetoothState& state, BluetoothStateChangeOrigin origin);
  void onPowerProfileChangedForEvents(const PowerProfilesState& state, PowerProfilesChangeOrigin origin);
  [[nodiscard]] std::vector<PollSource*> currentPollSources();
  [[nodiscard]] std::vector<PollSource*> buildPollSources();

  ShellWaylandConnection m_wayland;
  // dsk_shell_v1 app_activity flags last reported to the compositor, by pid (docs/qos.md §2).
  std::map<std::uint32_t, std::uint32_t> m_sentActivity;
  // Pids that hold a logind sleep block inhibitor, from org.andromeda.System1.Login ListInhibitors.
  std::vector<std::uint32_t> m_sleepInhibitorPids;
  WorkspaceAlertService m_workspaceAlertService;
  CompositorPlatform m_compositorPlatform{m_wayland};
  // dsk_output_manager_v1 "fullscreen" per output; null on other compositors.
  std::unique_ptr<MirrorControl> m_outputState;
  security::SecretStore m_secretStore;
  security::StorageKeyProvider m_storageKeyProvider{m_secretStore};
  ClipboardService m_clipboardService{m_storageKeyProvider};
  WaylandTextInputService m_textInputService;
  VirtualKeyboardService m_virtualKeyboardService;
  DirectoryWatcher m_dirWatcher;
  FileWatcher m_fileWatcher{m_dirWatcher};
  noctalia::theme::DesktopTheme m_desktopTheme{m_fileWatcher};
  ConfigService m_configService{&m_dirWatcher};
  HttpClient m_httpClient;
  CalculatorService m_calculator;
  // The desktop interface font family; the shell draws with it while font.ui is "system".
  std::optional<std::string> m_systemFontFamily;
  noctalia::theme::ThemeService m_themeService{m_configService, m_httpClient, m_desktopTheme};
  LiveAppearanceSync m_liveAppearance;
  // The From Wallpaper accent of m_wallpaperAccentPath, picked on the SharedWorker; empty until then.
  std::string m_wallpaperAccentPath;
  std::string m_wallpaperAccent;
  std::shared_ptr<int> m_wallpaperAccentAlive = std::make_shared<int>(0);
  scripting::ScriptApiContext m_scriptApi;
  std::function<void()> m_syncScriptApiOutputs;
  scripting::PluginManager m_pluginManager{m_configService};
  scripting::PluginServiceHost m_pluginServiceHost{m_scriptApi, &m_httpClient, &m_clipboardService, &m_fileWatcher};
  TimeService m_timeService;
  LockKeysService m_lockKeysService;
  NotificationManager m_notificationManager;
  // A run that ends hands Do Not Disturb to a hold that still wants it.
  FocusTimer m_focusTimer{m_notificationManager, [this] { endAutomaticFocus(); }};
  Signal<>::ScopedConnection m_focusTimerSaved;
  // What the desktop's quick buttons act on: the Quick Settings services.
  ShortcutServices m_desktopShortcuts;
  std::optional<std::uint32_t> m_configNotice; // the notice for the compositor's configuration problems
  std::string m_configNoticeText; // the problem list that notice shows
  std::optional<std::uint32_t> m_plainStartNotice; // while the compositor runs plain after crashes
  CalendarService m_calendarService;
  CalendarReminderMonitor m_calendarReminderMonitor{m_configService, m_notificationManager};
  CountdownService m_countdownService{m_configService, m_notificationManager};
  // The timer just paused from the bar: it stays there a moment, so a second press goes on with it and not with the next.
  std::uint32_t m_pausedInBar = 0;
  Timer m_pausedInBarEnd;
  AlarmService m_alarmService{m_configService, m_notificationManager};
  std::optional<IdleActionRequest> m_sleepAfterTimers;
  RefusedSleep m_refusedSleep;
  std::optional<std::chrono::steady_clock::time_point> m_resumedAt;
  Timer m_othersRingEnd; // runs while another person's timer or alarm rings here
  bool m_screenOnForAlarm = false;
  NotesService m_notes{desk::notes::defaultNotesFolder()};
  NoteReminderMonitor m_noteReminders{m_configService, m_notificationManager, m_notes};
  std::unique_ptr<SessionBus> m_bus;
  // Declared before its clients, so it is destroyed after them.
  AccessibilityBus m_accessibilityBus;
  std::unique_ptr<AccessibilityFollow> m_accessibilityFollow;
  std::unique_ptr<SessionActivityWatch> m_sessionActivity;
  // Set when the early session bus connection fails. Reported once i18n has been
  // initialized in initStyleThemeAndWayland().
  std::optional<std::string> m_earlySessionBusError;
  std::unique_ptr<SystemBus> m_systemBus;
  // Declared after m_systemBus, so it is destroyed before its bus.
  std::unique_ptr<sdbus::IProxy> m_system1Login;
  std::unique_ptr<AwayWatch> m_awayWatch;
  std::unique_ptr<AwayCameras> m_awayCameras;
  // What stopped when this user left the screen; shown once after the unlock that brings them back.
  std::optional<LeftScreen> m_leftScreen;
  std::optional<LiveActivity> m_cameBack;
  Timer m_cameBackTimer;
  void showCameBack();
  // Another person's timer or alarm, by uid: when it last rang here and its notification.
  struct OthersRing {
    std::chrono::steady_clock::time_point last;
    std::uint32_t notification = 0;
  };
  std::map<std::uint32_t, OthersRing> m_othersRings;
  void onOthersRing(std::uint32_t uid, const std::string& name, bool alarm);
  std::unique_ptr<PeopleService> m_peopleService;
  std::unique_ptr<LogindService> m_logindService;
  std::unique_ptr<AlarmWake> m_alarmWake;
  std::unique_ptr<PowerConfigService> m_powerConfigService;
  LockBeforeSleep m_lockBeforeSleep{lockBeforeSleepHooks()};
  LatestRequest m_outputPowerRequest;
  ScreenOffLock m_screenOffLock;
  Timer m_screenOffLockTimer;
  std::unique_ptr<AccountsService> m_accountsService;
  std::unique_ptr<SystemMonitorService> m_systemMonitor;
  // Created on the first Activity request; samples only under a lease.
  std::unique_ptr<ActivityMonitor> m_activityMonitor;
  std::unique_ptr<WindowRulesService> m_windowRules; // null without a session bus
  std::unique_ptr<ActivityActions> m_activityActions;
  std::unique_ptr<ContainerService> m_containerService;
  std::unique_ptr<BackgroundWarningState> m_backgroundWarningState;
  std::unique_ptr<BackgroundActivityMonitor> m_backgroundActivityMonitor;
  // Outlives the window: 24 h memory history fills from the background check.
  ActivityDetails m_activityDetails;
  // Declared after the monitor: it releases its monitor reference when it closes.
  ActivityWindow m_activityWindow;
  WallpaperWindow m_wallpaperWindow;
  std::unique_ptr<DebugService> m_debugService;
  std::unique_ptr<LauncherEntryWatch> m_launcherEntries;
  std::unique_ptr<AndromedaShellService> m_andromedaShellService;
  std::unique_ptr<AlarmBusService> m_alarmBusService;
  std::unique_ptr<CalendarBusService> m_calendarBusService;
  std::unique_ptr<SystemHealthService> m_systemHealthService;
  std::unique_ptr<SoftwareUpdateService> m_softwareUpdateService;
  // Owned by m_panelManager; told when m_softwareUpdateService changes.
  SetupWizardPanel* m_setupWizard = nullptr;
  // Owned by m_panelManager.
  PolkitPanel* m_polkitPanel = nullptr;
  VpnPromptPanel* m_vpnPromptPanel = nullptr;
  SoftwareUpdateService* softwareUpdateService();
  // display.brightness_step: the brightness each display had before a rule dimmed it one step.
  std::map<std::string, float> m_dimmedFrom;
  // The displays the held step has handled (dimmed or skipped); nullopt while the step does not hold.
  std::optional<std::set<std::string>> m_brightnessStep;
  // Automatic brightness: the sensor client, the learned curve, the level it last left on each built-in panel
  // (before the low-power step) and the lux of that level. A level that differs later is the user's choice.
  std::unique_ptr<AmbientLightService> m_ambientLight;
  AmbientBrightnessModel m_ambientModel;
  std::map<std::string, float> m_ambientSet;
  double m_ambientLux = -1.0;
  void syncAmbientLight();
  // Lock-on-leave and wake-on-approach (idle.lock_on_leave, idle.wake_on_approach): the claim exists iff the watch
  // asks for it.
  PresenceWatch m_presenceWatch;
  std::unique_ptr<PresenceService> m_presence;
  Timer m_presenceTimer;
  void syncPresenceSettings();
  void applyPresence(const PresenceWatch::Effects& effects);
  void syncPresenceClaim();
  void applyBrightnessSchedule();
  Timer m_brightnessScheduleTimer;
  void applyAmbientLight(double lux);
  void applyBrightnessStep();
  void applyRuleDoNotDisturb();
  void syncAppIdleInhibit();
  // lockscreen.dnd: Do Not Disturb while locked, as a Focus started by "lockscreen" that unlock ends.
  void syncLockScreenDoNotDisturb();
  // Switch user: somebody else came to the screen, or this user is back.
  void onAway(bool away);
  // To another person's session; asks first while an app of this one uses the microphone.
  void switchUser(const std::string& login, const std::string& name);
  // Reads the trigger inputs, starts or ends the trigger Focus, and arms the timer for the next schedule edge. Not the
  // filters: a Focus that changes here calls scheduleFocusUpdate().
  void applyFocusTriggers();
  // Applies the [notification.focus.<id>] filters of the Focus on now, or drops them; the user's settings stay.
  void applyFocusFilters();
  // Triggers and filters on the next loop turn: after startup (the saved Focus is restored in the constructor), and
  // after startFocus ends the old Focus first, an interim change that must not read as a dismissal. Also at a schedule
  // edge and after a sleep, which can jump over one.
  void scheduleFocusUpdate();
  // After an unlock: the wrong passwords typed while locked, with their times (docs/system-health.md §12.4).
  void notifyFailedUnlocks(const std::vector<std::int64_t>& rejectedAtMs);
  // The idle "dim" action: per display the brightness before the dim and the dimmed level.
  struct IdleDim {
    float from = 0.0F;
    float to = 0.0F;
  };
  std::map<std::string, IdleDim> m_idleDimmed;
  // Who holds the idle dim and how far. It holds even when no display was above the floor (m_idleDimmed empty).
  idle_dim::Sources m_idleDimSources;
  idle_dim::Level m_idleDimLevel = idle_dim::Level::None;
  // Owed to displays that were gone when their dim ended, or left by the shell before this one.
  DimmedLevels m_owedLevels;
  std::string m_savedDimmedLevels;
  // Where the low-power step leaves a display that was at `from`.
  [[nodiscard]] float lowPowerLevel(float from) const;
  // Everything the displays are owed, the dims held now included; saved for a shell that starts after a crash.
  [[nodiscard]] DimmedLevels dimmedLevels() const;
  void saveDimmedLevels(const DimmedLevels& levels);
  void giveBackOwedLevels();
  void giveBackLevelsAtExit();
  [[nodiscard]] bool idleDimHeld() const noexcept { return m_idleDimLevel != idle_dim::Level::None; }
  // One source (the idle manager's Dim action, or presence finding nobody at the screen) takes or releases its hold;
  // the displays move to the deeper of the two holds.
  enum class IdleDimSource : std::uint8_t { Idle, Presence };
  void applyIdleDim(IdleDimSource source, bool dim);
  void syncAmbientPause();
  IdleInhibitor m_idleInhibitor;
  RotationLock m_rotationLock;
  IdleManager m_idleManager;
  PluginIdleWatches m_pluginIdleWatches;
  IdleGraceOverlay m_idleGraceOverlay;
  LatestRequest m_idleGraceOverlayShow;
  ScreenFlash m_screenFlash;
  HookManager m_hookManager;
  DependencyService m_dependencyService;
  GammaService m_gammaService;
  ScreenshotService m_screenshotService{
      m_wayland, m_compositorPlatform, m_configService, m_notificationManager, &m_clipboardService
  };
  // Declared before m_services: PipeWireService points to it and must be destroyed first.
  std::unique_ptr<WirePlumberMixer> m_wirePlumberMixer;
  // Owns the moved service modules (docs/m0-foundation.md §4); stops them in reverse start order.
  ServiceHost m_services;
  PowerProfilesModule* m_powerProfilesModule = nullptr;
  UPowerModule* m_upowerModule = nullptr;
  NetworkModule* m_networkModule = nullptr;
  BluetoothModule* m_bluetoothModule = nullptr;
  MprisModule* m_mprisModule = nullptr;
  PipeWireModule* m_pipewireModule = nullptr;
  ScreenSaverModule* m_screenSaverModule = nullptr;
  std::optional<bool> m_profileAppliedOnBattery;
  std::unique_ptr<UDisksService> m_udisksService;
  std::unique_ptr<SettingsPortal> m_settingsPortal;
  std::unique_ptr<AppMenuRegistrar> m_appMenuRegistrar;
  std::unique_ptr<NotificationPortal> m_notificationPortal;
  std::unique_ptr<InhibitPortal> m_inhibitPortal;
  std::unique_ptr<BackgroundPortal> m_backgroundPortal;
  std::unique_ptr<GlobalShortcutsPortal> m_globalShortcutsPortal;
  std::unique_ptr<NmHotspot> m_hotspot;
  std::unique_ptr<LinkService> m_linkService;
  std::unique_ptr<LockClient> m_lockClient;
  Timer m_relockTimer; // a crashed lock process has this long to come back
  std::unique_ptr<QuickShareService> m_quickShareService;
  std::unique_ptr<ScreenRecorder> m_screenRecorder;
  std::unique_ptr<ModemManagerService> m_modemManagerService;
  Timer m_bluetoothResumeTimer;
  std::unique_ptr<PolkitAgent> m_polkitAgent;
  // Owner holds m_notificationDbus; Unset means not yet tried, so the next sync claims the name.
  enum class NotificationDaemonMode { Unset, Disabled, Owner, Failed };
  NotificationDaemonMode m_notificationDaemonMode = NotificationDaemonMode::Unset;
  bool m_notificationShellRefreshScheduled = false;
  BatteryHookState m_batteryHookState;
  BatteryWarningMonitor m_batteryWarningMonitor;
  std::optional<bool> m_prevBatteryPluggedForEvents;
  std::optional<bool> m_prevWirelessEnabledForEvents;
  std::optional<bool> m_prevBluetoothPoweredForEvents;
  std::optional<std::string> m_prevPowerProfileActiveForEvents;
  std::unique_ptr<BrightnessService> m_brightnessService;
  std::unique_ptr<KeyboardBacklightService> m_keyboardBacklightService;
  std::unique_ptr<TrayService> m_trayService;
  std::unique_ptr<NotificationDBusHost> m_notificationDbus;
  NameOwnerWatch m_notificationBusNameWatch;
  security::SecretServiceWatch m_secretServiceWatch;
  std::unique_ptr<EasyEffectsService> m_easyEffectsService;
  std::unique_ptr<PipeWireSpectrum> m_pipewireSpectrum;
  std::unique_ptr<compositors::andromeda::AndromedaAudioProvider> m_andromedaAudioProvider;
  std::uint64_t m_andromedaAudioListener = 0;
  std::shared_ptr<SoundPlayer> m_soundPlayer;

  ScreenTimeService m_screenTimeService;
  AppOpened m_appOpened;

  GlSharedContext m_glShared;
  // Pending m_glShared.initialize() on a worker thread; destroyed before m_glShared, so it waits for the worker.
  std::future<void> m_glSharedInit;
  SharedTextureCache m_sharedTextureCache;
  // The roots and stylesheet last handed to icon_color_scheme, so an unchanged palette reloads nothing.
  std::string m_iconColorScheme;
  RenderContext m_renderContext;
  // Image controls in panels retain cache-backed handles during teardown.
  AsyncTextureCache m_asyncTextureCache;
  // Outlives the panels, widgets, and layers whose pixel stream views register with it.
  PixelStreamService m_pixelStreamService;
  ThumbnailService m_thumbnailService;
  WallpaperScanner m_wallpaperScanner;
  LiveActivities m_liveActivities; // before every surface that reads it
  LeftBehind m_leftBehind{[this] {
    m_bar.refresh();
    m_panelManager.refreshPanel("live");
  }};
  std::unique_ptr<compositors::andromeda::AndromedaGames> m_games; // before the bar, whose stats listen to it
  // Before the bar and dock, which tell it of their layouts until they are gone.
  std::unique_ptr<ShellFocus> m_shellFocus;
  Bar m_bar;
  Dock m_dock;
  shelf::ShelfPanel* m_shelf = nullptr; // owned by m_panelManager
  // Before the controller: its host sets this and clears it as it goes.
  DesktopWidgetKeys m_desktopWidgetKeys;
  LivePanel* m_livePanel = nullptr; // the panel manager owns it
  // Closes the card of the computer's numbers and does `what` once it is off the screen.
  void afterStatsCard(std::function<void()> what); // or the view around the game
  void toggleGameTools();
  GameView m_gameView;
  Timer m_afterStatsCard; // what the card asked for, once it is gone
  StatsPanel* m_statsPanel = nullptr; // the panel manager owns it
  DesktopWidgetsController m_desktopWidgetsController;
  DesktopIcons m_desktopIcons;
  LockScreen m_lockScreen;
  LockscreenWidgetsController m_lockscreenWidgetsController;
  SessionActionRunner m_sessionActionRunner{m_compositorPlatform, m_lockScreen};
  // Before m_panelManager: the polkit panel holds a pointer to it.
  AskpassBroker m_askpassBroker;
  AuthDialogState m_authDialog;
  // Before m_panelManager: its "Keep this setup?" panel holds a reference to it.
  std::unique_ptr<setup::KeepPrompt> m_setupKeep;
  std::unique_ptr<setup::Folder> m_setupFolder;
  // Before m_panelManager: the first start shows its state.
  std::unique_ptr<setup::Steps> m_setupSteps;
  PanelManager m_panelManager;
  std::uint64_t m_phoneAskedPairing = 0; // the last pairing question a Link phone was asked about
  BluetoothPairingNotice m_bluetoothPairingNotice{
      m_notificationManager,
      {
          .pageShown =
              [this] {
                return m_panelManager.isOpenPanel("control-center") && !m_panelManager.isClosing()
                    && m_panelManager.isActivePanelContext("detail-bluetooth");
              },
          .pageMayOpen = [this] { return !m_panelManager.isOpen() && !m_lockScreen.isActive(); },
          .openPage = [this] { openBluetoothPage(); },
      }
  };
  // Owned by m_panelManager; kept raw so plugin launcher providers can be re-applied.
  LauncherPanel* m_launcherPanel = nullptr;
  // Owned by the launcher panel; polled for index daemon answers.
  FilesProvider* m_filesProvider = nullptr;
  StoreProvider* m_storeProvider = nullptr; // of the launcher panel, like the one above
  // Owned by the launcher panel; warms its thumbnails when the clipboard history changes.
  ClipboardProvider* m_clipboardProvider = nullptr;
  SettingsProvider* m_settingsProvider = nullptr;
  // Ids of plugin-backed panels currently registered with m_panelManager, so a
  // reload can retire the previous set before registering the new one.
  std::vector<std::string> m_pluginPanelIds;
  PluginLayerHost m_pluginLayerHost{
      PluginLayerServices{
          .platform = m_compositorPlatform, .renderContext = &m_renderContext, .config = &m_configService
      },
      m_scriptApi, &m_fileWatcher, &m_httpClient, &m_clipboardService
  };
  WindowSwitcher m_windowSwitcher;
  PowerOverlay m_powerOverlay;
  SessionGuard m_sessionGuard;
  AudioOsd m_audioOsd;
  HdmiAudioSwitch m_hdmiAudioSwitch;
  BrightnessOsd m_brightnessOsd;
  KeyboardBacklightOsd m_keyboardBacklightOsd;
  MediaOsd m_mediaOsd;
  LockKeysOsd m_lockKeysOsd;
  KeyboardLayoutOsd m_keyboardLayoutOsd;
  PrivacyOsd m_privacyOsd;
  OsdOverlay m_osdOverlay;
  ToastOverlay m_toastOverlay;
  std::unique_ptr<HoverClickPanel> m_hoverClickPanel;
  RecordingInterface m_recordingInterface;
  std::unique_ptr<LargeText> m_largeText;
  LiveActivityIsland m_liveActivity;
  int m_islandUnreadToken = -1;
  // Read aloud, live captions and voice typing; null without a session bus.
  std::unique_ptr<SpeechFeatures> m_speech;
  // Copy text from pictures; null without a session bus.
  std::unique_ptr<PictureTextFeatures> m_pictureText;
  HotCorners m_hotCorners{this};
  OskPanel m_onScreenKeyboard;
  TrayMenu m_trayMenu;
  WindowMenu m_windowMenu;
  Wallpaper m_wallpaper;
  // Null without the helper and its model.
  std::unique_ptr<WallpaperDepth> m_wallpaperDepth;
  Signal<>::ScopedConnection m_wallpaperDepthChanged;
  // The wallpaper the lock editor's preview wants a mask for; empty = none.
  std::string m_editorDepthWallpaper;
  settings::SpeakerTuning m_speakerTuning;
  SettingsWindow m_settingsWindow;
  LayerPopupHostRegistry m_layerPopupHosts;
  ColorPickerDialogPopup m_colorPickerDialogPopup;
  GlyphPickerDialogPopup m_glyphPickerDialogPopup;
  FileDialogPopup m_fileDialogPopup;
  SearchPickerPopup m_searchPickerDialogPopup;

  // Poll sources (must outlive MainLoop)
  IpcService m_ipcService;
  DmenuIpcService m_dmenuIpc;
  LocationService m_locationService;
  WeatherService m_weatherService;
  AppPollSources m_poll{
      .notification{m_notificationManager},
      .process{process::AsyncProcessManager::instance()},
      .time{m_timeService},
      .iconTheme{m_dirWatcher},
      .clipboard{m_clipboardService},
      .keyRepeat{m_wayland},
      .workspace{m_compositorPlatform},
      .keyboardLayout{m_compositorPlatform},
      .lockKeys{m_lockKeysService},
      .ipc{m_ipcService},
      .httpClient{m_httpClient},
      .location{m_locationService},
      .weather{m_weatherService},
      .calendar{m_calendarService},
      .calendarReminder{m_calendarReminderMonitor},
  };
  DesktopEntryWatch m_desktopEntryWatch{m_dirWatcher};

  Timer m_polkitInitTimer;
  std::vector<focus::Trigger> m_focusTriggers;
  focus::TriggerState m_focusTriggerState;
  Timer m_focusUpdateTimer;
  Timer m_focusScheduleTimer;
  FocusFilterConfig m_appliedFocusFilter;
  // The notifications.dnd rule hold. Held keeps DND on while the hold lasts, also when a trigger or lock-screen Focus
  // that covered it ends; UserCleared: the user ended DND during the hold, so it stays off until the next hold.
  enum class RuleDnd : std::uint8_t { Off, Held, UserCleared };
  RuleDnd m_ruleDnd = RuleDnd::Off;
  void endAutomaticFocus();
  Timer m_speakerOfferTimer;
  Timer m_plainStartTimer;
  Timer m_panelPrewarmTimer;
  Timer m_handoffTimer;
  Timer m_serviceReadyFallbackTimer;
  Timer m_safeModeCardTimer;
  bool m_safeModeCardDue = false;
  bool m_safeModeCardShown = false;
  std::vector<std::string> m_safeModePlugins; // on when safe mode started: what the card lists
  Timer m_polkitIdleCloseTimer;
  GreeterSync m_greeterSync{
      m_configService, m_themeService, m_compositorPlatform,
      GreeterSync::Hooks{
          .logindOnSystemBus = [this] { return m_logindService != nullptr; },
          .polkitAgentActive = [this] { return polkitAgentActive(); },
          .inSessionPolkit = [this] { return likelySupportsInSessionPolkit(); },
          .settingsError = [this](const std::string& message) { m_settingsWindow.markSettingsWriteError(message); },
      }
  };
  Timer m_clipboardAutoPasteTimer;
  Timer m_launcherAutoPasteTimer;
  Timer m_pluginAutoUpdateTimer;
  GraphicsRecovery m_graphicsRecovery{[this] { recoverGraphicsAfterReset(); }};

  std::unique_ptr<MainLoop> m_mainLoop;
  // Last member: destroyed first, so deferred calls queued with it drop before any service goes.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
