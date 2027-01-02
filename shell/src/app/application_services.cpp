#include "a11y/atspi_bridge.h"
#include "app/launcher_hooks.h"
#include "app/live/live_sources.h"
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
#include "app/modules/polkit_module.h"
#include "app/modules/proxy_module.h"
#include "app/modules/session_module.h"
#include "app/modules/wallpaper_depth_module.h"
#include "dbus/andromeda/people_service.h"
#include "app/modules/night_light_module.h"
#include "app/modules/notes_module.h"
#include "app/modules/screen_time_module.h"
#include "app/speech_features.h"
#include "application.h"
#include "application_internal.h"
#include "capture/picture_text_settings.h"
#include "capture/screen_recorder.h"
#include "compositors/andromeda/andromeda_audio_provider.h"
#include "compositors/compositor_detect.h"
#include "config/app_icon_settings.h"
#include "auth/sign_in_settings.h"
#include "compositors/compositor_link_settings.h"
#include "config/config_types.h"
#include "config/graphics_settings.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "net/offline_settings.h"
#include "system/automount_settings.h"
#include "core/blocking_pool.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/async_process_manager.h"
#include "core/process/process.h"
#include "core/shared_worker.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/andromeda/calendar_bus_service.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/andromeda/wallpaper_bus_service.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "alerts/battery_settings.h"
#include "pipewire/audio_settings.h"
#include "security/storage_settings.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/desktop_file_ops.h"
#include "dbus/idle/screensaver_poll_source.h"
#include "dbus/idle/screensaver_service.h"
#include "dbus/launcher_entry_watch.h"
#include "dbus/link/link_service.h"
#include "dbus/link/quickshare_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/modem/modem_manager_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/iwd_service.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/notification/notification_dbus_host.h"
#include "dbus/notification/notification_portal.h"
#include "dbus/notification/notification_service.h"
#include "dbus/polkit/polkit_agent.h"
#include "dbus/polkit/polkit_poll_source.h"
#include "dbus/polkit/polkit_session_support.h"
#include "dbus/portal/background_portal.h"
#include "dbus/portal/global_shortcuts_portal.h"
#include "dbus/portal/inhibit_portal.h"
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
#include "ipc/ipc_events.h"
#include "launcher/web_search_provider.h"
#include "config/accessibility_settings.h"
#include "config/theme_settings.h"
#include "control_center/control_center_settings.h"
#include "lockscreen/lockscreen_settings.h"
#include "net/url_open.h"
#include "notes/notes_settings.h"
#include "notification/notification_settings.h"
#include "notification/notifications.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
#include "pipewire/wireplumber_mixer.h"
#include "protocols/bus_names.h"
#include "render/backend/render_backend.h"
#include "render/core/image_file_loader.h"
#include "render/core/texture_manager.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "scripting/script_runtime.h"
#include "shell/announcer.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/lockscreen/lock_client.h"
#include "shell/osd/accessibility_osd.h"
#include "shell/panel/plugin_panel.h"
#include "shell/session/session_ipc.h"
#include "shell/settings/settings_pages.h"
#include "shell/tooltip/tooltip_manager.h"
#include "system/accessibility_follow.h"
#include "system/brightness_service.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
#include "system/keyboard_backlight_service.h"
#include "system/location_settings.h"
#include "system/system_monitor_service.h"
#include "theme/accent_pick.h"
#include "theme/toolkit_theme_files.h"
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
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"

#include <mutex>
#include <atomic>
#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <ranges>
#include <vector>
#include <gio/gio.h>
#include <malloc.h>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace {
  constexpr Logger kLog("app");

  void signal_handler(int signum) {
    if (signum == SIGTERM || signum == SIGINT) {
      scripting::ScriptRuntime::setShutdownSignal(signum);
      Application::s_shutdownRequested = true;
    }
  }

  // GTK 3 apps read the GNOME key rather than the Settings portal.
  // GSettings would start the gmain, gdbus and dconf worker threads for good, so the write goes straight to the dconf
  // writer: Change takes the bytes of an a{smv} changeset (key path to new value).
  void syncGSettingsColorScheme(SessionBus* bus, std::string_view mode) {
    if (mode.empty() || bus == nullptr) {
      return;
    }
    GVariantBuilder changes;
    g_variant_builder_init(&changes, G_VARIANT_TYPE("a{smv}"));
    g_variant_builder_add(
        &changes, "{smv}", "/org/gnome/desktop/interface/color-scheme",
        g_variant_new_string(mode == "light" ? "prefer-light" : "prefer-dark")
    );
    // GTK 3 has no dark variant switch of its own: pick adw-gtk3 or adw-gtk3-dark when installed.
    const std::string gtkTheme = mode == "light" ? "adw-gtk3" : "adw-gtk3-dark";
    const char* home = std::getenv("HOME");
    const bool installed = std::filesystem::exists("/usr/share/themes/" + gtkTheme)
        || (home != nullptr
            && (std::filesystem::exists(std::filesystem::path(home) / ".local/share/themes" / gtkTheme)
                || std::filesystem::exists(std::filesystem::path(home) / ".themes" / gtkTheme)));
    if (installed) {
      g_variant_builder_add(
          &changes, "{smv}", "/org/gnome/desktop/interface/gtk-theme", g_variant_new_string(gtkTheme.c_str())
      );
    }
    GVariant* changeset = g_variant_ref_sink(g_variant_builder_end(&changes));
    const auto* data = static_cast<const std::uint8_t*>(g_variant_get_data(changeset));
    std::vector<std::uint8_t> blob(data, data + g_variant_get_size(changeset));
    g_variant_unref(changeset);
    try {
      const auto writer = sdbus::createProxy(
          bus->connection(), sdbus::ServiceName{"ca.desrt.dconf"}, sdbus::ObjectPath{"/ca/desrt/dconf/Writer/user"}
      );
      writer->callMethod("Change").onInterface("ca.desrt.dconf.Writer").withArguments(blob).dontExpectReply();
    } catch (const sdbus::Error& e) {
      kLog.debug("dconf color-scheme write failed: {}", e.what());
    }
    // GSettings has no prefer-dark key, so a stale settings.ini value would mix a dark theme into light apps.
    if (home == nullptr) {
      return;
    }
    // g_key_file_save_to_file fsyncs: off the main thread, only on a change, and the newest request wins.
    static std::atomic<std::uint64_t> latest{0};
    static std::mutex writing;
    const std::uint64_t request = ++latest;
    const gboolean dark = mode == "light" ? FALSE : TRUE;
    BlockingPool::instance().run([request, dark, home = std::string(home)] {
      const std::scoped_lock lock(writing);
      if (request != latest.load()) {
        return;
      }
      for (const char* dir : {"gtk-3.0", "gtk-4.0"}) {
        const std::string path = home + "/.config/" + dir + "/settings.ini";
        GKeyFile* ini = g_key_file_new();
        GError* error = nullptr;
        if (g_key_file_load_from_file(ini, path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr) != FALSE
            && g_key_file_has_key(ini, "Settings", "gtk-application-prefer-dark-theme", nullptr) != FALSE) {
          const gboolean current = g_key_file_get_boolean(ini, "Settings", "gtk-application-prefer-dark-theme", &error);
          if (error != nullptr || current != dark) {
            g_key_file_set_boolean(ini, "Settings", "gtk-application-prefer-dark-theme", dark);
            g_key_file_save_to_file(ini, path.c_str(), nullptr);
          }
        }
        g_clear_error(&error);
        g_key_file_free(ini);
      }
    });
  }
} // namespace

void Application::syncScheduledShutdown() {
  syncLiveActivity();
  m_shutdownWarnTimer.stop();
  if (powerConfig() == nullptr || powerConfig()->state().scheduledUsec == 0) {
    return;
  }
  using namespace std::chrono;
  const auto at = system_clock::time_point(microseconds(powerConfig()->state().scheduledUsec));
  const auto left = duration_cast<seconds>(at - system_clock::now());
  const std::string& scheduled = powerConfig()->state().scheduledAction;
  // The "dry-" kinds only test logind's schedule; the session end would power off for real.
  if (scheduled != "poweroff" && scheduled != "reboot" && scheduled != "halt") {
    return;
  }
  // One minute before, the session end takes over from logind: apps get the close request and the countdown alert
  // (with Cancel) is the last warning, so a logind power-off never cuts open windows.
  const auto handOver = [this] {
    const std::string action = powerConfig()->state().scheduledAction == "reboot" ? "reboot" : "shutdown";
    // Refused (no layer shell for the sheet): logind keeps its schedule and runs it itself.
    if (m_ipcService.execute("power-overlay end " + action).starts_with("ok")) {
      powerConfig()->cancelScheduledShutdown();
    }
  };
  if (left <= minutes(1)) {
    handOver();
    return;
  }
  // A banner at 5 minutes, then the hand-over at 1 minute.
  for (const minutes mark : {minutes(5), minutes(1)}) {
    if (left > mark) {
      if (mark == minutes(1)) {
        m_shutdownWarnTimer.start(duration_cast<milliseconds>(left - mark), handOver);
        return;
      }
      m_shutdownWarnTimer.start(duration_cast<milliseconds>(left - mark), [this, mark] {
        const bool reboot = powerConfig()->state().scheduledAction == "reboot";
        notify::info("Andromeda",
                     i18n::tr(reboot ? "control-center.power-menu.scheduled-reboot-soon"
                                     : "control-center.power-menu.scheduled-shutdown-soon",
                              "minutes", std::to_string(mark.count())),
                     i18n::tr("control-center.power-menu.scheduled-body"), NoticeTarget::SettingsPage{"power"});
        syncScheduledShutdown();
      });
      return;
    }
  }
}

void Application::addLiveSources() {
  live_sources::addPhone(m_liveActivities, [this] { return m_linkService.get(); }, m_panelManager, m_notificationManager);
  live_sources::addAppCalls(m_liveActivities, m_notificationManager, m_panelManager);
  m_liveActivities.addOne(LiveRank::Agent, "agent", false, [this] { return agentActivity(); });
  live_sources::addRecording(m_liveActivities, [this] { return m_screenRecorder.get(); }, m_recordingInterface);
  live_sources::addSessionEnd(m_liveActivities, m_powerOverlay);
  live_sources::addTimers(m_liveActivities, countdownService(), [this] { syncLiveActivity(); });
  live_sources::addPausedJobs(m_liveActivities, m_notificationManager, m_panelManager);
  live_sources::addShutdown(m_liveActivities, [this] { return powerConfig(); }, m_configService);
  live_sources::addWaitingSession(
      m_liveActivities, sessionGuard(), [this] { return m_softwareUpdateService.get(); }, m_panelManager
  );
  live_sources::addFileJobs(m_liveActivities, m_desktopIcons, m_compositorPlatform);
  m_liveActivities.add(LiveRank::CameBack, [this](std::vector<LiveActivity>& items, bool watched) {
    if (const auto& back = m_awayModule->cameBackCard(); back.has_value()) {
      items.push_back(*back);
      if (watched) {
        items.back().subtitle.clear();
      }
    }
  });
}

// The center island shows the first but the timers; the live places of a bar show each.
void Application::syncLiveActivity() {
  m_liveActivities.setWatched(
      m_notificationManager.screenShared() || (m_screenRecorder != nullptr && m_screenRecorder->active())
  );
  const bool hadItems = !m_liveActivities.items().empty();
  const bool hadActivity = m_liveActivity.describeActivity() != "none";
  std::vector<LiveActivity> items = m_liveActivities.gather();
  std::optional<LiveActivity> first;
  // The open card of everything live already shows a ringing call, with both its buttons.
  const bool inCard = m_panelManager.isOpenPanel("live") && !items.empty() && items.front().overFullscreen;
  if (!inCard) {
    // A timer has its place beside the clock, and opens the island itself when it ends (CountdownService::show).
    if (const auto item = std::ranges::find_if(items, [](const LiveActivity& a) { return !a.timers.has_value(); });
        item != items.end()) {
      first = *item;
    }
  }
  std::erase_if(items, [](const LiveActivity& item) { return item.card; });
  const bool hasItems = !items.empty();
  const bool hasActivity = first.has_value();
  if (!hadItems && !hasItems && !hadActivity && !hasActivity) {
    return;
  }
  m_liveActivities.set(std::move(items));
  m_panelManager.refreshPanel("live");
  m_liveActivity.setActivity(std::move(first));
  m_bar.refresh();
  m_dock.refresh();
}

void Application::scheduleNotificationShellRefresh() {
  if (m_notificationShellRefreshScheduled) {
    return;
  }
  m_notificationShellRefreshScheduled = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_notificationShellRefreshScheduled = false;
    syncLiveActivity();
    m_bar.refresh();
    m_liveActivity.refresh();
    m_dock.refresh();
    if (m_panelManager.isOpenPanel("control-center") || m_panelManager.isOpenPanel("notification-center")) {
      m_panelManager.refresh();
    }
  });
}

security::SecretServiceConsumers Application::secretServiceConsumers() {
  return {
      .states =
          [this] {
            const calendar::CredentialState calendarState = calendarService().credentialState();
            return security::SecretConsumerStates{
                .storageKey = m_storageKeyProvider.state(),
                .calendarDeniedOrLocked = calendarState == calendar::CredentialState::DeniedOrLocked,
                .calendarRetryNeeded = calendarState == calendar::CredentialState::Unavailable
                    || calendarState == calendar::CredentialState::DeniedOrLocked
                    || calendarService().hasMissingRefreshTokens(),
            };
          },
      .retryStorageKey = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { m_storageKeyProvider.retry(); }); },
      .retryCalendar = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { calendarService().retryCredentialMigration(); }); },
  };
}

bool Application::likelySupportsInSessionPolkit() const noexcept {
  return polkit_session::likelySupportsInSessionPolkitAgent(logind() != nullptr);
}

void Application::tellScreenFree() {
  if (m_polkitModule->mode() != AuthDialogMode::Closed || m_panelManager.isOpen()) {
    return;
  }
  for (const auto& feature : m_features) {
    feature->screenFree();
  }
  syncAgentQuestion();
}

void Application::openPromptPanel(const char* panelId) {
  for (const auto& feature : m_features) {
    feature->promptOpens();
  }
  wl_output* output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
  m_panelManager.openPanel(panelId, PanelOpenRequest{.output = output});
}

// The control center page that answers a pairing question.
void Application::openBluetoothPage() {
  wl_output* output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
  m_panelManager.openPanel("control-center", PanelOpenRequest{.output = output, .context = "detail-bluetooth"});
}

void Application::syncToolkitTheme() {
  if (themeSettings(m_configService.config()).toolkitThemes) {
    const auto& toolkit = m_themeService.toolkitColors();
    toolkit_theme::write(
        m_themeService.resolvedMode(), toolkit.accent, toolkit.accentText, toolkit.onAccent,
        themeSettings(m_configService.config()).pureBlackDark
    );
    syncGSettingsColorScheme(m_bus.get(), m_themeService.resolvedMode());
  } else {
    toolkit_theme::remove();
  }
}

void Application::onClipboardSynced(bool history) {
  if (!history) {
    if (m_panelManager.isOpenPanel("clipboard")) {
      m_panelManager.close();
    }
    kLog.info("clipboard history disabled by config (live copy/paste still active)");
  }

  m_bar.refresh();
  if (m_panelManager.isOpenPanel("control-center")) {
    m_panelManager.refresh();
  }
}

void Application::startWaiting(const ServiceModule& module) {
  if (!m_services.start(m_configService.config(), module)) {
    kLog.error("service modules: {}", m_services.error());
  }
}

bool Application::rangForOthers(bool alarm) {
  if (!m_sessionModule->away() || people() == nullptr) {
    return false;
  }
  people()->ring(alarm);
  return true;
}

void Application::syncStorageKeyProvider() {
  const StorageConfig& storage = storageSettings(m_configService.config());
  const bool encryptedDataExists = clipboardService().hasEncryptedPersistence()
      || calendarService().hasEncryptedCache()
      || m_notificationManager.hasEncryptedHistory();
  m_storageKeyProvider.configure(storage.keySource, storage.keyFile, encryptedDataExists);
}

void Application::initServices() {
  if (!security::initializeSecurityPrimitives()) {
    kLog.error("libsodium initialization failed; encrypted persistence is unavailable");
  }
  m_storageKeyProvider.setChangeCallback([this] {
    clipboardService().syncPersistence();
    calendarService().syncCachePersistence();
    m_notificationManager.syncHistoryPersistence(m_storageKeyProvider);
    m_settingsWindow.onExternalOptionsChanged();
    m_secretServiceWatch.consumerChanged();
  });
  syncStorageKeyProvider();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<StorageConfig>(); },
      [this] { syncStorageKeyProvider(); }, "storage-key"
  );
  m_secretStore.retryAvailabilityCheck();
  initStyleThemeAndWayland();
  // initStyleThemeAndWayland() initialized i18n, so the early session bus failure
  // can now be reported with a translated message.
  if (m_earlySessionBusError.has_value()) {
    m_notificationManager.addInternal(
        {.appName = kShellNotificationAppName,
         .summary = i18n::tr("notifications.internal.session-bus-unavailable"),
         .body = *m_earlySessionBusError,
         .target = NoticeTarget::SettingsPage{"problems"},
         .urgency = Urgency::Low}
    );
    m_earlySessionBusError.reset();
  }
  initWaylandCallbacks();
  initAuxServicesAndHooks();
  initSystemBusServices();
  initBrightnessAndPipewire();
  initSessionBusServices();
  initActivity();
}

void Application::refreshWallpaperAccent(bool forSettingsRow) {
  const bool fromWallpaper = themeSettings(m_configService.config()).accentSource == AccentSource::Wallpaper;
  if (!forSettingsRow) {
    m_liveAppearance.setAccentOrigin(
        fromWallpaper ? LiveAppearanceSync::AccentOrigin::Wallpaper : LiveAppearanceSync::AccentOrigin::Palette,
        m_wallpaperAccent
    );
  }
  const std::string path = wallpaperChoices(m_configService).getPaletteWallpaperPath();
  if (path.empty() || path == m_wallpaperAccentPath || (!fromWallpaper && !forSettingsRow)) {
    return;
  }
  m_wallpaperAccentPath = path;
  m_wallpaperAccent.clear();
  SharedWorker::instance().post<std::string>(
      m_wallpaperAccentAlive,
      [path]() -> std::string {
        const auto image = loadImageFile(path, 96);
        if (!image) {
          return {};
        }
        const auto picked = noctalia::theme::pickImageAccent(image->rgba);
        return picked ? noctalia::theme::accentForWhiteText(*picked).toHex() : std::string{};
      },
      [this, path](std::string accent) {
        if (path != m_wallpaperAccentPath) {
          return;
        }
        m_wallpaperAccent = std::move(accent);
        kLog.info("wallpaper accent: {} from {}", m_wallpaperAccent.empty() ? "none" : m_wallpaperAccent, path);
        if (!m_wallpaperAccent.empty()
            && themeSettings(m_configService.config()).accentSource == AccentSource::Wallpaper) {
          m_liveAppearance.setAccentOrigin(LiveAppearanceSync::AccentOrigin::Wallpaper, m_wallpaperAccent);
        }
        m_settingsWindow.onExternalOptionsChanged();
      }
  );
}

void Application::initStyleThemeAndWayland() {
  std::signal(SIGTERM, signal_handler);
  std::signal(SIGINT, signal_handler);
  openDisplay();
  try {
    m_poll.iconTheme.start();
    initStyle();
    m_pluginApi.start();
    // Before any UI construction reads a translated string.
    initLanguage();
    // Before any UI constructs palette-dependent scene nodes.
    initTheme();
    startAudioServices();
    if (!m_wayland.connect()) {
      throw std::runtime_error("failed to connect to Wayland display");
    }
  } catch (...) {
    m_wayland.disconnect();
    m_wayland.setDisplayHooks({});
    throw;
  }
  // The hooks capture members that are destroyed before m_wayland.
  m_wayland.setDisplayHooks({});
  connectWayland();
  initTextureCaches();
  initKeybindMatchers();
}

void Application::initStyle() {
  auto applyStyleConfig = [this, lastCornerRadiusScale = std::optional<float>{}] mutable {
    const float corner = lookSettings(m_configService.config()).cornerRadiusScale;
    const bool cornerChanged =
        lastCornerRadiusScale.has_value() && std::abs(corner - *lastCornerRadiusScale) > 1.0e-4F;
    Style::setCornerRadiusScale(corner);
    m_liveAppearance.setCornerScale(corner);
    m_liveAppearance.setUiScale(m_configService.uiScale());
    Style::setInterfaceScale(m_configService.uiScale());
    const bool borders = lookSettings(m_configService.config()).borders;
    Style::setButtonBordersEnabled(borders);
    Style::setInputBordersEnabled(borders);
    Style::setPopupBordersEnabled(borders);
    Style::setCardBordersEnabled(borders);
    lastCornerRadiusScale = corner;
    if (cornerChanged) {
      m_panelManager.requestLayout();
      m_bar.requestLayout();
      m_liveActivity.refresh();
    }
  };
  auto applyPasswordMaskStyle = [this] {
    const auto style = signInSettings(m_configService.config()).passwordMaskStyle == PasswordMaskStyle::RandomIcons
        ? Input::PasswordMaskStyle::RandomIcons
        : Input::PasswordMaskStyle::CircleFilled;
    Input::setPasswordMaskStyle(style);
  };
  auto applyInputConfig = [] { Input::setReadlineShortcutsEnabled(false); };
  applyStyleConfig();
  applyPasswordMaskStyle();
  applyInputConfig();
  m_httpClient.setOfflineMode(offlineMode(m_configService.config()));
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          const LookSettings& look = lookSettings(config);
          return std::tie(look.cornerRadiusScale, look.borders, accessibilitySettings(config).uiScale);
        });
      },
      applyStyleConfig, "style"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(signInSettings(config).passwordMaskStyle); });
      },
      applyPasswordMaskStyle, "password-mask"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<OfflineSettings>(); },
      [this] { m_httpClient.setOfflineMode(offlineMode(m_configService.config())); }, "offline-mode"
  );
}

void Application::initLanguage() {
  i18n::Service::instance().init(localeSettings(m_configService.config()).lang);
  setDesktopEntryLanguage(i18n::Service::instance().requestedLanguage());
  m_liveAppearance.setLanguage(i18n::Service::instance().language());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(localeSettings(config).lang); });
      },
      [this] {
        i18n::Service::instance().setLanguage(localeSettings(m_configService.config()).lang);
        setDesktopEntryLanguage(i18n::Service::instance().requestedLanguage());
        m_liveAppearance.setLanguage(i18n::Service::instance().language());
      },
      "language"
  );
}

void Application::initTheme() {
  m_pluginApi.connect();
  m_themeService.setResolvedCallback([this, lastResolvedThemeMode = std::optional<std::string>{},
                                      lastGeneratedPalette = std::optional<noctalia::theme::GeneratedPalette>{}](
                                         const noctalia::theme::GeneratedPalette& generated, std::string_view mode
                                     ) mutable {
    const std::string resolvedMode(mode);
    const std::string configuredMode(enumToKey(kThemeModes, m_themeService.configuredMode()));
    m_pluginApi.onThemeResolved();
    const std::optional<std::string> previousMode = lastResolvedThemeMode;
    lastResolvedThemeMode = resolvedMode;
    const bool colorsChanged = !lastGeneratedPalette.has_value() || *lastGeneratedPalette != generated;
    lastGeneratedPalette = generated;
    const auto& shellTokens = m_themeService.isLightMode() ? generated.light : generated.dark;
    const auto primary = shellTokens.find("primary");
    // The lock clock sits on a dimmed wallpaper: the light fixed tones keep the gradient legible.
    // The second stop is the fixed tone farthest from the first: in a one-hue palette (the indigo default)
    // tertiary_fixed is nearly primary_fixed, and the gradient and its swatch would read as one flat colour.
    const auto gradientFrom = generated.dark.find("primary_fixed");
    if (gradientFrom != generated.dark.end()) {
      const auto distance = [from = gradientFrom->second](std::uint32_t rgb) {
        int sum = 0;
        for (const unsigned shift : {16U, 8U, 0U}) {
          sum += std::abs(static_cast<int>((rgb >> shift) & 0xFFU) - static_cast<int>((from >> shift) & 0xFFU));
        }
        return sum;
      };
      std::uint32_t to = gradientFrom->second;
      for (const char* token : {"tertiary_fixed", "secondary_fixed", "tertiary", "primary"}) {
        if (const auto it = generated.dark.find(token); it != generated.dark.end() && distance(it->second) > distance(to)) {
          to = it->second;
        }
      }
      m_lockScreen.setClockGradient((gradientFrom->second << 8U) | 0xFFU, (to << 8U) | 0xFFU);
      greeter::setLockClockGradient((gradientFrom->second << 8U) | 0xFFU, (to << 8U) | 0xFFU);
    }
    m_liveAppearance.publish(
        m_themeService.resolvedShellMode(),
        shellThemeMode(themeSettings(m_configService.config())) == ThemeMode::Auto
            ? LiveAppearanceSync::SchemeOrigin::Derived
            : LiveAppearanceSync::SchemeOrigin::Chosen,
        primary != shellTokens.end() ? formatRgbHex(rgbHex(primary->second)) : "",
        themeSettings(m_configService.config()).pureBlackDark
    );
    if (themeSettings(m_configService.config()).toolkitThemes) {
      syncGSettingsColorScheme(m_bus.get(), resolvedMode);
    }
    m_appSettings.onThemeResolved(resolvedMode != "light");
    // Until the hooks module starts there is no hook to run.
    if (colorsChanged && m_hooksModule != nullptr) {
      m_hooksModule->service().fire(HookKind::ColorsChanged);
    }
    if (previousMode.has_value() && *previousMode != resolvedMode) {
      m_desktopWidgetsController.requestUpdate();
    }
    if (previousMode.has_value() && *previousMode != resolvedMode && m_hooksModule != nullptr) {
      m_hooksModule->service().fire(
          HookKind::ThemeModeChanged,
          {{"ANDROMEDA_THEME_MODE", resolvedMode},
           {"ANDROMEDA_THEME_MODE_PREVIOUS", *previousMode},
           {"ANDROMEDA_THEME_MODE_CONFIGURED", configuredMode}}
      );
    }
  });
  if (m_bus != nullptr) {
    m_appSettings.open(*m_bus);
    try {
      m_appMenuRegistrar = std::make_unique<AppMenuRegistrar>(*m_bus);
    } catch (const sdbus::Error& e) {
      kLog.warn("app menu registrar disabled: {}", e.what());
    }
    try {
      m_notificationsModule->openPortal(*m_bus);
    } catch (const sdbus::Error& e) {
      kLog.warn("notification portal disabled: {}", e.what());
    }
  }
  m_themeService.apply();
  m_appSettings.start();
  syncToolkitTheme();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(themeSettings(config).toolkitThemes, themeSettings(config).pureBlackDark);
        });
      },
      [this] { syncToolkitTheme(); }, "toolkit-themes"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed<ThemeConfig>()
            || change.changed<LocationConfig>()
            || change.changed([](const Config& config) {
                 return std::tie(accessibilitySettings(config).highContrast);
               });
      },
      [this] { m_themeService.onConfigReload(); }, "theme"
  );
  m_pluginApi.followTheme();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed<WallpaperConfig>() || change.changed<ThemeConfig>() || change.changed<LocationConfig>();
      },
      [this] { refreshWallpaperBus(); }, "wallpaper-bus"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<AppIconSettings>(); },
      [] { notifyShellAppIconColorizationChanged(); }, "app-icon-colorization"
  );
}

void Application::openDisplay() {
  // EGL init loads Mesa (30 ms idle, 110 ms at login); it starts before the other services and before the first round
  // trip, which waits until the compositor's loop runs, and joins in initUi. Until Mesa is loaded, the start of any
  // other thread waits for it. Mesa uses its own Wayland event queue, and no context is made current on the worker.
  m_wayland.setDisplayHooks({
      .opened =
          [this, sharedGlContext = graphicsSettings(m_configService.config()).sharedGlContext](wl_display* display) {
            m_glSharedInit = std::async(std::launch::async, [this, display, sharedGlContext] {
              m_glShared.initialize(reinterpret_cast<EGLNativeDisplayType>(display), sharedGlContext);
            });
          },
      .closing =
          [this] {
            if (m_glSharedInit.valid()) {
              m_glSharedInit.wait();
            }
          },
  });
  if (!m_wayland.openDisplay()) {
    m_wayland.setDisplayHooks({});
    throw std::runtime_error("no Wayland display");
  }
}

void Application::connectWayland() {
  m_compositorPlatform.initialize();
  m_screenTimeModule = m_services.add<ScreenTimeModule>(m_compositorPlatform, [this] {
    if (m_panelManager.isOpenPanel("control-center") && m_panelManager.isActivePanelContext("detail-screen-time")) {
      m_panelManager.refresh();
    }
  });
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  m_appOpened.initialize(&m_compositorPlatform);
  m_wayland.setTextInputService(&m_textInputService);
  m_wayland.setVirtualKeyboardService(&m_virtualKeyboardService);
}

void Application::initTextureCaches() {
  if (graphicsSettings(m_configService.config()).disableMipmaps) {
    TextureManager::setGlobalMipmapsEnabled(false);
  }
  const bool sharedGlContext = graphicsSettings(m_configService.config()).sharedGlContext;
  // initialize() creates the root context or throws, so the config decides the share group up front.
  auto* sharedGlPtr = sharedGlContext ? &m_glShared : nullptr;
  m_sharedTextureCache.initialize(sharedGlPtr);
  m_asyncTextureCache.initialize(sharedGlPtr);
  m_asyncTextureCache.releaseUnusedOn(m_renderContext.unusedCacheRelease());
  m_asyncTextureCache.releaseIdleOn(m_renderContext.idleCacheExpiry());
  m_thumbnailService.keepReleasedUntil(m_renderContext.idleCacheExpiry());
  m_renderContext.setAsyncTextures(&m_asyncTextureCache);
}

void Application::initKeybindMatchers() {
  auto bindKeybind = [this](KeybindAction action) {
    return [this, action](std::uint32_t sym, std::uint32_t modifiers) {
      return m_configService.matchesKeybind(action, sym, modifiers);
    };
  };
  KeybindMatcher::setMatcher(KeybindAction::Validate, bindKeybind(KeybindAction::Validate));
  KeybindMatcher::setMatcher(KeybindAction::Cancel, bindKeybind(KeybindAction::Cancel));
  KeybindMatcher::setMatcher(KeybindAction::Left, bindKeybind(KeybindAction::Left));
  KeybindMatcher::setMatcher(KeybindAction::Right, bindKeybind(KeybindAction::Right));
  KeybindMatcher::setMatcher(KeybindAction::Up, bindKeybind(KeybindAction::Up));
  KeybindMatcher::setMatcher(KeybindAction::Down, bindKeybind(KeybindAction::Down));
  KeybindMatcher::setMatcher(KeybindAction::TabNext, bindKeybind(KeybindAction::TabNext));
  KeybindMatcher::setMatcher(KeybindAction::TabPrevious, bindKeybind(KeybindAction::TabPrevious));
  KeybindMatcher::setMatcher(KeybindAction::Copy, bindKeybind(KeybindAction::Copy));
  KeybindMatcher::setMatcher(KeybindAction::Save, bindKeybind(KeybindAction::Save));
  KeybindMatcher::setMatcher(KeybindAction::Delete, bindKeybind(KeybindAction::Delete));
  KeybindMatcher::setMatcher(KeybindAction::SelectAll, bindKeybind(KeybindAction::SelectAll));
  KeybindMatcher::setMatcher(KeybindAction::CategoryNext, bindKeybind(KeybindAction::CategoryNext));
  KeybindMatcher::setMatcher(KeybindAction::CategoryPrevious, bindKeybind(KeybindAction::CategoryPrevious));

  Input::setValidateKeyMatcher([this](std::uint32_t sym, std::uint32_t modifiers) {
    return m_configService.matchesKeybind(KeybindAction::Validate, sym, modifiers);
  });
}

bool Application::wallpaperAppRunning() const {
  return m_wallpaperBusService != nullptr && m_wallpaperBusService->appRunning();
}

void Application::refreshWallpaperBus() {
  if (m_wallpaperBusService != nullptr) {
    m_wallpaperBusService->refresh();
  }
}

void Application::reconcileOutputSurfaces() {
  // Canonical bottom-to-top (re)creation order for per-output layer surfaces.
  // This is the ONLY place this order is defined: it runs once after initUi()
  // wiring for first creation and again on every output change, so same-layer
  // stacking (e.g. screen corners above the dock) is identical in both cases.
  // Each owner's onOutputChange() reconciles idempotently against the current
  // output set, so re-running it is safe. initialize() only wires dependencies.
  m_wallpaper.onOutputChange();
  m_bar.onOutputChange();
  m_dock.onOutputChange();
  m_desktopWidgetsController.onOutputChange();
  m_desktopIcons.sync();
  m_lockscreenWidgetsController.onOutputChange();
  m_onScreenKeyboard.onOutputChange();
  m_lockScreen.onOutputChange();
  m_wallpaperDepthModule->sync();
  m_idleGraceOverlay.onOutputChange();
  m_screenFlash.onOutputChange();
  idleInhibitor().onOutputChange();
  m_screenshotService.onOutputChange();
  m_recordingInterface.onOutputChange();
  m_liveActivity.onOutputChange();
  m_windowSwitcher.onOutputChange();
  m_powerOverlay.onOutputChange();
  m_pluginLayerHost.onOutputChange();
  for (const auto& feature : m_features) {
    feature->outputsChanged();
  }
}

void Application::initWaylandCallbacks() {
  m_wayland.setOutputChangeCallback([this] {
    m_focusModule->applyTriggers();
    m_pluginApi.syncOutputs();
    if (BrightnessService* service = brightness(); service != nullptr) {
      service->onOutputsChanged();
    }
    if (m_nightLightModule != nullptr) {
      m_nightLightModule->service().onOutputsChanged();
    }
    m_pluginServiceHost.onOutputChange();
    reconcileOutputSurfaces();
    refreshWallpaperBus();
  });
  clipboardService().setChangeCallback([this] {
    m_scriptApi.setClipboardText(clipboardService().clipboardText());
    m_bar.refresh();
    for (const auto& feature : m_features) {
      feature->clipboardChanged();
    }
  });
  m_scriptApi.setClipboardText(clipboardService().clipboardText());
  m_compositorPlatform.setWorkspaceAlertService(&m_workspaceAlertService);
  m_compositorPlatform.setWorkspaceChangeCallback([this] {
    // Clear alerts for the workspace the user just switched to. Limit to the
    // focused output so activity on one monitor doesn't dismiss alerts on
    // another; fall back to all outputs when no focused output is known.
    if (wl_output* output = m_compositorPlatform.preferredInteractiveOutput(); output != nullptr) {
      (void)m_compositorPlatform.clearActiveWorkspaceAlerts(output);
    } else {
      (void)m_compositorPlatform.clearActiveWorkspaceAlerts();
    }
    m_bar.onWorkspaceChanged();
    m_dock.onWorkspaceChanged();
    m_bar.refreshWindowState();
    m_windowSwitcher.onToplevelChange();
    m_recordingInterface.onWindowsChanged();
    m_powerOverlay.onToplevelChange();
  });
  m_compositorPlatform.setKeyboardLayoutChangeCallback([this] {
    m_bar.refresh();
    m_desktopWidgetsController.requestUpdate();
    for (const auto& feature : m_features) {
      feature->keyboardLayoutChanged();
    }
    if (m_lockScreen.isActive()) {
      m_lockScreen.onKeyboardLayoutChanged();
    }
  });
  if (const auto [outputGlobal, outputVersion] = m_wayland.desktopOutputGlobal(); outputGlobal != 0) {
    m_outputState = std::make_unique<MirrorControl>(
        m_wayland.registry(), outputGlobal, outputVersion, [this] {
          syncFullscreenOutputs();
          m_focusModule->applyTriggers();
          if (m_rotationLock.refresh() && m_panelManager.isOpenPanel("control-center")) {
            m_panelManager.refresh();
          }
        }
    );
    m_rotationLock.setOutputs({
        .connectorWith = [this](std::string_view key) { return m_outputState->connectorWith(key); },
        .property = [this](const std::string& connector, std::string_view key) {
          return m_outputState->property(connector, key);
        },
        .setProperty = [this](const std::string& connector, const std::string& key, const std::string& value) {
          m_outputState->setProperty(connector, key, value);
        },
    });
    m_rotationLock.setChangeCallback([this](bool locked) { m_osdOverlay.show(rotationLockOsdContent(locked)); });
  }
  m_compositorPlatform.setToplevelChangeCallback([this] {
    m_screenTimeModule->service().onFocusChange();
    m_appOpened.onFocusChange();
    m_bar.scheduleHidingUpdate();
    m_dock.scheduleSmartAutoHideReevaluation();
    m_bar.refreshWindowState();
    m_dock.refresh();
    m_windowSwitcher.onToplevelChange();
    m_recordingInterface.onWindowsChanged();
    m_powerOverlay.onToplevelChange();
    syncFullscreenOutputs();
    m_focusModule->applyTriggers();
    if (m_inhibitPortal != nullptr && !m_inhibitPortal->sleepInhibitorAppIds().empty()) {
      syncAppActivity();
    }
    if (m_backgroundPortal != nullptr) {
      m_backgroundPortal->onToplevelsChanged();
    }
  });
  // Only the focused window's title shows at rest (bar island, taskbar); the switcher lists every title.
  m_compositorPlatform.setToplevelTitleCallback([this](bool active) {
    if (active) {
      m_bar.refreshWindowState();
    }
    m_windowSwitcher.onToplevelChange();
  });
  m_wayland.setShellBellCallback([this](const std::string& appId) {
    kLog.debug("system bell from '{}'", appId);
    if (m_soundPlayer != nullptr) {
      m_soundPlayer->play(SoundPlayer::kEventBell);
    } else {
      flashOnAlert();
    }
  });
  m_wayland.setAccessibilityToggledCallback([this](std::uint32_t feature, bool enabled) {
    // Nothing draws over the lock screen's password: it tells of the gesture itself.
    if (m_lockScreen.isActive()) {
      m_lockScreen.onAccessibilityToggled(feature, enabled);
    } else {
      showAccessibilityOsd(m_osdOverlay, feature, enabled, [this](const std::string& key, const std::string& value) {
        m_liveAppearance.set(key, value);
      });
    }
  });
  m_wayland.setZoomFollowCallback([this](std::uint32_t sources) {
    if (m_bus == nullptr) {
      return;
    }
    if (m_accessibilityFollow == nullptr) {
      m_accessibilityFollow = std::make_unique<AccessibilityFollow>(
          m_accessibilityBus,
          [this](std::uint32_t source, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height) {
            m_wayland.sendZoomRect(source, x, y, width, height);
          }
      );
    }
    m_accessibilityFollow->setSources(m_bus->connection(), sources);
  });
  if constexpr (kLockKeysEnabled) {
    m_wayland.setCompositorLockKeysCallback([this]() {
      if (lockKeysConsumersEnabled(m_configService.config())) {
        m_lockKeysService.refreshNow();
      }
    });
    if (lockKeysConsumersEnabled(m_configService.config())) {
      m_lockKeysService.refreshNow();
    }
    m_lockKeysService.setChangeCallback(
        [this](const WaylandSeat::LockKeysState& previous, const WaylandSeat::LockKeysState& current) {
          const Config& config = m_configService.config();
          for (const auto& feature : m_features) {
            feature->lockKeysChanged(previous, current);
          }
          if (configHasLockKeysWidget(config)) {
            m_bar.refresh();
          }
        }
    );
  }
  idleInhibitor().initialize(m_wayland);
  idleInhibitor().setChangeCallback([this] {
    idleManager().setCaffeine(idleInhibitor().enabled());
    syncAppIdleInhibit();
    m_osdOverlay.show(caffeineOsdContent(idleInhibitor().enabled()));
    m_bar.refresh();
    m_desktopWidgetsController.requestUpdate();
    m_panelManager.refreshPanel("control-center");
  });
  idleInhibitor().setLidChangeCallback([this] {
    if (idleSettings(m_configService.config()).keepAwakeOnLid != idleInhibitor().lidKeepAwake()) {
      m_configService.setOverride({"idle", "keep_awake_on_lid"}, idleInhibitor().lidKeepAwake());
    }
    m_settingsWindow.onPowerChanged();
    m_desktopWidgetsController.requestUpdate();
    m_panelManager.refreshPanel("control-center");
  });
}

void Application::initAuxServicesAndHooks() {
  m_hooksModule = m_services.add<HooksModule>(HooksModule::Hooks{
      .run = [this](const std::string& command) { return runShellCommand(command); },
      .runBlocking = [this](const std::string& command) { return runShellCommandBlocking(command); },
  });
  m_nightLightModule = m_services.add<NightLightModule>(
      m_wayland, m_configService, locationService(),
      NightLightModule::Hooks{
          .changed =
              [this] {
                m_bar.refresh();
                m_desktopWidgetsController.requestUpdate();
                m_panelManager.refreshPanel("control-center");
              },
          .feedback = [this] { m_osdOverlay.show(nightLightOsdContent(m_nightLightModule->service())); },
          .reloaded =
              [this] {
                if (m_brightnessModule != nullptr) {
                  m_brightnessModule->syncAmbientLight();
                }
              },
      }
  );
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }

  // Register all wallpaper consumers in the single-callback slot.
  refreshWallpaperAccent();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.changed<ThemeConfig>(); }, [this] { refreshWallpaperAccent(); },
      "wallpaper-accent"
  );
  wallpaperChoices(m_configService).setWallpaperChangeCallback([this] {
    refreshWallpaperAccent();
    const auto wallpaperChanges = m_wallpaper.onStateChange();
    m_pluginApi.syncOutputs();
    m_lockScreen.onWallpaperChanged();
    m_wallpaperDepthModule->sync();
    refreshWallpaperBus();
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
    m_greeterSync.scheduleAuto();
    const auto fireWallpaperChangedHook = [this](const std::string& path, const std::string& connector) {
      m_hooksModule->service().fire(
          HookKind::WallpaperChanged, {{"ANDROMEDA_WALLPAPER_PATH", path}, {"ANDROMEDA_WALLPAPER_CONNECTOR", connector}}
      );
    };
    if (wallpaperChanges.empty()) {
      fireWallpaperChangedHook(wallpaperChoices(m_configService).getPaletteWallpaperPath(), {});
    } else {
      for (const auto& change : wallpaperChanges) {
        fireWallpaperChangedHook(change.path, change.connector);
      }
    }
  });

  m_themeService.setChangeCallback([this] {
    requestAllSurfacesRedraw();
    m_bar.refresh();
    m_desktopWidgetsController.requestUpdate();
    m_lockScreen.onThemeChanged();
    m_onScreenKeyboard.onThemeChanged();
    ContextMenuPopup::relayoutOpen();
    m_settingsWindow.onThemeChanged();
    m_activityWindow.onThemeChanged();
    for (const auto& window : m_agentDesktops) {
      window->onThemeChanged();
    }
    refreshWallpaperBus();
    m_greeterSync.scheduleAuto();
    updateIconColorScheme();
  });
  m_themeService.setFrameFreeze(
      [this](std::uint32_t serial) { return m_wayland.freezeFrame(serial); },
      [this](std::uint32_t serial) { m_wayland.thawFrame(serial); }
  );
  m_wayland.setFrameFrozenCallback([this](std::uint32_t serial) { m_themeService.onFrameFrozen(serial); });

  if (const auto distro = DistroDetector::detect(); distro.has_value()) {
    const auto& label = !distro->prettyName.empty() ? distro->prettyName
        : !distro->name.empty()                     ? distro->name
                                                    : distro->id;
    kLog.info("distro: {}", label);
  } else {
    kLog.info("distro: unknown");
  }

  try {
    m_systemMonitor = std::make_unique<SystemMonitorService>();
    m_scriptApi.setSystemMonitor(m_systemMonitor.get());
  } catch (const std::exception& e) {
    kLog.warn("system monitor service disabled: {}", e.what());
    m_scriptApi.setSystemMonitor(nullptr);
    m_systemMonitor.reset();
  }
  // Bar widgets, desktop widgets and the control center read settings from any section as they draw.
  m_configService.addReloadCallback(
      kEverySetting,
      [this] {
        m_bar.refresh();
        m_desktopWidgetsController.requestLayout();
        m_panelManager.refreshPanel("control-center");
      },
      "redraw"
  );
}

LockBeforeSleep::Hooks Application::lockBeforeSleepHooks() {
  return {
      .enabled = [this] { return shouldLockBeforeSuspend(m_configService.config()); },
      .lockReadyForSleep = [this] { return m_lockScreen.isReadyForSleep(); },
      .lockHeldOrQueued = [this] { return m_lockScreen.isLockHeldOrQueued(); },
      .lockTearingDown = [this] { return m_lockScreen.isTearingDown(); },
      .lock = [this] { return m_lockScreen.lockForSleep(); },
      .prepareLockForSleep = [this] { m_lockScreen.prepareForSleep(); },
      .sleepReady = [this] { m_wayland.sendSleepReady(); },
  };
}

void Application::onSessionSleep(bool sleeping) {
  // Idle grace overlay must not survive suspend; hide on both edges as a fallback when
  // fade-complete cleanup races with process freeze.
  m_idleGraceOverlay.hide();
  if (sleeping) {
    // Sleep-related locks must never offer passwordless unlock: revoke
    // before handling the transition so locks already pending or engaged
    // lose the window, and idempotently again after the lock armed below.
    m_lockScreen.resetGracePeriod();
    // Screen time must not accumulate across suspend even when lock-before-suspend is off.
    m_screenTimeModule->service().setPaused(ScreenTimeService::Suspended, true);
    // The compositor holds the sleep until the lock is on screen or the hooks send sleep_ready.
    m_lockBeforeSleep.onPrepareForSleep(true);
    m_lockScreen.onSessionSleep(true);
    return;
  }
  m_screenTimeModule->service().setPaused(ScreenTimeService::Suspended, false);
  m_lockBeforeSleep.onPrepareForSleep(false);
  m_lockScreen.onSessionSleep(false);
  if (powerConfig() != nullptr) {
    powerConfig()->onResumed();
  }
  kLog.info("system resumed; rechecking night light and auto theme schedules");
  // Drivers may discard glyph textures while suspended without reporting a
  // full graphics reset. Re-rasterize them before the resumed surfaces paint.
  m_renderContext.invalidateGlyphTexturesNextFrame();
  // The lock surface's Wayland frame callback can go stale across suspend
  // (the compositor stops presenting the locked surface, so the callback
  // registered before the stall never fires). That leaves kickFrameLoop()
  // blocked forever and the password field never repaints. Drop the stale
  // callback and force an immediate repaint of the lock surfaces.
  if (m_lockScreen.isActive()) {
    m_lockScreen.forceRepaintAfterResume();
    m_lockScreen.onSystemResumed();
  }
  weatherService().requestRefresh();
  calendarService().requestRefresh();
  m_nightLightModule->service().reevaluateSchedule();
  m_notificationManager.onSystemResumed();
  m_focusModule->timer().apply(focus_timer::Sync{});
  m_focusModule->scheduleUpdate();
  countdownService().onSystemResumed();
  alarmService().onSystemResumed();
  m_alarmsModule->followWake();
  m_awayModule->resumed();
  if (alarmService().needsAwake() && !m_sessionModule->away()) {
    // Awake for an alarm: it goes back to sleep when that is over, unless someone came (the live idle callback).
    m_sleepAfterTimers = IdleActionRequest{.kind = IdleActionKind::Suspend, .command = {}};
  }
  // Auto theme mode schedules with steady_clock timers, which do not advance while
  // suspended. Re-resolve so a day/night boundary crossed during sleep is applied.
  m_themeService.onAutoSchemeChanged();
  // BlueZ property-change signals can be missed across the suspend window, leaving our
  // cached adapter state stale. Re-sync now and again shortly after, since BlueZ may take a
  // moment to restore the adapter on resume.
  if (bluetooth() != nullptr) {
    bluetooth()->refresh();
    m_bluetoothResumeTimer.start(std::chrono::seconds(2), [this] {
      if (bluetooth() != nullptr) {
        bluetooth()->refresh();
      }
    });
  }
  requestAllSurfacesRedraw();
  // The time poll deadline is monotonic and stalls across suspend; refresh clocks now.
  DeferredCall::callLaterIfAlive(m_alive, [this] { m_timeService.forceTick(); });
}

void Application::onPowerStarted(LogindService& logindService, PowerConfigService& powerConfigService) {
  powerConfigService.setChangeCallback([this] {
    m_settingsWindow.onPowerChanged();
    syncScheduledShutdown();
  });
  m_powerOverlay.setPowerKeyHandling(&logindService, &powerConfigService, [this] { return m_lockScreen.isActive(); });
}

void Application::onLogindStarted(LogindService& logindService) {
  m_powerOverlay.setSessionGuard(&sessionGuard());
  sessionGuard().setChangeCallback([this] {
    m_panelManager.refresh();
    m_powerOverlay.onGuardChanged();
    syncLiveActivity();
  });
  kLog.info("logind service active");
  idleInhibitor().setLogindService(&logindService);
  m_alarmsModule->wakeThrough(*m_systemBus, logindService);
}

void Application::onPeopleStarted(PeopleService& service) {
  service.setChangeCallback([this] {
    m_lockScreen.setPeople(people());
    m_panelManager.refresh();
  });
  m_lockScreen.setPeople(&service);
  service.setRangCallback([this](std::uint32_t uid, const std::string& name, bool alarm) {
    m_awayModule->onOthersRing(uid, name, alarm);
  });
  m_powerOverlay.setPeople(&service);
}

void Application::initSystemBusServices() {
  try {
    m_systemBus = std::make_unique<SystemBus>();
    kLog.info("connected to system bus");
  } catch (const std::exception& e) {
    kLog.warn("system dbus disabled: {}", e.what());
    m_systemBus.reset();
  }

  startWaiting(*m_sessionModule);
  startWaiting(*m_awayModule);

  if (m_systemBus != nullptr) {
    startAccounts();
    startDrives();
    addPowerModules();
    addNetworkModule();
    addBluetoothModule();
    if (!m_services.start(m_configService.config())) {
      kLog.error("service modules: {}", m_services.error());
    }
    startKeyboardBacklight();
    startModem();
    m_configService.addReloadCallback(
        // An agent that failed to register is tried again at the next reload.
        [this](const ConfigChangeSet& change) {
          return (signInSettings(m_configService.config()).polkitAgent && m_polkitModule->agent() == nullptr)
              || change.changed([](const Config& config) { return std::tie(signInSettings(config).polkitAgent); });
        },
        [this] { m_polkitModule->syncAgent(); }, "polkit-agent"
    );
  }

  m_configService.addReloadCallback(
      [this](const ConfigChangeSet& change) { return m_services.reads(change); },
      [this] { m_services.reload(m_configService.config(), m_configService.lastChange()); }, "service-modules"
  );
}

void Application::startAccounts() {
  try {
    m_accountsService = std::make_unique<AccountsService>(*m_systemBus);
    m_accountsService->setChangeCallback([this] {
      m_panelManager.refresh();
      m_settingsWindow.onExternalOptionsChanged();
    });
    kLog.info("accounts service active for uid {}", m_accountsService->sessionUid());
  } catch (const std::exception& e) {
    kLog.info("accounts service disabled: {}", e.what());
    m_accountsService.reset();
  }
}

void Application::startDrives() {
  try {
    m_udisksService = std::make_unique<UDisksService>(*m_systemBus);
    m_udisksService->setAutomount(automountDrives(m_configService.config()));
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<AutomountSettings>(); },
        [this] {
          if (m_udisksService != nullptr) {
            m_udisksService->setAutomount(automountDrives(m_configService.config()));
          }
        },
        "automount"
    );
    m_udisksService->setMountedCallback([this](const UDisksService::Mounted& drive) {
      m_notificationManager.addInternal(
          {.appName = i18n::tr("notifications.internal.drive"),
           .summary = i18n::tr("notifications.internal.drive-mounted", "label", drive.label),
           .body = drive.mountPoint,
           .target = NoticeTarget::File{drive.mountPoint},
           .buttons = {
               {"eject", i18n::tr("notifications.internal.drive-eject"),
                [this, blockPath = drive.blockPath](std::uint32_t, const std::string&) {
                  if (m_udisksService != nullptr) {
                    m_udisksService->eject(blockPath);
                  }
                }},
           }}
      );
    });
  } catch (const std::exception& e) {
    kLog.warn("drive automount disabled: {}", e.what());
    m_udisksService.reset();
  }
}

void Application::addPowerModules() {
  m_powerProfilesModule = m_services.add<PowerProfilesModule>(
      *m_systemBus,
      PowerProfilesModule::Hooks{
          .started =
              [this](PowerProfilesService& service) {
                if (service.hasStateSnapshot() && !service.activeProfile().empty()) {
                  m_prevPowerProfileActiveForEvents = service.activeProfile();
                }
              },
          .changed =
              [this](const PowerProfilesState& state, PowerProfilesChangeOrigin origin) {
                m_bar.refresh();
                m_desktopWidgetsController.requestUpdate();
                m_settingsWindow.onPowerChanged();
                m_panelManager.refreshPanel("control-center");
                if (!state.activeProfile.empty()) {
                  onPowerProfileChangedForEvents(state, origin);
                }
                syncLockStreamPause();
              },
      }
  );
  m_upowerModule = m_services.add<UPowerModule>(
      *m_systemBus, m_configService, *m_powerProfilesModule,
      UPowerModule::Hooks{
          .started =
              [this](UPowerService& service) {
                const auto& initialPower = service.state();
                m_batteryHookState.reset(initialPower);
                m_prevBatteryPluggedForEvents =
                    initialPower.isPresent ? std::optional(initialPower.pluggedIn()) : std::nullopt;
                m_batteryWarningMonitor.evaluate(
                    batterySettings(m_configService.config()), service, m_notificationManager
                );
                m_upowerModule->applySourceProfile();
                // The first snapshot lands after startup: show it and give Bluetooth its peripheral batteries.
                if (bluetooth() != nullptr) {
                  bluetooth()->refreshBatteryFromUPower();
                }
                m_bar.refresh();
                m_desktopWidgetsController.requestUpdate();
                m_settingsWindow.onExternalOptionsChanged();
                m_panelManager.refreshPanel("control-center");
              },
          .changed =
              [this](const UPowerChange& change) {
                m_settingsWindow.onPowerChanged();
                if (change.origin != UPowerService::ChangeOrigin::DeviceState) {
                  m_panelManager.refreshPanel("control-center");
                  return;
                }
                onUpowerStateChangedForHooks();
                m_upowerModule->applySourceProfile();
                m_batteryWarningMonitor.evaluate(
                    batterySettings(m_configService.config()), *upower(), m_notificationManager
                );
                sleepAfterTimers();
                tellBatteryFull();
                if (bluetooth() != nullptr) {
                  bluetooth()->refreshBatteryFromUPower();
                }
                m_bar.refresh();
                m_desktopWidgetsController.requestUpdate();
                if (change.deviceCatalogChanged) {
                  m_settingsWindow.onExternalOptionsChanged();
                }
                m_panelManager.refreshPanel("control-center");
              },
          .batteryChanged =
              [this] {
                m_batteryWarningMonitor.evaluate(
                    batterySettings(m_configService.config()), *upower(), m_notificationManager
                );
                sleepAfterTimers();
                tellBatteryFull();
                m_bar.refresh();
              },
          .onBattery =
              [this](bool onBattery) {
                idleManager().setOnBattery(onBattery);
                if (m_systemMonitor != nullptr) {
                  m_systemMonitor->setOnBattery(onBattery);
                }
                syncLockStreamPause();
              },
          // power.charger (docs/system-health.md §4.3): a text OSD in the center island when the charger is plugged
          // or pulled.
          .sourceSwitched =
              [this](const UPowerState& power) {
                m_osdOverlay.show(
                    OsdContent{
                        .kind = OsdKind::PowerProfile,
                        .icon = batteryGlyphName(power.percentage, power.state),
                        .value = i18n::tr(
                            power.onBattery ? "osd.power.on-battery" : "osd.power.charging", "percent",
                            std::format("{:.0f}", power.percentage)
                        ),
                        .showProgress = false,
                    }
                );
              },
      }
  );
}

void Application::addNetworkModule() {
  m_networkModule = m_services.add<NetworkModule>(
      *m_systemBus,
      NetworkModule::Hooks{
          .started =
              [this](INetworkService& service) {
                if (service.hasStateSnapshot()) {
                  m_prevWirelessEnabledForEvents = service.state().wirelessEnabled;
                }
              },
          .changed =
              [this](const NetworkState& state, NetworkChangeOrigin origin) {
                // NetworkManager leaving or returning is not a radio toggle.
                if (network()->available()) {
                  onNetworkStateChangedForEvents(state, origin);
                }
                m_settingsWindow.onConnectivityChanged();
                if (m_proxyModule != nullptr) {
                  m_proxyModule->setNetwork(state);
                }
                m_focusModule->applyTriggers();
                m_bar.refresh();
                m_desktopWidgetsController.requestUpdate();
                m_panelManager.refreshPanel("control-center");
              },
          // Deferred: the agent calls from inside a bus method or from the prompt's own button.
          .secretRequestChanged =
              [this] {
                DeferredCall::callLaterIfAlive(m_alive, [this] {
                  for (const auto& feature : m_features) {
                    feature->syncVpnPrompt();
                  }
                });
              },
      }
  );
}

void Application::addBluetoothModule() {
  auto refreshBluetoothUi = [this] {
    m_settingsWindow.onConnectivityChanged();
    m_bar.refresh();
    m_desktopWidgetsController.requestUpdate();
    m_panelManager.refreshPanel("control-center");
  };
  m_bluetoothModule = m_services.add<BluetoothModule>(
      *m_systemBus, *m_upowerModule,
      BluetoothModule::Hooks{
          .started =
              [this](BluetoothService& service) {
                if (service.hasStateSnapshot()) {
                  m_prevBluetoothPoweredForEvents = service.state().powered;
                }
              },
          .stateChanged =
              [this, refreshBluetoothUi](const BluetoothState& state, BluetoothStateChangeOrigin origin) {
                onBluetoothStateChangedForEvents(state, origin);
                refreshBluetoothUi();
              },
          .devicesChanged =
              [refreshBluetoothUi](const std::vector<BluetoothDeviceInfo>& /*devices*/) { refreshBluetoothUi(); },
          .pairingRequest =
              [this](const BluetoothPairingRequest& request) {
                const auto show = [this, asked = request] {
                  // Who holds the question may have changed while the phone was asked.
                  BluetoothPairingRequest request = asked;
                  if (request.kind != BluetoothPairingKind::None && bluetoothAgent() != nullptr) {
                    request = bluetoothAgent()->pendingRequest();
                  }
                  m_panelManager.refreshPanel("control-center");
                  m_settingsWindow.onConnectivityChanged();
                  std::string device = request.devicePath;
                  if (const auto it = std::ranges::find(bluetooth()->devices(), device, &BluetoothDeviceInfo::path);
                      it != bluetooth()->devices().end() && !it->alias.empty()) {
                    device = it->alias;
                  }
                  m_bluetoothPairingNotice.show(request, device, bluetooth()->isPairing(request.devicePath));
                };
                if (request.kind == BluetoothPairingKind::None) {
                  show();
                  return;
                }
                kLog.info(
                    "bluetooth pairing request: kind {} for {}", static_cast<int>(request.kind), request.devicePath
                );
                // A phone that reported this code over its Link session is confirmed without asking.
                // Only a phone: the report names no device, and a keyboard must not come in with it.
                const auto asking = std::ranges::find(bluetooth()->devices(), request.devicePath, &BluetoothDeviceInfo::path);
                const bool phone = asking != bluetooth()->devices().end() && asking->kind == BluetoothDeviceKind::Phone;
                if (request.kind == BluetoothPairingKind::Confirm && phone && m_linkService != nullptr) {
                  const std::uint64_t id = request.id;
                  // A change of holder reports the question again: the phone is asked once.
                  if (std::exchange(m_phoneAskedPairing, id) == id) {
                    show();
                    return;
                  }
                  m_linkService->confirmBluetoothPairing(request.passkey, [this, show, id, name = asking->alias](bool confirmed) {
                    // The question may have ended, and another one come, while the phone was asked.
                    if (bluetoothAgent() == nullptr || bluetoothAgent()->pendingRequest().id != id) {
                      return;
                    }
                    if (confirmed) {
                      bluetoothAgent()->acceptConfirm(id);
                      notify::info(
                          i18n::tr("notifications.internal.link"),
                          i18n::tr("notifications.internal.link-bluetooth-paired", "device", name),
                          i18n::tr("notifications.internal.link-bluetooth-paired-body"),
                          NoticeTarget::SettingsPage{"bluetooth"}, "andromeda-glyph:bluetooth"
                      );
                    } else {
                      show();
                    }
                  });
                  return;
                }
                show();
              },
      }
  );
}

void Application::startKeyboardBacklight() {
  try {
    m_keyboardBacklightService = std::make_unique<KeyboardBacklightService>(*m_systemBus);
    m_keyboardBacklightService->setChangeCallback([this] {
      for (const auto& feature : m_features) {
        feature->keyboardBacklightChanged();
      }
    });
  } catch (const std::exception& e) {
    kLog.warn("keyboard backlight disabled: {}", e.what());
    m_keyboardBacklightService.reset();
  }
}

void Application::startModem() {
  try {
    m_modemManagerService = std::make_unique<ModemManagerService>(*m_systemBus);
    m_modemManagerService->setChangeCallback([this] {
      m_bar.refresh();
      m_panelManager.refreshPanel("control-center");
    });
    kLog.info("modem manager service active");
  } catch (const std::exception& e) {
    kLog.warn("modem manager service disabled: {}", e.what());
    m_modemManagerService.reset();
  }
}

// PipeWire and WirePlumber need no compositor: they connect before the first Wayland round trip, which waits until the
// compositor's event loop runs.
void Application::startAudioServices() {
  m_pipewireModule = m_services.add<PipeWireModule>(m_fileWatcher);
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  if (pipewire() == nullptr) {
    kLog.warn("pipewire disabled: {}", m_pipewireModule->startError());
    return;
  }
  try {
    m_wirePlumberMixer = std::make_unique<WirePlumberMixer>([svc = pipewire()] { return svc->serverConnected(); });
    pipewire()->setWirePlumberMixer(m_wirePlumberMixer.get());
    m_wirePlumberMixer->setChangeCallback([svc = pipewire()](std::uint32_t id, float volume, bool muted) {
      svc->onMixerVolumeChanged(id, volume, muted);
    });
    m_wirePlumberMixer->setMonoChangeCallback([this] { m_settingsWindow.onExternalOptionsChanged(); });
  } catch (const std::exception& e) {
    kLog.warn("pipewire disabled: {}", e.what());
    // The service keeps a raw pointer to the mixer, so it goes first.
    m_pipewireModule->stop();
    m_wirePlumberMixer.reset();
  }
}

void Application::flashOnAlert() {
  if (accessibilitySettings(m_configService.config()).flashScreenOnAlerts) {
    m_screenFlash.flash();
  }
}

void Application::initBrightnessAndPipewire() {
  m_brightnessModule = m_services.add<BrightnessModule>(
      m_systemBus.get(), m_compositorPlatform, m_dirWatcher, m_configService, locationService(),
      BrightnessModule::Hooks{
          .changed =
              [this](BrightnessService& /*service*/) {
                for (const auto& feature : m_features) {
                  feature->brightnessChanged();
                }
                m_settingsWindow.onBrightnessChanged();
                m_bar.refresh();
                m_panelManager.refreshPanel("control-center");
              },
          .reloaded =
              [this] {
                m_bar.refresh();
                m_panelManager.refreshPanel("control-center");
              },
          .suppressOsd =
              [this](std::chrono::milliseconds duration) {
                if (m_features.empty()) {
                  m_brightnessHoldUntil = std::max(m_brightnessHoldUntil, std::chrono::steady_clock::now() + duration);
                  return;
                }
                for (const auto& feature : m_features) {
                  feature->holdBrightnessDisplay(duration);
                }
              },
          .ambientKelvin = [this](int kelvin) { m_nightLightModule->service().setAmbientKelvin(kelvin); },
          .stepHeld = [this]() -> std::optional<bool> {
            if (m_systemHealthService == nullptr) {
              return std::nullopt;
            }
            return m_systemHealthService->knob("display.brightness_step").value_or(0.0) < 0.0;
          },
      }
  );
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }

  if (m_wirePlumberMixer != nullptr) try {
    m_easyEffectsService = std::make_unique<EasyEffectsService>();
    m_easyEffectsService->refreshAsync();
    m_pipewireSpectrum = std::make_unique<PipeWireSpectrum>(*pipewire());
    m_andromedaAudioProvider = std::make_unique<compositors::andromeda::AndromedaAudioProvider>(
        m_compositorPlatform.andromedaRuntime(), [this] {
          compositors::andromeda::AndromedaAudioProvider::Bands bands{};
          const auto& values = m_pipewireSpectrum->values(m_andromedaAudioListener);
          if (values.size() == bands.size()) {
            std::ranges::copy(values, bands.begin());
          }
          return bands;
        }
    );
    auto applyAndromedaAudioConfig = [this] {
      const bool enabled = compositors::isAndromeda() && compositorLinkSettings(m_configService.config()).audioProvider;
      m_andromedaAudioProvider->setEnabled(enabled);
      if (enabled && m_andromedaAudioListener == 0) {
        m_andromedaAudioListener =
            m_pipewireSpectrum->addChangeListener(64, [this] { m_andromedaAudioProvider->notifyChanged(); });
      } else if (!enabled && m_andromedaAudioListener != 0) {
        m_pipewireSpectrum->removeChangeListener(m_andromedaAudioListener);
        m_andromedaAudioListener = 0;
      }
    };
    applyAndromedaAudioConfig();
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.changed([](const Config& config) {
            return std::tie(compositorLinkSettings(config).audioProvider);
          });
        },
        [this, applyAndromedaAudioConfig] {
          if (m_andromedaAudioProvider != nullptr) {
            applyAndromedaAudioConfig();
          }
        },
        "andromeda-audio"
    );
    m_soundPlayer = std::make_shared<SoundPlayer>();
    m_soundPlayer->setAlertCallback([this] { flashOnAlert(); });

    auto applySoundConfig = [this] {
      if (m_soundPlayer == nullptr) {
        return;
      }

      const auto& audio = audioSettings(m_configService.config());
      m_soundPlayer->setShellSoundsEnabled(audio.enableSounds);
      m_soundPlayer->setVolume(audio.soundVolume);
      m_soundPlayer->setTheme("freedesktop");
      m_soundPlayer->setEventEnabled(SoundPlayer::kEventVolumeChange, audio.enableVolumeSounds);
      m_soundPlayer->setEventEnabled(SoundPlayer::kEventNotification, audio.enableNotificationSounds);
      m_soundPlayer->setEventEnabled(SoundPlayer::kEventPowerPlug, true);
      m_soundPlayer->setEventEnabled(SoundPlayer::kEventPowerUnplug, true);
      m_soundPlayer->setEventEnabled(SoundPlayer::kEventScreenCapture, audio.enableScreenshotSounds);
    };
    applySoundConfig();
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) { return change.changed<AudioConfig>(); }, applySoundConfig, "sound"
    );
  } catch (const std::exception& e) {
    kLog.warn("pipewire disabled: {}", e.what());
    m_soundPlayer.reset();
    m_andromedaAudioProvider.reset();
    m_andromedaAudioListener = 0;
    m_pipewireSpectrum.reset();
    m_easyEffectsService.reset();
    // The service keeps a raw pointer to the mixer, so it goes first.
    m_pipewireModule->stop();
    m_wirePlumberMixer.reset();
  }

  const std::weak_ptr<SoundPlayer> soundPlayer = m_soundPlayer;
  m_scriptApi.setLoadSoundHook(
      [soundPlayer](
          std::uint64_t ownerId, const std::string& name, const std::string& path
      ) -> std::optional<std::string> {
        const auto player = soundPlayer.lock();
        if (player == nullptr) {
          return "sound playback is unavailable";
        }
        return player->loadPluginSound(ownerId, name, std::filesystem::path(path));
      }
  );
  m_scriptApi.setPlaySoundHook([soundPlayer](std::uint64_t ownerId, const std::string& name) {
    if (const auto player = soundPlayer.lock()) {
      player->playPluginSound(ownerId, name);
    }
  });
  m_scriptApi.setUnloadPluginSoundsHook([soundPlayer](std::uint64_t ownerId) {
    if (const auto player = soundPlayer.lock()) {
      player->unloadPluginSounds(ownerId);
    }
  });
}

void Application::initEarlySessionBusAndTray() {
  try {
    m_bus = std::make_unique<SessionBus>();
    kLog.info("connected to session bus");
    m_screenshotService.setSessionBus(m_bus.get());
    m_lockClient = std::make_unique<LockClient>(*m_bus);
    m_lockScreen.setRemote(m_lockClient.get());
    AtspiBridge::instance().start(m_bus->connection(), "andromeda-shell");
    Announcer::instance().setHidden([this] { return m_lockScreen.isActive(); });
  } catch (const std::exception& e) {
    // i18n is initialized later, in initStyleThemeAndWayland(), so hold the reason
    // and report it once translations are available.
    kLog.warn("dbus disabled: {}", e.what());
    m_earlySessionBusError = std::string(e.what());
    return;
  }

  m_trayService = std::make_unique<TrayService>(*m_bus);
  m_trayService->setChangeCallback([this] {
    syncAppActivity();
    m_bar.refresh();
    m_trayMenu.onTrayChanged();
    for (const auto& feature : m_features) {
      feature->trayChanged();
    }
  });
  m_trayService->setMenuToggleCallback(
      [this](const std::string& itemId, float contentScale, const TrayMenuAnchor& anchor) {
        m_trayMenu.toggleForItem(itemId, contentScale, anchor);
      }
  );
  startTrayService();
}

void Application::switchUser(const std::string& login, const std::string& name) {
  if (people() == nullptr) {
    return;
  }
  const auto go = [this, login, name] {
    people()->switchTo(login, [this, name](const std::string&) {
      m_toastOverlay.show(i18n::tr("lockscreen.people.failed", "name", name));
    });
  };
  if (const PipeWireService* pipewire = this->pipewire(); pipewire != nullptr) {
    const auto& captures = pipewire->privacyState().captures;
    const auto call = std::ranges::find_if(captures, [](const PrivacyCapture& capture) {
      return capture.kind == PrivacyCaptureKind::Microphone && capture.processId != static_cast<std::uint32_t>(::getpid());
    });
    if (call != captures.end()) {
      m_powerOverlay.askSwitch(call->appName, name, go);
      return;
    }
  }
  go();
}

void Application::notifyFailedUnlocks(const std::vector<std::int64_t>& rejectedAtMs) {
  if (rejectedAtMs.empty()) {
    return;
  }
  std::string times;
  const auto* zone = std::chrono::current_zone();
  for (const std::int64_t ms : rejectedAtMs) {
    const auto local = zone->to_local(std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds(ms)));
    times += std::format("{}{:%H:%M}", times.empty() ? "" : ", ", std::chrono::floor<std::chrono::minutes>(local));
  }
  m_notificationManager.addInternal(
      {.appName = kShellNotificationAppName,
       .summary = i18n::tr("lockscreen.failed-unlocks.summary", "count", rejectedAtMs.size()),
       .body = i18n::tr("lockscreen.failed-unlocks.body", "times", times),
       .target = NoticeTarget::SettingsPage{"lock-screen"}}
  );
}

BrightnessService* Application::brightness() const noexcept {
  return m_brightnessModule != nullptr ? m_brightnessModule->service() : nullptr;
}

void Application::initSessionBusServices() {
  if (m_bus != nullptr) {
    startSessionWatches();
    publishBusObjects();
    startSystemHealth();
    startPortals();
    startPhones();
    startMedia();
    startWaiting(*m_notificationsModule);
    m_configService.addReloadCallback(
        // A lost or never made bus registration is tried again at the next reload.
        [this](const ConfigChangeSet& change) {
          return change.changed<NotificationSettings>() || m_notificationsModule->needsSync();
        },
        [this] { m_notificationsModule->syncDaemon(); }, "notification-daemon"
    );
    m_secretServiceWatch.start(*m_bus, secretServiceConsumers());
  }

  startWaiting(*m_locationModule);
  startWaiting(*m_calendarModule);
  if (m_calendarBusModule != nullptr) {
    startWaiting(*m_calendarBusModule);
  }
  startWaiting(*m_alarmsModule);

  m_notesModule = m_services.add<NotesModule>(m_configService, m_notificationManager);
  if (m_bus != nullptr) {
    m_proxyModule = m_services.add<ProxyModule>(
        *m_bus, m_notificationManager,
        ProxyModule::Hooks{.changed = [this] { m_settingsWindow.onProxyChanged(); }}
    );
  }
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  if (m_proxyModule != nullptr && network() != nullptr && network()->hasStateSnapshot()) {
    m_proxyModule->setNetwork(network()->state());
  }
  followLocationAndWeather();
}

void Application::startSessionWatches() {
  try {
    m_sessionActivity = std::make_unique<SessionActivityWatch>(*m_bus);
    m_sessionActivity->addSleepListener([this](bool sleeping) { onSessionSleep(sleeping); });
    m_sessionActivity->addDriversListener([this](bool awake) {
      if (m_systemMonitor != nullptr) {
        m_systemMonitor->setDriversAwake(awake);
      }
    });
    m_sessionActivity->addChangeListener([this] { m_focusModule->applyTriggers(); });
    m_sessionActivity->addIdleListener([this](bool idle) {
      m_screenTimeModule->service().setPaused(ScreenTimeService::Idle, idle);
    });
  } catch (const std::exception& e) {
    kLog.warn("session activity watch disabled: {}", e.what());
    m_sessionActivity.reset();
  }
  try {
    m_launcherEntries = std::make_unique<LauncherEntryWatch>(*m_bus, [this] {
      m_liveActivities.setAppProgress(m_launcherEntries->progress());
      m_bar.refresh();
      m_dock.refresh();
    });
  } catch (const std::exception& e) {
    kLog.warn("app progress disabled: {}", e.what());
  }
  try {
    m_debugService = std::make_unique<DebugService>(*m_bus, m_notificationManager);
    kLog.info("debug service active on dev.andromeda.Debug");
  } catch (const std::exception& e) {
    kLog.warn("debug service disabled: {}", e.what());
    m_debugService.reset();
  }
}

void Application::publishBusObjects() {
  try {
    m_andromedaShellService = std::make_unique<AndromedaShellService>(
        *m_bus, m_notificationManager, m_calculator, countdownService(), alarmService(),
        [this](bool on) { return setOutputPower(on); }, [this] { return m_compositorPlatform.allOutputsOff(); },
        [this] { return m_lockScreen.lockFromPhone(); },
        AndromedaShellService::TextActions{
            .searchWeb =
                [this](const std::string& text, const std::string& activationToken) {
                  if (m_lockScreen.isActive()) {
                    return false;
                  }
                  return WebSearchProvider(launcherActivationOf(m_panelManager), &m_compositorPlatform)
                      .search(text, activationToken);
                },
            .readText =
                [this](const std::string& text) {
                  auto* speech = m_shellServices.find<SpeechFeatures>();
                  if (m_lockScreen.isActive() || speech == nullptr) {
                    return false;
                  }
                  speech->readAloud(text);
                  return true;
                },
        }
    );
  } catch (const std::exception& e) {
    kLog.warn("org.andromeda.Shell1 disabled: {}", e.what());
    m_andromedaShellService.reset();
  }
  if (m_andromedaShellService != nullptr) {
    try {
      m_calendarBusModule =
          m_services.addWaiting<CalendarBusModule>(*m_bus, calendarService(), weatherService(), m_configService);
    } catch (const std::exception& e) {
      kLog.warn("org.andromeda.Calendar1 disabled: {}", e.what());
    }
  }
  // On the name that Shell1 owns.
  if (m_andromedaShellService != nullptr) {
    try {
      m_alarmsModule->publish(*m_bus);
    } catch (const std::exception& e) {
      kLog.warn("org.andromeda.Alarms1 disabled: {}", e.what());
    }
  }
  if (m_andromedaShellService != nullptr) {
    try {
      m_wallpaperBusService = std::make_unique<WallpaperBusService>(
          *m_bus, m_configService, [this]() -> const std::vector<WaylandOutput>& { return m_wayland.outputs(); },
          [this] { return m_themeService.isLightMode(); }
      );
    } catch (const std::exception& e) {
      kLog.warn("org.andromeda.Wallpaper1 disabled: {}", e.what());
    }
  }
}

void Application::startSystemHealth() {
  try {
    m_systemHealthService = std::make_unique<SystemHealthService>(*m_bus);
    m_systemHealthService->setChangeCallback([this] {
      const SystemRule* critical = m_systemHealthService->rule("battery.critical");
      m_batteryWarningMonitor.setSystemCriticalAlertOwned(
          critical != nullptr && critical->enabled && critical->error.empty()
      );
      m_settingsWindow.onPowerChanged();
    });
    m_systemHealthService->setKnobCallback([this] {
      m_brightnessModule->applyStep();
      m_focusModule->applyRuleDoNotDisturb();
    });
  } catch (const std::exception& e) {
    kLog.warn("system health client disabled: {}", e.what());
    m_systemHealthService.reset();
  }
}

void Application::startPortals() {
  try {
    m_inhibitPortal = std::make_unique<InhibitPortal>(*m_bus, logind());
    m_inhibitPortal->setChangeCallback([this] {
      m_powerOverlay.onToplevelChange();
      syncAppActivity();
      syncAppIdleInhibit();
    });
    m_powerOverlay.setInhibitPortal(m_inhibitPortal.get());
    m_backgroundPortal = std::make_unique<BackgroundPortal>(
        *m_bus,
        [this] {
          BackgroundPortal::AppStates states;
          for (const auto& appId : m_wayland.runningAppIds()) {
            states[appId] = 1;
          }
          if (const auto active = m_wayland.activeToplevel(); active.has_value() && !active->appId.empty()) {
            states[active->appId] = 2;
          }
          return states;
        },
        [this](const std::string& appId, const std::string& name) {
          if (m_backgroundActivityMonitor != nullptr) {
            m_backgroundActivityMonitor->notifyPortalBackground(appId, name);
          }
        }
    );
    m_globalShortcutsPortal = std::make_unique<GlobalShortcutsPortal>(*m_bus, m_wayland);
    m_screenRecorder = std::make_unique<ScreenRecorder>(*m_bus, m_notificationManager, m_compositorPlatform);
    m_recordingInterface.setControlsVisibilityCallback([this] { syncLiveActivity(); });
    m_screenRecorder->setActiveCallback([this]() {
      m_recordingInterface.sync();
      syncLiveActivity();
      m_desktopWidgetsController.requestUpdate();
    });
    if (m_systemBus != nullptr) {
      m_hotspot = std::make_unique<NmHotspot>(*m_systemBus);
      m_hotspot->setChangeCallback([this] {
        m_desktopWidgetsController.requestUpdate();
        m_settingsWindow.onConnectivityChanged();
        m_panelManager.refreshPanel("control-center");
      });
    }
  } catch (const sdbus::Error& e) {
    kLog.warn("inhibit, background or global shortcuts portal disabled: {}", e.what());
  }
}

void Application::startPhones() {
  try {
    m_linkService = std::make_unique<LinkService>(*m_bus, m_notificationManager, clipboardService(), m_soundPlayer);
    m_linkService->setChangeCallback([this]() {
      m_bar.refresh();
      m_liveActivity.refresh();
      m_desktopWidgetsController.requestUpdate();
      m_settingsWindow.onPhonesChanged();
      if (m_panelManager.isOpenPanel("control-center") || m_panelManager.isOpenPanel("phone")) {
        m_panelManager.refresh();
      }
      if (m_lockScreen.isActive()) {
        m_lockScreen.requestUpdate();
      }
    });
    m_linkService->setActivityCallback([this]() {
      syncLiveActivity();
      if (m_lockScreen.isActive()) {
        m_lockScreen.requestUpdate();
      }
    });
    m_lockScreen.setPhoneServices(m_linkService.get());
    m_quickShareService = std::make_unique<QuickShareService>(*m_bus, m_notificationManager, clipboardService());
    m_quickShareService->setChangeCallback([this]() { m_panelManager.refreshPanel("control-center"); });
  } catch (const sdbus::Error& e) {
    kLog.warn("link client disabled: {}", e.what());
  }
}

void Application::startMedia() {
  m_mprisModule = m_services.add<MprisModule>(*m_bus);
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  if (mpris() != nullptr) {
    mpris()->setChangeCallback([this] {
      ipc_events::media(*mpris());
      for (const auto& feature : m_features) {
        feature->mediaChanged();
      }
      m_bar.refresh();
      m_panelManager.refreshPanel("live");
      m_liveActivity.refresh();
      m_desktopWidgetsController.requestUpdate();
      if (m_lockScreen.isActive()) {
        m_lockScreen.requestUpdate();
      }
      m_panelManager.refreshPanel("control-center");
    });
    m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, mpris(), &weatherService(), &m_httpClient);
    kLog.info("mpris discovery active");
  } else {
    const std::string& error = m_mprisModule->startError();
    kLog.warn("mpris disabled: {}", error);
    m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, nullptr, &weatherService(), &m_httpClient);
    m_notificationManager.addInternal(
        {.appName = kShellNotificationAppName,
         .summary = i18n::tr("notifications.internal.mpris-disabled"),
         .body = error,
         .target = NoticeTarget::SettingsPage{"problems"},
         .urgency = Urgency::Low}
    );
  }
}

void Application::followLocationAndWeather() {
  // LocationService is the single source of "where am I": push its resolved coordinates to the
  // weather service, night light, and theme auto mode. Fixed
  // sunrise/sunset live in [location] and reach night light/theme through their config reloads.
  auto pushLocation = [this] {
    GammaService& gamma = m_nightLightModule->service();
    gamma.setLocationResolving(locationService().resolving());
    const auto location = locationService().resolvedLocation();
    if (location.has_value()) {
      weatherService().setLocation(
          WeatherCoordinates{.latitude = location->latitude, .longitude = location->longitude}, location->name,
          location->sourceLabel
      );
      gamma.setResolvedCoordinates(location->latitude, location->longitude);
      m_themeService.setAutoCoordinates(location->latitude, location->longitude);
    } else {
      weatherService().setLocation(std::nullopt, {}, {});
      gamma.setResolvedCoordinates(std::nullopt, std::nullopt);
      m_themeService.setAutoCoordinates(std::nullopt, std::nullopt);
    }
  };
  pushLocation();
  locationService().addChangeCallback([this, pushLocation] {
    pushLocation();
    m_brightnessModule->applySchedule();
    m_bar.refresh();
    m_desktopWidgetsController.requestLayout();
    m_panelManager.refreshPanel("control-center");
  });
  weatherService().addChangeCallback([this] {
    m_bar.refresh();
    m_desktopWidgetsController.requestLayout();
    if (m_lockScreen.isActive()) {
      m_lockScreen.requestUpdate();
    }
    m_panelManager.refreshPanel("control-center");
  });
}

void Application::startTrayService() {
  if (m_bus == nullptr || m_trayService == nullptr) {
    return;
  }

  try {
    m_trayService->start();
  } catch (const std::exception& e) {
    kLog.warn("tray watcher disabled: {}", e.what());
  }
}

void Application::tellBatteryFull() {
  const BatteryState now = upower()->state().state;
  if (std::exchange(m_lastBatteryState, now) == BatteryState::Charging && now == BatteryState::FullyCharged) {
    m_eyeFeed.tell(BarEyeFeed::News::Done);
  }
}

bool Application::fullscreenShown(wl_output* output) const {
  if (m_outputState == nullptr || !m_outputState->ready()) {
    return m_wayland.hasFullscreenToplevel(output);
  }
  return std::ranges::any_of(m_wayland.outputs(), [this, output](const auto& entry) {
    return (output == nullptr || entry.output == output)
        && m_outputState->property(entry.connectorName, "fullscreen") == "1";
  });
}

std::optional<std::string> Application::fullscreenApp() const {
  if (m_outputState == nullptr || !m_outputState->ready()) {
    return m_wayland.fullscreenAppId();
  }
  for (const auto& entry : m_wayland.outputs()) {
    if (m_outputState->property(entry.connectorName, "fullscreen") == "1") {
      return m_outputState->property(entry.connectorName, "fullscreen_app");
    }
  }
  return std::nullopt;
}

void Application::syncFullscreenOutputs() {
  std::vector<wl_output*> fullscreen;
  for (const auto& output : m_wayland.outputs()) {
    if (fullscreenShown(output.output)) {
      fullscreen.push_back(output.output);
    }
  }
  m_bar.setFullscreenOutputs(fullscreen);
  m_liveActivity.setFullscreenOutputs(std::move(fullscreen));
}
