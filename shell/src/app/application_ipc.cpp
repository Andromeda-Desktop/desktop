#include "app/main_loop.h"
#include "app/modules/brightness_module.h"
#include "app/modules/night_light_module.h"
#include "scripting/plugins_config.h"
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <format>
#include <vector>
#include <system_error>
#include <string>
#include <fstream>
#include "app/picture_text_features.h"
#include "app/speech_features.h"
#include "application.h"
#include "ipc/ipc_events.h"
#include "ipc/service_ipc.h"
#include "application_internal.h"
#include "calendar/calendar_ipc.h"
#include "capture/screen_recorder.h"
#include "cli/schema_msg.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "shell/live_activity/live_panel.h"
#include "shell/stats/stats_panel.h"
#include "shell/notification_center/notification_icon.h"
#include "system/app_open.h"
#include "system/default_app_candidates.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "wayland/surface.h"
#include "compositors/compositor_detect.h"
#include "config/config_types.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/input/cursor_shape.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/idle/screensaver_poll_source.h"
#include "dbus/idle/screensaver_service.h"
#include "dbus/link/link_service.h"
#include "dbus/link/quickshare_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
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
#include "dbus/power/power_profiles_service.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/tray/tray_service.h"
#include "dbus/udisks/udisks_service.h"
#include "dbus/upower/upower_service.h"
#include "debug/debug_service.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "ipc/ipc_arg_parse.h"
#include "launcher/launcher_provider.h"
#include "notification/notifications.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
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
#include "shell/launcher/launcher.h"
#include "shell/panel/plugin_panel.h"
#include "shell/polkit/polkit_panel.h"
#include "shell/setup/setup_keep_prompt.h"
#include "shell/session/session_ipc.h"
#include "shell/setup_wizard/setup_wizard_panel.h"
#include "shell/test/test_panel.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/bar/widgets/tray_drawer_panel.h"
#include "wallpaper/wallpaper_paths.h"
#include "system/brightness_service.h"
#include "system/crash_report.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
#include "system/keyboard_backlight_service.h"
#include "system/rfkill_helper.h"
#include "system/system_monitor_service.h"
#include "ui/app_icon_colorization.h"
#include "ui/controls/input.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "ui/style.h"
#include "util/file_utils.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "compositors/settings_control.h"
#include "util/string_utils.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <malloc.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
  constexpr Logger kLog("app");
  constexpr std::chrono::seconds kPlainStartNoticeDelay{3};

  // The compositor's file that a diagnostic ("<file>[:line[:column]]: <message>") names, else its config.toml.
  NoticeTarget compositorConfigTarget(std::string_view diagnostic) {
    const std::filesystem::path dir = std::filesystem::path(xdg::configHome()) / "andromeda";
    for (const std::string_view name : {diagnostic.substr(0, diagnostic.find(':')), std::string_view("config.toml")}) {
      const std::filesystem::path file = dir / name;
      std::error_code ec;
      if (file.is_absolute() && std::filesystem::is_regular_file(file, ec)) {
        return NoticeTarget::File{file.string()};
      }
    }
    return NoticeTarget::Nothing{};
  }
} // namespace

void Application::initIpc() {
  if (m_ipcService.start()) {
    kLog.info("IPC socket at {}", m_ipcService.socketPath());
    ipc_events::setSink(&m_ipcService);
  } else {
    kLog.warn("IPC disabled: could not bind socket");
  }

  if (m_speech) {
    m_speech->registerIpc(m_ipcService);
  }

  m_ipcService.setAskpassHandler([this](ipc::Peer& peer) {
    // A polkit request without a prompt yet is not in the dialog state, so ask the agent too.
    if (!m_authDialog.canBeginAskpass() || (m_polkitAgent != nullptr && m_polkitAgent->hasPendingRequest())) {
      AskpassBroker::refuse(peer.conn.get(), "another password request is open");
      return false;
    }
    return m_askpassBroker.begin(peer);
  });
  m_askpassBroker.setStateCallback([this] {
    handleAuthDialog(m_askpassBroker.hasPendingRequest() ? AuthDialogEvent::AskpassBegin : AuthDialogEvent::AskpassEnded);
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

  m_ipcService.bind(noctalia::cli::msg::desktopLayoutSet, [this](const std::string& args) -> std::string {
    const std::string preset = StringUtils::trim(args);
    SettingsControl* compositor = m_liveAppearance.settingsControl();
    if (compositor == nullptr || !compositor->ready()) {
      return "error: the compositor settings are not known yet\n";
    }
    return desktop_layout::apply(preset, m_configService, compositor) ? "ok\n"
                                                                     : "error: unknown preset or refused write: " + preset + "\n";
  });

  m_ipcService.bind(noctalia::cli::msg::reportSave, [](const std::string&) -> std::string {
    crash_report::save(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    return "ok\n";
  });

  // One notice for the compositor's current configuration problems: each batch replaces it, an empty one clears it.
  m_ipcService.bind(noctalia::cli::msg::configDiagnostics, [this](const std::string& args) -> std::string {
    // Every reload and every shell bind resends the list; an unchanged one keeps the notice as it is.
    if (args == m_configNoticeText) {
      return "ok\n";
    }
    m_configNoticeText = args;
    if (m_configNotice.has_value()) {
      m_notificationManager.close(*m_configNotice);
      m_configNotice.reset();
    }
    if (args.empty()) {
      return "ok\n";
    }
    bool error = false;
    std::string body;
    std::string_view worst; // the first error, else the first warning
    for (const auto part : std::views::split(std::string_view(args), '\n')) {
      const std::string_view line(part.begin(), part.end());
      const auto space = line.find(' ');
      const std::string_view text = space == std::string_view::npos ? line : line.substr(space + 1);
      const bool isError = line.substr(0, space) == "error";
      if (worst.empty() || (isError && !error)) {
        worst = text;
      }
      error = error || isError;
      body += body.empty() ? "" : "\n";
      body += text;
    }
    m_configNotice = m_notificationManager.addInternal(
        {.appName = i18n::tr("notifications.internal.config"),
         .summary = i18n::tr(
             error ? "notifications.internal.config-errors-title" : "notifications.internal.config-warnings-title"
         ),
         .body = body,
         .target = compositorConfigTarget(worst),
         .urgency = error ? Urgency::Critical : Urgency::Normal,
         .timeout = error ? 0 : kDefaultNotificationTimeout,
         .dndPolicy = error ? NotificationDndPolicy::ShowToast : NotificationDndPolicy::Respect,
         .icon = "andromeda-glyph:settings"}
    );
    return "ok\n";
  });
  // The compositor crashed twice in a minute and left effects, window rules and start commands out
  // (compositor/src/config/plain_start.h). It says so to every shell that binds; its config-reload action ends it.
  m_ipcService.bind(noctalia::cli::msg::plainStart, [this](const std::string& args) -> std::string {
    if (StringUtils::trim(args) != "on") {
      m_plainStartTimer.stop();
      if (m_plainStartNotice.has_value()) {
        m_notificationManager.close(*m_plainStartNotice);
        m_plainStartNotice.reset();
      }
      return "ok\n";
    }
    // It comes as the shell starts, and the notification island drops banners until its surface is up.
    m_plainStartTimer.start(kPlainStartNoticeDelay, [this] {
      m_plainStartNotice = m_notificationManager.addInternal(
          {.appName = i18n::tr("notifications.internal.desktop"),
           .summary = i18n::tr("notifications.internal.desktop-plain"),
           .body = i18n::tr("notifications.internal.desktop-plain-body"),
           .target = NoticeTarget::SettingsPage{"problems"},
           .buttons = {
               {"again", i18n::tr("notifications.internal.desktop-plain-again"),
                [this](std::uint32_t, const std::string&) {
                  (void)m_compositorPlatform.andromedaRuntime().requestAction("config-reload");
                }},
               {"report", i18n::tr("notifications.internal.desktop-report"),
                [](std::uint32_t, const std::string&) { crash_report::save(0); }},
           },
           .timeout = 0, // stays until dismissed: it is why the desktop looks different
           .persistInHistory = true}
      );
    });
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::airplaneToggle, [this](const std::string&) -> std::string {
    const RfkillSwitchResult result = setAllRadiosSoftBlocked(!areAllRadiosSoftBlocked());
    if (result.success) {
      m_desktopWidgetsController.requestUpdate();
    }
    return result.success ? "ok\n" : "error: " + result.detail + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::globalShortcuts, [this](const std::string&) -> std::string {
    return m_globalShortcutsPortal != nullptr ? m_globalShortcutsPortal->list() : std::string{};
  });
  m_ipcService.bind(noctalia::cli::msg::screenRecordToggle, [this](const std::string&) -> std::string {
    if (m_screenRecorder == nullptr) {
      return "error: no session bus\n";
    }
    const std::string error = m_screenRecorder->toggle();
    return error.empty() ? "ok\n" : "error: " + error + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::screenRecordRegion, [this](const std::string& args) -> std::string {
    if (m_screenRecorder == nullptr) {
      return "error: no session bus\n";
    }
    if (m_screenRecorder->active()) {
      const std::string error = m_screenRecorder->toggle();
      return error.empty() ? "ok\n" : "error: " + error + "\n";
    }
    if (const std::string geometry = StringUtils::trim(args); !geometry.empty()) {
      LogicalRect region;
      if (std::sscanf(geometry.c_str(), "%d,%d %dx%d", &region.x, &region.y, &region.width, &region.height) != 4
          || region.width < 2
          || region.height < 2) {
        return "error: geometry must be \"X,Y WxH\"\n";
      }
      const std::string error = m_screenRecorder->toggle(region);
      return error.empty() ? "ok\n" : "error: " + error + "\n";
    }
    auto* renderContext = PanelManager::instance().renderContext();
    if (renderContext == nullptr) {
      return "error: render context unavailable\n";
    }
    m_screenshotService.pickRegion(*renderContext, [this](std::optional<LogicalRect> region) {
      if (region.has_value() && m_screenRecorder != nullptr && !m_screenRecorder->active()) {
        m_screenRecorder->toggle(region);
      }
    });
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::screenRecordStatus, [this](const std::string&) -> std::string {
    return m_screenRecorder != nullptr && m_screenRecorder->active() ? "on\n" : "off\n";
  });
  m_ipcService.bind(noctalia::cli::msg::hotspotToggle, [this](const std::string&) -> std::string {
    if (m_hotspot == nullptr) {
      return "error: no system bus\n";
    }
    // The result arrives later; `hotspot-status` shows it.
    m_hotspot->setEnabled(!m_hotspot->active());
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::hotspotStatus, [this](const std::string&) -> std::string {
    return m_hotspot != nullptr && m_hotspot->active() ? "on\n" : "off\n";
  });
  m_ipcService.bind(noctalia::cli::msg::airplaneStatus, [](const std::string&) -> std::string {
    return areAllRadiosSoftBlocked() ? "on\n" : "off\n";
  });

  m_ipcService.bind(
      noctalia::cli::msg::status,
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
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(
      noctalia::cli::msg::logLevelSet,
      [](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: log-level-set requires <debug|info|warn|error>\n";
        }

        const auto level = parseLogLevel(parts[0]);
        if (!level.has_value()) {
          return "error: invalid log level (use debug, info, warn, or error)\n";
        }

        setLogLevel(*level);
        kLog.info("log level set to {}", logLevelName(*level));
        return "ok\n";
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(
      noctalia::cli::msg::debugThreads,
      [](const std::string&) -> std::string {
        std::vector<std::string> names;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
          std::ifstream comm(entry.path() / "comm");
          std::string name;
          if (std::getline(comm, name) && name.starts_with("dsk-")) {
            names.push_back(name);
          }
        }
        std::ranges::sort(names);
        std::string out = std::to_string(names.size()) + "\n";
        for (const auto& name : names) {
          out += name + "\n";
        }
        return out;
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(
      noctalia::cli::msg::logLevelStatus,
      [](const std::string&) -> std::string { return std::string(logLevelName(currentLogLevel())) + "\n"; },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  auto applyNotificationDnd = [this](bool enabled) {
    m_notificationManager.setDoNotDisturb(enabled);
    m_bar.refresh();
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
  };

  m_ipcService.bind(
      noctalia::cli::msg::notificationDndSet, [this, applyNotificationDnd](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: notification-dnd-set requires <on|off|true|false|1|0>\n";
        }
        const std::string& value = parts[0];
        std::optional<bool> nextState;
        if (value == "on" || value == "true" || value == "1") {
          nextState = true;
        } else if (value == "off" || value == "false" || value == "0") {
          nextState = false;
        } else {
          return "error: invalid value (use on/off, true/false, 1/0)\n";
        }

        const bool currentState = m_notificationManager.doNotDisturb();
        if (currentState == *nextState) {
          return "ok\n";
        }
        applyNotificationDnd(*nextState);
        m_osdOverlay.show(dndOsdContent(*nextState));
        return "ok\n";
      }
  );

  m_ipcService.bind(
      noctalia::cli::msg::notificationDndToggle, [this, applyNotificationDnd](const std::string&) -> std::string {
        const bool nextState = !m_notificationManager.doNotDisturb();
        applyNotificationDnd(nextState);
        m_osdOverlay.show(dndOsdContent(nextState));
        return "ok\n";
      }
  );

  m_ipcService.bind(noctalia::cli::msg::focusStart, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.empty() || parts.size() > 2) {
      return "error: focus-start requires <focus> [minutes]\n";
    }
    std::optional<std::int64_t> until;
    if (parts.size() == 2) {
      std::int64_t minutes = 0;
      const auto [end, ec] = std::from_chars(parts[1].data(), parts[1].data() + parts[1].size(), minutes);
      if (ec != std::errc{} || end != parts[1].data() + parts[1].size() || minutes <= 0) {
        return "error: minutes must be a positive number\n";
      }
      until = std::time(nullptr) + minutes * 60;
    }
    if (!m_notificationManager.startFocus(parts[0], until, "user")) {
      return "error: unknown focus\n";
    }
    m_bar.refresh();
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::focusEnd, [this](const std::string&) -> std::string {
    m_notificationManager.endFocus();
    m_bar.refresh();
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
    return "ok\n";
  });

  m_ipcService.bind(
      noctalia::cli::msg::focusStatus,
      [this](const std::string&) -> std::string {
        const auto& active = m_notificationManager.focus().active();
        if (!active.has_value()) {
          return "{\"id\":null,\"until\":null,\"held\":0}\n";
        }
        int held = 0;
        for (const auto& [app, count] : m_notificationManager.heldByApp()) {
          held += count;
        }
        const std::string until = active->untilEpochSec.has_value() ? std::to_string(*active->untilEpochSec) : "null";
        return std::format("{{\"id\":\"{}\",\"until\":{},\"held\":{}}}\n", active->focusId, until, held);
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(
      noctalia::cli::msg::notificationDndStatus,
      [this](const std::string&) -> std::string { return m_notificationManager.doNotDisturb() ? "on\n" : "off\n"; },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(noctalia::cli::msg::notificationClearActive, [this](const std::string&) -> std::string {
    std::vector<uint32_t> activeIds;
    activeIds.reserve(m_notificationManager.all().size());
    for (const auto& notification : m_notificationManager.all()) {
      activeIds.push_back(notification.id);
    }
    for (const uint32_t id : activeIds) {
      (void)m_notificationManager.close(id, CloseReason::Dismissed);
    }
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::notificationInvokeLatest, [this](const std::string& args) -> std::string {
    // Without an argument this mirrors a left-click on the newest toast: its "default" action raises the source app.
    // With one, the newest notification offering that action key gets it, as if its button were pressed.
    // all() stores notifications oldest-first (push_back), so iterate in reverse for newest.
    const std::string trimmed = StringUtils::trim(args);
    const std::string key = trimmed.empty() ? "default" : trimmed;
    const auto& notifications = m_notificationManager.all();
    for (const auto& notification : std::views::reverse(notifications)) {
      if (key == "default" ? opensOnTap(notification) : hasAction(notification, key)) {
        if (!m_notificationManager.invokeAction(notification.id, key, true)) {
          return "error: invokeAction failed\n";
        }
        if (m_panelManager.isOpenPanel("control-center")) {
          m_panelManager.refresh();
        }
        return "ok\n";
      }
    }
    if (!trimmed.empty()) {
      return "error: no active notification offers " + key + "\n";
    }
    return "ok\n"; // No active notification carries a default action; nothing to do.
  });

  // The buttons, reply field, and close button of the newest notification that offers them: a toast, else an expired
  // one whose actions the center still offers.
  const auto latestWithAction = [this](const std::string& key) -> const Notification* {
    for (const auto& notification : std::views::reverse(m_notificationManager.all())) {
      if (hasAction(notification, key)) {
        return &notification;
      }
    }
    for (const auto& entry : std::views::reverse(m_notificationManager.history())) {
      if ((key == "default" ? opensOnTap(entry.notification) : hasAction(entry.notification, key))
          && m_notificationManager.canInvoke(entry.notification.id, key)) {
        return &entry.notification;
      }
    }
    return nullptr;
  };
  m_ipcService.bind(
      noctalia::cli::msg::notificationActionLatest, [this, latestWithAction](const std::string& args) -> std::string {
        const std::string key = StringUtils::trim(args);
        const Notification* notification = latestWithAction(key);
        if (notification == nullptr) {
          return "error: no active notification offers " + key + "\n";
        }
        return m_notificationManager.invokeAction(notification->id, key, true) ? "ok\n"
                                                                               : "error: invokeAction failed\n";
      }
  );
  m_ipcService.bind(noctalia::cli::msg::panelState, [this](const std::string&) -> std::string {
    if (!m_panelManager.isOpen() || m_panelManager.activePanel() == nullptr) {
      return "none\n";
    }
    const std::string context = m_panelManager.activePanel()->activeContext();
    return m_panelManager.activePanelId() + (context.empty() ? "" : " " + context) + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::panelRect, [this](const std::string&) -> std::string {
    const auto rect = m_panelManager.activePanelRect();
    if (!m_panelManager.isOpen() || !rect.has_value()) {
      return "none\n";
    }
    return std::format(
        "{} {} {} {} {}\n", rect->x, rect->y, rect->width, rect->height, m_panelManager.activePanelIslandTop()
    );
  });
  m_ipcService.bind(noctalia::cli::msg::liveActivityStatus, [this](const std::string&) -> std::string {
    return m_liveActivity.describeActivity() + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::livePlacesStatus, [this](const std::string&) -> std::string {
    return m_bar.describeLivePlaces() + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::liveCardStatus, [this](const std::string&) -> std::string {
    return (m_panelManager.isOpenPanel("live") && m_livePanel != nullptr ? m_livePanel->describe() : "none") + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::statsStatus, [this](const std::string&) -> std::string {
    return m_bar.describeStats() + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::gameTools, [this](const std::string&) -> std::string {
    toggleGameTools();
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::statsCardStatus, [this](const std::string&) -> std::string {
    if (m_gameView.isActive()) {
      return m_gameView.describe();
    }
    return (m_panelManager.isOpenPanel("stats") && m_statsPanel != nullptr ? m_statsPanel->describe() : "none") + "\n";
  });
  m_ipcService.bind(noctalia::cli::msg::liveActivityAction, [this](const std::string& args) -> std::string {
    const std::string button = StringUtils::trim(args);
    if (button != "primary" && button != "secondary" && button != "third") {
      return "error: live-activity-action takes primary, secondary or third\n";
    }
    return m_liveActivity.pressActivityButton(button) ? "ok\n" : "error: no such button\n";
  });
  m_ipcService.bind(
      noctalia::cli::msg::notificationReplyLatest, [this, latestWithAction](const std::string& args) -> std::string {
        const Notification* notification = latestWithAction("inline-reply");
        if (notification == nullptr) {
          return "error: no active notification takes a reply\n";
        }
        return m_notificationManager.invokeInlineReply(notification->id, StringUtils::trim(args), true)
            ? "ok\n"
            : "error: invokeInlineReply failed\n";
      }
  );
  m_ipcService.bind(noctalia::cli::msg::notificationDismissLatest, [this](const std::string&) -> std::string {
    const auto& notifications = m_notificationManager.all();
    if (notifications.empty()) {
      return "error: no active notification\n";
    }
    (void)m_notificationManager.close(notifications.back().id, CloseReason::Dismissed);
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::notificationClearHistory, [this](const std::string&) -> std::string {
    m_notificationManager.clearHistory();
    scheduleNotificationShellRefresh();
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::notificationShow, [this](const std::string& args) -> std::string {
    const std::string input = StringUtils::trim(args);
    if (input.empty()) {
      return "error: notification-show requires <summary> or <json-payload>\n";
    }

    std::string appName = kShellNotificationAppName;
    std::string summary;
    std::string body;
    Urgency urgency = Urgency::Normal;
    std::optional<int32_t> timeoutMs;
    std::optional<std::string> icon;
    std::optional<std::string> category;
    std::optional<std::string> desktopEntry;

    auto parseUrgency = [](const std::string& value, Urgency& outUrgency) -> bool {
      if (value == "low") {
        outUrgency = Urgency::Low;
        return true;
      }
      if (value == "normal") {
        outUrgency = Urgency::Normal;
        return true;
      }
      if (value == "critical") {
        outUrgency = Urgency::Critical;
        return true;
      }
      return false;
    };

    if (!input.empty() && input.front() == '{') {
      const nlohmann::json payload = nlohmann::json::parse(input, nullptr, false);
      if (payload.is_discarded() || !payload.is_object()) {
        return "error: notification-show JSON payload must be an object\n";
      }

      if (const auto it = payload.find("app_name"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'app_name' must be a string\n";
        }
        appName = it->get<std::string>();
      }

      if (const auto it = payload.find("summary"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'summary' must be a string\n";
        }
        summary = it->get<std::string>();
      }

      if (const auto it = payload.find("body"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'body' must be a string\n";
        }
        body = it->get<std::string>();
      }

      if (const auto it = payload.find("urgency"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'urgency' must be low, normal, or critical\n";
        }
        const std::string urgencyValue = StringUtils::toLower(it->get<std::string>());
        if (!parseUrgency(urgencyValue, urgency)) {
          return "error: notification-show field 'urgency' must be low, normal, or critical\n";
        }
      }

      if (const auto it = payload.find("timeout_ms"); it != payload.end()) {
        if (!it->is_number_integer()) {
          return "error: notification-show field 'timeout_ms' must be an integer\n";
        }
        const auto timeoutValue = it->get<std::int64_t>();
        if (timeoutValue < 0 || timeoutValue > std::numeric_limits<std::int32_t>::max()) {
          return "error: notification-show field 'timeout_ms' must be between 0 and 2147483647\n";
        }
        timeoutMs = static_cast<std::int32_t>(timeoutValue);
      }

      if (const auto it = payload.find("icon"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'icon' must be a string\n";
        }
        icon = it->get<std::string>();
      }

      if (const auto it = payload.find("category"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'category' must be a string\n";
        }
        category = it->get<std::string>();
      }

      if (const auto it = payload.find("desktop_entry"); it != payload.end()) {
        if (!it->is_string()) {
          return "error: notification-show field 'desktop_entry' must be a string\n";
        }
        desktopEntry = it->get<std::string>();
      }
    } else {
      constexpr std::string_view kBodyDelimiter = " -- ";
      const std::size_t delimiterPos = input.find(kBodyDelimiter);
      if (delimiterPos == std::string::npos) {
        summary = input;
      } else {
        summary = StringUtils::trim(input.substr(0, delimiterPos));
        body = StringUtils::trim(input.substr(delimiterPos + kBodyDelimiter.size()));
      }
    }

    summary = StringUtils::trim(summary);
    if (summary.empty()) {
      return "error: notification-show requires a non-empty summary\n";
    }

    if (icon.has_value()) {
      const std::string& iconValue = *icon;
      const bool hasExplicitPrefix = glyphIconName(iconValue).has_value();
      const bool looksLikePath = iconValue.starts_with('/') || iconValue.starts_with("~/") || iconValue.contains('/');
      const bool looksLikeFileUri = iconValue.starts_with("file:");
      const bool looksLikeRemoteUrl = iconValue.starts_with("http://") || iconValue.starts_with("https://");
      if (!hasExplicitPrefix && !looksLikePath && !looksLikeFileUri && !looksLikeRemoteUrl) {
        icon = "andromeda-glyph:" + iconValue;
      }
    }

    // Scripts that name only their app still open it.
    const std::optional<std::string> app = desktopEntry.has_value() ? desktopEntry
        : appName != kShellNotificationAppName                      ? app_open::onlyNamed(appName)
                                                                    : std::nullopt;
    NoticeTarget target = app.has_value() ? NoticeTarget(NoticeTarget::App{*app})
                                          : NoticeTarget(NoticeTarget::Nothing{});
    (void)m_notificationManager.addInternal(
        {.appName = std::move(appName),
         .summary = std::move(summary),
         .body = std::move(body),
         .target = std::move(target),
         .urgency = urgency,
         .timeout = timeoutMs.value_or(defaultNotifyTimeout(urgency)),
         .icon = std::move(icon),
         .category = std::move(category),
         .desktopEntry = std::move(desktopEntry)}
    );
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::clipboardClear, [this](const std::string&) -> std::string {
    // Pinned entries survive; with nothing pinned this clears the whole history.
    m_clipboardService.clearUnpinnedHistory();
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::clipboardCopy, [this](const std::string& args) -> std::string {
    if (args.empty()) {
      return "error: clipboard-copy requires <text>\n";
    }
    if (!m_clipboardService.copyText(args)) {
      return "error: failed to set the clipboard selection\n";
    }
    return "ok\n";
  });

  m_ipcService.bind(
      noctalia::cli::msg::clipboardText, // The response is the clipboard payload itself, so it carries no trailing
                                         // newline.
      [this](const std::string&) -> std::string { return m_clipboardService.clipboardText().value_or(""); },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(noctalia::cli::msg::dpmsOn, [this](const std::string&) -> std::string {
    if (!setOutputPower(true)) {
      return "error: failed to execute dpms-on command\n";
    }
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::dpmsOff, [this](const std::string&) -> std::string {
    if (!setOutputPower(false)) {
      return "error: failed to execute dpms-off command\n";
    }
    return "ok\n";
  });

  m_ipcService.bind(noctalia::cli::msg::overviewToggle, [this](const std::string&) -> std::string {
    return m_compositorPlatform.toggleOverview() ? "ok\n" : "error: the compositor has no overview\n";
  });

  m_ipcService.bind(noctalia::cli::msg::onScreenKeyboardToggle, [this](const std::string&) -> std::string {
    return m_onScreenKeyboard.toggle() ? "ok\n" : "error: the on-screen keyboard is off or not available\n";
  });

  m_ipcService.bind(noctalia::cli::msg::showDesktop, [this](const std::string&) -> std::string {
    return m_compositorPlatform.toggleShowDesktop() ? "ok\n" : "error: the compositor has no show desktop\n";
  });

  m_ipcService.bindCycle(noctalia::cli::msg::workspaceSwitch, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1 || (parts[0] != "next" && parts[0] != "prev")) {
      return "error: workspace-switch requires <next|prev>\n";
    }
    // A bar widget gesture targets its own monitor; a keybind targets the focused one.
    wl_output* output = nullptr;
    if (const auto& context = m_ipcService.invocationContext(); context.has_value()) {
      output = context->output;
    }
    if (output == nullptr) {
      output = m_compositorPlatform.preferredInteractiveOutput();
    }
    const auto workspaces = m_compositorPlatform.workspaces(output);
    if (workspaces.empty()) {
      return "error: no workspaces on the target monitor\n";
    }

    const bool forward = parts[0] == "next";
    const auto active = std::ranges::find(workspaces, true, &Workspace::active);
    std::size_t target = 0;
    if (active == workspaces.end()) {
      target = forward ? 0 : workspaces.size() - 1;
    } else {
      const auto current = static_cast<std::size_t>(std::ranges::distance(workspaces.begin(), active));
      if (forward) {
        if (current + 1 >= workspaces.size()) {
          return "ok\n";
        }
        target = current + 1;
      } else {
        if (current == 0) {
          return "ok\n";
        }
        target = current - 1;
      }
    }
    m_compositorPlatform.activateWorkspace(output, workspaces[target]);
    return "ok\n";
  });

  m_ipcService.bindCycle(noctalia::cli::msg::keyboardLayoutCycle, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: keyboard-layout-cycle takes no arguments\n";
    }
    if (!m_compositorPlatform.hasKeyboardLayoutBackend()) {
      return "error: this compositor has no keyboard layout backend\n";
    }
    if (!m_compositorPlatform.cycleKeyboardLayout()) {
      return "error: failed to cycle the keyboard layout\n";
    }
    return "ok\n";
  });

  auto workspaceAlertStatus = [this] {
    const auto tokens = m_workspaceAlertService.tokens();
    if (tokens.empty()) {
      return std::string{"(no workspace alerts)\n"};
    }
    return StringUtils::join(tokens, "\n") + "\n";
  };

  m_ipcService.bind(noctalia::cli::msg::workspaceAlertAdd, [this](const std::string& args) -> std::string {
    const std::string workspace = StringUtils::trim(args);
    if (workspace.empty()) {
      return "error: workspace-alert-add requires <workspace>\n";
    }
    if (!m_compositorPlatform.isKnownWorkspaceAlertKey(workspace)) {
      return "error: unknown workspace '" + workspace + "'\n";
    }
    // Store unconditionally. The overlay only marks inactive rows, so
    // alerting the active workspace simply shows once the user leaves it and
    // auto-clears on return; on per-output compositors this also lets an
    // inactive duplicate alert even when the same workspace is active elsewhere.
    (void)m_workspaceAlertService.add(workspace);
    m_bar.refresh();
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::workspaceAlertAddWindow, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1) {
      return "error: workspace-alert-add-window requires <window-id>\n";
    }
    const auto workspace = m_compositorPlatform.workspaceAlertKeyForWindow(parts[0]);
    if (!workspace.has_value()) {
      return "error: could not resolve workspace for window id '" + parts[0] + "'\n";
    }
    (void)m_workspaceAlertService.add(*workspace);
    m_bar.refresh();
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::workspaceAlertClear, [this](const std::string& args) -> std::string {
    const std::string workspace = StringUtils::trim(args);
    if (workspace.empty()) {
      return "error: workspace-alert-clear requires <workspace>\n";
    }
    (void)m_workspaceAlertService.clear(workspace);
    m_bar.refresh();
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::workspaceAlertClearAll, [this](const std::string& args) -> std::string {
    if (!noctalia::ipc::splitWords(args).empty()) {
      return "error: workspace-alert-clear-all takes no arguments\n";
    }
    m_workspaceAlertService.clearAll();
    m_bar.refresh();
    return "ok\n";
  });
  m_ipcService.bind(
      noctalia::cli::msg::workspaceAlertStatus,
      [workspaceAlertStatus](const std::string& args) -> std::string {
        if (!noctalia::ipc::splitWords(args).empty()) {
          return "error: workspace-alert-status takes no arguments\n";
        }
        return workspaceAlertStatus();
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(
      noctalia::cli::msg::activityDump,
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
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  m_ipcService.bind(noctalia::cli::msg::focusShell, [this](const std::string&) -> std::string {
    if (m_shellFocus == nullptr) {
      return "error: the shell is still starting\n";
    }
    m_shellFocus->shortcut();
    return "ok\n";
  });

  m_ipcService.bind(
      noctalia::cli::msg::activityOpen,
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
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  // As the launcher and dock launch: the settings' launch options, and a token with the app id, so the compositor
  // shows launch feedback, boosts the launch and logs its time.
  const auto ipcLaunchGrant = [this] {
    const auto& context = m_ipcService.invocationContext();
    return context.has_value() ? context->actionGrant : std::uint32_t{0};
  };
  const auto launchApp = [this](const DesktopEntry& entry, const DesktopAction* action, wl_surface* source,
                               std::uint32_t grant) {
    desktop_entry_launch::LaunchOptions options{
        .runAsSystemdService = m_configService.config().shell.launchAppsAsSystemdServices,
        .dbusActivatable = entry.dbusActivatable,
        .dbusAppId = entry.id,
    };
    auto launch = [this, entry, action = action != nullptr ? std::optional<DesktopAction>(*action) : std::nullopt,
                   options, grant](std::string token) mutable {
      m_wayland.nameActivationToken(grant, token);
      options.activationToken = std::move(token);
      const bool launched = action.has_value()
          ? desktop_entry_launch::launchAction(*action, entry.id, entry.workingDir, entry.terminal, options)
          : desktop_entry_launch::launchEntry(entry, options);
      if (!launched) {
        kLog.warn("ipc launch: failed to launch '{}'", entry.id);
      }
    };
    if (m_compositorPlatform.hasXdgActivation()) {
      m_compositorPlatform.requestActivationTokenAsync(source, entry.id, std::move(launch));
    } else {
      launch({});
    }
  };

  m_ipcService.bind(noctalia::cli::msg::appLaunch, [launchApp, ipcLaunchGrant](const std::string& args) -> std::string {
    const std::string id = StringUtils::trim(args);
    const auto& entries = desktopEntries();
    const auto entry =
        std::ranges::find_if(entries, [&id](const DesktopEntry& installed) { return namesDesktopEntry(id, installed.id); });
    if (entry == entries.end()) {
      return "error: no desktop entry '" + id + "'\n";
    }
    launchApp(*entry, nullptr, nullptr, ipcLaunchGrant());
    return "ok\n";
  });

  struct DefaultAppChoice {
    DesktopEntry entry;
    std::optional<DesktopAction> action;
  };
  const auto resolveDefaultApp = [](const std::string& name) -> std::expected<DefaultAppChoice, std::string> {
    using default_apps::Category;
    static constexpr std::array<std::pair<std::string_view, Category>, 5> kCategories{{
        {"terminal", Category::Terminal},
        {"files", Category::FileManager},
        {"browser", Category::WebBrowser},
        {"mail", Category::Mail},
        {"editor", Category::TextEditor},
    }};
    const auto* match = std::ranges::find(kCategories, std::string_view(name), &std::pair<std::string_view, Category>::first);
    if (match == kCategories.end()) {
      return std::unexpected("error: unknown category '" + name + "'\n");
    }
    const auto& entries = desktopEntries();
    const std::string current = default_apps::effectiveDefault(match->second);
    const DesktopEntry* entry = nullptr;
    if (match->second == Category::FileManager && !current.empty()) {
      const auto chosen = std::ranges::find_if(entries, [&current](const DesktopEntry& installed) {
        return (installed.dbusActivatable || !installed.exec.empty()) && installed.id + ".desktop" == current;
      });
      if (chosen != entries.end()) {
        entry = &*chosen;
      }
    }
    if (entry == nullptr) {
      const auto candidates = default_apps::candidatesForCategory(entries, match->second);
      const auto picked = std::ranges::find(candidates, current, [](const DesktopEntry* e) { return e->id + ".desktop"; });
      entry = picked != candidates.end() ? *picked : (candidates.empty() ? nullptr : candidates.front());
    }
    if (entry == nullptr) {
      return std::unexpected("error: no " + name + " app installed\n");
    }
    // A new window each time, as Win+E does, when the app offers one; otherwise the app decides (most focus).
    const auto newWindow = std::ranges::find(entry->actions, std::string_view("new-window"), &DesktopAction::id);
    return DefaultAppChoice{
        .entry = *entry,
        .action = newWindow != entry->actions.end() ? std::optional<DesktopAction>(*newWindow) : std::nullopt,
    };
  };
  const auto openDefaultApp = [launchApp, resolveDefaultApp](const std::string& name, wl_surface* source,
                                                           std::uint32_t grant) -> std::string {
    const auto choice = resolveDefaultApp(name);
    if (!choice.has_value()) {
      return choice.error();
    }
    launchApp(choice->entry, choice->action ? &*choice->action : nullptr, source, grant);
    return "ok\n";
  };
  m_ipcService.bind(noctalia::cli::msg::defaultAppOpen, [openDefaultApp, ipcLaunchGrant](const std::string& args) {
    return openDefaultApp(StringUtils::trim(args), nullptr, ipcLaunchGrant());
  });
  if (m_launcherPanel != nullptr) {
    m_ipcService.bind(noctalia::cli::msg::launcherRun, [this](const std::string& args) -> std::string {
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
    m_launcherPanel->setDefaultFilesResolver([resolveDefaultApp]() -> std::optional<Launcher::DefaultApp> {
      auto choice = resolveDefaultApp("files");
      if (!choice.has_value()) {
        return std::nullopt;
      }
      return Launcher::DefaultApp{.entry = std::move(choice->entry), .action = std::move(choice->action)};
    });
  }

  m_ipcService.bind(
      noctalia::cli::msg::activityCheck,
      [this](const std::string& /*args*/) -> std::string {
        if (m_backgroundActivityMonitor == nullptr) {
          return "error: no session bus\n";
        }
        m_backgroundActivityMonitor->checkNow();
        return "ok\n";
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );

  registerCalendarIpc(m_ipcService, m_calendarService);
  registerSessionIpc(m_ipcService, m_sessionActionRunner, m_configService);

  if (powerProfiles() != nullptr) {
    registerPowerProfilesIpc(m_ipcService, *powerProfiles(), [this](std::string_view profile) {
      m_osdOverlay.show(powerProfileOsdContent(profile));
    });
  }
  if (network() != nullptr) {
    registerNetworkIpc(m_ipcService, *network(), [this](bool enabled) { m_osdOverlay.show(wifiOsdContent(enabled)); });
  }
  if (m_linkService != nullptr) {
    m_linkService->registerIpc(m_ipcService);
  }
  if (m_quickShareService != nullptr) {
    m_quickShareService->registerIpc(m_ipcService);
  }
  m_locationService.registerIpc(m_ipcService);
  m_countdownService.registerIpc(m_ipcService);
  m_alarmService.registerIpc(m_ipcService);
  if (bluetooth() != nullptr) {
    registerBluetoothIpc(m_ipcService, *bluetooth(), [this](bool enabled) {
      m_osdOverlay.show(bluetoothOsdContent(enabled));
    });
  }

  m_osdOverlay.registerIpc(m_ipcService);
  m_toastOverlay.registerIpc(m_ipcService);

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
  m_ipcService.bind(noctalia::cli::msg::keyboardBacklightOsd, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1) {
      return "error: keyboard-backlight-osd requires <value>\n";
    }
    const auto value = noctalia::ipc::parseNormalizedOrPercent(parts[0]);
    if (!value.has_value()) {
      return "error: invalid keyboard backlight value (use percent like 65 or 65%, or normalized like 0.65)\n";
    }
    m_keyboardBacklightOsd.showValue(*value);
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::brightnessOsd, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1) {
      return "error: brightness-osd requires <value>\n";
    }
    const auto value = noctalia::ipc::parseNormalizedOrPercent(parts[0]);
    if (!value.has_value()) {
      return "error: invalid brightness value (use percent like 65 or 65%, or normalized like 0.65)\n";
    }
    m_brightnessOsd.showValue(*value);
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::volumeOsd, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() > 1) {
      return "error: volume-osd accepts at most one optional [value]\n";
    }
    const auto* sink = pipewire() != nullptr ? pipewire()->defaultSink() : nullptr;
    if (sink == nullptr && parts.empty()) {
      return "error: no default output\n";
    }
    float volume = sink != nullptr ? sink->volume : 0.0F;
    if (parts.size() == 1) {
      const auto value =
          noctalia::ipc::parseNormalizedOrPercent(parts[0], maxAudioVolume(m_configService.config().audio) * 100.0F);
      if (!value.has_value()) {
        return "error: invalid volume value (use percent like 65 or 65%, or normalized like 0.65)\n";
      }
      volume = *value;
    }
    m_audioOsd.showOutputValue(volume, sink != nullptr && sink->muted);
    return "ok\n";
  });
  m_ipcService.bind(noctalia::cli::msg::micVolumeOsd, [this](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() > 1) {
      return "error: mic-volume-osd accepts at most one optional [value]\n";
    }
    if (pipewire() == nullptr) {
      return "error: audio unavailable\n";
    }
    const auto* source = pipewire()->defaultSource();
    if (source == nullptr) {
      return "error: no default input\n";
    }
    float volume = source->volume;
    if (parts.size() == 1) {
      const auto value =
          noctalia::ipc::parseNormalizedOrPercent(parts[0], maxAudioVolume(m_configService.config().audio) * 100.0F);
      if (!value.has_value()) {
        return "error: invalid mic volume value (use percent like 65 or 65%, or normalized like 0.65)\n";
      }
      volume = *value;
    }
    m_audioOsd.showInputValue(volume, source->muted);
    return "ok\n";
  });
  m_configService.registerIpc(m_ipcService);
  scripting::PluginIpcRouter::instance().setPlatform(&m_compositorPlatform);
  m_ipcService.bind(noctalia::cli::msg::plugin, [](const std::string& args) -> std::string {
    return scripting::PluginIpcRouter::instance().dispatch(args);
  });
  m_ipcService.bind(
      noctalia::cli::msg::plugins,
      [this](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.empty()) {
          return "error: plugins <list|enable|disable> [author/plugin]\n";
        }
        const std::string& cmd = parts[0];
        if (cmd == "list") {
          std::string out;
          // Local-only: IPC handlers run on the main loop, so the listing must never
          // clone or lazy-fetch; it reflects the last-fetched local catalog.
          for (const auto& s : m_pluginManager.list(scripting::CatalogAccess::LocalOnly)) {
            const std::string dependencies =
                s.dependencies.empty() ? std::string{} : " requires " + StringUtils::join(s.dependencies, ", ");
            const std::string heldBack = s.heldBack
                ? std::format(" held-back (v{} needs plugin API {})", s.latestVersion, s.latestPluginApiVersion)
                : std::string{};
            out += std::format(
                "{} [{}] {} {}{}{}{}{}\n", s.id, s.source, s.version.empty() ? "-" : s.version,
                s.enabled ? "enabled" : "disabled", s.compatible ? "" : " incompatible", heldBack,
                s.deprecated ? " deprecated" : "", dependencies
            );
          }
          return out.empty() ? "(no plugins)\n" : out;
        }
        if (cmd == "enable") {
          if (parts.size() != 2) {
            return "error: plugins enable <author/plugin>\n";
          }
          const auto res = m_pluginManager.enable(parts[1]);
          if (!res.ok) {
            return "error: " + res.error + "\n";
          }
          return m_pluginManager.isEnabling(parts[1]) ? "ok (exporting in background)\n" : "ok\n";
        }
        if (cmd == "disable") {
          if (parts.size() != 2) {
            return "error: plugins disable <author/plugin>\n";
          }
          m_pluginManager.disable(parts[1]);
          return "ok\n";
        }
        if (cmd == "update") {
          if (parts.size() != 2) {
            return "error: plugins update <source-name>\n";
          }
          m_pluginManager.update(parts[1]);
          return "ok (updating in background)\n";
        }
        if (cmd == "source") {
          if (parts.size() < 2) {
            return "error: plugins source <list|add|remove> ...\n";
          }
          const std::string& sub = parts[1];
          if (sub == "list") {
            std::string out;
            for (const auto& s : m_configService.config().features.get<PluginsConfig>().sources) {
              out += std::format("{} {} {}\n", s.name, enumToKey(kPluginSourceKinds, s.kind), s.location);
            }
            return out.empty() ? "(no sources)\n" : out;
          }
          if (sub == "add") {
            if (parts.size() < 5) {
              return "error: plugins source add <name> <git|path> <location>\n";
            }
            const auto kind = enumFromKey(kPluginSourceKinds, parts[3]);
            if (!kind.has_value()) {
              return "error: source kind must be 'git' or 'path'\n";
            }
            if (!isValidPluginSourceName(parts[2])) {
              return "error: source name must use letters, digits, '.', '_' or '-', starting with a letter or digit\n";
            }
            PluginSourceConfig source{
                .kind = *kind,
                .name = parts[2],
                .location = parts[4],
            };
            m_pluginManager.addSource(source);
            return "ok\n";
          }
          if (sub == "remove") {
            if (parts.size() != 3) {
              return "error: plugins source remove <name>\n";
            }
            if (isDefaultPluginSourceName(parts[2])) {
              return "error: built-in plugin sources cannot be removed from IPC\n";
            }
            m_pluginManager.removeSource(parts[2]);
            return "ok\n";
          }
          return "error: unknown plugins source subcommand '" + sub + "'\n";
        }
        return "error: unknown plugins subcommand '" + cmd + "'\n";
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );
  m_bar.registerIpc(m_ipcService);
  m_desktopWidgetsController.registerIpc(m_ipcService);
  m_lockscreenWidgetsController.registerIpc(m_ipcService);
  m_panelManager.registerIpc(m_ipcService);
  m_idleInhibitor.registerIpc(m_ipcService);
  m_nightLightModule->service().registerIpc(m_ipcService);
  m_themeService.registerIpc(m_ipcService);
  m_dock.registerIpc(m_ipcService);
  m_wallpaper.registerIpc(m_ipcService);
  greeter::registerIpc(
      m_ipcService, m_configService, [this] { return m_themeService.resolvedShellMode(); }, &m_compositorPlatform,
      [this] { return m_logindService != nullptr; }
  );
  if (mpris() != nullptr) {
    registerMprisIpc(m_ipcService, *mpris());
  }
  if (pipewire() != nullptr) {
    pipewire()->registerIpc(m_ipcService, [this] { return maxAudioVolume(m_configService.config().audio); });
  }
  if (m_easyEffectsService) {
    m_easyEffectsService->registerIpc(
        m_ipcService, m_configService, [this](AudioEffectsProfileKind kind, std::string_view profile) {
          m_osdOverlay.show(effectsProfileOsdContent(kind, profile));
        }
    );
  }
  m_screenshotService.registerIpc(m_ipcService, m_configService);
  m_windowSwitcher.registerIpc(m_ipcService);
  m_powerOverlay.registerIpc(m_ipcService);
  m_windowMenu.registerIpc(m_ipcService);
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
      m_screenOffLock.setScreenOn(true);
      syncScreenOffLock();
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
      m_screenOffLock.setScreenOn(false);
      syncScreenOffLock();
    }
    *result = success;
  });
  return result->has_value() ? **result : true;
}

void Application::syncScreenOffLock() {
  if (!m_screenOffLock.waiting()) {
    m_screenOffLockTimer.stop();
    return;
  }
  if (m_screenOffLockTimer.active()) {
    return;
  }
  m_screenOffLockTimer.start(ScreenOffLock::kDelay, [this] {
    m_screenOffLock.onDelayElapsed();
    if (m_configService.shouldLockAfterScreenOff() && !m_lockScreen.isLockHeldOrQueued()) {
      kLog.info("screens off: locking the session");
      (void)m_sessionActionRunner.lock();
    }
  });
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
    if (m_idleManager.liveIdleSeconds() > 0) {
      m_refusedSleep.refused(action);
    }
  };
  switch (action.kind) {
  case IdleActionKind::None:
    return true;
  case IdleActionKind::Command:
    return runShellCommand(action.command);
  case IdleActionKind::Lock:
    if (!m_configService.isLockScreenEnabled()) {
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
    if (!m_configService.isLockScreenEnabled()) {
      m_sessionActionRunner.requestSuspend(refused);
      return true;
    }
    m_sessionActionRunner.lockThenSuspend(refused);
    return true;
  case IdleActionKind::Hibernate:
    // Resume is not proven since the last kernel, command line or swap change: sleep keeps the session safe.
    if (m_powerConfigService != nullptr && !m_powerConfigService->hibernateVerified()) {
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
  if (m_alarmService.needsAwake() || m_othersRingEnd.active()) {
    return true;
  }
  return (m_countdownService.keepsAwake() || m_alarmService.keepsAwake())
      && (upower() == nullptr || !runsOnLowBattery(m_configService.config().battery, upower()->state()));
}

void Application::lightScreenForAlarms() {
  if (!m_alarmService.ringing().empty() || m_countdownService.rings()) {
    if (!m_screenOnForAlarm && !m_screenOffLock.screenOn()) {
      kLog.info("an alarm or a timer turns the screen on");
      m_screenOnForAlarm = setOutputPower(true);
    }
    return;
  }
  // The idle timers fire again only after someone was here; that cleared this already (the live idle callback).
  if (std::exchange(m_screenOnForAlarm, false) && m_idleManager.liveIdleSeconds() > 0) {
    (void)setOutputPower(false);
  }
}

void Application::wakeForAlarms() {
  if (m_alarmWake != nullptr) {
    m_alarmWake->follow(m_alarmService.wakeTime(), m_alarmService.needsAwake());
  }
}

void Application::sleepAfterTimers() {
  if (!m_sleepAfterTimers.has_value() || timerHoldsSleep()) {
    return;
  }
  const IdleActionRequest action = *std::exchange(m_sleepAfterTimers, std::nullopt);
  // Whoever is back at the computer cleared it already (the live idle callback); an app may hold it awake by now.
  if (m_idleManager.liveIdleSeconds() > 0) {
    kLog.info("nothing holds the sleep any more, and nobody came");
    (void)runIdleAction(action);
  }
}
