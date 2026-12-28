#include "alarm/alarm_service.h"
#include "alerts/battery_settings.h"
#include "app/modules/away_module.h"
#include "app/modules/brightness_module.h"
#include "app/modules/idle_module.h"
#include "app/modules/night_light_module.h"
#include "app/modules/polkit_module.h"
#include "app/speech_features.h"
#include "application.h"
#include "application_internal.h"
#include "calendar/calendar_ipc.h"
#include "calendar/calendar_service.h"
#include "capture/screen_record_ipc.h"
#include "capture/screen_recorder.h"
#include "cli/schema_msg.h"
#include "clipboard/clipboard_service.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_ipc.h"
#include "config/config_types.h"
#include "core/log.h"
#include "core/process/process.h"
#include "countdown/countdown_service.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/link/link_service.h"
#include "dbus/link/quickshare_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/portal/global_shortcuts_portal.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "debug/debug_ipc.h"
#include "ipc/ipc_events.h"
#include "ipc/service_ipc.h"
#include "launcher/launcher_provider.h"
#include "lockscreen/lockscreen_settings.h"
#include "pipewire/audio_settings.h"
#include "pipewire/pipewire_service.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugins_ipc.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/launcher/launcher.h"
#include "shell/live_activity/live_panel.h"
#include "shell/notification_center/notification_ipc.h"
#include "shell/osd/osd_ipc.h"
#include "shell/session/session_ipc.h"
#include "shell/stats/stats_panel.h"
#include "system/app_launch_ipc.h"
#include "system/brightness_service.h"
#include "system/crash_report.h"
#include "system/easyeffects_service.h"
#include "system/keyboard_backlight_service.h"
#include "system/location_service.h"
#include "system/rfkill_helper.h"
#include "util/string_utils.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {
  namespace msg = noctalia::cli::msg;

  constexpr Logger kLog("app");
  constexpr IpcService::HandlerOptions kHidden{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden};
} // namespace

void Application::initIpc() {
  if (m_ipcService.start()) {
    kLog.info("IPC socket at {}", m_ipcService.socketPath());
    ipc_events::setSink(&m_ipcService);
  } else {
    kLog.warn("IPC disabled: could not bind socket");
  }

  startPromptPrograms();
  registerFeatureCommands();
  registerStateCommands();
  registerActivityCommands();

  for (const noctalia::cli::Command& command : noctalia::cli::kMsgCmd.subcommands) {
    if (!m_ipcService.hasHandler(command.name))
      kLog.debug("IPC schema command '{}' has no registered handler", command.name);
  }
  // Once every command is there: the compositor sends some as soon as the shell binds.
  m_wayland.setShellActionCallback([this](const std::string& command, std::uint32_t grant) {
    const IpcService::InvocationScope scope(
        m_ipcService, grant != 0 ? std::optional(IpcInvocationContext{.actionGrant = grant}) : std::nullopt
    );
    (void)m_ipcService.execute(command);
  });
}

void Application::startPromptPrograms() {
  m_ipcService.setAskpassHandler([this](ipc::Peer& peer) {
    if (!m_polkitModule->canBeginAskpass()) {
      AskpassBroker::refuse(peer.conn.get(), "another password request is open");
      return false;
    }
    return m_askpassBroker.begin(peer);
  });
  m_askpassBroker.setStateCallback([this] {
    m_polkitModule->handle(
        m_askpassBroker.hasPendingRequest() ? AuthDialogEvent::AskpassBegin : AuthDialogEvent::AskpassEnded
    );
  });

  if (m_launcherPanel != nullptr) {
    m_dmenuIpc.setLauncher({
        .addProvider = [this](std::unique_ptr<LauncherProvider> provider) {
          m_launcherPanel->addProvider(std::move(provider));
        },
        .setScopedProvider = [this](std::string_view providerId, std::string_view placeholder) {
          m_launcherPanel->setScopedProvider(providerId, placeholder);
        },
        .clearProvidersWithIdPrefix = [this](std::string_view prefix) {
          m_launcherPanel->clearProvidersWithIdPrefix(prefix);
        },
        .isOpen = [this] { return m_panelManager.isOpenPanel("launcher"); },
        .open = [this] { m_panelManager.openPanel("launcher", PanelOpenRequest{}); },
    });
  } else {
    m_dmenuIpc.setLauncher({});
  }
  m_dmenuIpc.start();
}

// Each feature registers its own commands; a new one adds its line here.
void Application::registerFeatureCommands() {
  const auto maxVolume = [this] { return maxAudioVolume(audioSettings(m_configService.config())); };
  const auto refreshControlCenter = [this] {
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
  };

  registerDebugIpc(m_ipcService);
  m_configService.registerIpc(m_ipcService);
  m_compositorNotices.registerIpc(m_ipcService);
  registerCompositorIpc(m_ipcService, m_compositorPlatform, m_workspaceAlertService, [this] { m_bar.refresh(); });
  registerNotificationIpc(
      m_ipcService, m_notificationManager,
      {
          .modeChanged = [this, refreshControlCenter] {
            m_bar.refresh();
            refreshControlCenter();
          },
          .activeChanged = refreshControlCenter,
          .historyCleared = [this] { scheduleNotificationShellRefresh(); },
          .dndFeedback = [this](bool enabled) { m_osdOverlay.show(dndOsdContent(enabled)); },
      }
  );
  registerAppLaunchIpc(m_ipcService, m_configService, m_wayland, m_compositorPlatform);
  registerScreenRecordIpc(
      m_ipcService, [this] { return m_screenRecorder.get(); }, m_screenshotService,
      [this] { return m_panelManager.renderContext(); }
  );
  m_screenshotService.registerIpc(m_ipcService, m_configService);
  scripting::PluginIpcRouter::instance().setPlatform(&m_compositorPlatform);
  scripting::registerPluginsIpc(m_ipcService, m_pluginManager, m_configService);
  registerCalendarIpc(m_ipcService, calendarService());
  registerSessionIpc(m_ipcService, m_sessionActionRunner, m_configService);
  locationService().registerIpc(m_ipcService);
  countdownService().registerIpc(m_ipcService);
  alarmService().registerIpc(m_ipcService);
  idleInhibitor().registerIpc(m_ipcService);
  m_nightLightModule->service().registerIpc(m_ipcService);
  m_themeService.registerIpc(m_ipcService);

  m_osdOverlay.registerIpc(m_ipcService);
  m_toastOverlay.registerIpc(m_ipcService);
  registerLevelOsdIpc(
      m_ipcService, m_audioOsd, m_brightnessOsd, m_keyboardBacklightOsd,
      {.service = [this] { return pipewire(); }, .maxVolume = maxVolume}
  );
  m_bar.registerIpc(m_ipcService);
  m_dock.registerIpc(m_ipcService);
  m_wallpaper.registerIpc(m_ipcService);
  m_panelManager.registerIpc(m_ipcService);
  m_desktopWidgetsController.registerIpc(m_ipcService);
  m_lockscreenWidgetsController.registerIpc(m_ipcService);
  m_windowSwitcher.registerIpc(m_ipcService);
  m_powerOverlay.registerIpc(m_ipcService);
  m_windowMenu.registerIpc(m_ipcService);
  greeter::registerIpc(
      m_ipcService, m_configService, [this] { return m_themeService.resolvedShellMode(); }, &m_compositorPlatform,
      [this] { return logind() != nullptr; }
  );

  if (m_speech) {
    m_speech->registerIpc(m_ipcService);
  }
  if (powerProfiles() != nullptr) {
    registerPowerProfilesIpc(m_ipcService, *powerProfiles(), [this](std::string_view profile) {
      m_osdOverlay.show(powerProfileOsdContent(profile));
    });
  }
  if (network() != nullptr) {
    registerNetworkIpc(m_ipcService, *network(), [this](bool enabled) { m_osdOverlay.show(wifiOsdContent(enabled)); });
  }
  if (bluetooth() != nullptr) {
    registerBluetoothIpc(m_ipcService, *bluetooth(), [this](bool enabled) {
      m_osdOverlay.show(bluetoothOsdContent(enabled));
    });
  }
  if (m_linkService != nullptr) {
    m_linkService->registerIpc(m_ipcService);
  }
  if (m_quickShareService != nullptr) {
    m_quickShareService->registerIpc(m_ipcService);
  }
  if (BrightnessService* service = brightness(); service != nullptr) {
    service->registerIpc(m_ipcService, [this](BrightnessService::BatchChangePhase phase) {
      if (phase == BrightnessService::BatchChangePhase::Begin) {
        m_brightnessOsd.beginBatch();
      } else {
        m_brightnessOsd.endBatch();
      }
    });
  }
  if (m_keyboardBacklightService != nullptr) {
    m_keyboardBacklightService->registerIpc(m_ipcService);
  }
  if (mpris() != nullptr) {
    registerMprisIpc(m_ipcService, *mpris());
  }
  if (pipewire() != nullptr) {
    pipewire()->registerIpc(m_ipcService, maxVolume);
  }
  if (m_easyEffectsService) {
    m_easyEffectsService->registerIpc(
        m_ipcService, m_configService, [this](AudioEffectsProfileKind kind, std::string_view profile) {
          m_osdOverlay.show(effectsProfileOsdContent(kind, profile));
        }
    );
  }
  if (m_launcherPanel != nullptr) {
    m_ipcService.bind(msg::launcherRun, [this](const std::string& args) -> std::string {
      const std::string text = StringUtils::trim(args);
      const std::size_t space = text.find(' ');
      if (space == std::string::npos) {
        return "error: launcher-run needs a provider and an id\n";
      }
      if (!m_launcherPanel->runResult(text.substr(0, space), StringUtils::trim(std::string_view(text).substr(space + 1)))) {
        return std::format("error: no launcher result \"{}\"\n", text);
      }
      return "ok\n";
    });
    m_launcherPanel->setDefaultFilesResolver([]() -> std::optional<Launcher::DefaultApp> {
      auto choice = resolveDefaultApp("files");
      if (!choice.has_value()) {
        return std::nullopt;
      }
      return Launcher::DefaultApp{.entry = std::move(choice->entry), .action = std::move(choice->action)};
    });
  }
}

// Commands that read or change what several features hold together.
void Application::registerStateCommands() {
  m_ipcService.bind(msg::desktopLayoutSet, [this](const std::string& args) -> std::string {
    const std::string preset = StringUtils::trim(args);
    SettingsControl* compositor = m_liveAppearance.settingsControl();
    if (compositor == nullptr || !compositor->ready()) {
      return "error: the compositor settings are not known yet\n";
    }
    return desktop_layout::apply(preset, m_configService, compositor) ? "ok\n"
                                                                     : "error: unknown preset or refused write: " + preset + "\n";
  });
  m_ipcService.bind(msg::reportSave, [](const std::string&) -> std::string {
    crash_report::save(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    return "ok\n";
  });
  m_ipcService.bind(msg::airplaneToggle, [this](const std::string&) -> std::string {
    const RfkillSwitchResult result = setAllRadiosSoftBlocked(!areAllRadiosSoftBlocked());
    if (result.success) {
      m_desktopWidgetsController.requestUpdate();
    }
    return result.success ? "ok\n" : "error: " + result.detail + "\n";
  });
  m_ipcService.bind(msg::airplaneStatus, [](const std::string&) -> std::string {
    return areAllRadiosSoftBlocked() ? "on\n" : "off\n";
  });
  m_ipcService.bind(msg::hotspotToggle, [this](const std::string&) -> std::string {
    if (m_hotspot == nullptr) {
      return "error: no system bus\n";
    }
    // The result arrives later; `hotspot-status` shows it.
    m_hotspot->setEnabled(!m_hotspot->active());
    return "ok\n";
  });
  m_ipcService.bind(msg::hotspotStatus, [this](const std::string&) -> std::string {
    return m_hotspot != nullptr && m_hotspot->active() ? "on\n" : "off\n";
  });
  m_ipcService.bind(msg::globalShortcuts, [this](const std::string&) -> std::string {
    return m_globalShortcutsPortal != nullptr ? m_globalShortcutsPortal->list() : std::string{};
  });

  m_ipcService.bind(
      msg::status,
      [this](const std::string&) -> std::string {
        const bool panelOpen = m_panelManager.isOpen();
        std::string json = "{\n";
        json += "  \"barVisible\": ";
        json += m_bar.isVisible() ? "true" : "false";
        json += ",\n  \"panelOpen\": ";
        json += panelOpen ? "true" : "false";
        json += ",\n  \"activePanelId\": ";
        json += panelOpen ? ("\"" + m_panelManager.activePanelId() + "\"") : "null";
        json += ",\n  \"panelsBuilt\": {";
        std::string_view separator;
        for (const auto& [id, built] : m_panelManager.panelsBuilt()) {
          json += std::format("{}\"{}\": {}", separator, id, built);
          separator = ", ";
        }
        json += "}";
        json += ",\n  \"locked\": ";
        json += m_lockScreen.isActive() ? "true" : "false";
        json += "\n}\n";
        return json;
      },
      kHidden
  );
  m_ipcService.bind(msg::panelState, [this](const std::string&) -> std::string {
    if (!m_panelManager.isOpen() || m_panelManager.activePanel() == nullptr) {
      return "none\n";
    }
    const std::string context = m_panelManager.activePanel()->activeContext();
    return m_panelManager.activePanelId() + (context.empty() ? "" : " " + context) + "\n";
  });
  m_ipcService.bind(msg::panelRect, [this](const std::string&) -> std::string {
    const auto rect = m_panelManager.activePanelRect();
    if (!m_panelManager.isOpen() || !rect.has_value()) {
      return "none\n";
    }
    return std::format(
        "{} {} {} {} {}\n", rect->x, rect->y, rect->width, rect->height, m_panelManager.activePanelIslandTop()
    );
  });

  m_ipcService.bind(msg::clipboardClear, [this](const std::string&) -> std::string {
    // Pinned entries survive; with nothing pinned this clears the whole history.
    clipboardService().clearUnpinnedHistory();
    return "ok\n";
  });
  m_ipcService.bind(msg::clipboardCopy, [this](const std::string& args) -> std::string {
    if (args.empty()) {
      return "error: clipboard-copy requires <text>\n";
    }
    if (!clipboardService().copyText(args)) {
      return "error: failed to set the clipboard selection\n";
    }
    return "ok\n";
  });
  m_ipcService.bind(
      msg::clipboardText, // The response is the clipboard payload itself, so it carries no trailing newline.
      [this](const std::string&) -> std::string { return clipboardService().clipboardText().value_or(""); }, kHidden
  );

  m_ipcService.bind(msg::dpmsOn, [this](const std::string&) -> std::string {
    return setOutputPower(true) ? "ok\n" : "error: failed to execute dpms-on command\n";
  });
  m_ipcService.bind(msg::dpmsOff, [this](const std::string&) -> std::string {
    return setOutputPower(false) ? "ok\n" : "error: failed to execute dpms-off command\n";
  });
  m_ipcService.bind(msg::onScreenKeyboardToggle, [this](const std::string&) -> std::string {
    return m_onScreenKeyboard.toggle() ? "ok\n" : "error: the on-screen keyboard is off or not available\n";
  });
  m_ipcService.bind(msg::focusShell, [this](const std::string&) -> std::string {
    if (m_shellFocus == nullptr) {
      return "error: the shell is still starting\n";
    }
    m_shellFocus->shortcut();
    return "ok\n";
  });
}

// Live activities, stats and the Activity window.
void Application::registerActivityCommands() {
  m_ipcService.bind(msg::liveActivityStatus, [this](const std::string&) -> std::string {
    return m_liveActivity.describeActivity() + "\n";
  });
  m_ipcService.bind(msg::livePlacesStatus, [this](const std::string&) -> std::string {
    return m_bar.describeLivePlaces() + "\n";
  });
  m_ipcService.bind(msg::liveCardStatus, [this](const std::string&) -> std::string {
    return (m_panelManager.isOpenPanel("live") && m_livePanel != nullptr ? m_livePanel->describe() : "none") + "\n";
  });
  m_ipcService.bind(msg::liveActivityAction, [this](const std::string& args) -> std::string {
    const std::string button = StringUtils::trim(args);
    if (button != "primary" && button != "secondary" && button != "third") {
      return "error: live-activity-action takes primary, secondary or third\n";
    }
    return m_liveActivity.pressActivityButton(button) ? "ok\n" : "error: no such button\n";
  });
  m_ipcService.bind(msg::statsStatus, [this](const std::string&) -> std::string {
    return m_bar.describeStats() + "\n";
  });
  m_ipcService.bind(msg::statsCardStatus, [this](const std::string&) -> std::string {
    if (m_gameView.isActive()) {
      return m_gameView.describe();
    }
    return (m_panelManager.isOpenPanel("stats") && m_statsPanel != nullptr ? m_statsPanel->describe() : "none") + "\n";
  });
  m_ipcService.bind(msg::gameTools, [this](const std::string&) -> std::string {
    toggleGameTools();
    return "ok\n";
  });

  m_ipcService.bind(
      msg::activityDump,
      [this](const std::string& /*args*/) -> std::string {
        if (ensureActivityMonitor() == nullptr) {
          return "error: no session bus\n";
        }
        m_activityMonitor->touch();
        auto dump = nlohmann::json::parse(m_activityMonitor->dumpJson());
        for (auto& row : dump["rows"]) {
          const std::string key = row["key"];
          if (const auto net = m_activityDetails.networkBytesPerSec(key)) { // set only by a probe (window open)
            row["net_bps"] = *net;
            row["gpu_percent"] = m_activityDetails.gpuPercent(key);
          }
        }
        if (m_containerService != nullptr) {
          auto containers = nlohmann::json::parse(m_containerService->dumpJson());
          dump["engines"] = std::move(containers["engines"]);
          dump["containers"] = std::move(containers["containers"]);
        }
        if (m_activityWindow.isOpen()) {
          dump["buttons"] = nlohmann::json::parse(m_activityWindow.buttonsJson());
        }
        return dump.dump() + "\n";
      },
      kHidden
  );
  m_ipcService.bind(
      msg::activityOpen,
      [this](const std::string& args) -> std::string {
        if (m_activityMonitor == nullptr) {
          return "error: no session bus\n";
        }
        const auto& context = m_ipcService.invocationContext();
        openActivityWindow(
            StringUtils::trim(args), context.has_value() && context->userInput,
            context.has_value() ? context->activationToken : std::string{}
        );
        return "ok\n";
      },
      kHidden
  );
  m_ipcService.bind(
      msg::activityCheck,
      [this](const std::string& /*args*/) -> std::string {
        if (m_backgroundActivityMonitor == nullptr) {
          return "error: no session bus\n";
        }
        m_backgroundActivityMonitor->checkNow();
        return "ok\n";
      },
      kHidden
  );
}

void Application::reloadCompositorConfig() {
  (void)m_compositorPlatform.andromedaRuntime().requestAction("config-reload");
}

bool Application::runShellCommand(const std::string& command) {
  if (!process::runShell(command)) {
    kLog.warn("command failed to launch: {}", Private{command});
    return false;
  }
  return true;
}

bool Application::runShellCommandBlocking(const std::string& command) {
  const auto result = process::runShellSync(command);
  if (!result) {
    kLog.warn("command failed: {} exit_code={} stderr={}", Private{command}, result.exitCode, Private{result.err});
    return false;
  }
  return true;
}

bool Application::setOutputPower(bool on) {
  const auto request = m_outputPowerRequest.begin();
  m_lockScreen.cancelOutputPowerOff();
  m_compositorPlatform.setOutputPowerOffPending(!on);
  if (on) {
    m_lockScreen.markOutputsWoke();
    const bool success = m_compositorPlatform.setOutputPower(true);
    if (success) {
      m_idleModule->screensPowered(true);
    }
    return success;
  }
  const auto result = std::make_shared<std::optional<bool>>();
  m_lockScreen.prepareForOutputPowerOff([this, request, result](bool ready) {
    if (!m_outputPowerRequest.current(request)) {
      return;
    }
    const bool success = ready && m_compositorPlatform.setOutputPower(false);
    if (ready && !success) {
      kLog.warn("failed to turn outputs off after preparing the lock frame");
    }
    m_compositorPlatform.setOutputPowerOffPending(false);
    if (success) {
      // Compositors without power events: the shell's own request is all it learns.
      m_idleModule->screensPowered(false);
    }
    *result = success;
  });
  return result->has_value() ? **result : true;
}

bool Application::runIdleAction(const IdleActionRequest& action) {
  const bool sleeps = action.kind == IdleActionKind::Suspend || action.kind == IdleActionKind::LockAndSuspend
      || action.kind == IdleActionKind::Hibernate;
  if (sleeps && timerHoldsSleep()) {
    // A computer asleep cannot ring: the sleep waits for the timer, the lock does not.
    kLog.info("idle sleep waits for a timer");
    m_sleepAfterTimers = action;
    return action.kind != IdleActionKind::LockAndSuspend || runIdleAction({.kind = IdleActionKind::Lock, .command = {}});
  }
  const auto refused = [this, action] {
    if (idleManager().liveIdleSeconds() > 0) {
      m_refusedSleep.refused(action);
    }
  };
  switch (action.kind) {
  case IdleActionKind::None:
    return true;
  case IdleActionKind::Command:
    return runShellCommand(action.command);
  case IdleActionKind::Lock:
    if (!isLockScreenEnabled(m_configService.config())) {
      return true;
    }
    return m_sessionActionRunner.lock();
  case IdleActionKind::ScreenOff:
    return setOutputPower(false);
  case IdleActionKind::ScreenOn:
    return setOutputPower(true);
  case IdleActionKind::Dim:
    m_brightnessModule->applyIdleDim(BrightnessModule::IdleDimSource::Idle, true);
    return true;
  case IdleActionKind::Undim:
    m_brightnessModule->applyIdleDim(BrightnessModule::IdleDimSource::Idle, false);
    return true;
  case IdleActionKind::Suspend:
    // Only a rule with lock_before_suspend = false stays a plain suspend (normalizeIdleBehaviorAction).
    m_sessionActionRunner.requestSuspendWithoutLock(refused);
    return true;
  case IdleActionKind::LockAndSuspend:
    if (!isLockScreenEnabled(m_configService.config())) {
      m_sessionActionRunner.requestSuspend(refused);
      return true;
    }
    m_sessionActionRunner.lockThenSuspend(refused);
    return true;
  case IdleActionKind::Hibernate:
    // Resume is not proven since the last kernel, command line or swap change: sleep keeps the session safe.
    if (powerConfig() != nullptr && !powerConfig()->hibernateVerified()) {
      kLog.warn("idle hibernate: resume not proven, sleeping instead");
      m_sessionActionRunner.requestSuspend(refused);
      return true;
    }
    m_sessionActionRunner.requestHibernate(refused);
    return true;
  }
  return false;
}

bool Application::timerHoldsSleep() const {
  if (alarmService().needsAwake() || m_awayModule->othersRinging()) {
    return true;
  }
  return (countdownService().keepsAwake() || alarmService().keepsAwake())
      && (upower() == nullptr || !runsOnLowBattery(batterySettings(m_configService.config()), upower()->state()));
}

void Application::lightScreenForAlarms() {
  if (!alarmService().ringing().empty() || countdownService().rings()) {
    if (!m_screenOnForAlarm && !m_idleModule->screensOn()) {
      kLog.info("an alarm or a timer turns the screen on");
      m_screenOnForAlarm = setOutputPower(true);
    }
    return;
  }
  // The idle timers fire again only after someone was here; that cleared this already (the live idle callback).
  if (std::exchange(m_screenOnForAlarm, false) && idleManager().liveIdleSeconds() > 0) {
    (void)setOutputPower(false);
  }
}

void Application::sleepAfterTimers() {
  if (!m_sleepAfterTimers.has_value() || timerHoldsSleep()) {
    return;
  }
  const IdleActionRequest action = *std::exchange(m_sleepAfterTimers, std::nullopt);
  // Whoever is back at the computer cleared it already (the live idle callback); an app may hold it awake by now.
  if (idleManager().liveIdleSeconds() > 0) {
    kLog.info("nothing holds the sleep any more, and nobody came");
    (void)runIdleAction(action);
  }
}
