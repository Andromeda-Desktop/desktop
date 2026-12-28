#include "app/main_loop.h"
#include "app/modules/brightness_module.h"
#include "app/modules/hooks_module.h"
#include "app/modules/night_light_module.h"
#include "app/modules/notes_module.h"
#include "app/modules/screen_time_module.h"
#include "app/picture_text_features.h"
#include "app/safe_mode.h"
#include "app/speech_features.h"
#include "application.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/andromeda/store_service.h"
#include "dbus/picture_text/dbus_picture_text_client.h"
#include "growth_build.h"
#ifdef ANDROMEDA_GROWTH_TEST
#include "app/growth_features.h"
#endif
#include "app/launcher_hooks.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "application_internal.h"
#include "capture/screen_recorder.h"
#include "capture/screenshot_settings.h"
#include "compositors/andromeda/andromeda_games.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_detect.h"
#include "compositors/settings_control.h"
#include "compositors/settings_writes.h"
#include "compositors/shortcut_actions.h"
#include "config/config_types.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/desktop_file_ops.h"
#include "dbus/file_manager1.h"
#include "dbus/idle/screensaver_poll_source.h"
#include "dbus/idle/screensaver_service.h"
#include "dbus/link/link_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/notification/notification_dbus_host.h"
#include "dbus/notification/notification_service.h"
#include "dbus/polkit/polkit_agent.h"
#include "dbus/polkit/polkit_poll_source.h"
#include "dbus/polkit/polkit_session_support.h"
#include "dbus/portal/inhibit_portal.h"
#include "dbus/portal/settings_portal.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/tray/tray_service.h"
#include "dbus/udisks/udisks_service.h"
#include "dbus/upower/upower_service.h"
#include "debug/debug_service.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "ipc/ipc_arg_parse.h"
#include "launcher/app_provider.h"
#include "launcher/clipboard_provider.h"
#include "launcher/command_provider.h"
#include "launcher/dmenu_provider.h"
#include "launcher/emoji_provider.h"
#include "launcher/files_provider.h"
#include "launcher/focus_provider.h"
#include "launcher/launcher_settings.h"
#include "launcher/math_provider.h"
#include "launcher/menu_provider.h"
#include "launcher/panel_provider.h"
#include "launcher/people_provider.h"
#include "launcher/plugin_launcher_provider.h"
#include "launcher/quicklink_provider.h"
#include "launcher/script_provider.h"
#include "launcher/session_provider.h"
#include "launcher/snippet_provider.h"
#include "launcher/sticker_provider.h"
#include "launcher/store_provider.h"
#include "launcher/symbol_provider.h"
#include "launcher/timer_provider.h"
#include "launcher/wallpaper_provider.h"
#include "launcher/web_search_provider.h"
#include "launcher/window_provider.h"
#include "net/url_open.h"
#include "notification/notification_settings.h"
#include "notification/notifications.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
#include "protocols/xdg_dirs.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_dispatcher.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "session/session_settings.h"
#include "shell/auth/person_avatar.h"
#include "shell/bar/widgets/app_menu_source.h"
#include "shell/bar/widgets/tray_drawer_panel.h"
#include "shell/bar/widgets/tray_settings.h"
#include "shell/calendar_panel/calendar_panel.h"
#include "shell/calendar_panel/timer_panel.h"
#include "shell/clipboard/clipboard_panel.h"
#include "shell/clipboard/clipboard_paste.h"
#include "shell/control_center/battery_reading.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/display_mode/display_mode_panel.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/hover_click/hover_click_panel.h"
#include "shell/large_text/large_text.h"
#include "shell/launcher/launcher.h"
#include "shell/live_activity/live_panel.h"
#include "shell/lockscreen/lock_client.h"
#include "shell/lockscreen/lock_recovery.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/network/vpn_prompt_panel.h"
#include "shell/notification_center/notification_center_panel.h"
#include "shell/osk/osk_overlay.h"
#include "shell/panel/plugin_panel.h"
#include "shell/phone/phone_panel.h"
#include "shell/polkit/polkit_panel.h"
#include "shell/quick_capture/quick_capture_panel.h"
#include "shell/session/power_inhibitors.h"
#include "shell/session/session_ipc.h"
#include "shell/settings/settings_provider.h"
#include "shell/settings/setup_words.h"
#include "shell/settings/speaker_sound.h"
#include "shell/setup/setup_folder.h"
#include "shell/setup/setup_keep_prompt.h"
#include "shell/setup/setup_steps.h"
#include "shell/setup_wizard/setup_wizard_panel.h"
#include "shell/shelf/shelf_panel.h"
#include "shell/stats/stats_card.h"
#include "shell/stats/stats_panel.h"
#include "shell/test/test_panel.h"
#include "shell/tooltip/tooltip_manager.h"
#include "system/app_open.h"
#include "system/battery_impact.h"
#include "system/brightness_service.h"
#include "system/crash_report.h"
#include "system/day_night_schedule.h"
#include "system/desktop_entry_launch.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
#include "system/game_tools.h"
#include "system/media_player_open.h"
#include "system/system_font.h"
#include "system/system_monitor_service.h"
#include "time/time_format.h"
#include "ui/app_icon_colorization.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/input.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "wallpaper/wallpaper_paths.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include "desktop-unstable-v1-client-protocol.h"

#include <algorithm>
#include <iterator>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <malloc.h>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>

namespace {

  // The unit starts it again after two seconds at most (session/andromeda-lock.service), and it takes one to start.
  constexpr std::chrono::seconds kLockProcessReturn{6};

  // App ids of the windows open before the last compositor crash (written by the compositor, docs/resilience.md §5).
  std::vector<std::string> crashSessionAppIds() {
    const std::filesystem::path path = std::filesystem::path(xdg::stateHome()) / "andromeda/session-crash.json";
    std::ifstream in(path);
    const nlohmann::json session = nlohmann::json::parse(in, nullptr, false);
    std::vector<std::string> ids;
    if (session.is_discarded() || !session.contains("windows") || !session["windows"].is_array()) {
      return ids;
    }
    for (const auto& window : session["windows"]) {
      const std::string id = window.value("app_id", "");
      if (!id.empty() && std::ranges::find(ids, id) == ids.end()) {
        ids.push_back(id);
      }
    }
    return ids;
  }

  constexpr Logger kLog("app");

  template <typename... Handlers> struct Overloaded : Handlers... {
    using Handlers::operator()...;
  };

  [[nodiscard]] bool overviewCloseOnLaunchEnabled(const ConfigService& configService) {
    if (compositors::isAndromeda()) {
      return configService.config().shell.andromedaOverviewCloseOnLaunchEnabled;
    }
    return false;
  }
} // namespace

bool Application::routeKeyToFocusOwner(const KeyboardEvent& event) {
  wl_surface* const focus = m_wayland.lastKeyboardSurface();
  if (focus == nullptr) {
    return false;
  }
  // A grab-less dialog popup leaves keyboard focus on its parent surface.
  const auto dialogOwns = [focus](const DialogPopupHost& dialog) {
    return dialog.isOpen()
        && (WaylandSurface::wlOf(dialog.surface()) == focus || WaylandSurface::wlOf(dialog.parentSurface()) == focus);
  };
  if (m_powerOverlay.ownsSurface(focus)) {
    (void)m_powerOverlay.onKeyboardEvent(event);
  } else if (m_gameView.ownsSurface(focus)) {
    (void)m_gameView.onKeyboardEvent(event);
  } else if (m_screenshotService.ownsSurface(focus)) {
    (void)m_screenshotService.onKeyboardEvent(event);
  } else if (dialogOwns(m_colorPickerDialogPopup)) {
    m_colorPickerDialogPopup.onKeyboardEvent(event);
  } else if (dialogOwns(m_glyphPickerDialogPopup)) {
    m_glyphPickerDialogPopup.onKeyboardEvent(event);
  } else if (dialogOwns(m_fileDialogPopup)) {
    m_fileDialogPopup.onKeyboardEvent(event);
  } else if (dialogOwns(m_searchPickerDialogPopup)) {
    m_searchPickerDialogPopup.onKeyboardEvent(event);
  } else if (m_pluginLayerHost.onKeyboardEvent(event)) {
  } else if (m_liveActivity.ownsKeyboardSurface(focus)) {
    m_liveActivity.onKeyboardEvent(event);
  } else if (m_shellFocus != nullptr && m_shellFocus->owns(focus)) {
    m_shellFocus->onKeyboardEvent(event);
  } else if (m_desktopIcons.ownsSurface(focus)) {
    m_desktopIcons.onKeyboardEvent(event);
  } else if (m_desktopWidgetKeys && m_desktopWidgetKeys(focus, event)) {
  } else if (m_settingsWindow.ownsKeyboardSurface(focus)) {
    m_settingsWindow.onKeyboardEvent(event);
  } else if (m_activityWindow.ownsKeyboardSurface(focus)) {
    m_activityWindow.onKeyboardEvent(event);
  } else if (focus == m_panelManager.wlSurface()) {
    (void)m_panelManager.onKeyboardEvent(event);
  } else if (m_windowSwitcher.ownsSurface(focus)) {
    (void)m_windowSwitcher.onKeyboardEvent(event);
  } else {
    return false;
  }
  return true;
}

void Application::initUi() {
  initUiRenderSurfacesAndSettings();
  initLockScreenAndSession();
  initInputDispatch();
  initPanelManagerAndPanels();
  initNotificationAndOsd();
  initBarDockAndLayout();
  initWidgetControllersAndCallbacks();
  initSpeech();
  initPictureText();
  // Wiring is complete and outputs are enumerated; build every per-output layer
  // surface once in canonical order. initialize() above only wired dependencies.
  reconcileOutputSurfaces();
}

void Application::initUiRenderSurfacesAndSettings() {
  m_glSharedInit.get();
  m_renderContext.initialize(m_glShared);
  m_glShared.setGraphicsResetCallback([this](RenderGraphicsResetStatus status) { onGraphicsReset(status); });
  if (!m_glShared.hasSharedContext()) {
    m_asyncTextureCache.setMakeCurrentCallback([this] { m_renderContext.backend().makeCurrentNoSurface(); });
  }
  m_systemFontFamily = system_font::readFamily();
  m_renderContext.setTextFontFamily(
      system_font::resolveFamily(system_font::themeFamily(), m_systemFontFamily)
  );
  m_renderContext.setTextScale(m_configService.config().accessibility.textScale);
  Style::setRtl(i18n::Service::instance().rtl());
  m_renderContext.setTextBaseDirection(i18n::Service::instance().rtl());
  m_wallpaper.setSunTimes([this] {
    const auto place = m_locationService.resolvedLocation();
    return day_night_schedule::sunTimes(
        m_configService.config().location, place ? std::optional(place->latitude) : std::nullopt,
        place ? std::optional(place->longitude) : std::nullopt
    );
  });
  m_wallpaper.initialize(m_wayland, &m_configService, &m_renderContext, &m_sharedTextureCache, &m_themeService);
  m_settingsWindow.initialize(
      m_wayland, &m_configService, &m_renderContext, &m_dependencyService, upower(), &m_compositorPlatform,
      m_accountsService.get()
  );
  m_settingsWindow.setWallpaperSources(&m_thumbnailService, &m_themeService);
  m_settingsWindow.setSystemBus(m_systemBus.get());
  m_settingsWindow.setSessionBus(m_bus.get());
  m_settingsWindow.setConnectivityProviders([this] { return network(); }, [this] { return bluetooth(); });
  m_settingsWindow.setHotspotProvider([this] { return m_hotspot.get(); });
  m_settingsWindow.setBluetoothAgentProvider([this] { return bluetoothAgent(); });
  m_settingsWindow.setSoundExtras(
      [this] { return m_easyEffectsService.get(); },
      [this] {
        if (m_soundPlayer != nullptr) {
          (void)m_soundPlayer->playAlert(std::string(SoundPlayer::kEventNotification));
        }
      }
  );
  m_settingsWindow.setAudioProvider([this] { return pipewire(); });
  m_settingsWindow.setSpeakerTuning(&m_speakerTuning);
  m_settingsWindow.setBrightnessProvider([this] { return brightness(); });
  m_settingsWindow.setSpeechModels([this] { return m_speech ? &m_speech->models() : nullptr; });
  m_settingsWindow.setPictureTextModels([this] { return m_pictureText ? &m_pictureText->models() : nullptr; });
  m_settingsWindow.setMprisProvider([this] { return mpris(); });
  m_settingsWindow.setLinkProvider([this] { return m_linkService.get(); });
  m_settingsWindow.setOneAlertSwitch([this](bool on) { m_notificationManager.setOneAlert(on); });
  m_settingsWindow.setPowerProfilesProvider([this] { return powerProfiles(); });
  m_settingsWindow.setPowerConfigProvider([this] { return m_powerConfigService.get(); });
  m_settingsWindow.setIdleInhibitor(&m_idleInhibitor);
  m_settingsWindow.setSystemHealthProvider([this] { return m_systemHealthService.get(); });
  m_notificationManager.setTargetOpener([this, files = std::make_shared<FileManager1>(m_bus.get())](
                                            const NoticeTarget& target, const std::string& token, bool userInput
                                        ) { openNoticeTarget(*files, target, token, userInput); });
  m_settingsWindow.setSoftwareUpdateSources(
      [this] { return softwareUpdateService(); },
      [this] {
        std::vector<std::pair<std::string, std::string>> failures;
        for (const auto& failure : m_hooksModule->service().dirHookFailures()) {
          failures.emplace_back(failure.event, failure.script);
        }
        return failures;
      },
      [this] { m_sessionActionRunner.requestReboot(); }
  );
  m_settingsWindow.setBatteryAppsSources(
      [this] { return ensureActivityMonitor(); }, &m_activityDetails, &m_screenTimeModule->service(),
      [this](const std::string& key) { openActivityWindow(key, true); }
  );
  m_settingsWindow.setFileWatcher(&m_fileWatcher);
  m_settingsWindow.setPluginManager(&m_pluginManager);
  m_settingsWindow.setIpcService(&m_ipcService);
  m_settingsWindow.setActivity(
      [this]() -> std::optional<std::size_t> {
        return m_backgroundActivityMonitor != nullptr ? m_backgroundActivityMonitor->flaggedCount() : std::nullopt;
      },
      [this] { openActivityWindow({}, true); }
  );
  m_settingsWindow.setAsyncTextureCache(&m_asyncTextureCache);
  m_settingsWindow.setOpenDesktopWidgetEditor([this] {
    if (m_lockscreenWidgetsController.isEditing()) {
      m_lockscreenWidgetsController.exitEdit();
    }
    const bool wasEditing = m_desktopWidgetsController.isEditing();
    m_desktopWidgetsController.toggleEdit();
    if (!wasEditing && m_desktopWidgetsController.isEditing()) {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.desktop-widgets-editor"),
          i18n::tr("notifications.internal.desktop-widgets-editor-enabled"), NoticeTarget::Nothing{}
      );
    }
  });
  m_settingsWindow.setOpenLockscreenWidgetEditor([this] {
    if (!m_configService.isLockScreenEnabled()) {
      return;
    }
    if (m_lockScreen.isActive()) {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.lockscreen-widgets-editor"),
          i18n::tr("notifications.internal.lockscreen-widgets-editor-blocked-locked"), NoticeTarget::Nothing{}
      );
      return;
    }
    if (m_desktopWidgetsController.isEditing()) {
      m_desktopWidgetsController.exitEdit();
    }
    m_lockscreenWidgetsController.toggleEdit();
  });
  m_settingsWindow.setSyncGreeterAppearance(
      [this] { m_greeterSync.sync(); },
      [this] { return greeter::appearanceSyncAvailable(m_configService.config().shell.greeterSync); }
  );
  m_settingsWindow.setWallpaperAccent([this] {
    refreshWallpaperAccent(true);
    return m_wallpaperAccent;
  });
  m_settingsWindow.setAccentChoices([this](bool light) {
    const auto custom = m_desktopTheme.userAccent(light);
    return SettingsWindow::AccentChoices{
        .theme = StringUtils::toLower(formatRgbHex(m_desktopTheme.themeAccent(light))),
        .custom = custom ? StringUtils::toLower(formatRgbHex(*custom)) : std::string{},
    };
  });
}

void Application::initSpeech() {
  if (m_bus == nullptr) {
    return;
  }
  m_speech = std::make_unique<SpeechFeatures>(SpeechFeatures::Services{
      .bus = m_bus->connection(),
      .wayland = m_wayland,
      .platform = m_compositorPlatform,
      .config = m_configService,
      .renderContext = m_renderContext,
      .clipboard = m_clipboardService,
      .osd = m_osdOverlay,
      .pipewire = [this] { return pipewire(); },
      .activityChanged = [this] { syncLiveActivity(); },
      .levels = [this](const auto& levels) { m_liveActivity.setLevels(levels); },
      .dockReserves = [this](wl_output* output) {
        const DockSettings& dock = dockSettings(m_configService.config());
        return dock.enabled && dock.position == DockEdge::Bottom && dock.hide == shell::ChromeHiding::Never
            && m_dock.visibleOn(output);
      },
      .openSettings = [this](const std::string& page) { m_panelManager.openSettingsWindow(page, true); },
      .modelsChanged = [this] { m_settingsWindow.onModelsChanged(); },
  });
  m_speech->setLocked(m_lockScreen.isActive());
  m_speech->onConfigReload();
  m_configService.addReloadCallback(
      // Live captions that could not start are tried again at the next reload.
      [this](const ConfigChangeSet& change) {
        return change.accessibility || change.shell || m_configService.config().accessibility.liveCaptions;
      },
      [this] { m_speech->onConfigReload(); }, "speech"
  );
}

void Application::initPictureText() {
  if (m_bus == nullptr) {
    return;
  }
  std::function<void(const std::string&)> readAloud;
  if (m_speech) {
    readAloud = [this](const std::string& text) { m_speech->readAloud(text); };
  }
  m_pictureText = std::make_unique<PictureTextFeatures>(
      std::make_unique<picture_text::DbusClient>(m_bus->connection()),
      PictureTextFeatures::Services{
          .clipboard = m_clipboardService,
          .readAloud = std::move(readAloud),
          .openSettings = [this] { m_panelManager.openSettingsWindow("text-in-pictures", true); },
          .activityChanged = [this] { syncLiveActivity(); },
          .modelsChanged = [this] { m_settingsWindow.onModelsChanged(); },
      }
  );
  m_screenshotService.setTextReader(m_pictureText->client(), [this](PictureTextRead read) {
    m_pictureText->copyTextResult(std::move(read));
  });
}

void Application::initLockScreenAndSession() {
  m_lockScreen.initialize(
      m_wayland, &m_renderContext, &m_configService, &m_sharedTextureCache, m_systemBus.get(), &m_compositorPlatform
  );
  m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, mpris(), &m_weatherService, &m_httpClient);
  m_lockScreen.setNoticeProvider([this] { return groupUnseenNotices(m_notificationManager.history()); });
  m_lockScreen.setTimers({
      .list = [this] { return m_countdownService.timers().sorted(); },
      .stop = [this](std::uint32_t id) { (void)m_countdownService.stop(id); },
      .addMinute = [this](std::uint32_t id) { (void)m_countdownService.add(id, std::chrono::minutes(1)); },
      .alarms = [this] { return lockAlarms(m_alarmService); },
      .stopAlarm = [this](std::uint32_t id) { (void)m_alarmService.stop(id); },
      .snoozeAlarm = [this](std::uint32_t id) { (void)m_alarmService.snooze(id); },
  });
  const auto updateLock = [this] {
    if (m_lockScreen.isActive()) {
      m_lockScreen.requestUpdate();
    }
  };
  m_countdownService.addChangeCallback(updateLock);
  m_alarmService.addChangeCallback(updateLock);
  m_lockScreen.setOpenPlayer([this](const std::string& busName, const std::string& desktopEntry) {
    if (MprisService* service = mpris(); service != nullptr) {
      media_player_open::openPlayer(
          *service, &m_compositorPlatform, busName, desktopEntry, media_player_open::Launch::Never
      );
    }
  });
  refreshLockStatus();
  m_wallpaper.setAutomationGate([this] {
    if (m_lockScreen.isActive()) {
      return false;
    }
    return true;
  });
  m_greeterSync.start();
  m_configService.addReloadCallback(
      // A shown lock draws any setting; the greeter takes the clock format and the language too.
      [this](const ConfigChangeSet& change) {
        return m_lockScreen.isActive()
            || change.lockscreen
            || change.onScreenKeyboard
            || change.changed<LockscreenWidgetsConfig>()
            || change.changed([](const Config& config) {
                 return std::tie(config.shell.timeFormat, config.shell.lang);
               });
      },
      [this] {
        if (m_logindService != nullptr) {
          m_logindService->setSessionLockIntegrationEnabled(m_configService.isLockScreenEnabled());
        }
        m_lockScreen.onConfigChanged();
        m_lockscreenWidgetsController.onLockStateChanged();
        m_greeterSync.onConfigReload();
        syncLockScreenDoNotDisturb();
      },
      "lock-screen"
  );
  m_lockScreen.setSessionHooks(
      [this] {
        m_idleGraceOverlay.hide();
        m_screenshotService.onSessionLocked();
        if (m_screenRecorder != nullptr) {
          m_screenRecorder->screenLocked();
        }
        m_lockscreenWidgetsController.onLockStateChanged();
        m_desktopWidgetsController.setSessionLocked(true);
        m_idleManager.setSessionLocked(true);
        syncBarUnseen();
        syncAppIdleInhibit();
        m_panelManager.endClosingPanels();
        (void)m_onScreenKeyboard.setOpen(false);
        m_gameView.hide();
        if (m_shelf) m_shelf->lock(true);
        applyPresence(m_presenceWatch.setLocked(true));
        m_screenTimeModule->service().setPaused(ScreenTimeService::Locked, true);
        if (m_speech) m_speech->setLocked(true);
        m_hooksModule->service().fire(HookKind::SessionLocked);
        syncLockScreenDoNotDisturb();
        if (m_logindService != nullptr) {
          m_logindService->setSessionLockedHint(true);
        }
        if (screenSaver() != nullptr) {
          screenSaver()->emitActiveChanged(true);
        }
      },
      [this] {
        m_idleGraceOverlay.hide();
        m_lockscreenWidgetsController.onLockStateChanged();
        m_desktopWidgetsController.setSessionLocked(false);
        m_idleManager.setSessionLocked(false);
        syncBarUnseen();
        syncAppIdleInhibit();
        if (m_shelf) m_shelf->lock(false);
        applyPresence(m_presenceWatch.setLocked(false));
        m_screenOffLock.onUnlocked();
        syncScreenOffLock();
        m_screenTimeModule->service().setPaused(ScreenTimeService::Locked, false);
        if (m_speech) m_speech->setLocked(false);
        m_hooksModule->service().fire(HookKind::SessionUnlocked);
        syncLockScreenDoNotDisturb();
        notifyFailedUnlocks(m_lockScreen.takeRejectedWhileLocked());
        showSafeModeCard();
        m_lockBeforeSleep.onLockEnded();
        requestAllSurfacesRedraw();
        // The bar skipped ticks while locked; refresh it now rather than at the next minute.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          m_timeService.forceTick();
          showCameBack();
        });
        if (m_logindService != nullptr) {
          m_logindService->setSessionLockedHint(false);
        }
        if (screenSaver() != nullptr) {
          screenSaver()->emitActiveChanged(false);
        }
      },
      [this] {
        m_idleGraceOverlay.hide();
        m_lockscreenWidgetsController.onLockStateChanged();
        m_desktopWidgetsController.setSessionLocked(m_lockScreen.isActive());
        syncLockStreamPause();
        m_lockBeforeSleep.onLockEnded();
        requestAllSurfacesRedraw();
      },
      [this] { m_lockBeforeSleep.onLockSettled(); }
  );
  m_compositorPlatform.setOutputPowerChangeCallback([this] {
    m_lockScreen.onOutputPowerChanged();
    syncLockStreamPause();
    syncBarUnseen();
    m_brightnessModule->syncAmbientPause();
    const bool screenOn = !m_compositorPlatform.allOutputsOff();
    applyPresence(m_presenceWatch.setScreenOn(screenOn));
    m_screenOffLock.setScreenOn(screenOn);
    syncScreenOffLock();
    if (m_andromedaShellService) {
      m_andromedaShellService->screenPowerChanged();
    }
    if (screenOn) {
      m_nightLightModule->service().onOutputsChanged();
    }
  });
  if (m_logindService != nullptr) {
    m_logindService->setSessionLockIntegrationEnabled(m_configService.isLockScreenEnabled());
    m_logindService->setLockCallback([this] {
      if (!m_configService.isLockScreenEnabled()) {
        return;
      }
      if (!m_lockScreen.isLockHeldOrQueued()) {
        (void)m_lockScreen.lock();
      }
    });
    m_logindService->setUnlockCallback([this] {
      if (m_lockScreen.isActive()) {
        m_lockScreen.unlock();
      }
    });
  }

  SessionActionHooks sessionActionHooks;
  // Update lock: logout, restart and power-off wait for a running system update, and say so. The session goes on
  // meanwhile, so the end starts anew after the wait and asks for the windows opened since.
  sessionActionHooks.onWait = [this](const SessionAction& run, std::function<void(bool)> done) {
    SoftwareUpdateService* update = softwareUpdateService();
    if (update == nullptr) {
      done(false);
      return;
    }
    update->afterSystemUpdate(
        [this, run, done](bool waited) {
          if (waited) {
            // The end of the update frees a refused idle sleep too: this choice goes first.
            m_refusedSleep.drop();
            m_powerOverlay.endAfterWait(run);
          } else {
            done(false);
          }
        },
        [this, action = run.action, done] {
          done(true);
          m_notificationManager.addInternal(
              {.appName = "Andromeda",
               .summary = i18n::tr("settings.update.lock-title"),
               .body = i18n::tr(
                   action == "logout"         ? "settings.update.lock-logout"
                       : action == "shutdown" ? "settings.update.lock-shutdown"
                                              : "settings.update.lock-restart"
               ),
               .target = NoticeTarget::SettingsPage{"software-update"}}
          );
        }
    );
  };
  sessionActionHooks.onLogout = [this](std::function<void(bool)> done) {
    m_hooksModule->service().fireAsync(HookKind::LoggingOut, std::move(done));
  };
  sessionActionHooks.onReboot = [this](std::function<void(bool)> done) {
    m_hooksModule->service().fireAsync(HookKind::Rebooting, std::move(done));
  };
  sessionActionHooks.onShutdown = [this](std::function<void(bool)> done) {
    m_hooksModule->service().fireAsync(HookKind::ShuttingDown, std::move(done));
  };
  sessionActionHooks.onBeforeUnlockedSuspend = [this] {
    m_lockBeforeSleep.setSkipNextLock(true);
    if (m_lockClient != nullptr) {
      m_lockClient->skipLockOnNextSleep(true);
    }
  };
  sessionActionHooks.onUnlockedSuspendAborted = [this] {
    m_lockBeforeSleep.setSkipNextLock(false);
    if (m_lockClient != nullptr) {
      m_lockClient->skipLockOnNextSleep(false);
    }
  };
  sessionActionHooks.onHold = [this](std::string_view action) { return m_powerOverlay.holdForOthers(action); };
  m_sessionActionRunner.setHooks(std::move(sessionActionHooks));
  m_powerOverlay.setSessionActionRunner(&m_sessionActionRunner);
  m_sessionActionRunner.setPowerConfig(sessionSettings(m_configService.config()).power);
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<SessionSettings>(); },
      [this] { m_sessionActionRunner.setPowerConfig(sessionSettings(m_configService.config()).power); }, "session-power"
  );
}

void Application::initInputDispatch() {
  m_wayland.setAxisStopCallback([](Surface*, std::uint32_t axis) { InputDispatcher::axisStopped(axis); });
  m_wayland.setTouchEventCallback([this](const TouchEvent& event) {
    return m_lockScreen.isActive() ? m_lockScreen.onTouchEvent(event) : m_onScreenKeyboard.onTouchEvent(event);
  });
  m_wayland.setPointerEventCallback([this](const PointerEvent& event) {
    if (m_lockScreen.isActive()) {
      m_lockScreen.onPointerEvent(event);
      return;
    }
    // Over every panel and popup, which it types into: a press on it is never a press outside them.
    if (m_onScreenKeyboard.onPointerEvent(event)) {
      return;
    }
    // The screenshot overlays are the top layer (Overlay + exclusive keyboard), above the power menu and switcher.
    if (m_screenshotService.onPointerEvent(event)) {
      return;
    }
    if (m_powerOverlay.onPointerEvent(event) || m_gameView.onPointerEvent(event)) {
      return;
    }
    if (m_windowSwitcher.onPointerEvent(event)) {
      return;
    }
    if (m_recordingInterface.onPointerEvent(event)) {
      return;
    }
    if (m_toastOverlay.onPointerEvent(event) || (m_shelf && m_shelf->pointer(event))) return;
    if (m_hoverClickPanel && m_hoverClickPanel->pointer(event))
      return;
    if (m_speech && m_speech->pointer(event))
      return;
    if (m_dock.onPopupPointerEvent(event)) {
      return;
    }
    if (m_colorPickerDialogPopup.onPointerEvent(event)) {
      return;
    }
    if (m_glyphPickerDialogPopup.onPointerEvent(event)) {
      return;
    }
    if (m_fileDialogPopup.onPointerEvent(event)) {
      return;
    }
    if (m_searchPickerDialogPopup.onPointerEvent(event)) {
      return;
    }
    if (m_pluginLayerHost.onPointerEvent(event)) {
      return;
    }
    if (m_lockscreenWidgetsController.onPointerEvent(event)) {
      return;
    }
    if (m_desktopWidgetsController.onPointerEvent(event)) {
      return;
    }
    if (m_desktopIcons.onPointerEvent(event)) {
      return;
    }
    if (m_wallpaper.onPointerEvent(event)) {
      return;
    }
    if (m_trayMenu.onPointerEvent(event)) {
      return;
    }
    if (m_windowMenu.onPointerEvent(event)) {
      return;
    }
    if (m_settingsWindow.onPointerEvent(event))
      return;
    if (m_activityWindow.onPointerEvent(event))
      return;
    if (m_liveActivity.onPointerEvent(event))
      return;
    if (m_bar.onPointerEvent(event))
      return;
    if (m_dock.onPointerEvent(event))
      return;
    if (m_panelManager.onPointerEvent(event))
      return;
    (void)m_hotCorners.onPointerEvent(event);
  });

  // The lock client died, or the compositor restarted into the lock (docs/resilience.md §4): lock again at once.
  // Waits for the lock process query: a shell that restarts while the lock process holds the lock must not race it.
  m_wayland.setRelockCallback([this] {
    auto relock = [this] {
      if (m_lockScreen.isLockHeldOrQueued()) {
        return;
      }
      // systemd starts a crashed lock process again within two seconds, simple if it must be (lock_recovery.h). Its
      // lock screen here instead would run into the same crash and take the desktop along.
      const bool comesBack = m_lockClient != nullptr
          && !m_lockClient->owned()
          && (m_lockClient->delegating() || lock_recovery::crashedLately());
      if (!comesBack) {
        m_lockScreen.lock(true);
        return;
      }
      m_relockTimer.start(kLockProcessReturn, [this] {
        if (!m_lockClient->owned() && !m_lockScreen.isLockHeldOrQueued()) {
          kLog.warn("the lock process does not come back; the shell shows the lock screen");
          m_lockScreen.setPlain(true);
          m_lockScreen.lock(true);
        }
      });
    };
    if (m_lockClient != nullptr) {
      m_lockClient->whenResolved(std::move(relock));
    } else {
      relock();
    }
  });
  // One notification per restart; "restore" relaunches every saved app that has no window when it is clicked, so
  // apps that reconnected meanwhile (Qt) are not started twice.
  const NoticeCode report = [](std::uint32_t, const std::string&) { crash_report::save(0); };
  m_wayland.setRestartedCallback([this, report] {
    const std::vector<std::string> saved = crashSessionAppIds();
    kLog.info("the compositor restarted after a crash; {} apps were open", saved.size());
    std::vector<NoticeButton> buttons;
    if (!saved.empty()) {
      buttons.push_back(
          {"restore", i18n::tr("notifications.internal.desktop-restore"),
           [this](std::uint32_t, const std::string& token) {
             const std::vector<std::string> running = m_wayland.runningAppIds();
             for (const std::string& appId : crashSessionAppIds()) {
               if (std::ranges::find(running, appId) != running.end()) {
                 continue;
               }
               if (const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries()); entry.has_value()) {
                 (void)desktop_entry_launch::launchEntry(*entry, {.activationToken = token});
               }
             }
           }}
      );
    }
    buttons.push_back({"report", i18n::tr("notifications.internal.desktop-report"), report});
    m_notificationManager.addInternal(
        {.appName = i18n::tr("notifications.internal.desktop"),
         .summary = i18n::tr("notifications.internal.desktop-restarted"),
         .body = saved.empty() ? i18n::tr("notifications.internal.desktop-restarted-none")
                               : i18n::tr("notifications.internal.desktop-restarted-body", "count",
                                          std::to_string(saved.size())),
         .target = NoticeTarget::SettingsPage{"problems"},
         .buttons = std::move(buttons),
         .timeout = 0, // stays until dismissed: the user may come back to it after the restart
         .persistInHistory = true}
    );
  });
  if (m_lockClient != nullptr) {
    m_lockClient->setPlainCallback([this, report] {
      kLog.info("the lock screen runs plain after crashes");
      m_notificationManager.addInternal(
          {.appName = i18n::tr("notifications.internal.desktop"),
           .summary = i18n::tr("notifications.internal.lock-plain"),
           .body = i18n::tr("notifications.internal.lock-plain-body"),
           .target = NoticeTarget::SettingsPage{"problems"},
           .buttons = {
               {"again", i18n::tr("notifications.internal.lock-plain-again"),
                [this](std::uint32_t, const std::string&) { m_lockClient->leavePlain(); }},
               {"report", i18n::tr("notifications.internal.desktop-report"), report},
           },
           .timeout = 0, // stays until dismissed: it may come up while nobody looks
           .persistInHistory = true}
      );
    });
    // A changed lock screen may be the way out of the crash: the next lock shows it.
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.lockscreen || change.changed<LockscreenWidgetsConfig>();
        },
        [this] { m_lockClient->leavePlain(); }, "lock-plain"
    );
  }
  m_wayland.setLockKeysChangeCallback([this] {
    if (m_lockScreen.isActive()) {
      m_lockScreen.onLockKeysChanged();
    }
  });
  m_wayland.setKeyboardModifiersCallback([this](std::uint32_t modifiers) {
    m_windowSwitcher.onKeyboardModifiers(modifiers);
  });
  m_wayland.setKeyboardEventCallback([this](const KeyboardEvent& event) {
    if (m_lockScreen.isActive()) {
      m_lockScreen.onKeyboardEvent(event);
      return;
    }
    // Grab popups are modal: while one is open it owns the keyboard and ESC
    // dismisses it before anything behind can react.
    if (ContextMenuPopup::dispatchKeyboardEvent(event)) {
      return;
    }
    if (routeKeyToFocusOwner(event)) {
      return;
    }
    // No consumer owns the focused surface: fixed order.
    if (m_powerOverlay.isActive() && m_screenshotService.onKeyboardEvent(event)) {
      return;
    }
    if (m_powerOverlay.onKeyboardEvent(event)) {
      return;
    }
    if (m_colorPickerDialogPopup.isOpen()) {
      m_colorPickerDialogPopup.onKeyboardEvent(event);
      return;
    }
    if (m_glyphPickerDialogPopup.isOpen()) {
      m_glyphPickerDialogPopup.onKeyboardEvent(event);
      return;
    }
    if (m_fileDialogPopup.isOpen()) {
      m_fileDialogPopup.onKeyboardEvent(event);
      return;
    }
    if (m_searchPickerDialogPopup.isOpen()) {
      m_searchPickerDialogPopup.onKeyboardEvent(event);
      return;
    }
    if (m_screenshotService.onKeyboardEvent(event)) {
      return;
    }
    if (m_lockscreenWidgetsController.isEditing()) {
      m_lockscreenWidgetsController.onKeyboardEvent(event);
      return;
    }
    if (m_desktopWidgetsController.isEditing()) {
      m_desktopWidgetsController.onKeyboardEvent(event);
      return;
    }
    if (m_panelManager.onKeyboardEvent(event)) {
      return;
    }
    (void)m_windowSwitcher.onKeyboardEvent(event);
  });
}

void Application::afterStatsCard(std::function<void()> what) {
  m_panelManager.closePanelById("stats");
  m_gameView.closeSoon();
  // The compositor may still fade the card out when the panel is done with it.
  constexpr std::chrono::milliseconds kLook{30};
  constexpr int kStill = 12; // and the game grows back to its size
  constexpr int kMostLooks = 40;
  m_afterStatsCard.startRepeating(kLook, [this, what = std::move(what), still = 0, looks = 0]() mutable {
    still = m_panelManager.isOpen() || m_panelManager.isPanelTransitionActive() ? 0 : still + 1;
    // A panel that was opened meanwhile stays: what was asked for comes now or it comes as a surprise.
    if (still < kStill && ++looks < kMostLooks) {
      return;
    }
    const auto run = std::move(what);
    m_afterStatsCard.stop();
    run();
  });
}

void Application::toggleGameTools() {
  if (m_gameView.isActive()) {
    m_gameView.hide();
    return;
  }
  if (!m_gameView.show()) {
    m_panelManager.togglePanel("stats");
  }
}

void Application::openActivityWindow(const std::string& rowKey, bool userInput, std::string activationToken) {
  if (!activationToken.empty()) {
    m_activityWindow.open(rowKey, activationToken);
    return;
  }
  m_panelManager.openWindowFromInput(userInput, m_activityWindow.isOpen(), [this, rowKey](std::string token) {
    m_activityWindow.open(rowKey, token);
  });
}

void Application::openNoticeTarget(
    FileManager1& files, const NoticeTarget& target, const std::string& activationToken, bool userInput
) {
  const auto there = [](const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
  };
  const auto gone = [this] { m_toastOverlay.showProblem(i18n::tr("notifications.internal.target-gone")); };
  const auto appGone = [this] { m_toastOverlay.showProblem(i18n::tr("notifications.internal.target-app-gone")); };
  std::visit(
      Overloaded{
          [&](const NoticeTarget::File& file) {
            if (there(file.path)) {
              (void)net::openFile(file.path, activationToken);
            } else {
              gone();
            }
          },
          [&](const NoticeTarget::InFolder& items) {
            std::vector<std::string> present;
            std::ranges::copy_if(items.paths, std::back_inserter(present), there);
            if (present.empty()) {
              gone();
            } else {
              files.showItems(present, activationToken);
            }
          },
          [&](const NoticeTarget::SettingsPage& settings) {
            m_panelManager.openSettingsWindow(settings.page, userInput, activationToken);
          },
          [&](const NoticeTarget::App& app) {
            if (!app_open::open(&m_compositorPlatform, app.desktopId, activationToken)) {
              appGone();
            }
          },
          [&](const NoticeTarget::AppAction& app) {
            if (!app_open::action(app.desktopId, app.action, app.arguments, activationToken)) {
              appGone();
            }
          },
          [&](const NoticeTarget::Activity& activity) {
            openActivityWindow(activity.row, userInput, activationToken);
          },
          [&](const NoticeTarget::NotificationPanel&) {
            m_panelManager.openPanel("notification-center", PanelOpenRequest{});
          },
          [&](const NoticeTarget::Link& link) { (void)net::openInBrowser(link.url, activationToken); },
          [](const NoticeTarget::Nothing&) {},
      },
      target.kind()
  );
}

void Application::initPanelManagerAndPanels() {
  // Panel manager must be before bar so widgets can access PanelManager::instance()
  m_panelManager.initialize(m_compositorPlatform, &m_configService, &m_renderContext);
  m_panelManager.setOpenSettingsWindowCallback([this](std::string context, std::string token) {
    m_settingsWindow.open(std::move(context), token);
  });
  m_panelManager.setSettingsWindowOpenProbe([this] { return m_settingsWindow.isOpen(); });
  m_wayland.setSettingsShortcutCallback([this] { return m_settingsWindow.shortcutSurface(); });
  m_wayland.setActivityShortcutCallback([this] { return m_activityWindow.shortcutSurface(); });
  m_panelManager.setCloseSettingsWindowCallback([this] { m_settingsWindow.close(); });
  m_panelManager.setToggleSettingsWindowCallback([this](std::string context, wl_output* output, std::string token) {
    if (output == nullptr) {
      output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
    }
    m_settingsWindow.toggle(std::move(context), output, token);
  });
  m_panelManager.setCloseDesktopWidgetsEditorCallback([this] {
    if (m_desktopWidgetsController.isEditing()) {
      m_desktopWidgetsController.exitEdit();
    }
  });
  m_settingsWindow.setOpenWallpaperPanel([this] {
    m_panelManager.openWindowFromInput(true, m_wallpaperAppWindow.isOpen(), [this](std::string token) {
      m_wallpaperAppWindow.open(token);
    });
  });
  m_settingsWindow.setCalendarService(&m_calendarService);
  m_calendarService.setCredentialChangeCallback([this] {
    m_settingsWindow.onExternalOptionsChanged();
    m_secretServiceWatch.consumerChanged();
  });
  m_settingsWindow.setClipboardService(&m_clipboardService);
  m_settingsWindow.setNotificationManager(&m_notificationManager);
  m_clipboardService.setPersistenceChangeCallback([this] { m_settingsWindow.onExternalOptionsChanged(); });
  m_settingsWindow.setResetEncryptedStorage([this] {
    m_clipboardService.clearEncryptedPersistenceForRecovery([this](bool clipboardCleared) {
      m_calendarService.clearEncryptedCacheForRecovery([this, clipboardCleared](bool calendarCleared) {
        const bool notificationsCleared = m_notificationManager.clearEncryptedHistoryForRecovery();
        if (!clipboardCleared || !calendarCleared || !notificationsCleared) {
          m_settingsWindow.showTransientStatus(i18n::tr("settings.storage-recovery.error-delete"), true);
          m_settingsWindow.onExternalOptionsChanged();
          return;
        }
        m_storageKeyProvider.resetAfterEncryptedDataCleared([this](bool success) {
          m_settingsWindow.showTransientStatus(
              i18n::tr(success ? "settings.storage-recovery.success" : "settings.storage-recovery.error-key"), !success
          );
          m_settingsWindow.onExternalOptionsChanged();
        });
      });
    });
  });
  m_panelManager.registerPanel("clipboard", [this] {
    auto clipboardPanel = std::make_unique<ClipboardPanel>(&m_clipboardService, &m_configService, &m_asyncTextureCache);
    clipboardPanel->setShowInFilesCallback(
        [this, fileManager = std::make_shared<FileManager1>(m_bus.get())](const std::filesystem::path& path) {
          m_panelManager.requestActivationToken("clipboard", [fileManager, path](const std::string& token) {
            fileManager->showItem(path, token);
          });
        }
    );
    clipboardPanel->setActivateCallback([this](const ClipboardEntry& entry) {
      const ClipboardAutoPasteMode mode = m_configService.config().shell.clipboardAutoPaste;
      if (mode == ClipboardAutoPasteMode::Off) {
        m_panelManager.close();
        return;
      }
      // Auto-paste injects a keystroke into whatever holds keyboard focus. The animated close keeps
      // the panel surface (and its keyboard focus) alive for the duration of the reveal animation, so
      // the keys would land on the closing panel instead of the target window. Close without animation
      // so focus returns to the toplevel before we paste, mirroring the launcher's app-launch close.
      m_panelManager.closePanel(false);
      const bool isImage = entry.isImage();
      m_clipboardAutoPasteTimer.stop();
      m_clipboardAutoPasteTimer.start(std::chrono::milliseconds(150), [this, isImage] {
        DeferredCall::callLaterIfAlive(m_alive, [this, isImage] {
          const ClipboardAutoPasteMode activeMode = m_configService.config().shell.clipboardAutoPaste;
          (void)clipboard_paste::pasteEntry(isImage, activeMode, m_virtualKeyboardService);
        });
      });
    });
    return clipboardPanel;
  });
  auto shelfPanel = std::make_unique<shelf::ShelfPanel>(
      m_wayland, m_configService, m_renderContext,
      shelf::DockHooks{
          .setShelf = [this](shelf::Store* store, std::function<void()> changed) {
            m_dock.setShelf(store, std::move(changed));
          },
          .shelfChanged = [this] { m_dock.shelfChanged(); },
          .visibleOn = [this](wl_output* output) { return m_dock.visibleOn(output); },
      },
      m_toastOverlay, m_thumbnailService, m_bus.get(),
      [this] { return screenshotSettings(m_configService.config()).directory; }
  );
  m_shelf = shelfPanel.get();
  m_panelManager.registerPanel("shelf", std::move(shelfPanel));
  m_panelManager.registerPanel("quick-capture", [this] {
    return std::make_unique<QuickCapturePanel>(m_notesModule->service(), m_configService);
  });
  // The Spotlight launcher owns clipboard history as a mode (DESIGN.md "Launcher media modes").
  if (launcherSettings(m_configService.config()).layout == LauncherLayout::Full) {
    m_panelManager.setPanelAlias("clipboard", "launcher", "mode:Clipboard");
  }
  syncClipboardService();
  m_panelManager.setPanelAlias("session", "control-center", "session");
  m_panelManager.registerPanel("display-mode", [this] { return std::make_unique<DisplayModePanel>(m_wayland); });
  m_panelManager.registerPanel("test", [] { return std::make_unique<TestPanel>(); });
  m_panelManager.registerPanel("live", [this] {
    auto livePanel = std::make_unique<LivePanel>(
        LiveFaces::Services{
            .activities = &m_liveActivities,
            .left = &m_leftBehind,
            .mpris = mpris(),
            .weather = &m_weatherService,
            .calendar = &m_calendarService,
            .notifications = &m_notificationManager,
            .clipboard = &m_clipboardService,
        },
        m_configService, m_compositorPlatform
    );
    m_livePanel = livePanel.get();
    return livePanel;
  });
  m_panelManager.registerPanel("phone", [this] { return std::make_unique<PhonePanel>(m_linkService.get()); });
  const ControlCenterServices controlCenterServices{
      .notifications = &m_notificationManager,
      .audio = pipewire(),
      .easyEffects = m_easyEffectsService.get(),
      .mpris = mpris(),
      .config = &m_configService,
      .httpClient = &m_httpClient,
      .weather = &m_weatherService,
      .spectrum = m_pipewireSpectrum.get(),
      .upower = upower(),
      .powerProfiles = powerProfiles(),
      .network = network(),
      .hotspot = m_hotspot.get(),
      .link = m_linkService.get(),
      .quickShare = m_quickShareService.get(),
      .screenRecorder = m_screenRecorder.get(),
      .modem = m_modemManagerService.get(),
      .networkSecrets = networkSecretAgent(),
      .bluetooth = bluetooth(),
      .bluetoothAgent = bluetoothAgent(),
      .brightness = brightness(),
      .sysmon = m_systemMonitor.get(),
      .screenTime = &m_screenTimeModule->service(),
      .nightLight = &m_nightLightModule->service(),
      .theme = &m_themeService,
      .idleInhibitor = &m_idleInhibitor,
      .rotationLock = &m_rotationLock,
      .dependencies = &m_dependencyService,
      .platform = &m_compositorPlatform,
      .ipc = &m_ipcService,
      .wallpaper = &m_wallpaper,
      .calendar = &m_calendarService,
      .scriptApi = &m_scriptApi,
      .fileWatcher = &m_fileWatcher,
      .clipboard = &m_clipboardService,
      .accounts = m_accountsService.get(),
      .thumbnails = &m_thumbnailService,
      .sessionGuard = &m_sessionGuard,
      .people = m_peopleService.get(),
      .switchUser = [this](const std::string& login, const std::string& name) { switchUser(login, name); },
      .requestFirmwareReboot = [this] { m_sessionActionRunner.requestFirmwareReboot(true); },
      .softwareUpdates = [this] { return softwareUpdateService(); },
      .showToast = [this](std::string text) { m_toastOverlay.show(std::move(text)); },
  };
  m_desktopShortcuts = controlCenterServices.shortcutServices();
  // A plugin's button refreshes only while its panel is open, and the desktop has none.
  m_desktopShortcuts.scriptApi = nullptr;
  auto controlCenterPanel = std::make_unique<ControlCenterPanel>(controlCenterServices);
  ControlCenterPanel* controlCenterPanelPtr = controlCenterPanel.get();
  m_panelManager.registerPanel("control-center", std::move(controlCenterPanel));
  {
    auto launcherPanel = createLauncher(&m_configService, m_accountsService.get(), &m_asyncTextureCache);
    const ActivationTokenRequest launcherActivation = launcherActivationOf(m_panelManager);
    auto apps = std::make_unique<AppProvider>(
        &m_configService, &m_compositorPlatform, launcherSurfaceOf(m_panelManager)
    );
    AppProvider* const appProvider = apps.get();
    launcherPanel->addProvider(std::move(apps));
    launcherPanel->addProvider(std::make_unique<WallpaperProvider>(&m_configService, &m_wayland, [this] {
      const ThemeMode mode = wallpaper::effectiveThemeMode(
          shellThemeMode(m_configService.config().theme), m_themeService.isLightMode()
      );
      return wallpaper::resolveGlobalWallpaperDirectory(m_configService.config().wallpaper, mode);
    }));
    launcherPanel->addProvider(std::make_unique<WindowProvider>(&m_compositorPlatform));
    launcherPanel->addProvider(std::make_unique<MenuProvider>(
        [this](std::function<void()> onChanged) -> std::shared_ptr<AppMenuSource> {
          const auto address = focusedAppMenuAddress(m_compositorPlatform, m_appMenuRegistrar.get());
          if (appMenuKey(address, m_bus != nullptr).empty()) {
            return nullptr;
          }
          return openAppMenu(*address, m_compositorPlatform, m_bus.get(), std::move(onChanged));
        }
    ));
    launcherPanel->addProvider(
        std::make_unique<PanelProvider>(
            &m_panelManager,
            panelHooksOf(*controlCenterPanelPtr, m_configService, controlCenterServices.shortcutServices())
        )
    );
    launcherPanel->addProvider(std::make_unique<CommandProvider>(CommandProvider::Hooks{
        .run =
            [this](const std::string& action) {
              if (const auto command = settings::shellCommand(action)) {
                return !m_ipcService.execute(*command).starts_with("error");
              }
              return m_compositorPlatform.andromedaRuntime().requestAction(action);
            },
        .level = [this](std::string_view level) -> std::optional<CommandProvider::Level> {
          if (level == "brightness") {
            const auto* display = brightness() != nullptr
                ? brightness()->findByOutput(m_compositorPlatform.preferredInteractiveOutput()) : nullptr;
            return display != nullptr && display->controllable
                ? std::optional(CommandProvider::Level{.value = display->brightness * 100.0}) : std::nullopt;
          }
          const bool volume = level == "volume";
          const PipeWireService* audio = pipewire();
          const AudioNode* node = audio == nullptr ? nullptr
              : volume ? audio->defaultSink() : audio->defaultSource();
          if (node == nullptr) {
            return std::nullopt;
          }
          return CommandProvider::Level{
              .value = node->volume * 100.0, .max = std::round(maxAudioVolume(m_configService.config().audio) * 100.0F)
          };
        },
        .compositor = [this]() -> const SettingsControl* { return m_liveAppearance.settingsControl(); },
        .failed =
            [this](const std::string& title) {
              m_toastOverlay.showProblem(i18n::tr("launcher.commands.failed", "name", title));
            },
    }));
    auto settingsProvider = std::make_unique<SettingsProvider>(m_panelManager, m_configService, SettingsProvider::Hooks{
        .environment =
            [this] {
              auto environment = m_settingsWindow.buildRegistryEnvironment();
              // The window knows the compositor's settings only while it is open.
              const SettingsControl* compositor = m_liveAppearance.settingsControl();
              if (environment.compositorSettings == nullptr && compositor != nullptr && compositor->ready()) {
                environment.compositorSettings = compositor;
              }
              return environment;
            },
        .write =
            [this](settings::SettingWrite write) {
              const auto compositorWrites = settings::takeCompositorWrites(write, m_configService);
              bool changed = false;
              if ((!write.values.empty() || !write.clears.empty() || !write.stashes.empty())
                  && !m_configService.mutateOverrides(write.values, write.clears, &changed, write.stashes)) {
                return false;
              }
              SettingsControl* compositor = m_liveAppearance.settingsControl();
              if (compositorWrites.empty()) {
                return true;
              }
              if (compositor == nullptr || !compositor->ready()) {
                return false;
              }
              settings::commitCompositorWrites(*compositor, m_configService, compositorWrites);
              return true;
            },
        .failed =
            [this](const std::string& title) {
              m_toastOverlay.showProblem(i18n::tr("launcher.actions.setting-failed", "name", title));
            },
    });
    m_settingsProvider = settingsProvider.get();
    launcherPanel->addProvider(std::move(settingsProvider));
    launcherPanel->addProvider(
        std::make_unique<SessionProvider>(&m_configService, sessionHooksOf(m_sessionActionRunner))
    );
    if (m_peopleService != nullptr) {
      launcherPanel->addProvider(std::make_unique<PeopleProvider>(
          [this] {
            std::vector<PeopleProvider::Person> people;
            for (const AuthPerson& person : authPeople(m_peopleService.get())) {
              people.push_back({
                  .login = person.login,
                  .name = person.name,
                  .picture = person.picture,
                  .initial = personInitial(person.name),
                  .color = personColorHex(person.login),
                  .loggedIn = person.loggedIn,
              });
            }
            return people;
          },
          [this](const std::string& login, const std::string& name) { switchUser(login, name); }
      ));
    }
    launcherPanel->addProvider(
        std::make_unique<WebSearchProvider>(launcherActivation, &m_compositorPlatform, &m_clipboardService)
    );
    launcherPanel->addProvider(std::make_unique<QuicklinkProvider>(
        &m_configService, launcherActivation, &m_compositorPlatform, &m_clipboardService
    ));
    const auto openPath = [this](const std::filesystem::path& path) {
      m_panelManager.requestActivationToken("launcher", [path = path.string()](const std::string& token) {
        (void)net::openFile(path, token);
      });
    };
    launcherPanel->addProvider(std::make_unique<ScriptProvider>(
        std::filesystem::path(FileUtils::configDir()) / "scripts",
        ScriptProvider::Hooks{
            .run =
                [](std::vector<std::string> argv, std::function<void(ScriptProvider::Finished)> done) {
                  constexpr std::size_t kMaxOutput = 1024UL * 1024;
                  return process::runAsync(
                      argv,
                      process::RunCallbacks{.onExit =
                                                [done = std::move(done)](const process::RunResult& result) {
                                                  DeferredCall::callLater([done, end = ScriptProvider::Finished{
                                                                                     .exitCode = result.exitCode,
                                                                                     .out = result.out,
                                                                                     .err = result.err}] { done(end); });
                                                }},
                      process::RunOptions{.maxOutputBytes = kMaxOutput}
                  );
                },
            .notify =
                [](const std::string& title, const std::string& body, bool failed) {
                  if (failed) {
                    notify::error(i18n::tr("launcher.scripts.title"), title, body, NoticeTarget::Nothing{});
                  } else {
                    notify::info(i18n::tr("launcher.scripts.title"), title, body, NoticeTarget::Nothing{});
                  }
                },
            .copy = [this](const std::string& text) { (void)m_clipboardService.copyText(text); },
            .open = openPath,
        }
    ));
    const auto trashPath = [this](const std::filesystem::path& path) {
      const std::string name = path.filename().string();
      DesktopFileOps* ops = m_desktopIcons.fileOps();
      const bool started = ops != nullptr && ops->trash({path}, [this, name](bool done) {
        if (!done) {
          return; // the job's own error is shown by setOnError
        }
        m_toastOverlay.show(i18n::tr("launcher.actions.trashed", "name", name), [this] {
          if (DesktopFileOps* undo = m_desktopIcons.fileOps(); undo != nullptr) {
            (void)undo->undo();
          }
        });
      });
      if (!started) {
        m_toastOverlay.showProblem(i18n::tr("launcher.actions.trash-failed", "name", name));
      }
    };
    launcherPanel->addProvider(std::make_unique<SnippetProvider>(
        std::filesystem::path(FileUtils::configDir()) / "snippets",
        SnippetProvider::Hooks{
            .copy =
                [this](const std::string& text, bool secret) {
                  return secret ? m_clipboardService.copySecretText(text) : m_clipboardService.copyText(text);
                },
            .clipboard = [this] { return m_clipboardService.clipboardText(); },
            .clock =
                [this] {
                  return launcher::SnippetValues{
                      .date = formatLocaleDate(),
                      .time = formatLocalTime(m_configService.config().shell.timeFormat.c_str()),
                      .clipboard = std::nullopt,
                  };
                },
            .open = openPath,
            .trash = trashPath,
            .saved =
                [this](const std::string& name, bool ok) {
                  const char* said = ok ? "launcher.snippets.saved" : "launcher.snippets.not-saved";
                  m_toastOverlay.show(i18n::tr(said, "name", name));
                },
        }
    ));
    launcherPanel->addProvider(std::make_unique<FocusProvider>(&m_notificationManager));
    launcherPanel->addProvider(std::make_unique<TimerProvider>(m_countdownService, m_configService));
    launcherPanel->addProvider(std::make_unique<MathProvider>(&m_clipboardService, m_calculator));
    launcherPanel->addProvider(std::make_unique<EmojiProvider>(&m_clipboardService, &m_configService));
    auto clipboard = std::make_unique<ClipboardProvider>(&m_clipboardService, m_bus.get(), launcherActivation);
    m_clipboardProvider = clipboard.get();
    m_clipboardProvider->warmThumbnails();
    launcherPanel->addProvider(std::move(clipboard));
    launcherPanel->addProvider(std::make_unique<StickerProvider>(&m_httpClient, &m_clipboardService));
    launcherPanel->addProvider(std::make_unique<SymbolProvider>(&m_clipboardService));
    if (m_bus != nullptr) {
      // Any entry with the app's id, also one from a package: then the app is here.
      const auto entryOf = [](const std::string& id) -> const DesktopEntry* {
        return StoreProvider::entryOf(windowDesktopEntries(), id);
      };
      const std::vector<std::string> answer{"shell", "launcher", "providers", "store", "global"};
      auto store = std::make_unique<StoreProvider>(
          std::make_unique<StoreBusService>(*m_bus),
          StoreProvider::Hooks{
              .allowed = [this]() -> std::optional<bool> {
                const auto& providers = launcherSettings(m_configService.config()).providers;
                const auto it = std::ranges::find(providers, "store", &LauncherProviderConfig::name);
                return it != providers.end() ? it->global : std::nullopt;
              },
              .allow = [this, answer](bool yes) { (void)m_configService.setOverride(answer, yes); },
              .starts = [](const std::string& text) {
                return std::ranges::any_of(desktopEntries(), [&text](const DesktopEntry& e) {
                  return StoreProvider::startsWord(StringUtils::foldForSearch(e.name), text);
                });
              },
              .installed = [entryOf](const std::string& id) { return entryOf(id) != nullptr; },
              .named = [](const std::string& name) { return std::ranges::contains(desktopEntries(), name, &DesktopEntry::name); },
              .open =
                  [entryOf, appProvider](const std::string& id) {
                    if (const DesktopEntry* entry = entryOf(id); entry != nullptr) {
                      appProvider->launchEntry(*entry, nullptr);
                    }
                  },
              .hasWindow = [entryOf] { return entryOf("dev.andromeda.AppStore") != nullptr; },
              .show =
                  [entryOf, appProvider](const std::string& id) {
                    if (const DesktopEntry* store = entryOf("dev.andromeda.AppStore"); store != nullptr) {
                      // Activate carries no address: the command line does, and hands it to a store that runs already.
                      DesktopEntry page = *store;
                      page.dbusActivatable = false;
                      page.exec = "andromeda-app-store appstream:" + id;
                      appProvider->launchEntry(page, nullptr);
                    }
                  },
              .ended =
                  [](const StoreApp& app, const std::string& reason) {
                    if (reason.empty()) {
                      notify::info(
                          i18n::tr("launcher.providers.store.title"), i18n::tr("launcher.store.done-title", "name", app.name),
                          i18n::tr("launcher.store.done-body"), NoticeTarget::App{app.id}, StoreProvider::iconOf(app)
                      );
                    } else {
                      notify::error(
                          i18n::tr("launcher.providers.store.title"),
                          i18n::tr("launcher.store.failed-title", "name", app.name), StoreProvider::failureText(reason),
                          NoticeTarget::App{"dev.andromeda.AppStore"}
                      );
                    }
                  },
              .progress = [this] { syncLiveActivity(); },
          }
      );
      m_storeProvider = store.get();
      launcherPanel->addProvider(std::move(store));
    }
    auto files = std::make_unique<FilesProvider>(&m_clipboardService, m_bus.get(), launcherActivation);
    m_filesProvider = files.get();
    files->setHooks({
        .trash = trashPath,
        .phones =
            [this] {
              std::vector<std::pair<std::string, std::string>> phones;
              if (m_linkService != nullptr) {
                for (const LinkDevice& device : m_linkService->devices()) {
                  if (device.connected) {
                    phones.emplace_back(device.id, device.name);
                  }
                }
              }
              return phones;
            },
        .send =
            [this](const std::string& device, const std::filesystem::path& path) {
              if (m_linkService != nullptr) {
                (void)m_linkService->sendFiles(device, {path.string()});
              }
            },
    });
    launcherPanel->addProvider(std::move(files));
    launcherPanel->setCopiedActivationCallback([this](bool isImage) {
      constexpr ClipboardAutoPasteMode mode = ClipboardAutoPasteMode::Auto;
      m_launcherAutoPasteTimer.stop();
      m_launcherAutoPasteTimer.start(std::chrono::milliseconds(150), [this, isImage] {
        DeferredCall::callLaterIfAlive(m_alive, [this, isImage] {
          (void)clipboard_paste::pasteEntry(isImage, mode, m_virtualKeyboardService);
        });
      });
    });
    launcherPanel->setThumbnails(m_thumbnailService);
    launcherPanel->setCompositorKeys([this]() -> SettingsControl* {
      SettingsControl* compositor = m_liveAppearance.settingsControl();
      return compositor != nullptr && compositor->ready() ? compositor : nullptr;
    });
    launcherPanel->setAddToDesktopCallback([this](const std::filesystem::path& entry) {
      m_desktopIcons.addShortcut(entry);
    });
    launcherPanel->setWindowCounter([this](const std::string& entryPath) {
      std::size_t windows = 0;
      for (const auto& run : app_identity::resolveRunningApps(m_compositorPlatform.runningAppIds(), windowDesktopEntries())) {
        if (run.entry.path == entryPath) {
          windows += m_compositorPlatform.windowsForApp(run.runningLower, run.runningLower).size();
        }
      }
      return windows;
    });
    launcherPanel->setQuitAppCallback([this](const std::string& entryPath, bool force) {
      for (const auto& run : app_identity::resolveRunningApps(m_compositorPlatform.runningAppIds(), windowDesktopEntries())) {
        if (run.entry.path != entryPath) {
          continue;
        }
        for (const ToplevelInfo& window : m_compositorPlatform.windowsForApp(run.runningLower, run.runningLower)) {
          if (!force) {
            m_compositorPlatform.closeToplevelInfo(window);
          } else if (window.exactIdentity) {
            (void)m_compositorPlatform.commandWindow(window.identifier, CompositorPlatform::WindowCommand::Kill);
          }
        }
      }
    });
    launcherPanel->setOnAppLaunchCallback([this] {
      if (!overviewCloseOnLaunchEnabled(m_configService)) {
        return;
      }
      (void)m_compositorPlatform.closeOverview();
    });
    m_launcherPanel = launcherPanel.get();
    m_panelManager.registerPanel("launcher", std::move(launcherPanel));
  }
  m_panelManager.registerPanel("notification-center", [this] {
    return std::make_unique<NotificationCenterPanel>(
        &m_notificationManager, &m_compositorPlatform, &m_configService, &m_clipboardService
    );
  });
  // Keep keybinds saved before the shortcut used the registered panel id.
  m_panelManager.setPanelAlias("notifications", "notification-center", {});
  m_panelManager.registerPanel("calendar", [this] {
    return std::make_unique<CalendarPanel>(
        &m_configService, &m_calendarService, &m_compositorPlatform, &m_countdownService
    );
  });
  m_panelManager.registerPanel("timer", [this] {
    return std::make_unique<TimerPanel>(m_configService, m_countdownService, &m_calendarService);
  });
  if (compositors::isAndromeda()) {
    m_games = std::make_unique<compositors::andromeda::AndromedaGames>(
        m_compositorPlatform.andromedaRuntime(),
        compositors::andromeda::AndromedaGames::Limits{
            .load = [this](const std::string& appId) -> std::optional<std::string> {
              return game_tools::keptLimit(m_configService.stateStringArray("games", "frame_limits").value_or({}), appId);
            },
            .save =
                [this](const std::string& appId, const std::string& limit) {
                  (void)m_configService.setStateStringArray(
                      "games", "frame_limits",
                      game_tools::keepLimit(m_configService.stateStringArray("games", "frame_limits").value_or({}), appId, limit)
                  );
                },
            .usual = [this]() -> std::optional<std::string> {
              auto usual = m_configService.stateString("games", "usual_limit");
              return usual && !usual->empty() ? usual : std::nullopt;
            },
            .played =
                [this](const compositors::andromeda::AndromedaGames::Game& game) {
                  const auto before = m_configService.stateStringArray("games", "played").value_or({});
                  if (auto now = game_tools::keepPlayed(before, game.appId, game.title); now != before) {
                    (void)m_configService.setStateStringArray("games", "played", now);
                  }
                },
        }
    );
    m_settingsWindow.setGameLimitsChanged([this] { m_games->applyLimits(); });
    m_settingsWindow.setGameLimitHeld([this]() -> std::optional<std::pair<std::string, double>> {
      if (auto held = m_games->held()) {
        return std::pair{std::move(held->title), held->limit};
      }
      return std::nullopt;
    });
    (void)m_games->listen([this] {
      if (m_panelManager.isOpenPanel("stats")) {
        m_panelManager.requestUpdateOnly();
      }
      m_gameView.onGamesChanged();
    });
  }
  const GamePart::Hooks gameHooks{
      .games = m_games.get(),
      .audio = pipewire(),
      .screenshot =
          [this] {
            afterStatsCard([this] {
              m_screenshotService.captureFullscreen(ScreenshotService::outputOptionsFromConfig(m_configService.config()));
            });
          },
      .record =
          [this] {
            afterStatsCard([this] {
              if (m_screenRecorder != nullptr) {
                (void)m_screenRecorder->toggle(); // it says itself what went wrong
              }
            });
          },
      .recording = [this] { return m_screenRecorder != nullptr && m_screenRecorder->active(); },
      .closeWindow =
          [this](const std::string& id) {
            m_panelManager.closePanelById("stats");
            m_gameView.closeSoon();
            (void)m_compositorPlatform.commandWindow(id, CompositorPlatform::WindowCommand::Close);
          },
  };
  if (m_games != nullptr) {
    m_gameView.initialize(
        {.wayland = &m_wayland, .renderContext = &m_renderContext, .config = &m_configService, .platform = &m_compositorPlatform,
         .monitor = m_systemMonitor.get()},
        gameHooks
    );
  }
  m_panelManager.registerPanel("stats", [this, gameHooks] {
  auto statsPanel = std::make_unique<StatsPanel>(
      m_systemMonitor.get(),
      StatsPanel::Hooks{
          .watchApps =
              [this](bool on) {
                if (ActivityMonitor* monitor = ensureActivityMonitor(); monitor != nullptr) {
                  on ? monitor->retain() : monitor->release();
                }
              },
          .busiest =
              [this]() {
                std::vector<StatsPanel::App> apps;
                if (m_activityMonitor != nullptr) {
                  for (const ActivityRow* row : stats_card::mostMemory(m_activityMonitor->activity().rows(), 3)) {
                    const RowIdentity identity = identityFor(*row);
                    apps.push_back(
                        {.name = identity.name, .icon = identity.icon, .cpuPercent = row->cpuPercent, .memoryBytes = row->memoryBytes}
                    );
                  }
                }
                return apps;
              },
          .profiles = [this] { return powerProfiles(); },
          .batteryDraw = [this]() -> std::optional<double> {
            const UPowerService* service = upower();
            if (service == nullptr || !service->state().onBattery) {
              return std::nullopt;
            }
            return control_center::batteryReading(service->state(), false).watts;
          },
          .openActivity = [this] { openActivityWindow({}, true); },
      },
      gameHooks
  );
  m_statsPanel = statsPanel.get();
  return statsPanel;
  });
  m_configService.addReloadCallback(
      // The launcher's providers answer the open query from any setting.
      [this](const ConfigChangeSet&) { return m_launcherPanel != nullptr && m_panelManager.isOpenPanel("launcher"); },
      [this] { m_launcherPanel->syncUsageOrderingState(); }, "launcher-usage"
  );
  m_settingsWindow.setResetLauncherUsage([this] {
    if (m_launcherPanel != nullptr) {
      m_launcherPanel->clearUsage();
    }
    notify::info(
        kShellNotificationAppName, i18n::tr("notifications.internal.launcher-usage-reset"),
        i18n::tr("notifications.internal.launcher-usage-reset-success"), NoticeTarget::Nothing{}
    );
  });
  m_settingsWindow.setOpenScreenTime([this] {
    m_panelManager.openPanel(
        "control-center",
        PanelOpenRequest{
            .output = m_compositorPlatform.preferredInteractiveOutput(), .context = "detail-screen-time"
        }
    );
  });
  m_settingsWindow.setLocationProvider([this] { return &m_locationService; });
  m_locationService.addChangeCallback([this] { m_settingsWindow.onLocationChanged(); });
  m_settingsWindow.setResetScreenTime([this] {
    m_screenTimeModule->service().clearAll();
    notify::info(
        kShellNotificationAppName, i18n::tr("notifications.internal.screen-time-reset"),
        i18n::tr("notifications.internal.screen-time-reset-success"), NoticeTarget::Nothing{}
    );
  });
  reloadPluginLauncherProviders();
  reloadDmenuProviders();
  reloadPluginPanels();
  reloadPluginLayers();
  m_configService.addReloadCallback(
      // A plugin draws from any setting.
      [this](const ConfigChangeSet&) { return m_pluginLayerHost.hasInstances(); },
      [this] { m_pluginLayerHost.onConfigReload(); }, "plugin-layers"
  );
  m_compositorPlatform.setOverviewChangeCallback([this] {
    m_bar.refresh();
    m_bar.scheduleHidingUpdate();
    m_dock.scheduleSmartAutoHideReevaluation();
  });
  m_shellFocus = std::make_unique<ShellFocus>(
      m_wayland,
      ShellFocus::Hooks{
          .locked = [this] { return m_lockScreen.isActive(); },
          .panelOpen = [this] { return m_panelManager.isOpen(); },
          .closePanel = [this] { m_panelManager.closePanel(false); },
          .output = [this] { return m_compositorPlatform.preferredInteractiveOutput(); },
      }
  );
  m_shellFocus->setSurfaces(shell_focus::Area::Bar, &m_bar);
  m_shellFocus->setSurfaces(shell_focus::Area::Dock, &m_dock);
  m_shellFocus->setSurfaces(shell_focus::Area::Banner, &m_liveActivity);
  m_bar.setRowsChangedCallback([this] { m_shellFocus->rowsChanged(); });
  m_dock.setRowsChangedCallback([this] { m_shellFocus->rowsChanged(); });
  m_liveActivity.setRowsChangedCallback([this] { m_shellFocus->rowsChanged(); });
  m_panelManager.setPanelOpenedCallback([this] {
    syncLiveActivity(); // the card and the island take turns with a ringing call
    m_shellFocus->panelOpened();
    m_launcherAutoPasteTimer.stop(); // the copied text was for the window, not for the field that opens over it
    if (m_panelManager.isAttachedOpen()) {
      m_bar.revealAutoHideForAttachedPanel(
          m_panelManager.attachedPanelOutput(), m_panelManager.attachedSourceBarName()
      );
    }
    // Open-panel lenses on bar cells.
    m_bar.refresh();
    // proto openNC: the history takes the island's banners, so none covers the column.
    if (m_panelManager.activePanelId() == "notification-center") {
      m_liveActivity.clearBanners();
    }
    m_liveActivity.syncOpenCard(); // a banner the panel lies on waits until it closes
  });
  m_panelManager.setPanelResizedCallback([this] {
    if (m_liveActivity.showsBanner()) {
      m_liveActivity.syncOpenCard(); // the card may reach the banner now, or leave it
    }
  });
  m_panelManager.setPanelClosedCallback([this] {
    m_liveActivity.syncOpenCard();
    syncLiveActivity(); // the card and the island take turns with a ringing call
    m_bar.rearmTooltipForHoveredWidget();
    m_bar.updateHiding();
    // Widgets that stay visible while their panel is open re-evaluate on the next update.
    m_bar.refresh();
    m_shellFocus->panelClosed();
    // Deferred: the panel that took this one's place is open by then.
    DeferredCall::callLaterIfAlive(m_alive, [this] { returnSetupWizard(); });
  });
  m_panelManager.setWindowPanel("wallpaper", [this](bool toggle, wl_output* output, std::string token) {
    if (!toggle) {
      m_wallpaperAppWindow.open(token);
      return;
    }
    if (output == nullptr) {
      output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
    }
    m_wallpaperAppWindow.toggle(output, token, m_panelManager.isOpen());
  }, [this] { m_wallpaperAppWindow.close(); }, [this] { return m_wallpaperAppWindow.isOpen(); });
  m_panelManager.registerPanel("tray-drawer", [this] {
    return std::make_unique<TrayDrawerPanel>(m_trayService.get(), &m_configService);
  });
  m_panelManager.registerPanel("polkit", [this] {
    auto polkitPanel = std::make_unique<PolkitPanel>(
        &m_configService, [this] { return m_polkitAgent.get(); }, &m_askpassBroker,
        [this] { return m_authDialog.mode(); }, [this](AuthDialogEvent event) { handleAuthDialog(event); }
    );
    m_polkitPanel = polkitPanel.get();
    return polkitPanel;
  });
  m_panelManager.registerPanel(VpnPromptPanel::kPanelId, [this] {
    auto vpnPromptPanel = std::make_unique<VpnPromptPanel>(
        [this] { return networkSecretAgent(); },
        [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { syncVpnPrompt(); }); }
    );
    m_vpnPromptPanel = vpnPromptPanel.get();
    return vpnPromptPanel;
  });
  m_setupKeep = std::make_unique<setup::KeepPrompt>(m_dirWatcher, setup::KeepPrompt::Host{
      .open = [this] { m_panelManager.openPanel("setup-keep", PanelOpenRequest{}); },
      .close = [this] { m_panelManager.closePanelById("setup-keep"); },
      .refresh = [this] { m_panelManager.refreshPanel("setup-keep"); },
      .isOpen = [this] { return m_panelManager.isOpenPanel("setup-keep"); },
      .kept =
          [this](setup::StepList steps) {
            m_setupSteps->kept(std::move(steps));
            m_settingsWindow.onSetupAnswered(true);
          },
      .settled =
          [this](bool kept) {
            m_setupSteps->reread();
            m_settingsWindow.onSetupAnswered(kept);
          },
      .title = setup::keepTitle,
      .text = setup::keepText,
      .error = setup::errorText,
  });
  m_panelManager.registerPanel("setup-keep", [this] { return m_setupKeep->makePanel(); }, PanelHosting::Persistent);
  initSafeMode();
  m_panelManager.registerPanel("setup-wizard", [this] {
    auto setupWizard = std::make_unique<SetupWizardPanel>(
        &m_configService, &m_wayland, m_linkService.get(), m_systemBus.get(),
        [this] { return softwareUpdateService(); }
    );
    // Both are made later in initUi, before anything can open a panel.
    setupWizard->setSetupFolder(*m_setupFolder);
    setupWizard->setSetupSteps(*m_setupSteps);
    m_setupWizard = setupWizard.get();
    return setupWizard;
  });
  m_settingsWindow.setOnClosed([this] {
    if (m_setupWizard != nullptr) {
      m_setupWizard->onSettingsGone();
    }
  });
#ifdef ANDROMEDA_GROWTH_TEST
  registerGrowthFeatures(m_panelManager, m_configService);
#endif

  if (SetupWizardPanel::isFirstRun(m_configService)) {
    DeferredCall::callLater([] { PanelManager::instance().togglePanel("setup-wizard"); });
  }
}

// Dual boot: once per user, offer the Windows speaker tuning while only our basic tuning plays.
void Application::offerWindowsSpeakerTuning() {
  if (m_configService.stateBool("sound", "windows_tuning_offered").value_or(false)) {
    return;
  }
  const NoticeCode use = [this](std::uint32_t, const std::string&) {
    m_speakerTuning.importWindows([this](bool ok, const std::string& err) {
      m_notificationManager.addInternal(
          {.appName = i18n::tr("settings.sound.speaker-sound"),
           .summary = i18n::tr(ok ? "notifications.internal.speaker-tuning-done" : settings::speakerImportErrorKey(err)),
           .target = NoticeTarget::SettingsPage{"sound"}}
      );
    });
  };
  m_speakerTuning.read([this, use](const std::optional<settings::SpeakerStatus>& status) {
    if (!status || !status->speakers || !status->windows || !status->basic()) {
      return;
    }
    (void)m_configService.setStateBool("sound", "windows_tuning_offered", true);
    const std::uint32_t id = m_notificationManager.addInternal(
        {.appName = i18n::tr("settings.sound.speaker-sound"),
         .summary = i18n::tr("notifications.internal.speaker-tuning-title"),
         .body = i18n::tr("notifications.internal.speaker-tuning-body"),
         .target = NoticeTarget::SettingsPage{"sound"},
         .buttons = {
             {"use", i18n::tr("settings.sound.use-tuning"), use},
             {"later", i18n::tr("notifications.internal.speaker-tuning-later"),
              NoticeCode([](std::uint32_t, const std::string&) {})},
         },
         .timeout = 0,
         .persistInHistory = true}
    );
    kLog.info("offered the Windows speaker tuning (notification #{})", id);
  });
}

void Application::initNotificationAndOsd() {
  auto applyNotificationFilterConfig = [this] {
    m_notificationManager.setFilters(notificationSettings(m_configService.config()).filters);
  };
  auto applyHistoryRetention = [this] {
    m_notificationManager.setHistoryRetentionHours(
        notificationSettings(m_configService.config()).historyRetentionHours
    );
  };
  auto applyDismissedHistory = [this] {
    m_notificationManager.setKeepDismissedInHistory(
        notificationSettings(m_configService.config()).keepDismissedInHistory
    );
  };
  const auto readsNotification = [](const ConfigChangeSet& change) { return change.changed<NotificationSettings>(); };
  applyDismissedHistory();
  m_configService.addReloadCallback(readsNotification, applyDismissedHistory, "notification-dismissed");
  auto applyFocusTriggerConfig = [this] {
    m_notificationManager.configureFocuses(
        focus::focusesFromConfig(notificationSettings(m_configService.config()).focusFilters)
    );
    m_focusTriggers = focus::triggersFromConfig(notificationSettings(m_configService.config()).focusTriggers);
    scheduleFocusUpdate();
  };
  applyFocusTriggerConfig();
  m_configService.addReloadCallback(readsNotification, applyFocusTriggerConfig, "notification-focus");
  applyHistoryRetention();
  m_configService.addReloadCallback(readsNotification, applyHistoryRetention, "notification-retention");
  applyNotificationFilterConfig();
  m_configService.addReloadCallback(readsNotification, applyNotificationFilterConfig, "notification-filters");
  m_configService.setNotices({
      .show =
          [this](ConfigNotice notice) {
            return m_notificationManager.addInternal(
                {.appName = kShellNotificationAppName,
                 .summary = std::move(notice.title),
                 .body = std::move(notice.body),
                 .target = notice.file.empty() ? NoticeTarget(NoticeTarget::Nothing{})
                                               : NoticeTarget(NoticeTarget::File{std::move(notice.file)}),
                 .urgency = notice.critical ? Urgency::Critical : Urgency::Normal,
                 .timeout = notice.critical ? 0 : kDefaultNotificationTimeout}
            );
          },
      .close = [this](std::uint32_t id) { (void)m_notificationManager.close(id); },
  });
  m_notificationManager.setSoundPlayer(m_soundPlayer.get());

  // session/andromeda-shell.service writes this marker when the previous run failed.
  if (const std::string runtime = xdg::runtimeDir(); !runtime.empty()) {
    std::error_code ec;
    if (std::filesystem::remove(std::filesystem::path(runtime) / "andromeda-shell-crashed", ec)
        && !safe_mode::active()) {
      m_notificationManager.addInternal(
          {.appName = kShellNotificationAppName,
           .summary = i18n::tr("notifications.internal.shell-restarted"),
           .body = i18n::tr("notifications.internal.shell-restarted-body"),
           .target = NoticeTarget::SettingsPage{"problems"}}
      );
    }
  }

  TooltipManager::instance().initialize(
      m_wayland, [this] { return m_configService.config().accessibility.uiScale; }, &m_renderContext
  );
  m_osdOverlay.initialize(&m_configService);
  m_toastOverlay.initialize(m_wayland, m_compositorPlatform, &m_configService, &m_renderContext);
  m_hoverClickPanel =
      std::make_unique<HoverClickPanel>(m_compositorPlatform, m_wayland, m_configService, m_renderContext);
  m_configService.addReloadCallback(
      // Its size and text; the compositor turns it on, and it follows its output while on.
      [this](const ConfigChangeSet& change) {
        return change.accessibility || change.shell || m_wayland.hoverClick().enabled;
      },
      [this] { m_hoverClickPanel->sync(); }, "hover-click-panel"
  );
  m_wayland.setHoverClickCallback([this] { m_hoverClickPanel->sync(); });
  m_recordingInterface.initialize(m_wayland, m_compositorPlatform, &m_configService, &m_renderContext);
  if (m_screenRecorder != nullptr) {
    m_recordingInterface.attach(*m_screenRecorder);
  }
  m_largeText = std::make_unique<LargeText>(m_wayland, m_configService, m_renderContext, m_accessibilityBus);
  m_wayland.setLargeTextCallbacks(
      [this](const ShellWaylandConnection::LargeTextRequest& request) { m_largeText->show(request); },
      [this] { m_largeText->end(); }
  );
  if (m_shelf) m_shelf->start(m_dirWatcher);
  m_liveActivity.initialize(m_wayland, &m_configService, &m_renderContext);
  m_liveActivity.setClipboard(&m_clipboardService);
  m_liveActivity.setVisibilityCallback([this](wl_output* output, bool visible) { m_bar.setCenterIslandHidden(output, visible); });
  m_liveActivity.setSpaceProvider([this](wl_output* output) { return m_bar.centerIslandSpace(output); });
  m_liveActivity.setCoverCallback([this](wl_output* output, bool covered) { m_bar.setCenterCovered(output, covered); });
  m_liveActivity.setClockWidthCallback([this](wl_output* output, float width) { m_bar.setClockWidth(output, width); });
  m_liveActivity.setTransitionPredicate([this](wl_output* output) { return m_bar.isTransitioning(output); });
  m_liveActivity.setRestSources(
      [this] { return pipewire(); }, [this] { return mpris(); }, &m_notificationManager,
      [this](wl_output* output, std::string_view context, std::optional<LiveActivityIsland::SheetSource> source) {
        if (context == "notification-center" || context == "calendar") {
          PanelOpenRequest request{.output = output};
          if (source.has_value()) {
            request.sourceOutputRect = source->outputRect;
          }
          m_panelManager.togglePanel(std::string(context), request);
          return;
        }
        PanelOpenRequest request{.output = output, .context = context};
        if (source.has_value()) {
          // A lane island: the sheet grows out of the pill and keeps its top edge.
          request.anchorX = source->anchorX;
          request.anchorY = source->anchorY;
          request.hasAnchorPosition = true;
          request.sourceSurface = source->surface;
          request.sourceRect = source->rect;
        }
        m_panelManager.togglePanel("control-center", request);
      }
  );
  m_liveActivity.setOpenPlayer([this](const std::string& busName, const std::string& desktopEntry) {
    if (MprisService* service = mpris(); service != nullptr) {
      media_player_open::openPlayer(
          *service, &m_compositorPlatform, busName, desktopEntry, media_player_open::Launch::Allowed
      );
    }
  });
  m_liveActivity.setOpenApp([this](const std::string& app) { return app_open::open(&m_compositorPlatform, app); });
  m_liveActivity.setHoverGate([this] { return !m_panelManager.isOpen(); });
  m_liveActivity.setExtraSources(&m_httpClient, [this] { return m_pipewireSpectrum.get(); }, &m_calendarService);
  m_liveActivity.setPrivacyActions({
      .remoteViewers =
          [this] {
            std::vector<island_privacy::Viewer> viewers;
            if (m_linkService != nullptr) {
              for (auto& [id, name] : m_linkService->remoteControlDevices()) {
                viewers.push_back({.deviceId = std::move(id), .name = std::move(name)});
              }
            }
            return viewers;
          },
      .stopRemote =
          [this](const std::string& deviceId) {
            if (m_linkService != nullptr) {
              m_linkService->stopRemoteControl(deviceId);
            }
          },
      .recording = [this] { return m_screenRecorder != nullptr && m_screenRecorder->active(); },
      .stopRecording =
          [this] {
            if (m_screenRecorder != nullptr && m_screenRecorder->active()) {
              (void)m_screenRecorder->toggle();
            }
          },
  });
  (void)m_calendarService.addChangeCallback(m_liveActivity.refresher());
  (void)m_calendarService.addChangeCallback([this] { m_bar.refresh(); });
  m_osdOverlay.setIsland(
      [this](const OsdContent& content) { return m_liveActivity.showOsd(content); },
      [this] { return m_liveActivity.osdVisible(); }
  );
  m_bar.setCenterIslandSpaceCallback(m_liveActivity.refresher());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.shell
            || change.accessibility
            || change.controlCenter
            || change.weather
            || change.calendar
            || change.audio
            || change.changed<BarSettings>()
            || change.changed<BarWidgets>()
            || change.changed<NotificationSettings>();
      },
      m_liveActivity.refresher(), "live-activity"
  );
  m_islandUnreadToken = m_notificationManager.addUnreadCountCallback(m_liveActivity.refresher());
  m_windowSwitcher.initialize(m_wayland, &m_renderContext, m_compositorPlatform, &m_configService);
  m_configService.addReloadCallback(
      // An open switcher draws any setting.
      [this](const ConfigChangeSet&) { return m_windowSwitcher.isActive(); },
      [this] { m_windowSwitcher.onConfigReload(); }, "window-switcher"
  );
  m_powerOverlay.initialize(m_wayland, &m_renderContext, &m_configService, &m_ipcService, &m_compositorPlatform);
  m_powerOverlay.setWaitingCallback([this] { syncLiveActivity(); });
  // The last session ended with "Reopen windows when you log back in": open its apps again, once.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    const std::vector<std::string> running = m_wayland.runningAppIds();
    for (const std::string& appId : PowerOverlay::takeReopenApps()) {
      if (std::ranges::contains(running, appId)) {
        continue;
      }
      if (const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries()); entry.has_value()) {
        (void)desktop_entry_launch::launchEntry(*entry);
      }
    }
  });
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.osd; }, [this] { m_osdOverlay.onConfigReload(); }, "osd"
  );
  m_scriptApi.setShowOsdHook(
      [this](const std::string& icon, const std::string& value, std::optional<double> progress, bool inactive) {
        m_osdOverlay.show(customOsdContent(icon, value, progress, inactive));
      }
  );
  m_idleGraceOverlay.initialize(m_wayland, &m_renderContext);
  m_screenFlash.initialize(m_wayland, &m_renderContext);
  m_pluginIdleWatches.initialize(m_wayland);
  m_wayland.setIdleCapabilitiesReadyCallback([this] {
    m_idleManager.reload(idleSettings(m_configService.config()));
    m_pluginIdleWatches.onCapabilitiesReady();
  });
  m_idleManager.initialize(
      m_wayland,
      [this](
          const std::string& behaviorName, std::chrono::milliseconds fadeIn, bool willLockSession,
          std::function<void()> onFadeComplete
      ) {
        (void)behaviorName;
        (void)willLockSession;
        const auto request = m_idleGraceOverlayShow.begin();
        // Snapshot before the overlay fades in. A lock behavior can join an
        // already-active grace period after this callback has run.
        if (m_configService.isLockScreenEnabled()) {
          m_lockScreen.primeDesktopCaptures();
        }
        DeferredCall::callLaterIfAlive(m_alive, [this, request, fadeIn, done = std::move(onFadeComplete)] mutable {
          if (!m_idleGraceOverlayShow.current(request)) {
            return;
          }
          m_idleGraceOverlay.show(fadeIn, std::move(done));
        });
      },
      [this](bool userCancelled, bool willLockSession) {
        m_idleGraceOverlayShow.cancel();
        // Keep the overlay only when handing off to Noctalia's lock screen (avoids a flash).
        // External lockers never take ownership; deferred hide also races with suspend.
        const bool handoffToLockScreen = !userCancelled && willLockSession && m_configService.isLockScreenEnabled();
        if (!handoffToLockScreen) {
          m_idleGraceOverlay.hide();
          m_lockScreen.clearPrimedDesktopCaptures();
        }
      }
  );
  m_idleManager.setActionRunner(
      [this](const IdleBehavior& /*behavior*/, const IdleActionRequest& action) -> bool {
        return runIdleAction(action);
      }
  );
  m_idleManager.setLiveIdleChangeCallback([this] {
    if (m_idleManager.liveIdleSeconds() == 0) {
      m_sleepAfterTimers.reset();
      m_refusedSleep.drop();
      m_screenOnForAlarm = false;
      applyPresence(m_presenceWatch.activity());
    }
  });
  m_idleManager.reload(idleSettings(m_configService.config()));
  m_idleInhibitor.setLidKeepAwake(idleSettings(m_configService.config()).keepAwakeOnLid);
  syncPresenceSettings();
  m_screenSaverModule = m_services.add<ScreenSaverModule>(m_systemBus.get());
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  if (screenSaver() != nullptr) {
    screenSaver()->setChangeCallback([this](std::int64_t /*locks*/) { syncAppIdleInhibit(); });
    syncAppIdleInhibit();
  } else if (!m_screenSaverModule->startError().empty()) {
    kLog.warn("idle inhibit service disabled: {}", m_screenSaverModule->startError());
  }
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<IdleSettings>(); },
      [this] {
        m_idleManager.reload(idleSettings(m_configService.config()));
        m_idleInhibitor.setLidKeepAwake(idleSettings(m_configService.config()).keepAwakeOnLid);
      },
      "idle"
  );
  m_configService.addReloadCallback(
      // Locking on leave needs the lock screen.
      [](const ConfigChangeSet& change) { return change.changed<IdleSettings>() || change.lockscreen; },
      [this] { syncPresenceSettings(); }, "presence"
  );
  m_audioOsd.bindOverlay(m_osdOverlay);
  m_audioOsd.setSoundPlayer(m_soundPlayer.get());
  m_screenshotService.setSoundPlayer(m_soundPlayer.get());
  m_screenshotService.setLockedProbe([this] { return m_lockScreen.isActive(); });
  m_screenshotService.setPageScrollingChanged([this] { syncAppIdleInhibit(); });
  m_screenshotService.setRenderContext(&m_renderContext);
  // A bottom dock stands on what a bottom bar reserves.
  m_screenshotService.setBottomTakenProbe([this](wl_output* output) {
    return m_bar.bottomReserved(output) + m_dock.bottomReach(output);
  });
  m_screenshotService.setCornerTakenProbe([this](wl_output* output) {
    return capture::CornerTaken{
        .bottom = std::max(
            m_bar.bottomReserved(output) + m_dock.bottomReach(output),
            m_recordingInterface.bottomRightTaken(output)
        ),
        .right = m_bar.rightReserved(output) + m_dock.rightReach(output),
    };
  });
  m_brightnessOsd.bindOverlay(m_osdOverlay);
  if (BrightnessService* service = brightness(); service != nullptr) {
    m_brightnessOsd.primeFromService(*service);
  }
  m_keyboardBacklightOsd.bindOverlay(m_osdOverlay);
  if constexpr (kLockKeysEnabled) {
    m_lockKeysOsd.bindOverlay(m_osdOverlay);
    m_lockKeysOsd.primeFromService(m_lockKeysService);
  }
  m_keyboardLayoutOsd.bindOverlay(m_osdOverlay);
  m_keyboardLayoutOsd.prime(m_compositorPlatform);
  m_mediaOsd.bindOverlay(m_osdOverlay);
  m_privacyOsd.bindOverlay(m_osdOverlay);
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.shell; }, [this] { m_bar.refresh(); }, "bar-shell-settings"
  );
  // Here the banners are up: a run that ended while the shell was not running is told and seen.
  m_focusTimer.restore(m_configService.stateString("focus", "timer").value_or(""));
}

void Application::initBarDockAndLayout() {
  m_trayMenu.initialize(m_wayland, &m_configService, m_trayService.get(), &m_renderContext, [this] {
    auto options = tray::resolvedTrayOptions(m_configService).options;
    return TrayMenuSettings{.drawer = options.drawerMode, .pinned = std::move(options.pinnedItems)};
  });
  m_trayMenu.setClosedCallback([this] { m_bar.reevaluateAutoHideAfterPopup(); });
  m_windowMenu.initialize(m_compositorPlatform, &m_configService, &m_renderContext);
  if (m_bus != nullptr && compositors::isAndromeda()) {
    m_windowRules = std::make_unique<WindowRulesService>(*m_bus);
    m_windowMenu.setRules(m_windowRules.get());
    m_windowMenu.setOpenRule([this](const std::string& appId) { m_settingsWindow.open("window-rule:" + appId); });
    m_settingsWindow.setWindowRules(m_windowRules.get());
  }

  m_bar.initialize({
      .platform = m_compositorPlatform,
      .config = m_configService,
      .notifications = &m_notificationManager,
      .tray = m_trayService.get(),
      .audio = pipewire(),
      .easyEffects = m_easyEffectsService.get(),
      .upower = upower(),
      .sysmon = m_systemMonitor.get(),
      .games = m_games.get(),
      .powerProfiles = powerProfiles(),
      .network = network(),
      .modem = m_modemManagerService.get(),
      .idleInhibitor = &m_idleInhibitor,
      .mpris = mpris(),
      .audioSpectrum = m_pipewireSpectrum.get(),
      .httpClient = &m_httpClient,
      .weather = &m_weatherService,
      .calendar = &m_calendarService,
      .liveActivities = &m_liveActivities,
      .renderContext = &m_renderContext,
      .nightLight = &m_nightLightModule->service(),
      .theme = &m_themeService,
      .bluetooth = bluetooth(),
      .link = m_linkService.get(),
      .brightness = brightness(),
      .lockKeys = kLockKeysEnabled ? &m_lockKeysService : nullptr,
      .clipboard = &m_clipboardService,
      .fileWatcher = &m_fileWatcher,
      .screenshots = &m_screenshotService,
      .scriptApi = &m_scriptApi,
      .bus = m_bus.get(),
      .appMenuRegistrar = m_appMenuRegistrar.get(),
      .shelf = m_shelf != nullptr ? &m_shelf->store() : nullptr,
      .trash = &m_dock.trashAccess(),
      .left = &m_leftBehind,
  });
  m_dock.trashAccess().changed = [this] { m_bar.refresh(); };
  m_leftBehind.start(m_dirWatcher, m_notificationManager);
  if (m_shelf != nullptr) {
    m_shelf->setChangedCallback([this] { m_bar.refresh(); });
  }
  if (m_appMenuRegistrar != nullptr) {
    m_appMenuRegistrar->setChangedCallback([this] { m_bar.refresh(); });
  }
  m_wayland.setStickyModifiersCallback([this] { m_bar.syncStickyModifiers(); });
  m_idleInhibitor.setAnchorSurfacesProvider([this] { return m_bar.caffeineAnchorSurfaces(); });
  m_panelManager.setOpenWidgetSettingsCallback([this](std::string barName, std::string widgetName) {
    m_settingsWindow.openToBarWidget(std::move(barName), std::move(widgetName));
  });
  m_panelManager.setOpenPluginSettingsCallback([this](std::string pluginId) {
    return m_settingsWindow.openToPlugin(std::move(pluginId));
  });
  m_panelManager.setAttachedPanelGeometryCallback(
      [this](wl_output* output, std::string_view barName, std::optional<AttachedPanelGeometry> geometry) {
        m_bar.setAttachedPanelGeometry(output, barName, geometry);
      }
  );
  m_panelManager.setAttachedPanelStateCallback([this](wl_output* output, std::string_view barName, bool open) {
    m_bar.setAttachedPanelOpen(output, barName, open);
  });
  m_panelManager.setClickShieldExcludeRectsProvider([this](wl_output* output) {
    auto rects = m_bar.surfaceRectsForOutput(output);
    if (const auto keyboard = m_onScreenKeyboard.rectOn(output)) {
      rects.push_back(*keyboard);
    }
    return rects;
  });
  m_panelManager.setBelowKeyboardProvider([this] { return m_onScreenKeyboard.open(); });
  m_panelManager.setFocusGrabBarSurfacesProvider([this] {
    auto surfaces = m_bar.allBarSurfaces();
    const auto island = m_liveActivity.surfaces();
    surfaces.insert(surfaces.end(), island.begin(), island.end());
    const auto dock = m_dock.surfaces();
    surfaces.insert(surfaces.end(), dock.begin(), dock.end());
    if (wl_surface* keyboard = m_onScreenKeyboard.wlSurface()) {
      surfaces.push_back(keyboard);
    }
    return surfaces;
  });
  m_panelManager.setAttachedPanelAvailabilityCallback([this](wl_output* output, std::string_view barName) {
    return m_bar.canAttachPanelToBar(output, barName);
  });
  m_panelManager.setBarConfigProvider([this](wl_output* output, std::string_view barName) {
    return m_bar.configForBar(output, barName);
  });
  m_panelManager.setAttachedPanelBarSettledCallback([this](wl_output* output, std::string_view barName) {
    return m_bar.isAttachedPanelBarSettled(output, barName);
  });
  m_panelManager.setIslandSourceProvider([this](PanelOpenRequest& request, std::string_view panelId) {
    m_bar.fillIslandSource(request, panelId);
  });
  m_bar.setAutoHideSuppressionCallback([this](const BarInstance& instance) {
    if (m_trayMenu.isOpen()) {
      return true;
    }
    return m_panelManager.isAttachedOpen() && m_panelManager.attachedSourceBarName() == instance.barConfig.name;
  });
  // When config reloads, refresh any open panel: bar-driven attached decoration restyle and
  // shell-driven compositor blur.
  m_configService.addReloadCallback(
      // Panels beside the open one take their scale and background from these too.
      [this](const ConfigChangeSet& change) {
        return m_panelManager.isOpen()
            || change.shell
            || change.accessibility
            || change.theme
            || change.changed<BarSettings>()
            || change.changed<BarWidgets>()
            || change.changed<DockSettings>()
            || change.changed<PluginsConfig>()
            || change.changed<settings::PluginSettings>();
      },
      [this] { m_panelManager.onConfigReloaded(); }, "panels"
  );
  m_setupFolder = std::make_unique<setup::Folder>(m_dirWatcher, m_fileWatcher, m_notificationManager);
  m_setupFolder->start();
  m_settingsWindow.setSetupFolder(*m_setupFolder);
  // The settings files changed, also when no value did: an override was written, or an import, undo or restore swapped
  // the setup in use.
  m_configService.addReloadCallback(
      kEverySetting,
      [this] {
        m_settingsWindow.onConfigReloaded();
        m_setupKeep->sync();
        m_setupFolder->settingsChanged();
      },
      "settings-files"
  );
  m_setupSteps = std::make_unique<setup::Steps>(
      setup::Steps::Host{
          .updates = [this] { return softwareUpdateService(); },
          .bus = m_systemBus.get(),
          .logind = [this] { return m_logindService.get(); },
          .shown =
              [this] {
                return m_settingsWindow.showsSetupSteps()
                    || (m_setupWizard != nullptr && m_setupWizard->showsSetupSteps());
              },
          .changed =
              [this] {
                m_settingsWindow.onSetupStepsChanged();
                if (m_setupWizard != nullptr) {
                  m_setupWizard->onSetupStepsChanged();
                }
              },
          .copy = [this](const std::string& text) { (void)m_clipboardService.copyText(text); },
          .words = setup::stepsText,
      },
      m_notificationManager
  );
  m_settingsWindow.setSetupSteps(*m_setupSteps);
  m_setupSteps->start();
  DeferredCall::callLaterIfAlive(m_alive, [this] { m_setupKeep->sync(); });
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.shell; }, [this] { reloadDmenuProviders(); }, "dmenu-providers"
  );
  m_configService.addReloadCallback(
      // The corners sit on the layer of the bar in that place.
      [](const ConfigChangeSet& change) {
        return change.hotCorners || change.changed<BarSettings>() || change.changed<DockSettings>();
      },
      [this] { m_hotCorners.onConfigReload(); }, "hot-corners"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.onScreenKeyboard || change.accessibility || change.shell;
      },
      [this] { m_onScreenKeyboard.onConfigReload(); }, "on-screen-keyboard"
  );
  // Its button comes and goes with the setting.
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.onScreenKeyboard; }, [this] { m_bar.refresh(); },
      "keyboard-button"
  );

  m_layerPopupHosts.registerHost(
      [this](Surface* surface) { return m_lockscreenWidgetsController.popupParentContextForSurface(surface); }, {}, {},
      [this] { return m_lockscreenWidgetsController.fallbackPopupParentContext(); }
  );
  m_layerPopupHosts.registerHost(
      [this](Surface* surface) { return m_panelManager.popupParentContextForSurface(surface); },
      [this](Surface* surface) {
        m_panelManager.beginAttachedPopup(surface);
        m_panelManager.setDialogDim(surface, true);
      },
      [this](Surface* surface) {
        m_panelManager.setDialogDim(surface, false);
        m_panelManager.endAttachedPopup(surface);
      },
      [this] { return m_panelManager.fallbackPopupParentContext(); }
  );
  m_layerPopupHosts.registerHost(
      [this](Surface* surface) { return m_bar.popupParentContextForSurface(surface); },
      [this](Surface* surface) { m_bar.beginAttachedPopup(surface); },
      [this](Surface* surface) { m_bar.endAttachedPopup(surface); },
      [this] {
        return m_bar.preferredPopupParentContext(
            m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200))
        );
      }
  );
  m_layerPopupHosts.registerHost(
      [this](Surface* surface) { return m_settingsWindow.popupParentContextForSurface(surface); }, {}, {},
      [this] { return m_settingsWindow.fallbackPopupParentContext(); }
  );

  m_colorPickerDialogPopup.initialize(m_wayland, m_configService, m_renderContext, m_layerPopupHosts);

  m_glyphPickerDialogPopup.initialize(m_wayland, m_configService, m_renderContext, m_layerPopupHosts);

  m_fileDialogPopup.initialize(m_wayland, m_configService, m_renderContext, m_layerPopupHosts, m_thumbnailService);
  m_searchPickerDialogPopup.initialize(m_wayland, m_configService, m_renderContext, m_layerPopupHosts);
  SearchPickerDialog::setPopup(&m_searchPickerDialogPopup);
  m_settingsWindow.initializeDialogPresenter(
      m_colorPickerDialogPopup, m_glyphPickerDialogPopup, m_fileDialogPopup, m_thumbnailService
  );
  ColorPickerDialog::setPresenter(m_settingsWindow.colorPickerDialogPresenter());
  GlyphPickerDialog::setPresenter(m_settingsWindow.glyphPickerDialogPresenter());
  FileDialog::setPresenter(m_settingsWindow.fileDialogPresenter());
}

void Application::initWidgetControllersAndCallbacks() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  m_dock.initialize(m_compositorPlatform, &m_configService, &m_renderContext, &m_notificationManager);
  const DesktopWidgetScriptDeps desktopWidgetScriptDeps{
      .scriptApi = &m_scriptApi,
      .fileWatcher = &m_fileWatcher,
      .clipboard = &m_clipboardService,
      .configService = &m_configService,
  };
  const DesktopWidgetRuntimeServices desktopWidgetRuntime{
      .calendar = &m_calendarService,
      .platform = &m_compositorPlatform,
      .pipewire = pipewire(),
      .pipewireSpectrum = m_pipewireSpectrum.get(),
      .weather = &m_weatherService,
      .location = &m_locationService,
      .mpris = mpris(),
      .httpClient = &m_httpClient,
      .sysmon = m_systemMonitor.get(),
      .upower = upower(),
      .link = m_linkService.get(),
      .focusTimer = &m_focusTimer,
      .scriptDeps = desktopWidgetScriptDeps,
  };
  const DesktopWidgetServices lockscreenWidgetServices{
      .wayland = m_wayland,
      .config = &m_configService,
      .renderContext = &m_renderContext,
      .runtime = desktopWidgetRuntime,
      .textureCache = &m_sharedTextureCache,
  };
  DesktopWidgetRuntimeServices desktopRuntime = desktopWidgetRuntime;
  desktopRuntime.shortcuts = &m_desktopShortcuts;
  desktopRuntime.dirWatcher = &m_dirWatcher;
  const DesktopWidgetServices desktopWidgetServices{
      .wayland = m_wayland,
      .config = &m_configService,
      .renderContext = &m_renderContext,
      .runtime = desktopRuntime,
      .textureCache = &m_sharedTextureCache,
      .keys = &m_desktopWidgetKeys,
      .wallpaper = &m_wallpaper,
  };
  m_lockscreenWidgetsController.initialize({
      .widgets = lockscreenWidgetServices,
      .lockScreen = m_lockScreen,
      .bar = m_bar,
      .dock = m_dock,
      .desktopWidgets = &m_desktopWidgetsController,
  });
  m_desktopWidgetsController.initialize({
      .widgets = desktopWidgetServices,
      .closeLockEditor = [this] {
        if (m_lockscreenWidgetsController.isEditing()) {
          m_lockscreenWidgetsController.exitEdit();
        }
      },
  });
  m_desktopIcons.initialize(m_wayland, m_configService, m_renderContext, m_thumbnailService, m_bus.get());
  m_desktopIcons.setFileDropHandler(
      [this](wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths) {
        return m_desktopWidgetsController.dropFilesAt(output, x, y, paths);
      }
  );
  m_desktopIcons.setEditWidgetsHandler([this] { m_desktopWidgetsController.enterEdit(); });
  if (DesktopFileOps* ops = m_desktopIcons.fileOps(); ops != nullptr) {
    ops->setOnProgress([this] { syncLiveActivity(); });
    ops->setOnError([this](DesktopFileOps::Kind, const std::string& message) {
      m_notificationManager.addInternal(
          {.appName = i18n::tr("live-activity.files-app"),
           .summary = i18n::tr("live-activity.files-failed"),
           .body = message,
           .target = NoticeTarget::Nothing{}}
      );
    });
  }
  m_dock.setLiveActivities(&m_liveActivities);
  m_dock.setFileOps(m_desktopIcons.fileOps(), &m_desktopIcons.watcher());
  m_configService.addReloadCallback(
      // The icons keep clear of the bar and the dock.
      [](const ConfigChangeSet& change) {
        return change.desktopIcons
            || change.accessibility
            || change.shell
            || change.changed<BarSettings>()
            || change.changed<DockSettings>();
      },
      [this] { m_desktopIcons.sync(); }, "desktop-icons"
  );
  // A quick button on the desktop shows a setting (room light), or is off while its feature is off.
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.nightlight || change.weather || change.shell || change.changed<settings::PluginSettings>();
      },
      [this] { m_desktopWidgetsController.requestUpdate(); }, "desktop-quick-buttons"
  );
  m_desktopWidgetsController.setOnEnterEditCallback([this] { m_settingsWindow.closeForWidgetEditor(); });
  m_lockscreenWidgetsController.setOnEnterEditCallback([this] { m_settingsWindow.closeForWidgetEditor(); });
  // The editor is a full-screen preview on the overlay layer: the island must not draw over its top bar.
  m_lockscreenWidgetsController.setLockEditorOpenChangedCallback([this](bool open) {
    m_liveActivity.setUnderEditor(open);
  });
  initWallpaperDepth();
  const auto restoreSettingsAfterWidgetEditor = [this] {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (!m_desktopWidgetsController.isEditing() && !m_lockscreenWidgetsController.isEditing()) {
        m_settingsWindow.reopenAfterWidgetEditor();
      }
    });
  };
  m_desktopWidgetsController.setOnExitEditCallback(restoreSettingsAfterWidgetEditor);
  m_lockscreenWidgetsController.setOnExitEditCallback(restoreSettingsAfterWidgetEditor);
  m_poll.iconTheme.setChangeCallback([this] { onIconThemeChanged(); });

  const auto shellFontFamily = [this] {
    return system_font::resolveFamily(system_font::themeFamily(), m_systemFontFamily);
  };
  // Shared by the config reload and the system font watch, so both compare against the last applied values.
  auto syncShellFont = std::make_shared<std::function<void()>>(
      [this, shellFontFamily, lastShellFontFamily = shellFontFamily(),
       lastTextScale = m_configService.config().accessibility.textScale] mutable {
        const std::string newShellFontFamily = shellFontFamily();
        const float newTextScale = m_configService.config().accessibility.textScale;
        if (newShellFontFamily == lastShellFontFamily && newTextScale == lastTextScale) {
          return;
        }

        lastShellFontFamily = newShellFontFamily;
        lastTextScale = newTextScale;
        m_renderContext.setTextFontFamily(newShellFontFamily);
        m_renderContext.setTextScale(newTextScale);
        m_bar.reload();
        m_dock.requestLayout();
        m_desktopIcons.sync(); // its grid follows the height of a name
        m_desktopWidgetsController.requestLayout();
        m_lockscreenWidgetsController.requestLayout();
        m_panelManager.requestLayout();
        m_lockScreen.onFontChanged();
        ContextMenuPopup::relayoutOpen();
        m_settingsWindow.onFontChanged();
        m_colorPickerDialogPopup.requestLayout();
        m_glyphPickerDialogPopup.requestLayout();
        m_fileDialogPopup.requestLayout();
        m_searchPickerDialogPopup.requestLayout();
        m_greeterSync.scheduleAuto();
      }
  );
  m_configService.addReloadCallback(
      // The family comes from the theme's tokens, the text scale from accessibility.
      [](const ConfigChangeSet& change) { return change.theme || change.accessibility; },
      [syncShellFont] { (*syncShellFont)(); }, "shell-font-family"
  );
  for (const auto& file : system_font::watchFiles()) {
    m_fileWatcher.watch(
        file,
        [this, syncShellFont] {
          m_systemFontFamily = system_font::readFamily();
          (*syncShellFont)();
        },
        FileWatcher::WatchTrigger::WriteCompleted
    );
  }

  bool lastRtl = i18n::Service::instance().rtl();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(config.shell.lang); });
      },
      [this, lastRtl] mutable {
        const bool rtl = i18n::Service::instance().rtl();
        if (rtl == lastRtl) {
          return;
        }

        lastRtl = rtl;
        Style::setRtl(rtl);
        m_renderContext.setTextBaseDirection(rtl);
        m_bar.requestLayout();
        m_dock.requestLayout();
        m_desktopWidgetsController.requestLayout();
        m_lockscreenWidgetsController.requestLayout();
        m_panelManager.requestLayout();
        m_lockScreen.onFontChanged();
        ContextMenuPopup::relayoutOpen();
        m_settingsWindow.onFontChanged();
        m_colorPickerDialogPopup.requestLayout();
        m_glyphPickerDialogPopup.requestLayout();
        m_fileDialogPopup.requestLayout();
        m_searchPickerDialogPopup.requestLayout();
        m_greeterSync.scheduleAuto();
      },
      "shell-language-direction"
  );

  m_timeService.setTickCallback([this] {
    m_liveActivity.onTimeTick();
    m_wallpaper.onSecondTick();
    // The timer's own wake-up does not follow a clock that was moved.
    m_focusTimer.apply(focus_timer::Sync{});
    m_dock.onTimeTick();
    if (m_lockScreen.isActive()) {
      m_lockscreenWidgetsController.onSecondTick();
    } else {
      m_bar.onSecondTick();
      m_desktopWidgetsController.onSecondTick();
      m_lockscreenWidgetsController.onSecondTick();
    }
  });
  m_timeService.setPrecisionProvider([this] { return timePrecisionNeeded(); });
  m_timeService.setDeadlineProvider([this] { return m_wallpaper.nextAutomationDeadline(); });

  if (pipewire() != nullptr) {
    pipewire()->setChangeCallback([this, shouldRefreshControlCenter] {
      if (m_pipewireSpectrum != nullptr) {
        m_pipewireSpectrum->handleAudioStateChanged();
      }
      applyFocusTriggers();
      m_bar.refresh();
      m_liveActivity.refresh();
      m_settingsWindow.onAudioChanged();
      m_desktopWidgetsController.requestUpdate();
      if (shouldRefreshControlCenter()) {
        m_panelManager.refresh();
      }
      syncAppActivity();
      if (pipewire() != nullptr) {
        m_hdmiAudioSwitch.onAudioStateChanged(*pipewire(), m_configService.config().audio.autoSwitchHdmi);
        m_audioOsd.onAudioStateChanged(*pipewire());
        m_privacyOsd.onPrivacyStateChanged(*pipewire());
      }
    });
    // The first sync can already have completed while the service was created, before this callback existed.
    m_hdmiAudioSwitch.onAudioStateChanged(*pipewire(), m_configService.config().audio.autoSwitchHdmi);
    m_audioOsd.onAudioStateChanged(*pipewire());
    // Headphones out of the jack: the music stops instead of moving to the speakers (docs/system-health.md §12.2).
    pipewire()->setHeadphonesUnpluggedCallback([this] {
      if (mpris() != nullptr) {
        (void)mpris()->pauseActive();
      }
    });
    pipewire()->setVolumePreviewCallback([this](bool isInput, std::uint32_t id, float volume, bool muted) {
      if (isInput) {
        m_audioOsd.showInput(id, volume, muted);
      } else {
        m_audioOsd.showOutput(id, volume, muted);
      }
    });
  }
  if (m_easyEffectsService != nullptr) {
    m_easyEffectsService->setChangeCallback([this, shouldRefreshControlCenter] {
      m_settingsWindow.onExternalOptionsChanged();
      m_bar.refresh();
      if (shouldRefreshControlCenter()) {
        m_panelManager.refresh();
      }
    });
  }

  // Wire the corner surface owners here alongside the dock. Surface creation and
  // stacking order live entirely in reconcileOutputSurfaces(): the hot-corner
  // trigger zones are built after the bar and dock so they are never occluded by
  // shell chrome on their shared layer.
  m_hotCorners.initialize(m_wayland, &m_configService, &m_renderContext);
  m_onScreenKeyboard.initialize(
      m_wayland, m_configService, m_renderContext, m_virtualKeyboardService,
      {
          .output = [this] { return m_compositorPlatform.preferredInteractiveOutput(); },
          .dockHidden = [this](bool hidden) { hidden ? m_dock.suppressDisplay() : m_dock.unsuppressDisplay(); },
          .dockRoom = [this](wl_output* output) { return m_dock.reservedBottom(output); },
          .layouts = [] { return oskLayoutsFor(i18n::Service::instance().language()); },
          .emoji =
              [this] {
                m_panelManager.togglePanel(
                    "launcher",
                    PanelOpenRequest{.output = m_compositorPlatform.preferredInteractiveOutput(), .context = "/emo"}
                );
              },
          .surface =
              [this](wl_surface* surface, bool shown) {
                if (!shown) {
                  m_panelManager.unregisterPopupSurface(surface);
                } else if (m_panelManager.isOpen()) {
                  m_panelManager.registerPopupSurface(surface);
                }
              },
      }
  );
  m_wayland.setTextInputStateCallback([this](const ShellWaylandConnection::TextInputState& state) {
    // text-input-v3 content_purpose: 8 password, 9 pin.
    m_onScreenKeyboard.setPrivate(state.enabled && (state.purpose == 8 || state.purpose == 9));
    m_onScreenKeyboard.onTextField(state.enabled ? std::optional(state.purpose) : std::nullopt);
  });
  m_wayland.setTextInputTappedCallback([this] { m_onScreenKeyboard.onTextFieldTapped(); });
  m_liveAppearance.setOnExternalScheme([this](std::string_view scheme) {
    m_configService.adoptThemeMode(scheme == "light" ? ThemeMode::Light : ThemeMode::Dark);
  });
  m_configService.setThemeModeDecidedCallback([this](bool adopted) {
    m_liveAppearance.schemeDecided();
    if (!adopted) {
      m_themeService.onConfigReload(); // what it published while the choice waited did not count
    }
  });
  m_liveAppearance.setOnBatch([this](const SettingsControl& compositor) {
    if (m_bus != nullptr && m_largeText != nullptr) {
      m_largeText->setPointerSize(compositor.value("input.cursor.size"));
      m_largeText->setEnabled(m_bus->connection(), compositor.value("input.accessibility.large_text") == "true");
    }
    m_configService.seedScalesFromCompositor(
        [&compositor](std::string_view key) { return compositor.value(key); },
        [&compositor](std::string_view key) { return compositor.customized(key); }
    );
    m_configService.moveLegacyCompositorSettings(
        [&compositor](std::string_view key) { return compositor.value(key); }, compositor.lastFailure(),
        [this](const std::string& key, const std::string& value) { m_liveAppearance.set(key, value); }
    );
    m_configService.moveLegacyCompositorThemeKeys(
        [&compositor](std::string_view key) { return compositor.value(key); },
        [&compositor](std::string_view key) { return compositor.customized(key); },
        [this](const std::string& key, const std::string& value) { m_liveAppearance.set(key, value); },
        m_liveAppearance.paletteAccent()
    );
    if (m_settingsProvider != nullptr) {
      m_settingsProvider->onCompositorSettings(compositor.lastFailure());
    }
  });
  m_liveAppearance.initialize(m_wayland, [this](const LiveAppearance& appearance) {
    kLog.info(
        "live appearance: glass_tint={:.2f} glass_blur={:.2f} glass_lens={:.2f} window_glass_tint={:.2f} window_glass_blur={:.2f} reduce_transparency={} increase_contrast={} reduce_motion={} accent={}",
        appearance.glass.tint, appearance.glass.blur, appearance.glass.lens, appearance.glass.windowTint,
        appearance.glass.windowBlur, appearance.glass.reduceTransparency,
        appearance.increaseContrast, appearance.reduceMotion, appearance.accent
    );
    Style::setGlass(appearance.glass, appearance.blurEnabled);
    // Reduce Transparency turns the lock clock's depth off.
    syncWallpaperDepth();
    if (Style::windowButtonsLeft() != appearance.titleBarButtonsLeft
        || Style::windowButtonStyle() != appearance.titleBarStyle) {
      Style::setWindowButtonsLeft(appearance.titleBarButtonsLeft);
      Style::setWindowButtonStyle(appearance.titleBarStyle);
      m_settingsWindow.onWindowButtonsChanged();
    }
    MainLoop::setDeveloperDiagnostics(appearance.developerDiagnostics);
    applyLiveMotion(appearance);
    m_themeService.setLiveAppearance(appearance.accent, appearance.increaseContrast);
    if (m_settingsPortal != nullptr) {
      const Color accent = m_themeService.toolkitColors().accent;
      m_settingsPortal->setAccent(accent.r, accent.g, accent.b);
      m_settingsPortal->setHighContrast(appearance.increaseContrast);
      m_settingsPortal->setReducedMotion(appearance.reduceMotion);
      m_settingsPortal->setAnimationSpeed(appearance.animationEnabled ? appearance.animationSpeed : 0.0);
      m_settingsPortal->setGlass(appearance.glass, appearance.blurEnabled);
      m_settingsPortal->setButtonsLeft(appearance.titleBarButtonsLeft);
      m_settingsPortal->setButtonStyle(appearance.titleBarStyle);
      m_settingsPortal->publish();
    }
    syncToolkitTheme();
    // Bar and dock re-apply their material fills on this signal; the other glass surfaces re-read them on reload.
    paletteChanged().emit();
    m_panelManager.onConfigReloaded();
    m_osdOverlay.onConfigReload();
    m_settingsWindow.onGlassChanged();
    requestAllSurfacesRedraw();
  });
}

TimeService::Precision Application::timePrecisionNeeded() const {
  // Only a visible clock that renders seconds needs the finer boundary. The
  // bar, desktop, and lockscreen hosts each report only their live widgets.
  if (m_bar.wantsSecondTicks()
      || m_desktopWidgetsController.wantsSecondTicks()
      || m_lockscreenWidgetsController.wantsSecondTicks()) {
    return TimeService::Precision::Second;
  }
  // Minute is the idle floor: it settles minute-aligned clocks. Wallpaper
  // automation wakes through its own deadline instead.
  return TimeService::Precision::Minute;
}

void Application::syncBarUnseen() {
  m_bar.setUnseen(m_idleManager.sessionLocked() || m_compositorPlatform.allOutputsOff());
}

void Application::syncLockStreamPause() {
  const PowerProfilesService* profiles = powerProfiles();
  const bool powerSaver = profiles != nullptr && profiles->powerSaverActive();
  setLockClockPowerSaver(powerSaver);
  m_lockscreenWidgetsController.setStreamsPaused(powerSaver, m_compositorPlatform.outputPowerStates());
}

void Application::syncAppActivity() {
  std::map<std::uint32_t, std::uint32_t> activity;
  if (pipewire() != nullptr) {
    for (const std::uint32_t pid : pipewire()->state().audioPids) {
      activity[pid] |= DSK_SHELL_V1_APP_ACTIVITY_FLAG_AUDIO;
    }
  }
  for (const std::uint32_t pid : m_sleepInhibitorPids) {
    activity[pid] |= DSK_SHELL_V1_APP_ACTIVITY_FLAG_USER_WORK;
  }
  // A portal request names only its app id: its windows' pids lead the compositor to the app's scope.
  if (m_inhibitPortal != nullptr) {
    const std::vector<std::string> appIds = m_inhibitPortal->sleepInhibitorAppIds();
    for (const WindowProcess& window : appIds.empty() ? std::vector<WindowProcess>{} : m_compositorPlatform.windowPids()) {
      if (std::ranges::find(appIds, window.appId) != appIds.end()) {
        activity[static_cast<std::uint32_t>(window.pid)] |= DSK_SHELL_V1_APP_ACTIVITY_FLAG_USER_WORK;
      }
    }
  }
  if (m_trayService != nullptr) {
    for (const int pid : m_trayService->itemPids()) {
      activity[static_cast<std::uint32_t>(pid)] |= DSK_SHELL_V1_APP_ACTIVITY_FLAG_TRAY_ITEM;
    }
  }
  for (const auto& [pid, flags] : m_sentActivity) {
    if (!activity.contains(pid)) {
      m_wayland.sendAppActivity(pid, 0);
    }
  }
  for (const auto& [pid, flags] : activity) {
    if (const auto sent = m_sentActivity.find(pid); sent == m_sentActivity.end() || sent->second != flags) {
      m_wayland.sendAppActivity(pid, flags);
    }
  }
  m_sentActivity = std::move(activity);
}

void Application::refreshSleepInhibitors() {
  using Row = sdbus::Struct<std::string, std::string, std::string, std::string, std::uint32_t, std::uint32_t>;
  m_system1Login->callMethodAsync("ListInhibitors")
      .onInterface("org.andromeda.System1.Login")
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, const std::vector<Row>& rows) {
        if (error.has_value()) {
          kLog.warn("ListInhibitors failed: {}", error->getMessage());
          return;
        }
        std::vector<std::uint32_t> pids;
        for (const Row& row : rows) {
          const LogindInhibitor inhibitor{.what = std::get<0>(row), .mode = std::get<3>(row), .pid = std::get<5>(row)};
          if (powerActionBlocked({inhibitor}, "sleep", 0)) {
            pids.push_back(inhibitor.pid);
          }
        }
        if (pids != m_sleepInhibitorPids) {
          m_sleepInhibitorPids = std::move(pids);
          syncAppActivity();
        }
        if (const auto sleep = m_refusedSleep.onBlocked(!m_sleepInhibitorPids.empty());
            sleep.has_value() && m_idleManager.liveIdleSeconds() > 0) {
          kLog.info("nothing blocks the idle sleep any more, and nobody came");
          (void)runIdleAction(*sleep);
        }
      });
}

SoftwareUpdateService* Application::softwareUpdateService() {
  // Created on first use (Settings page, session action), so Update1 is not D-Bus activated at login.
  if (m_softwareUpdateService == nullptr && m_bus != nullptr) {
    try {
      m_softwareUpdateService = std::make_unique<SoftwareUpdateService>(*m_bus, m_systemBus.get());
      m_softwareUpdateService->setChangeCallback([this] {
        m_settingsWindow.onSoftwareUpdateChanged();
        m_sessionGuard.onUpdateChanged();
        if (m_setupWizard != nullptr) {
          m_setupWizard->onSoftwareUpdateChanged();
        }
        if (m_setupSteps != nullptr) {
          m_setupSteps->updatesChanged();
        }
      });
    } catch (const std::exception& e) {
      kLog.warn("software update client disabled: {}", e.what());
    }
  }
  return m_softwareUpdateService.get();
}

// One app idle inhibit: D-Bus ScreenSaver locks, portal idle requests and a page that scrolls by itself. The idle
// behaviors, plugin watches and the compositor (through a Wayland inhibitor) all follow it. While the session is locked
// it does not count, as the compositor ignores the apps' own Wayland inhibitors then; Caffeine still does.
void Application::syncAppIdleInhibit() {
  const std::int64_t locks = (screenSaver() != nullptr ? screenSaver()->inhibitLocks() : 0)
      + (m_inhibitPortal != nullptr ? m_inhibitPortal->idleInhibitorCount() : 0)
      + (m_screenshotService.pageScrolling() ? 1 : 0);
  m_idleManager.setScreenSaverInhibitLocks(locks);
  const bool inhibited = locks > 0 && !m_idleManager.sessionLocked();
  m_pluginIdleWatches.setScreenSaverInhibited(inhibited || m_idleInhibitor.enabled());
  m_idleInhibitor.setAppInhibited(inhibited);
}
