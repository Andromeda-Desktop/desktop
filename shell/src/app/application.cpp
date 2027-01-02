#include "core/sys/sys.h"
#include "application.h"
#include "lockscreen/lock_wallpaper.h"
#include "lockscreen/lockscreen_settings.h"
#include "protocols/async_file_writer.h"
#include "protocols/heap.h"
#include "protocols/run_record.h"
#include "protocols/xdg_dirs.h"
#include "scripting/plugins_config.h"
#include "shell/lockscreen/lock_client.h"
#include "a11y/atspi_bridge.h"
#include "widgets/plugin_setting_specs.h"

#include "app/main_loop.h"
#include "app/modules/alarms_module.h"
#include "app/modules/away_module.h"
#include "app/modules/brightness_module.h"
#include "app/modules/calendar_module.h"
#include "app/modules/clipboard_module.h"
#include "app/modules/focus_module.h"
#include "app/modules/hooks_module.h"
#include "app/modules/idle_module.h"
#include "app/modules/location_module.h"
#include "app/modules/notifications_module.h"
#include "shell/settings/settings_pages.h"
#include "app/modules/polkit_module.h"
#include "app/modules/session_module.h"
#include "app/modules/wallpaper_depth_module.h"
#include "capture/screen_recorder.h"
#include "compositors/andromeda/andromeda_audio_provider.h"
#include "compositors/compositor_detect.h"
#include "config/config_types.h"
#include "net/offline_settings.h"
#include "config/theme_settings.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/input/cursor_shape.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/andromeda/wallpaper_bus_service.h"
#include "system/accessibility_follow.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/idle/screensaver_poll_source.h"
#include "dbus/idle/screensaver_service.h"
#include "dbus/link/link_service.h"
#include "dbus/link/quickshare_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/modem/modem_manager_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/notification/notification_dbus_host.h"
#include "dbus/notification/notification_service.h"
#include "dbus/polkit/polkit_agent.h"
#include "dbus/polkit/polkit_poll_source.h"
#include "dbus/polkit/polkit_session_support.h"
#include "dbus/portal/global_shortcuts_portal.h"
#include "dbus/portal/background_portal.h"
#include "dbus/portal/inhibit_portal.h"
#include "dbus/notification/notification_portal.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/sensor/ambient_light_service.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/tray/tray_service.h"
#include "dbus/udisks/udisks_service.h"
#include "dbus/upower/upower_service.h"
#include "dbus/launcher_entry_watch.h"
#include "debug/debug_service.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_events.h"
#include "notification/notifications.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
#include "pipewire/wireplumber_mixer.h"
#include "render/animation/motion_service.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "shell/clipboard/clipboard_panel.h"
#include "shell/clipboard/clipboard_paste.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/hover_click/hover_click_panel.h"
#include "shell/large_text/large_text.h"
#include "shell/panel/plugin_panel.h"
#include "shell/safe_mode/safe_mode_panel.h"
#include "shell/session/session_ipc.h"
#include "shell/test/test_panel.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/bar/widgets/tray_drawer_panel.h"
#include "wallpaper/wallpaper_paths.h"
#include "system/brightness_service.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
#include "system/keyboard_backlight_service.h"
#include "core/memory_pressure_poll_source.h"
#include "system/system_monitor_service.h"
#include "ui/app_icon_colorization.h"
#include "ui/controls/input.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/dialogs/search_picker_popup.h"
#include "ui/style.h"
#include "util/file_utils.h"
#include "util/json_text.h"
#include "util/string_utils.h"

#include <ctime>
#include <algorithm>
#include <ranges>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

std::atomic<bool> Application::s_shutdownRequested{false};
std::atomic<bool> Application::s_displayLost{false};

namespace {
  constexpr Logger kLog("app");

  float elapsedSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
  }

  template <typename Fn> void runStartupPhase(std::string_view label, Fn&& fn) {
    constexpr float kSlowStartupPhaseDebugMs = 50.0F;
    constexpr float kSlowStartupPhaseWarnMs = 1000.0F;

    const auto start = std::chrono::steady_clock::now();
    try {
      fn();
    } catch (...) {
      kLog.warn("startup phase {} failed after {:.1F}ms", label, elapsedSince(start));
      throw;
    }

    const float ms = elapsedSince(start);
    if (ms >= kSlowStartupPhaseWarnMs) {
      kLog.warn("startup phase {} took {:.1F}ms", label, ms);
    } else if (ms >= kSlowStartupPhaseDebugMs) {
      kLog.debug("startup phase {} took {:.1F}ms", label, ms);
    }
  }

  // The open panel at a compositor crash, for the next shell process (docs/resilience.md §7).
  std::filesystem::path runtimePath(std::string_view name) {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / name;
  }

  // A handoff older than this belongs to a log-out, not a crash.
  constexpr auto kHandoffMaxAge = std::chrono::seconds(30);

  // The log of a version that named it noctalia.log goes on as shell.log, so a report still shows the time before.
  void adoptOldLog() {
    const std::string cache = xdg::cacheHome();
    if (cache.empty()) {
      return;
    }
    const std::filesystem::path dir = std::filesystem::path(cache) / "andromeda" / "shell";
    std::error_code ec;
    if (std::filesystem::exists(dir / "shell.log", ec)) {
      return;
    }
    std::filesystem::rename(dir / "noctalia.log.1", dir / "shell.log.1", ec);
    std::filesystem::rename(dir / "noctalia.log", dir / "shell.log", ec);
  }
} // namespace

void Application::writeShellHandoff() const {
  const std::filesystem::path path = runtimePath("andromeda/handoff.json");
  const std::string& panel = m_panelManager.activePanelId();
  // Only safe mode has its card, and shows it by itself.
  if (path.empty() || panel.empty() || panel == SafeModePanel::kPanelId || m_panelManager.activePanel() == nullptr) {
    return;
  }
  const nlohmann::json handoff{
      {"version", 1}, {"panel", panel}, {"context", m_panelManager.activePanel()->handoffContext()}
  };
  // Synchronous: the shell exits right after, and the next shell must find the file.
  if (!andromeda::writeFileReplacing(path, jsonText(handoff))) {
    kLog.warn("cannot save the open panel '{}' for the next shell", panel);
    return;
  }
  kLog.info("saved the open panel '{}' for the next shell", panel);
}

void Application::restoreShellHandoff() {
  const std::filesystem::path path = runtimePath("andromeda/handoff.json");
  std::error_code ec;
  if (path.empty() || !std::filesystem::exists(path, ec)) {
    return;
  }
  const auto age = std::filesystem::file_time_type::clock::now() - std::filesystem::last_write_time(path, ec);
  const nlohmann::json handoff = nlohmann::json::parse(std::ifstream(path), nullptr, false);
  std::filesystem::remove(path, ec);
  if (ec || age > kHandoffMaxAge || handoff.is_discarded() || !handoff.contains("panel")) {
    return;
  }
  // The compositor's relock event brings the lock screen back; a panel must not open under it.
  if (std::filesystem::exists(runtimePath("andromeda/locked"), ec)) {
    return;
  }
  if (std::ranges::any_of(m_features, [](const auto& feature) { return feature->opensAtStart(); })) {
    return;
  }
  const std::string panel = handoff.value("panel", "");
  const std::string context = handoff.value("context", "");
  kLog.info("reopening the panel '{}' open before the compositor restart", panel);
  m_panelManager.openPanel(panel, PanelOpenRequest{.context = context});
}


void trimAllocator() {
  if (const int purgeResult = heap::releaseFree(); purgeResult != 0) {
    kLog.warn("failed to purge jemalloc arenas: {}", std::strerror(purgeResult));
  }
}

Application::Application()
    : m_calculator(&m_httpClient, &m_dirWatcher, [this] { return offlineMode(m_configService.config()); }),
      m_lockKeysService(m_wayland),
      m_clipboardModule(m_services.addWaiting<ClipboardModule>(
          m_storageKeyProvider, m_wayland,
          ClipboardModule::Hooks{.synced = [this](bool history) { onClipboardSynced(history); }}
      )),
      m_calendarModule(m_services.addWaiting<CalendarModule>(
          m_configService, m_httpClient, m_secretStore, m_storageKeyProvider, m_dirWatcher, m_notificationManager,
          CalendarModule::Hooks{.snapshot = [this](const CalendarSnapshot& snapshot) { m_pluginApi.setCalendar(snapshot); }}
      )),
      m_alarmsModule(m_services.addWaiting<AlarmsModule>(
          m_configService, m_notificationManager,
          AlarmsModule::Hooks{
              .lightScreen = [this] { lightScreenForAlarms(); },
              .countdown =
                  {.ring =
                       [this] {
                         if (!rangForOthers(false) && m_soundPlayer != nullptr) {
                           m_soundPlayer->playAlert(std::string(SoundPlayer::kEventAlarm));
                         }
                       },
                   .canPopUp = [this] { return !m_liveActivity.surfaces().empty(); }},
              .timersChanged =
                  [this] {
                    sleepAfterTimers();
                    syncLiveActivity();
                  },
              .alarm =
                  {.ring =
                       [this](const std::string& event, float gain) {
                         if (rangForOthers(true)) {
                           return;
                         }
                         if (m_soundPlayer != nullptr
                             && !m_soundPlayer->playAlert(event, gain)
                             && event != SoundPlayer::kEventAlarm) {
                           // A theme without the chosen sound still wakes the user.
                           m_soundPlayer->playAlert(std::string(SoundPlayer::kEventAlarm), gain);
                         }
                       },
                   .canPopUp = [this] { return !m_liveActivity.surfaces().empty(); }},
              .alarmsChanged = [this] { lightScreenForAlarms(); },
              .alarmsSettled = [this] { sleepAfterTimers(); },
          }
      )),
      m_locationModule(m_services.addWaiting<LocationModule>(m_configService, m_httpClient, m_systemBus, m_bus)),
      // Before idle: modules are destroyed last first, and the inhibitor lets go of logind when it goes.
      m_sessionModule(m_services.addWaiting<SessionModule>(
          m_systemBus, m_bus, m_ipcService,
          SessionModule::Hooks{
              .inhibitorsChanged = [this] { refreshSleepInhibitors(); },
              .powerStarted =
                  [this](LogindService& logindService, PowerConfigService& powerConfigService) {
                    onPowerStarted(logindService, powerConfigService);
                  },
              .logindStarted = [this](LogindService& logindService) { onLogindStarted(logindService); },
              .away = [this](bool away) { m_awayModule->onAway(away); },
              .peopleStarted = [this](PeopleService& service) { onPeopleStarted(service); },
          }
      )),
      m_idleModule(m_services.addWaiting<IdleModule>(
          m_configService, m_wayland, m_systemBus,
          IdleModule::Hooks{
              .graceBegin =
                  [this](
                      const std::string& /*behaviorName*/, std::chrono::milliseconds fadeIn, bool /*willLockSession*/,
                      std::function<void()> onFadeComplete
                  ) {
                    const auto request = m_idleGraceOverlayShow.begin();
                    // Snapshot before the overlay fades in. A lock behavior can join an
                    // already-active grace period after this callback has run.
                    if (isLockScreenEnabled(m_configService.config())) {
                      m_lockScreen.primeDesktopCaptures();
                    }
                    DeferredCall::callLaterIfAlive(
                        m_alive, [this, request, fadeIn, done = std::move(onFadeComplete)] mutable {
                          if (!m_idleGraceOverlayShow.current(request)) {
                            return;
                          }
                          m_idleGraceOverlay.show(fadeIn, std::move(done));
                        }
                    );
                  },
              .graceEnd =
                  [this](bool userCancelled, bool willLockSession) {
                    m_idleGraceOverlayShow.cancel();
                    // Keep the overlay only when handing off to Noctalia's lock screen (avoids a flash).
                    // External lockers never take ownership; deferred hide also races with suspend.
                    const bool handoffToLockScreen =
                        !userCancelled && willLockSession && isLockScreenEnabled(m_configService.config());
                    if (!handoffToLockScreen) {
                      m_idleGraceOverlay.hide();
                      m_lockScreen.clearPrimedDesktopCaptures();
                    }
                  },
              .run =
                  [this](const IdleBehavior& /*behavior*/, const IdleActionRequest& action) {
                    return runIdleAction(action);
                  },
              .userActive =
                  [this] {
                    m_sleepAfterTimers.reset();
                    m_refusedSleep.drop();
                    m_screenOnForAlarm = false;
                    m_eyeFeed.tell(BarEyeFeed::News::Active);
                  },
              .userResting = [this] { m_eyeFeed.tell(BarEyeFeed::News::Resting); },
              .dim =
                  [this](bool dimmed) {
                    m_brightnessModule->applyIdleDim(BrightnessModule::IdleDimSource::Presence, dimmed);
                  },
              .lock = [this] { (void)m_sessionActionRunner.lock(); },
              .wake = [this] { (void)setOutputPower(true); },
              .screensStayedOff =
                  [this] {
                    if (shouldLockAfterScreenOff(m_configService.config()) && !m_lockScreen.isLockHeldOrQueued()) {
                      kLog.info("screens off: locking the session");
                      (void)m_sessionActionRunner.lock();
                    }
                  },
          }
      )),
      m_polkitModule(m_services.addWaiting<PolkitModule>(
          m_configService, m_systemBus, m_askpassBroker,
          PolkitModule::Hooks{
              .clearInput =
                  [this] {
                    for (const auto& feature : m_features) {
                      feature->clearPromptInput();
                    }
                  },
              .syncPanel =
                  [this] {
                    for (const auto& feature : m_features) {
                      feature->syncAuthPrompt();
                    }
                    m_eyeFeed.setPromptOpen(m_polkitModule->mode() != AuthDialogMode::Closed);
                  },
              .noSession =
                  [] {
                    notify::error(
                        kShellNotificationAppName, i18n::tr("notifications.internal.polkit-agent"),
                        i18n::tr("notifications.internal.polkit-no-session"), NoticeTarget::SettingsPage{"problems"}
                    );
                  },
          }
      )),
      m_notificationsModule(m_services.addWaiting<NotificationsModule>(
          m_configService, m_notificationManager, m_bus,
          NotificationsModule::Hooks{
              .daemon = [this](NotificationDBusHost* daemon) { m_poll.notification.setDbusService(daemon); },
              .settingsPageExists =
                  [](std::string_view page) { return settings::settingsPageFromId(page) != nullptr; },
          }
      )),
      m_focusModule(m_services.addWaiting<FocusModule>(
          m_configService, m_notificationManager,
          FocusModule::Hooks{
              .sessionActivity = [this] { return m_sessionActivity.get(); },
              .pipewire = [this] { return pipewire(); },
              .network = [this] { return network(); },
              .systemHealth = [this] { return m_systemHealthService.get(); },
              .fullscreenApp = [this] { return fullscreenApp(); },
              .outputs =
                  [this] {
                    std::vector<std::string> names;
                    for (const auto& output : m_wayland.outputs()) {
                      names.push_back(output.connectorName);
                    }
                    return names;
                  },
              .lockShown = [this] { return m_lockScreen.isActive(); },
              .screenSharedChanged = [this] { syncLiveActivity(); },
              .liveScheme = [this](const std::string& scheme) { m_liveAppearance.setFocusScheme(scheme); },
              .themeMode = [this](const std::string& mode) { m_themeService.setModeOverride(mode); },
              .wallpaper = [this](const std::string& path) { m_wallpaper.setFocusPath(path); },
              .bars =
                  [this](const std::optional<std::vector<std::string>>& names) {
                    m_bar.setFocusBars(names);
                    m_dock.setFocusBars(names);
                  },
              .badgesChanged = [this] { m_dock.refresh(); },
          }
      )),
      m_awayModule(m_services.addWaiting<AwayModule>(
          m_notificationManager,
          AwayModule::Hooks{
              .pipewire = [this] { return pipewire(); },
              .mpris = [this] { return mpris(); },
              .screenRecorder = [this] { return m_screenRecorder.get(); },
              .link = [this] { return m_linkService.get(); },
              .people = [this] { return people(); },
              .screenAway =
                  [this](bool away) {
                    m_lockScreen.setAway(away); // the lock process follows it by itself; this is for a lock without one
                    idleManager().setAway(away);
                    m_refusedSleep.drop();
                  },
              .camerasAway =
                  [this](bool away, std::vector<std::uint32_t> clients) {
                    m_sessionModule->setCamerasAway(away, std::move(clients));
                  },
              .somebodyElse = [this] { return m_sessionModule->away(); },
              .lockShown = [this] { return m_lockScreen.isActive(); },
              .cardChanged = [this] { syncLiveActivity(); },
              .ringSound =
                  [this] {
                    if (m_soundPlayer != nullptr) {
                      m_soundPlayer->playAlert(std::string(SoundPlayer::kEventAlarm));
                    }
                  },
              .wokeForRing =
                  [this] {
                    if (!m_sleepAfterTimers.has_value()) {
                      m_sleepAfterTimers = IdleActionRequest{.kind = IdleActionKind::Suspend, .command = {}};
                    }
                  },
              .ringingStopped = [this] { sleepAfterTimers(); },
              .switchUser =
                  [this](const std::string& login, const std::string& name) { switchUser(login, name); },
          }
      )),
      m_wallpaperDepthModule(m_services.addWaiting<WallpaperDepthModule>(
          m_configService, m_wayland,
          WallpaperDepthModule::Hooks{
              .listen =
                  [this](
                      std::function<void()> desktopChanged, std::function<void(const std::string&)> editorShows
                  ) {
                    m_desktopWidgetsController.setDepthWallpapersChanged(std::move(desktopChanged));
                    m_lockscreenWidgetsController.setLockEditorDepthCallback(std::move(editorShows));
                  },
              .lockPicture =
                  [this](const std::string& connector) {
                    std::string path = m_lockScreen.wallpaperPathForOutput(connector);
                    return lock_wallpaper::liveType(path).empty() ? path : std::string();
                  },
              .desktopPictures = [this] { return m_desktopWidgetsController.depthWallpapers(); },
              .masksChanged =
                  [this] {
                    m_lockScreen.onDepthMasksChanged();
                    m_lockscreenWidgetsController.onDepthMasksChanged();
                    m_desktopWidgetsController.onDepthMasksChanged();
                    m_greeterSync.onDepthMasksChanged();
                  },
          }
      )),
      // Here, where the types it holds by pointer are known.
      m_poll{
          .notification{m_notificationManager},
          .process{process::AsyncProcessManager::instance()},
          .time{m_timeService},
          .iconTheme{m_dirWatcher},
          .clipboard{clipboardService()},
          .keyRepeat{m_wayland},
          .workspace{m_compositorPlatform},
          .keyboardLayout{m_compositorPlatform},
          .lockKeys{m_lockKeysService},
          .ipc{m_ipcService},
          .httpClient{m_httpClient},
          .location{locationService()},
          .weather{weatherService()},
          .calendar{calendarService()},
          .calendarReminder{calendarReminders()},
      } {
  addLiveSources();
  m_notificationManager.loadPersistedHistory();
  notify::setInstance(&m_notificationManager);

  m_notificationManager.addEventCallback([this](const Notification& n, NotificationEvent event) {
    const char* kind = "updated";
    if (event == NotificationEvent::Added) {
      kind = "added";
      m_eyeFeed.tell(BarEyeFeed::News::Notice);
    } else if (event == NotificationEvent::Listed) {
      kind = "listed";
    } else if (event == NotificationEvent::Closed) {
      kind = "closed";
    }
    kLog.debug("notification {} id={} origin={}", kind, n.id, static_cast<int>(n.origin));

    // Keep bar widgets in sync with notification state changes.
    scheduleNotificationShellRefresh();
    if (m_lockScreen.isActive()) {
      m_lockScreen.requestUpdate();
    }
  });

  m_focusModule->restore();
  m_notificationManager.restoreMutes(m_configService.stateString("notifications", "muted").value_or(""));
  m_notificationManager.restorePopupApps(m_configService.stateString("notifications", "popup_apps").value_or(""));
  m_notificationManager.setOneAlert(m_configService.stateBool("android", "one_alert").value_or(true));
  m_notificationManager.setMutesChangedCallback([this] {
    (void)m_configService.setStateString("notifications", "muted", m_notificationManager.storeMutes());
    (void)m_configService.setStateString("notifications", "popup_apps", m_notificationManager.storePopupApps());
    if (m_panelManager.isOpenPanel("notification-center") || m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
  });
  // Releases before the Focus state kept the user's Do Not Disturb in [notifications] do_not_disturb.
  if (m_configService.stateBool("notifications", "do_not_disturb").value_or(false)) {
    m_notificationManager.setDoNotDisturb(true);
    (void)m_configService.setStateBool("notifications", "do_not_disturb", false);
  }
  m_notificationManager.setFocusEndedCallback([this](const focus::Focus& ended, const auto& held) {
    int total = 0;
    std::string apps;
    for (std::size_t i = 0; i < held.size(); ++i) {
      total += held[i].second;
      if (i < 3) {
        apps += (i == 0 ? "" : ", ") + held[i].first;
      }
    }
    if (held.size() > 3) {
      apps = i18n::tr("notifications.internal.focus-summary-more", "apps", apps, "count", held.size() - 3);
    }
    (void)m_notificationManager.addInternal(
        {.appName = kShellNotificationAppName,
         .summary = i18n::trp("notifications.internal.focus-summary", total, "focus", ended.name),
         .body = apps,
         .target = NoticeTarget::NotificationPanel{}}
    );
  });
  m_notificationManager.setStateCallback([this] {
    if (m_notificationManager.doNotDisturb()) {
      m_liveActivity.hideDndSuppressed();
    }
    if (m_andromedaShellService != nullptr) {
      m_andromedaShellService->notificationStateChanged();
    }
    m_settingsWindow.onNotificationStateChanged();
    scheduleNotificationShellRefresh();
    m_desktopWidgetsController.requestUpdate();
  });
}

ClipboardService& Application::clipboardService() const noexcept { return m_clipboardModule->service(); }

CalendarService& Application::calendarService() const noexcept { return m_calendarModule->service(); }

CalendarReminderMonitor& Application::calendarReminders() const noexcept { return m_calendarModule->reminders(); }

CountdownService& Application::countdownService() const noexcept { return m_alarmsModule->countdowns(); }

AlarmService& Application::alarmService() const noexcept { return m_alarmsModule->alarms(); }

LocationService& Application::locationService() const noexcept { return m_locationModule->location(); }

WeatherService& Application::weatherService() const noexcept { return m_locationModule->weather(); }

IdleManager& Application::idleManager() const noexcept { return m_idleModule->manager(); }

IdleInhibitor& Application::idleInhibitor() const noexcept { return m_idleModule->inhibitor(); }

LogindService* Application::logind() const noexcept { return m_sessionModule->logind(); }

PowerConfigService* Application::powerConfig() const noexcept { return m_sessionModule->powerConfig(); }

PeopleService* Application::people() const noexcept { return m_sessionModule->people(); }

SessionGuard& Application::sessionGuard() const noexcept { return m_sessionModule->guard(); }

bool Application::polkitActive() const noexcept { return m_polkitModule->active(); }

Application::~Application() {
  // The panel factories use services that go from here on.
  m_panelManager.stopBuildingPanels();
  ipc_events::setSink(nullptr);
  AtspiBridge::instance().stop();
  // A held screen's pictures are textures, and its text is read through the picture text feature.
  m_screenshotService.shutdown();
  for (const auto& feature : std::views::reverse(m_features)) {
    feature->stop();
  }
  m_bar.setCenterIslandSpaceCallback({});
  m_liveActivity.setTransitionPredicate({});
  m_notificationManager.removeUnreadCountCallback(m_islandUnreadToken);
  m_compositorPlatform.setOutputPowerChangeCallback({});
  m_outputPowerRequest.cancel();
  m_lockScreen.cancelOutputPowerOff();
  ColorPickerDialog::setPresenter(nullptr);
  GlyphPickerDialog::setPresenter(nullptr);
  FileDialog::setPresenter(nullptr);
  SearchPickerDialog::setPopup(nullptr);
  m_settingsWindow.shutdownDialogPresenter();
  // m_activityWindow outlives m_renderContext and the activity monitor (declared before them): close it while they live.
  m_activityWindow.close();
  m_agentDesktops.clear();
  // m_systemMonitor is declared after the plugin hosts, so it is destroyed first; drop the script
  // API's pointer to it here, while both are still alive, or a plugin that used noctalia.cpuCores
  // releases its reference through a dangling pointer as its host is torn down.
  m_scriptApi.setSystemMonitor(nullptr);
  TooltipManager::instance().shutdown();
  m_notificationManager.flushPersistedHistory();
  m_wayland.setClipboardService(nullptr);
  m_wayland.setTextInputService(nullptr);
  m_wayland.setVirtualKeyboardService(nullptr);
  notify::setInstance(nullptr);
  // Their callbacks use members that go before m_services does.
  m_focusModule->stop();
  m_wallpaperDepthModule->stop();
}

void Application::run(const std::function<void()>& startupReadyCallback) {
  adoptOldLog();
  const andromeda::run_record::LogEnd lastLog = andromeda::run_record::logEnd("shell/shell.log");
  initLogFile("shell/shell.log");
  andromeda::run_record::RunRecord runRecord("andromeda-shell", noctalia::build_info::displayVersion(), lastLog);
  initLogLevelFromEnvironment();
  kLog.info("andromeda-shell {}", noctalia::build_info::displayVersion());
  try {
    startUp(startupReadyCallback);
  } catch (const std::exception& e) {
    if (!m_wayland.displayGone()) {
      throw;
    }
    // The compositor ended or restarts: no crash of the shell.
    kLog.warn("the display went away while the shell started: {}", e.what());
    s_displayLost = true;
    runRecord.endedCleanly();
    return;
  }
  m_mainLoop->run();
  m_brightnessModule->giveBackLevelsAtExit();
  if (s_displayLost) {
    writeShellHandoff();
  }
  kLog.info("shutdown");
  runRecord.endedCleanly();
}

void Application::startUp(const std::function<void()>& startupReadyCallback) {
  m_configService.setTokenSource([this](const Config& config, const std::optional<std::string>& overridesText) {
    const ThemeConfig& theme = themeSettings(config);
    return m_desktopTheme.sync(theme.desktopTheme, theme.accentSource == AccentSource::Custom, overridesText);
  });
  m_desktopTheme.setChangeCallback([this] { m_configService.reloadAllSections(); });
  m_configService.moveLegacyThemeKeys();
  // Claim the tray watcher name first. The tray UI itself is wired up later.
  // Item callbacks run from deferred work on the main loop, after the shell
  // is initialized.
  initEarlySessionBusAndTray();
  runStartupPhase("initServices", [this] { initServices(); });
  runStartupPhase("initPlugins", [this] {
    // Configure the plugin registry from [plugins] before any UI consumes it, and
    // re-apply on reload. Registered first so the registry updates ahead of bar /
    // control-center rebuilds when a plugin is enabled or disabled.
    m_pluginManager.refresh();
    // Also picks up plugin manifests edited on disk, which no setting holds.
    m_configService.addReloadCallback(kEverySetting, [this] { m_pluginManager.refresh(); }, "plugin-registry");
    // Opt-in auto-update: pull each flagged git source in the background, once now
    // and then every 6h so a long-running session isn't stuck on the startup snapshot.
    runPluginAutoUpdate();
    m_pluginAutoUpdateTimer.startRepeating(std::chrono::hours(6), [this] { runPluginAutoUpdate(); });
  });
  runStartupPhase("initUi", [this] { initUi(); });
  runStartupPhase("initPluginServices", [this] {
    // Outputs are enumerated by now (wallpaper created its surfaces in initUi); refresh
    // the script-visible output snapshot before any service/panel reads noctalia.outputs().
    m_pluginApi.syncOutputs();
    m_pluginServiceHost.start(m_configService.config().features.get<settings::PluginSettings>().byPlugin);
    // Reconcile services when plugin settings change (start new, stop removed, re-seed changed).
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.changed<PluginsConfig>() || change.changed<settings::PluginSettings>();
        },
        [this] {
          m_pluginServiceHost.refresh(m_configService.config().features.get<settings::PluginSettings>().byPlugin);
          tellPluginsChanged();
          reloadPluginPanels();
          reloadPluginLayers();
          m_settingsWindow.onPluginsChanged();
        },
        "plugin-services"
    );
    // Plugins materialized after the bar was built (first-run clone/export) or a git
    // update() advance a source without a config change, so they bypass the config-reload
    // path. reload() rebuilds the bar widget tree against the now-populated registry —
    // refresh() only repaints, leaving newly available plugin widgets uncreated.
    m_pluginManager.setOnChanged([this] {
      m_pluginServiceHost.refresh(m_configService.config().features.get<settings::PluginSettings>().byPlugin);
      m_bar.reload();
      tellPluginsChanged();
      reloadPluginPanels();
      reloadPluginLayers();
      m_settingsWindow.onPluginsChanged();
    });
    // A git-source enable exports on a worker thread; redraw the plugins list so the
    // row swaps between its spinner and toggle as the export starts and finishes.
    m_pluginManager.setOnEnablingChanged([this] { m_settingsWindow.onPluginsChanged(); });
    m_pluginManager.setOnSourceUpdated([this](const std::string& sourceName) {
      m_settingsWindow.invalidatePluginSourceCache(sourceName);
    });
    m_pluginManager.setOnPermissionsWanted([this](const scripting::PluginManifest& manifest) {
      if (!m_settingsWindow.askPluginPermissions(manifest)) {
        notify::info(
            kShellNotificationAppName, i18n::tr("plugins.wants-permissions.title", "plugin", manifest.name),
            i18n::tr("plugins.wants-permissions.body-new"), NoticeTarget::SettingsPage{"plugins"}
        );
      }
    });
    m_pluginManager.setOnEnabled([this](std::string_view pluginId) { m_pluginServiceHost.enablePlugin(pluginId); });
  });
  runStartupPhase("initIpc", [this] { initIpc(); });
  runStartupPhase("buildPollSources", [this] { (void)buildPollSources(); });

  runStartupPhase("startup hooks", [this] {
    m_hooksModule->service().reload(hooksSettings(m_configService.config()));
    m_hooksModule->service().fire(HookKind::Started);
  });

  runStartupPhase("allocator_trim", [] { trimAllocator(); });

  m_polkitInitTimer.start(std::chrono::milliseconds(1000), [this] { startWaiting(*m_polkitModule); });
  // After the first frame and the bar settle, before the launcher's icon prefetch at 3 s.
  // Only prewarm the launcher; control-center builds on first open so its tabs, fonts, and code pages stay cold until needed.
  m_panelPrewarmTimer.start(std::chrono::seconds(2), [this] {
    m_panelManager.prewarmPanels({"launcher"});
  });

  m_mainLoop = std::make_unique<MainLoop>(
      m_wayland, [this] { return currentPollSources(); }, [this] { m_bar.closeAllInstances(); }
  );
  if (startupReadyCallback) {
    startupReadyCallback();
  }
  m_handoffTimer.start(std::chrono::milliseconds(0), [this] { restoreShellHandoff(); });
  // The first frame reports READY (startup_metrics); this covers a shell with no output to draw on.
  m_serviceReadyFallbackTimer.start(std::chrono::seconds(3), [] {
    if (s_shutdownRequested) return;
    switch (sys::notifyServiceReady()) {
    case sys::ServiceReadyResult::Failed: {
      const int error = errno;
      throw std::runtime_error(std::format("failed to report shell service readiness: {}", std::strerror(error)));
    }
    case sys::ServiceReadyResult::Sent:
      kLog.info("shell service readiness reported by startup fallback");
      break;
    case sys::ServiceReadyResult::NotPending:
      break;
    }
  });
  // Longer than the start limit's 10 s, so a shell that crashes soon after each start stays backed off.
  m_serviceStableTimer.start(std::chrono::minutes(1), [] {
    if (!s_shutdownRequested && sys::notifyServiceStable() == sys::ServiceReadyResult::Failed) {
      kLog.warn("cannot reset the service's restart delay: {}", std::strerror(errno));
    }
  });
}
