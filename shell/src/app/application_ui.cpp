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
#include "app/modules/polkit_module.h"
#include "app/modules/session_module.h"
#include "app/modules/wallpaper_depth_module.h"
#include "dbus/andromeda/people_service.h"
#include "app/modules/night_light_module.h"
#include "app/modules/notes_module.h"
#include "app/modules/screen_time_module.h"
#include "app/safe_mode.h"
#include "application.h"
#include "dbus/andromeda/software_update_service.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "application_internal.h"
#include "capture/screen_recorder.h"
#include "capture/screenshot_settings.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_detect.h"
#include "compositors/settings_control.h"
#include "compositors/settings_writes.h"
#include "compositors/shortcut_actions.h"
#include "calendar/calendar_settings.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_types.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "shell/panel/panel_settings.h"
#include "system/screen_time_settings.h"
#include "ui/shadow_style.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/shared_worker.h"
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
#include "dbus/power/power_profiles_service.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/tray/tray_service.h"
#include "dbus/udisks/udisks_service.h"
#include "dbus/upower/upower_service.h"
#include "render/animation/motion_service.h"
#include "system/location_settings.h"
#include "system/night_light_settings.h"
#include "system/weather_settings.h"
#include "debug/debug_service.h"
#include "dock/dock_settings.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "ipc/ipc_arg_parse.h"
#include "config/accessibility_settings.h"
#include "config/theme_settings.h"
#include "control_center/control_center_settings.h"
#include "lockscreen/lockscreen_settings.h"
#include "net/url_open.h"
#include "notification/notification_settings.h"
#include "notification/notifications.h"
#include "pipewire/audio_settings.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
#include "protocols/window_list.h"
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
#include "shell/bar/widgets/tray_settings.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/live_activity/left_behind.h"
#include "shell/lockscreen/lock_client.h"
#include "shell/lockscreen/lock_recovery.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/osd/osd_settings.h"
#include "shell/osk/osk_overlay.h"
#include "shell/osk/osk_settings.h"
#include "desktop_icons/desktop_icons_settings.h"
#include "shell/panel/plugin_panel.h"
#include "session/power_inhibitors.h"
#include "shell/session/session_ipc.h"
#include "shell/settings/settings_provider.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/notifications/open_sender.h"
#include "system/app_open.h"
#include "system/brightness_service.h"
#include "system/cache_limits.h"
#include "system/crash_report.h"
#include "system/day_night_schedule.h"
#include "system/desktop_entry_launch.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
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
#include "wallpaper/wallpaper_settings.h"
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
#include <limits>
#include <memory>
#include <malloc.h>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <sdbus-c++/sdbus-c++.h>

namespace {

  // The unit starts it again after two seconds at most (session/andromeda-lock.service), and it takes one to start.
  constexpr std::chrono::seconds kLockProcessReturn{6};

  // App ids of the windows open before the last compositor crash (written by the compositor, docs/resilience.md §5).
  std::vector<std::string> crashSessionAppIds() {
    const std::filesystem::path path = std::filesystem::path(xdg::stateHome()) / "andromeda/session-crash.json";
    std::vector<std::string> ids;
    for (const auto& window : andromeda::readWindowList(path)) {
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
  } else if (std::ranges::any_of(m_features, [&](const auto& feature) { return feature->key(focus, event); })) {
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
  initPanelManager();
  registerPanels();
  initPluginSurfaces();
  initShellFocus();
  initPanelCallbacks();
  initNotificationAndOsd();
  initBarDockAndLayout();
  initDockAndWidgetControllers();
  initTextAndLanguage();
  initClockTick();
  initAudioCallbacks();
  initHotCornersAndKeyboard();
  initLiveAppearance();
  m_polkitModule->setLocked(m_lockScreen.isActive());
  for (const auto& feature : m_features) {
    feature->start();
    if (m_lockScreen.isActive()) {
      feature->setLocked(true);
    }
  }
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
  m_renderContext.setTextScale(accessibilitySettings(m_configService.config()).textScale);
  Style::setRtl(i18n::Service::instance().rtl());
  m_renderContext.setTextBaseDirection(i18n::Service::instance().rtl());
  m_wallpaper.setSunTimes([this] {
    const auto place = locationService().resolvedLocation();
    return day_night_schedule::sunTimes(
        locationSettings(m_configService.config()), place ? std::optional(place->latitude) : std::nullopt,
        place ? std::optional(place->longitude) : std::nullopt
    );
  });
  m_wallpaper.initialize(m_wayland, &m_configService, &m_renderContext, &m_sharedTextureCache, &m_themeService);
  initSettingsWindow();
  m_notificationManager.setTargetOpener([this, files = std::make_shared<FileManager1>(m_bus.get())](
                                            const NoticeTarget& target, const std::string& token, bool userInput
                                        ) { openNoticeTarget(*files, target, token, userInput); });
}

void Application::initLockScreenAndSession() {
  m_lockScreen.initialize(
      m_wayland, &m_renderContext, &m_configService, &m_sharedTextureCache, m_systemBus.get(), &m_compositorPlatform
  );
  m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, mpris(), &weatherService(), &m_httpClient);
  m_lockScreen.setNoticeProvider([this] { return groupUnseenNotices(m_notificationManager.history()); });
  m_lockScreen.setTimers({
      .list = [this] { return countdownService().timers().sorted(); },
      .stop = [this](std::uint32_t id) { (void)countdownService().stop(id); },
      .addMinute = [this](std::uint32_t id) { (void)countdownService().add(id, std::chrono::minutes(1)); },
      .alarms = [this] { return lockAlarms(alarmService()); },
      .stopAlarm = [this](std::uint32_t id) { (void)alarmService().stop(id); },
      .snoozeAlarm = [this](std::uint32_t id) { (void)alarmService().snooze(id); },
  });
  const auto updateLock = [this] {
    if (m_lockScreen.isActive()) {
      m_lockScreen.requestUpdate();
    }
  };
  countdownService().addChangeCallback(updateLock);
  alarmService().addChangeCallback(updateLock);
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
            || change.changed<LockscreenConfig>()
            || change.changed<OnScreenKeyboardConfig>()
            || change.changed<LockscreenWidgetsConfig>()
            || change.changed([](const Config& config) {
                 return std::tie(localeSettings(config).timeFormat, localeSettings(config).lang);
               });
      },
      [this] {
        if (logind() != nullptr) {
          logind()->setSessionLockIntegrationEnabled(isLockScreenEnabled(m_configService.config()));
        }
        m_lockScreen.onConfigChanged();
        syncLockStreamPause();
        m_lockscreenWidgetsController.onLockStateChanged();
        m_greeterSync.onConfigReload();
        m_focusModule->syncLockScreenDoNotDisturb();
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
        idleManager().setSessionLocked(true);
        m_desktopWidgetsController.setSessionLocked(true);
        syncBarUnseen();
        syncAppIdleInhibit();
        m_panelManager.endClosingPanels();
        (void)m_onScreenKeyboard.setOpen(false);
        for (const auto& feature : m_features) {
          feature->setLocked(true);
        }
        m_idleModule->presenceLocked(true);
        m_polkitModule->setLocked(true);
        m_screenTimeModule->service().setPaused(ScreenTimeService::Locked, true);
        m_hooksModule->service().fire(HookKind::SessionLocked);
        m_focusModule->syncLockScreenDoNotDisturb();
        if (logind() != nullptr) {
          logind()->setSessionLockedHint(true);
        }
        if (screenSaver() != nullptr) {
          screenSaver()->emitActiveChanged(true);
        }
      },
      [this] {
        m_idleGraceOverlay.hide();
        m_lockscreenWidgetsController.onLockStateChanged();
        idleManager().setSessionLocked(false);
        m_desktopWidgetsController.setSessionLocked(false);
        syncBarUnseen();
        syncAppIdleInhibit();
        for (const auto& feature : m_features) {
          feature->setLocked(false);
        }
        m_idleModule->presenceLocked(false);
        m_polkitModule->setLocked(false);
        m_idleModule->sessionUnlocked();
        m_screenTimeModule->service().setPaused(ScreenTimeService::Locked, false);
        m_hooksModule->service().fire(HookKind::SessionUnlocked);
        m_focusModule->syncLockScreenDoNotDisturb();
        notifyFailedUnlocks(m_lockScreen.takeRejectedWhileLocked());
        for (const auto& feature : m_features) {
          feature->afterUnlock();
        }
        m_lockBeforeSleep.onLockEnded();
        requestAllSurfacesRedraw();
        // The bar skipped ticks while locked; refresh it now rather than at the next minute.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          m_timeService.forceTick();
          m_awayModule->showCameBack();
        });
        if (logind() != nullptr) {
          logind()->setSessionLockedHint(false);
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
    m_idleModule->presenceScreenOn(screenOn);
    m_idleModule->screensPowered(screenOn);
    if (m_andromedaShellService) {
      m_andromedaShellService->screenPowerChanged();
    }
    if (screenOn) {
      m_nightLightModule->service().onOutputsChanged();
    }
  });
  if (logind() != nullptr) {
    logind()->setSessionLockIntegrationEnabled(isLockScreenEnabled(m_configService.config()));
    logind()->setLockCallback([this] {
      if (!isLockScreenEnabled(m_configService.config())) {
        return;
      }
      if (!m_lockScreen.isLockHeldOrQueued()) {
        (void)m_lockScreen.lock();
      }
    });
    logind()->setUnlockCallback([this] {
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
    // The lock screen and the overlays take every event: a leave goes here first, so that the cursor comes back.
    if (event.type == PointerEvent::Type::Leave
        && std::ranges::any_of(m_agentDesktops, [&](const auto& window) { return window->onPointerEvent(event); })) {
      return;
    }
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
    if (m_powerOverlay.onPointerEvent(event)) {
      return;
    }
    if (m_windowSwitcher.onPointerEvent(event)) {
      return;
    }
    if (m_recordingInterface.onPointerEvent(event)) {
      return;
    }
    if (m_toastOverlay.onPointerEvent(event)
        || std::ranges::any_of(m_features, [&event](const auto& feature) { return feature->pointer(event); })) {
      return;
    }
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
    if (std::ranges::any_of(m_features, [&event](const auto& feature) { return feature->menuPointer(event); })) {
      return;
    }
    if (m_settingsWindow.onPointerEvent(event))
      return;
    if (m_activityWindow.onPointerEvent(event))
      return;
    if (std::ranges::any_of(m_agentDesktops, [&](const auto& window) { return window->onPointerEvent(event); })) {
      return;
    }
    if (m_liveActivity.onPointerEvent(event))
      return;
    if (m_bar.onPointerEvent(event))
      return;
    if (m_dock.onPointerEvent(event))
      return;
    if (m_panelManager.onPointerEvent(event))
      return;
    for (const auto& feature : m_features) {
      feature->cornerPointer(event);
    }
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
  m_wayland.setClipboardBlockedCallbacks(
      [this](std::uint32_t serial, const std::string& app) {
        const auto entry = app_identity::findDesktopEntry(app, windowDesktopEntries());
        m_compositorNotices.askClipboard(serial, entry.has_value() ? entry->name : app, [this, serial](bool allow) {
          m_wayland.answerClipboard(serial, allow);
        });
      },
      [this](std::uint32_t serial) { m_compositorNotices.endClipboard(serial); }
  );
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
          return change.changed<LockscreenConfig>() || change.changed<LockscreenWidgetsConfig>();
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
    for (const auto& window : m_agentDesktops) {
      window->onModifiers();
    }
  });
  m_wayland.setRawKeyCallback([this](wl_surface* surface, std::uint32_t key, bool pressed) {
    return std::ranges::any_of(m_agentDesktops, [&](const auto& window) {
      return window->onKey(surface, key, pressed);
    });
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

void Application::initPanelManager() {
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
}

void Application::offerShellServices() {
  m_shellServices.offer(m_accessibilityBus);
  m_shellServices.offer(m_activityWindow);
  m_shellServices.offer(m_askpassBroker);
  m_shellServices.offer(m_asyncTextureCache);
  m_shellServices.offer(m_bar);
  m_shellServices.offer(m_calculator);
  m_shellServices.offer(m_compositorPlatform);
  m_shellServices.offer(m_configService);
  m_shellServices.offer(m_dependencyService);
  m_shellServices.offer(m_desktopIcons);
  m_shellServices.offer(m_dirWatcher);
  m_shellServices.offer(m_dock);
  m_shellServices.offer(m_fileWatcher);
  m_shellServices.offer(m_httpClient);
  m_shellServices.offer(m_ipcService);
  m_shellServices.offer(m_liveActivities);
  m_shellServices.offer(m_liveActivity);
  m_shellServices.offer(m_liveAppearance);
  m_shellServices.offer(m_lockScreen);
  m_shellServices.offer(m_nightLightModule->service());
  m_shellServices.offer(m_notificationManager);
  m_shellServices.offer(m_osdOverlay);
  m_shellServices.offer(m_panelManager);
  m_shellServices.offer(*m_polkitModule);
  m_shellServices.offer(m_promptHost);
  m_shellServices.offer(m_renderContext);
  m_shellServices.offer(m_rotationLock);
  m_shellServices.offer(m_screenTimeModule->service());
  m_shellServices.offer(m_screenshotService);
  m_shellServices.offer(m_scriptApi);
  m_shellServices.offer(m_sessionActionRunner);
  m_shellServices.offer(m_settingsWindow);
  m_shellServices.offer(m_shellRestart);
  m_shellServices.offer(m_speakerTuning);
  m_shellServices.offer(m_themeService);
  m_shellServices.offer(m_thumbnailService);
  m_shellServices.offer(m_toastOverlay);
  m_shellServices.offer(m_userSwitch);
  m_shellServices.offer(m_virtualKeyboardService);
  m_shellServices.offer(m_wallpaper);
  m_shellServices.offer(m_wayland);
  m_shellServices.offer(m_windowSwitcher);
  m_shellServices.offer(calendarService());
  m_shellServices.offer(clipboardService());
  m_shellServices.offer(countdownService());
  m_shellServices.offer(idleInhibitor());
  m_shellServices.offer(m_notesModule->service());
  m_shellServices.offer(sessionGuard());
  m_shellServices.offer(weatherService());
  // The activity monitor and the update client are made when they are first asked for.
  m_shellServices.offer<ActivityMonitor>([this] { return ensureActivityMonitor(); });
  m_shellServices.offer<AccountsService>([this] { return m_accountsService.get(); });
  m_shellServices.offer<AppMenuRegistrar>([this] { return m_appMenuRegistrar.get(); });
  m_shellServices.offer<BluetoothAgent>([this] { return bluetoothAgent(); });
  m_shellServices.offer<BluetoothService>([this] { return bluetooth(); });
  m_shellServices.offer<BrightnessService>([this] { return brightness(); });
  m_shellServices.offer<EasyEffectsService>([this] { return m_easyEffectsService.get(); });
  m_shellServices.offer<INetworkService>([this] { return network(); });
  m_shellServices.offer<KeyboardBacklightService>([this] { return m_keyboardBacklightService.get(); });
  m_shellServices.offer<ModemManagerService>([this] { return m_modemManagerService.get(); });
  m_shellServices.offer<NetworkSecretAgent>([this] { return networkSecretAgent(); });
  m_shellServices.offer<NmHotspot>([this] { return m_hotspot.get(); });
  m_shellServices.offer<PeopleService>([this] { return people(); });
  m_shellServices.offer<PipeWireSpectrum>([this] { return m_pipewireSpectrum.get(); });
  m_shellServices.offer<QuickShareService>([this] { return m_quickShareService.get(); });
  m_shellServices.offer<LinkService>([this] { return m_linkService.get(); });
  m_shellServices.offer<LockKeysService>([this] { return kLockKeysEnabled ? &m_lockKeysService : nullptr; });
  m_shellServices.offer<LogindService>([this] { return logind(); });
  m_shellServices.offer<MprisService>([this] { return mpris(); });
  m_shellServices.offer<PipeWireService>([this] { return pipewire(); });
  m_shellServices.offer<PowerProfilesService>([this] { return powerProfiles(); });
  m_shellServices.offer<ScreenRecorder>([this] { return m_screenRecorder.get(); });
  m_shellServices.offer<SessionBus>([this] { return m_bus.get(); });
  m_shellServices.offer<SoftwareUpdateService>([this] { return softwareUpdateService(); });
  m_shellServices.offer<SoundPlayer>([this] { return m_soundPlayer.get(); });
  m_shellServices.offer<SystemBus>([this] { return m_systemBus.get(); });
  m_shellServices.offer<SystemMonitorService>([this] { return m_systemMonitor.get(); });
  m_shellServices.offer<UPowerService>([this] { return upower(); });
  m_shellServices.offer<TrayService>([this] { return m_trayService.get(); });
  m_shellServices.offer<WindowRulesService>([this] { return m_windowRules.get(); });
}

void Application::registerPanels() {
  offerShellServices();
  m_liveActivities.setRefresh([this] { syncLiveActivity(); });
  m_features = shell_features::makeAll(m_shellServices);
  if (const auto now = std::chrono::steady_clock::now(); now < m_brightnessHoldUntil) {
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(m_brightnessHoldUntil - now);
    for (const auto& feature : m_features) {
      feature->holdBrightnessDisplay(remaining);
    }
    m_brightnessHoldUntil = {};
  }
  for (const auto& feature : m_features) {
    feature->registerPanels(m_panelManager);
  }
  registerAgentPanels();
  startWaiting(*m_clipboardModule);
}

void Application::initPluginSurfaces() {
  reloadPluginPanels();
  reloadPluginLayers();
  m_configService.addReloadCallback(
      // A plugin draws from any setting.
      [this](const ConfigChangeSet&) { return m_pluginLayerHost.hasInstances(); },
      [this] { m_pluginLayerHost.onConfigReload(); }, "plugin-layers"
  );
}

void Application::initShellFocus() {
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
  m_bar.setPointerCallback([this](const shell::PointerOnBar& pointer) { m_dock.onBarPointer(pointer); });
  m_dock.setRowsChangedCallback([this] {
    m_shellFocus->rowsChanged();
    m_onScreenKeyboard.onDockChanged();
  });
  m_liveActivity.setRowsChangedCallback([this] { m_shellFocus->rowsChanged(); });
}

void Application::initPanelCallbacks() {
  m_panelManager.setPanelOpenedCallback([this] {
    syncLiveActivity(); // the card and the island take turns with a ringing call
    m_shellFocus->panelOpened();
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
    DeferredCall::callLaterIfAlive(m_alive, [this] { tellScreenFree(); });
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
  startWaiting(*m_focusModule);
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
      m_wayland, [this] { return accessibilitySettings(m_configService.config()).uiScale; }, &m_renderContext
  );
  m_osdOverlay.initialize(&m_configService);
  m_toastOverlay.initialize(m_wayland, m_compositorPlatform, &m_configService, &m_renderContext);
  m_recordingInterface.initialize(m_wayland, m_compositorPlatform, &m_configService, &m_renderContext);
  if (m_screenRecorder != nullptr) {
    m_recordingInterface.attach(*m_screenRecorder);
  }
  m_liveActivity.initialize(m_wayland, &m_configService, &m_renderContext);
  m_liveActivity.setClipboard(&clipboardService());
  m_liveActivity.setVisibilityCallback([this](wl_output* output, bool visible) { m_bar.setCenterIslandHidden(output, visible); });
  m_liveActivity.setSpaceProvider([this](wl_output* output) { return m_bar.centerIslandSpace(output); });
  m_liveActivity.setBannerCorner(
      [this](wl_output* output) { return m_bar.bannerSpace(output); },
      [this](wl_output* output) { return bannerCornerTaken(output); }
  );
  m_liveActivity.setPointerCallback([this](const shell::PointerOnBar& pointer) { m_bar.onClockPointer(pointer); });
  m_liveActivity.setCoverCallback([this](wl_output* output, bool covered) { m_bar.setCenterCovered(output, covered); });
  m_liveActivity.setClockWidthCallback([this](wl_output* output, float rest, float drawn) {
    m_bar.setClockWidth(output, rest, drawn);
  });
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
  m_liveActivity.setOpenSender([this](const std::string& desktopEntry, const std::string& name) {
    (void)notification_sender::open(&m_compositorPlatform, desktopEntry, name);
  });
  m_liveActivity.setHoverGate([this] { return !m_panelManager.isOpen(); });
  m_liveActivity.setExtraSources(&m_httpClient, [this] { return m_pipewireSpectrum.get(); }, &calendarService());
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
  (void)calendarService().addChangeCallback(m_liveActivity.refresher());
  (void)calendarService().addChangeCallback([this] { m_bar.refresh(); });
  m_osdOverlay.setIsland(
      [this](const OsdContent& content) { return m_liveActivity.showOsd(content); },
      [this] { return m_liveActivity.osdVisible(); }
  );
  m_bar.setCenterIslandSpaceCallback(m_liveActivity.refresher());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed<LookSettings>()
            || change.changed<LocaleSettings>()
            || change.changed<ShadowStyle>()
            || change.changed<AccessibilityConfig>()
            || change.changed<ControlCenterConfig>()
            || change.changed<WeatherConfig>()
            || change.changed<CalendarConfig>()
            || change.changed<AudioConfig>()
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
      [](const ConfigChangeSet& change) { return change.changed<OsdConfig>(); },
      [this] { m_osdOverlay.onConfigReload(); }, "osd"
  );
  m_scriptApi.setShowOsdHook(
      [this](const std::string& icon, const std::string& value, std::optional<double> progress, bool inactive) {
        m_osdOverlay.show(customOsdContent(icon, value, progress, inactive));
      }
  );
  m_idleGraceOverlay.initialize(m_wayland, &m_renderContext);
  m_screenFlash.initialize(m_wayland, &m_renderContext);
  m_pluginIdleWatches.initialize(m_wayland);
  // Host 0 is the shell itself; script hosts count from 1. The caches are trimmed once, at the first long idle.
  constexpr std::uint32_t kCacheTrimIdleMs = 5 * 60 * 1000;
  m_pluginIdleWatches.watch(0, 0, kCacheTrimIdleMs, false, [trimmed = false](bool idle) mutable {
    if (!idle || std::exchange(trimmed, true)) {
      return;
    }
    SharedWorker::instance().post([cache = std::filesystem::path(xdg::cacheHome())] {
      cache_limits::trimAll(cache, std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    });
  });
  m_wayland.setIdleCapabilitiesReadyCallback([this] {
    idleManager().reload(idleSettings(m_configService.config()));
    m_pluginIdleWatches.onCapabilitiesReady();
  });
  startWaiting(*m_idleModule);
  m_screenSaverModule = m_services.add<ScreenSaverModule>(m_systemBus.get(), m_bus.get());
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
      [this] { m_idleModule->applySettings(m_configService.config()); }, "idle"
  );
  m_configService.addReloadCallback(
      // Locking on leave needs the lock screen.
      [](const ConfigChangeSet& change) { return change.changed<IdleSettings>() || change.changed<LockscreenConfig>(); },
      [this] { m_idleModule->syncPresenceSettings(); }, "presence"
  );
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
            std::max(m_recordingInterface.bottomRightTaken(output), m_liveActivity.cornerReach(output))
        ),
        .right = m_bar.rightReserved(output) + m_dock.rightReach(output),
    };
  });
  // Here the banners are up: a run that ended while the shell was not running is told and seen.
  m_focusModule->restoreTimer();
  m_focusTimerRan = std::holds_alternative<focus_timer::Running>(m_focusModule->timer().state());
}

std::vector<banner_corner::Taken> Application::bannerCornerTaken(wl_output* output) const {
  std::vector<banner_corner::Taken> taken;
  const auto* info = m_wayland.findOutputByWl(output);
  if (info == nullptr) {
    return taken;
  }
  const auto width = static_cast<float>(info->logicalWidth);
  const auto height = static_cast<float>(info->logicalHeight);
  // The dock's place at rest counts while it hides too: a banner never lies where it comes out.
  if (const auto dock = m_dock.restPlace(output); dock.has_value()) {
    const auto& r = dock->rect;
    switch (dock->edge) {
    case DockEdge::Top:
      taken.push_back({.rect = {r.x, r.y + m_bar.topReserved(output), r.width, r.height}, .edge = banner_corner::Edge::Top});
      break;
    case DockEdge::Bottom:
      taken.push_back({.rect = {r.x, r.y - m_bar.bottomReserved(output), r.width, r.height}, .edge = banner_corner::Edge::Bottom});
      break;
    case DockEdge::Right:
      taken.push_back({.rect = {r.x - m_bar.rightReserved(output), r.y, r.width, r.height}, .edge = banner_corner::Edge::End});
      break;
    case DockEdge::Left: break;
    }
  }
  if (const auto keyboard = m_onScreenKeyboard.rectOn(output); keyboard.has_value()) {
    const bool upper = 2 * keyboard->y + keyboard->height < info->logicalHeight;
    taken.push_back(
        {.rect =
             {static_cast<float>(keyboard->x), static_cast<float>(keyboard->y), static_cast<float>(keyboard->width),
              static_cast<float>(keyboard->height)},
         .edge = upper ? banner_corner::Edge::Top : banner_corner::Edge::Bottom}
    );
  }
  const auto lowerCorner = [&](float up, float in) {
    if (up > 0.0F && in > 0.0F) {
      taken.push_back({.rect = {width - in, height - up, in, up}, .edge = banner_corner::Edge::Bottom, .passing = true});
    }
  };
  const capture::CornerTaken preview = m_screenshotService.previewReach(output);
  lowerCorner(preview.bottom, preview.right);
  if (const float trim = m_recordingInterface.bottomRightTaken(output); trim > 0.0F) {
    // The compositor places it beside what a bar and a dock reserve.
    lowerCorner(trim + m_bar.bottomReserved(output) + static_cast<float>(m_dock.reservedBottom(output)),
                m_recordingInterface.rightTaken(output) + m_bar.rightReserved(output) + m_dock.rightReach(output));
  }
  return taken;
}

void Application::initBarDockAndLayout() {
  m_eyeFeed.setQuiet([this] {
    return m_notificationManager.doNotDisturb()
        || m_notificationManager.screenShared()
        || (powerProfiles() != nullptr && powerProfiles()->powerSaverActive());
  });
  // Only a run that reaches its end leaves Running for Idle.
  FocusTimer& timer = m_focusModule->timer();
  m_focusTimerEnds = timer.changed().connect([this, &timer] {
    const bool ran = std::exchange(m_focusTimerRan, std::holds_alternative<focus_timer::Running>(timer.state()));
    if (ran && std::holds_alternative<focus_timer::Idle>(timer.state())) {
      m_eyeFeed.tell(BarEyeFeed::News::Done);
    }
  });
  m_trayMenu.initialize(m_wayland, &m_configService, m_trayService.get(), &m_renderContext, [this] {
    auto options = tray::resolvedTrayOptions(m_configService).options;
    return TrayMenuSettings{.drawer = options.drawerMode, .pinned = std::move(options.pinnedItems)};
  });
  m_trayMenu.setClosedCallback([this] { m_bar.reevaluateAutoHideAfterPopup(); });
  if (m_bus != nullptr && compositors::isAndromeda()) {
    m_windowRules = std::make_unique<WindowRulesService>(*m_bus);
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
      .games = m_shellServices.find<compositors::andromeda::AndromedaGames>(),
      .powerProfiles = powerProfiles(),
      .network = network(),
      .modem = m_modemManagerService.get(),
      .idleInhibitor = &idleInhibitor(),
      .mpris = mpris(),
      .audioSpectrum = m_pipewireSpectrum.get(),
      .httpClient = &m_httpClient,
      .weather = &weatherService(),
      .calendar = &calendarService(),
      .liveActivities = &m_liveActivities,
      .renderContext = &m_renderContext,
      .nightLight = &m_nightLightModule->service(),
      .theme = &m_themeService,
      .bluetooth = bluetooth(),
      .link = m_linkService.get(),
      .brightness = brightness(),
      .lockKeys = kLockKeysEnabled ? &m_lockKeysService : nullptr,
      .clipboard = &clipboardService(),
      .fileWatcher = &m_fileWatcher,
      .screenshots = &m_screenshotService,
      .scriptApi = &m_scriptApi,
      .bus = m_bus.get(),
      .appMenuRegistrar = m_appMenuRegistrar.get(),
      .shelf = m_shellServices.find<shelf::Store>(),
      .trash = &m_dock.trashAccess(),
      .left = m_shellServices.find<LeftBehind>(),
      .eyeFeed = &m_eyeFeed,
  });
  m_dock.trashAccess().changed = [this] { m_bar.refresh(); };
  if (m_appMenuRegistrar != nullptr) {
    m_appMenuRegistrar->setChangedCallback([this] { m_bar.refresh(); });
  }
  m_wayland.setStickyModifiersCallback([this] { m_bar.syncStickyModifiers(); });
  idleInhibitor().setAnchorSurfacesProvider([this] { return m_bar.caffeineAnchorSurfaces(); });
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
            || change.changed<ShellPanelConfig>()
            || change.changed<LookSettings>()
            || change.changed<LocaleSettings>()
            || change.changed<ShadowStyle>()
            || change.changed<AccessibilityConfig>()
            || change.changed<ThemeConfig>()
            || change.changed<BarSettings>()
            || change.changed<BarWidgets>()
            || change.changed<DockSettings>()
            || change.changed<PluginsConfig>()
            || change.changed<settings::PluginSettings>();
      },
      [this] { m_panelManager.onConfigReloaded(); }, "panels"
  );
  // It shows every setting.
  m_configService.addReloadCallback(
      kEverySetting, [this] { m_settingsWindow.onConfigReloaded(); }, "settings-files"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed<OnScreenKeyboardConfig>()
            || change.changed<AccessibilityConfig>()
            || change.changed<LookSettings>()
            || change.changed<LocaleSettings>();
      },
      [this] { m_onScreenKeyboard.onConfigReload(); }, "on-screen-keyboard"
  );
  // Its button comes and goes with the setting.
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<OnScreenKeyboardConfig>(); },
      [this] { m_bar.refresh(); },
      "keyboard-button"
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

  m_layerPopupHosts.registerHost([this](Surface* surface) {
    return m_lockscreenWidgetsController.popupParentContextForSurface(surface);
  });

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

void Application::initDockAndWidgetControllers() {
  m_dock.initialize(m_compositorPlatform, &m_configService, &m_renderContext, &m_notificationManager);
  const DesktopWidgetScriptDeps desktopWidgetScriptDeps{
      .scriptApi = &m_scriptApi,
      .fileWatcher = &m_fileWatcher,
      .clipboard = &clipboardService(),
      .configService = &m_configService,
  };
  const DesktopWidgetRuntimeServices desktopWidgetRuntime{
      .calendar = &calendarService(),
      .platform = &m_compositorPlatform,
      .pipewire = pipewire(),
      .pipewireSpectrum = m_pipewireSpectrum.get(),
      .weather = &weatherService(),
      .location = &locationService(),
      .mpris = mpris(),
      .httpClient = &m_httpClient,
      .sysmon = m_systemMonitor.get(),
      .upower = upower(),
      .link = m_linkService.get(),
      .focusTimer = &m_focusModule->timer(),
      .dirWatcher = &m_dirWatcher,
      .notes = &m_notesModule->service(),
      .screenshotFolder = [this] { return screenshotSettings(m_configService.config()).directory; },
      .scriptDeps = desktopWidgetScriptDeps,
  };
  DesktopWidgetRuntimeServices lockRuntime = desktopWidgetRuntime;
  lockRuntime.lock = true;
  const DesktopWidgetServices lockscreenWidgetServices{
      .wayland = m_wayland,
      .config = &m_configService,
      .renderContext = &m_renderContext,
      .runtime = lockRuntime,
      .textureCache = &m_sharedTextureCache,
  };
  DesktopWidgetRuntimeServices desktopRuntime = desktopWidgetRuntime;
  desktopRuntime.shortcuts = m_shellServices.find<ShortcutServices>();
  desktopRuntime.phone = m_linkService.get();
  desktopRuntime.notifications = &m_notificationManager;
  desktopRuntime.thumbnails = &m_thumbnailService;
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
  });
  m_desktopWidgetsController.initialize({
      .widgets = desktopWidgetServices,
      .closeLockEditor = [this] {
        if (m_lockscreenWidgetsController.isEditing()) {
          m_lockscreenWidgetsController.exitEdit();
        }
      },
      .notice = [this](std::string text, std::function<void()> undo) {
        m_toastOverlay.show(std::move(text), std::move(undo));
      },
  });
  m_desktopIcons.initialize(m_wayland, m_configService, m_renderContext, m_thumbnailService, m_bus.get());
  m_desktopIcons.setFileDropHandler(
      [this](wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths) {
        return m_desktopWidgetsController.dropFilesAt(output, x, y, paths);
      }
  );
  m_desktopIcons.setSurfaceMadeHandler([this] { m_desktopWidgetsController.restack(); });
  m_desktopIcons.setEditWidgetsHandler([this] { m_desktopWidgetsController.enterEdit(); });
  m_desktopIcons.setEditLockScreenHandler([this] { m_lockscreenWidgetsController.enterEdit(); });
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
        return change.changed<DesktopIconsConfig>()
            || change.changed<AccessibilityConfig>()
            || change.changed<LookSettings>()
            || change.changed<LocaleSettings>()
            || change.changed<ShadowStyle>()
            || change.changed<BarSettings>()
            || change.changed<DockSettings>();
      },
      [this] { m_desktopIcons.sync(); }, "desktop-icons"
  );
  // A quick button on the desktop shows a setting (room light), or is off while its feature is off.
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed<NightLightConfig>()
            || change.changed<WeatherConfig>()
            || change.changed<ClipboardSettings>()
            || change.changed<ScreenTimeSettings>()
            || change.changed<LocaleSettings>()
            || change.changed<settings::PluginSettings>();
      },
      [this] { m_desktopWidgetsController.requestUpdate(); }, "desktop-quick-buttons"
  );
  // Both editors fill the screen: the island must not draw over their top bar.
  const auto islandUnderEditor = [this] {
    m_liveActivity.setUnderEditor(m_desktopWidgetsController.isEditing() || m_lockscreenWidgetsController.isEditing());
  };
  m_desktopWidgetsController.setOnEnterEditCallback([this, islandUnderEditor] {
    islandUnderEditor();
    m_settingsWindow.closeForWidgetEditor();
  });
  // One editor with two sides: the desktop stays open under the lock screen, so that going back and forth shows no
  // window in between, and leaving either side leaves the editor.
  m_lockscreenWidgetsController.setLockEditorOpenChangedCallback([this](bool open) {
    if (!open && !std::exchange(m_editorChangesSides, false)) {
      m_desktopWidgetsController.exitEdit();
    }
    m_liveActivity.setUnderEditor(open || m_desktopWidgetsController.isEditing());
  });
  m_desktopWidgetsController.setShowLockScreenCallback([this](std::optional<editor::Tab> tab) {
    m_lockscreenWidgetsController.enterEditFromDesktop(tab);
  });
  m_lockscreenWidgetsController.setShowDesktopCallback([this](std::optional<editor::Tab> tab) {
    m_desktopWidgetsController.enterEditFromLockScreen(tab);
  });
  m_desktopWidgetsController.setEditShownCallback([this] {
    if (m_lockscreenWidgetsController.isEditing()) {
      m_editorChangesSides = true;
      m_lockscreenWidgetsController.exitEdit();
    }
  });
  startWaiting(*m_wallpaperDepthModule);
  const auto depthStatus = [this](const std::string& picture) { return m_wallpaperDepthModule->status(picture); };
  m_desktopWidgetsController.setDepthStatus(depthStatus);
  m_lockscreenWidgetsController.setDepthStatus(depthStatus);
  const auto keyboardPlace = [this](wl_output* output) { return m_onScreenKeyboard.rectOn(output); };
  m_desktopWidgetsController.setKeyboardPlace(keyboardPlace);
  m_lockscreenWidgetsController.setKeyboardPlace(keyboardPlace);
  m_desktopWidgetsController.setOnExitEditCallback([this, islandUnderEditor] {
    islandUnderEditor();
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (!m_desktopWidgetsController.isEditing() && !m_lockscreenWidgetsController.isEditing()) {
        m_settingsWindow.reopenAfterWidgetEditor();
      }
    });
  });
  m_poll.iconTheme.setChangeCallback([this] { onIconThemeChanged(); });
}

void Application::initClockTick() {
  m_timeService.setTickCallback([this] {
    m_liveActivity.onTimeTick();
    m_wallpaper.onSecondTick();
    // The timer's own wake-up does not follow a clock that was moved.
    m_focusModule->timer().apply(focus_timer::Sync{});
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
}

void Application::initAudioCallbacks() {
  if (pipewire() != nullptr) {
    pipewire()->setChangeCallback([this] {
      if (m_pipewireSpectrum != nullptr) {
        m_pipewireSpectrum->handleAudioStateChanged();
      }
      m_focusModule->applyTriggers();
      m_bar.refresh();
      m_liveActivity.refresh();
      m_settingsWindow.onAudioChanged();
      m_desktopWidgetsController.requestUpdate();
      m_panelManager.refreshPanel("control-center");
      syncAppActivity();
      if (pipewire() != nullptr) {
        m_hdmiAudioSwitch.onAudioStateChanged(*pipewire(), audioSettings(m_configService.config()).autoSwitchHdmi);
        for (const auto& feature : m_features) {
          feature->audioChanged();
        }
      }
    });
    // The first sync can already have completed while the service was created, before this callback existed.
    m_hdmiAudioSwitch.onAudioStateChanged(*pipewire(), audioSettings(m_configService.config()).autoSwitchHdmi);
    // Headphones out of the jack: the music stops instead of moving to the speakers (docs/system-health.md §12.2).
    pipewire()->setHeadphonesUnpluggedCallback([this] {
      if (mpris() != nullptr) {
        (void)mpris()->pauseActive();
      }
    });
    pipewire()->setVolumePreviewCallback([this](bool isInput, std::uint32_t id, float volume, bool muted) {
      for (const auto& feature : m_features) {
        feature->volumePreview(isInput, id, volume, muted);
      }
    });
  }
  if (m_easyEffectsService != nullptr) {
    m_easyEffectsService->setChangeCallback([this] {
      m_settingsWindow.onExternalOptionsChanged();
      m_bar.refresh();
      m_panelManager.refreshPanel("control-center");
    });
  }
}

void Application::initHotCornersAndKeyboard() {
  // Surface creation and stacking order live in reconcileOutputSurfaces().
  m_onScreenKeyboard.initialize(
      m_wayland, m_configService, m_renderContext, m_virtualKeyboardService,
      {
          .output = [this] { return m_compositorPlatform.preferredInteractiveOutput(); },
          .dockHidden = [this](bool hidden) { hidden ? m_dock.suppressDisplay() : m_dock.unsuppressDisplay(); },
          .dockRoom = [this](wl_output* output) { return m_dock.reservedBottom(output); },
          .dockPlace = [this](wl_output* output) -> std::optional<InputRect> {
            auto dock = m_dock.restPlace(output);
            if (!dock.has_value()) {
              return std::nullopt;
            }
            // Its place counts from what a bar on the same edge keeps free.
            switch (dock->edge) {
            case DockEdge::Top:
              dock->rect.y += m_bar.topReserved(output);
              break;
            case DockEdge::Bottom:
              dock->rect.y -= m_bar.bottomReserved(output);
              break;
            case DockEdge::Left:
              dock->rect.x += m_bar.leftReserved(output);
              break;
            case DockEdge::Right:
              dock->rect.x -= m_bar.rightReserved(output);
              break;
            }
            return InputRect{
                .x = static_cast<int>(dock->rect.x),
                .y = static_cast<int>(dock->rect.y),
                .width = static_cast<int>(std::ceil(dock->rect.width)),
                .height = static_cast<int>(std::ceil(dock->rect.height)),
            };
          },
          .barRoom =
              [this](wl_output* output) {
                const auto px = [](float reserved) { return static_cast<int>(std::ceil(reserved)); };
                return OskPanel::BarRoom{
                    .left = px(m_bar.leftReserved(output)),
                    .top = px(m_bar.topReserved(output)),
                    .right = px(m_bar.rightReserved(output)),
                    .bottom = px(m_bar.bottomReserved(output)),
                };
              },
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
          .moved =
              [this] {
                m_desktopWidgetsController.onKeyboardMoved();
                m_lockscreenWidgetsController.onKeyboardMoved();
              },
      }
  );
  m_wayland.setTextInputStateCallback([this](const ShellWaylandConnection::TextInputState& state) {
    // text-input-v3 content_purpose: 8 password, 9 pin.
    m_onScreenKeyboard.setPrivate(state.enabled && (state.purpose == 8 || state.purpose == 9));
    m_onScreenKeyboard.onTextField(state.enabled ? std::optional(state.purpose) : std::nullopt);
  });
  m_wayland.setTextInputTappedCallback([this] { m_onScreenKeyboard.onTextFieldTapped(); });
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
  m_bar.setUnseen(idleManager().sessionLocked() || m_compositorPlatform.allOutputsOff());
}

void Application::syncLockStreamPause() {
  const PowerProfilesService* profiles = powerProfiles();
  const bool powerSaver = profiles != nullptr && profiles->powerSaverActive();
  setLockClockPowerSaver(powerSaver);
  const LiveConditions conditions{
      .powerSaver = powerSaver,
      .onBattery = upower() != nullptr && upower()->state().onBattery,
      .reduceMotion = MotionService::instance().reduced(),
  };
  m_wallpaper.setLiveConditions(conditions);
  m_lockscreenWidgetsController.setStreamsPaused(powerSaver, m_compositorPlatform.outputPowerStates());
  m_lockScreen.setLiveConditions(conditions);
  const auto& saver = lockscreenSettings(m_configService.config()).screensaver;
  idleManager().setLockedScreenTime(
      lockSaverPlays(saver, conditions.onBattery, conditions.powerSaver) ? saver.minutes * 60.0 : 0.0
  );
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
  m_sessionModule->system1Login()->callMethodAsync("ListInhibitors")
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
            sleep.has_value() && idleManager().liveIdleSeconds() > 0) {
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
        sessionGuard().onUpdateChanged();
        for (const auto& feature : m_features) {
          feature->softwareUpdatesChanged();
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
  idleManager().setScreenSaverInhibitLocks(locks);
  const bool inhibited = locks > 0 && !idleManager().sessionLocked();
  m_pluginIdleWatches.setScreenSaverInhibited(inhibited || idleInhibitor().enabled());
  idleInhibitor().setAppInhibited(inhibited);
}
