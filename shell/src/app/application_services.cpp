#include "app/main_loop.h"
#include "net/uri.h"
#include "protocols/async_file_writer.h"
#include "protocols/bus_names.h"
#include "protocols/shell_socket.h"
#include "protocols/xdg_dirs.h"
#include "config/app_icon_settings.h"
#include "application.h"
#include "a11y/atspi_bridge.h"
#include "application_internal.h"
#include "capture/screen_recorder.h"
#include "compositors/andromeda/andromeda_audio_provider.h"
#include "compositors/compositor_detect.h"
#include "config/config_types.h"
#include "core/blocking_pool.h"
#include "core/build_info.h"
#include "core/deferred_call.h"
#include "core/shared_worker.h"
#include "render/core/image_file_loader.h"
#include "theme/accent_pick.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/process/async_process_manager.h"
#include "core/process/process.h"
#include "dbus/andromeda/calendar_bus_service.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/andromeda/alarm_bus_service.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/idle/screensaver_poll_source.h"
#include "dbus/idle/screensaver_service.h"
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
#include "dbus/sensor/ambient_light_service.h"
#include "dbus/polkit/polkit_poll_source.h"
#include "dbus/polkit/polkit_session_support.h"
#include "dbus/portal/global_shortcuts_portal.h"
#include "dbus/portal/background_portal.h"
#include "dbus/portal/inhibit_portal.h"
#include "dbus/portal/settings_portal.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/session_bus.h"
#include "app/picture_text_features.h"
#include "app/speech_features.h"
#include "shell/announcer.h"
#include "shell/hover_click/hover_click_panel.h"
#include "shell/osd/accessibility_osd.h"
#include "shell/lockscreen/lock_client.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/tray/tray_service.h"
#include "dbus/udisks/udisks_service.h"
#include "dbus/upower/upower_service.h"
#include "debug/debug_service.h"
#include "i18n/i18n.h"
#include "dbus/desktop_file_ops.h"
#include "shell/live_activity/file_job_face.h"
#include "app/store_install_face.h"
#include "dbus/launcher_entry_watch.h"
#include "i18n/i18n_service.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_events.h"
#include "launcher/app_provider.h"
#include "launcher/clipboard_provider.h"
#include "launcher/dmenu_provider.h"
#include "launcher/emoji_provider.h"
#include "launcher/math_provider.h"
#include "launcher/plugin_launcher_provider.h"
#include "launcher/session_provider.h"
#include "launcher/wallpaper_provider.h"
#include "launcher/web_search_provider.h"
#include "launcher/window_provider.h"
#include "net/url_open.h"
#include "notification/notification_settings.h"
#include "notification/notifications.h"
#include "time/time_format.h"
#include "pipewire/pipewire_poll_source.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/pipewire_spectrum.h"
#include "pipewire/pipewire_spectrum_poll_source.h"
#include "pipewire/sound_player.h"
#include "pipewire/wireplumber_mixer.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "scripting/plugin_ipc.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "scripting/script_runtime.h"
#include "shell/clipboard/clipboard_panel.h"
#include "shell/clipboard/clipboard_paste.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/launcher/launcher.h"
#include "shell/panel/plugin_panel.h"
#include "shell/network/vpn_prompt_panel.h"
#include "shell/polkit/polkit_panel.h"
#include "shell/session/session_action_meta.h"
#include "shell/session/session_ipc.h"
#include "shell/settings/settings_pages.h"
#include "shell/setup/setup_keep_prompt.h"
#include "shell/setup_wizard/setup_wizard_panel.h"
#include "shell/test/test_panel.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/bar/widgets/tray_drawer_panel.h"
#include "shell/wallpaper/panel/wallpaper_panel.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "shell/auth/clock_style.h"
#include "system/accessibility_follow.h"
#include "system/brightness_schedule.h"
#include "system/brightness_service.h"
#include "system/distro_info.h"
#include "system/easyeffects_service.h"
#include "system/keyboard_backlight_service.h"
#include "system/system_monitor_service.h"
#include "ui/app_icon_colorization.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/input.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/dialogs/glyph_picker_dialog.h"
#include "theme/toolkit_theme_files.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <mutex>
#include <atomic>
#include <array>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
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

  constexpr auto kUndimFade = std::chrono::milliseconds(400);

  // Kept for the shell that starts after a crash, one file per session of this user.
  std::filesystem::path dimmedLevelsPath() {
    const std::string runtime = xdg::runtimeDir();
    const char* display = std::getenv("WAYLAND_DISPLAY");
    if (runtime.empty() || display == nullptr || display[0] == '\0') {
      return {};
    }
    return shell_runtime::path(runtime, "andromeda/dimmed-", display, "");
  }

  // False for a display that is unplugged, and for one whose control is not found yet.
  bool brightnessReachable(const BrightnessService& brightness, const std::string& id) {
    const BrightnessDisplay* display = brightness.findDisplay(id);
    return display != nullptr && display->controllable;
  }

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

  // Installed by the andromeda-depth package and its model.
  constexpr const char* kDepthHelper = "/usr/lib/andromeda/andromeda-depth";
  constexpr const char* kDepthModel = "/usr/share/andromeda/depth/depth-anything-v2-small-q7.onnx";
  constexpr std::uint64_t kDepthMinAvailableKb = 1024ULL * 1024;
} // namespace

void Application::syncScheduledShutdown() {
  syncLiveActivity();
  m_shutdownWarnTimer.stop();
  if (m_powerConfigService == nullptr || m_powerConfigService->state().scheduledUsec == 0) {
    return;
  }
  using namespace std::chrono;
  const auto at = system_clock::time_point(microseconds(m_powerConfigService->state().scheduledUsec));
  const auto left = duration_cast<seconds>(at - system_clock::now());
  const std::string& scheduled = m_powerConfigService->state().scheduledAction;
  // The "dry-" kinds only test logind's schedule; the session end would power off for real.
  if (scheduled != "poweroff" && scheduled != "reboot" && scheduled != "halt") {
    return;
  }
  // One minute before, the session end takes over from logind: apps get the close request and the countdown alert
  // (with Cancel) is the last warning, so a logind power-off never cuts open windows.
  const auto handOver = [this] {
    const std::string action = m_powerConfigService->state().scheduledAction == "reboot" ? "reboot" : "shutdown";
    // Refused (no layer shell for the sheet): logind keeps its schedule and runs it itself.
    if (m_ipcService.execute("power-overlay end " + action).starts_with("ok")) {
      m_powerConfigService->cancelScheduledShutdown();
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
        const bool reboot = m_powerConfigService->state().scheduledAction == "reboot";
        notify::info("Andromeda",
                     i18n::tr(reboot ? "control-center.power-menu.scheduled-reboot-soon"
                                     : "control-center.power-menu.scheduled-shutdown-soon",
                              "minutes", std::to_string(mark.count())),
                     i18n::tr("control-center.power-menu.scheduled-body"));
        syncScheduledShutdown();
      });
      return;
    }
  }
}

// Everything running, by priority: call, copied text, speech, screen recording, a session end that waits, timers, paused jobs, shutdown, file
// jobs of every app, file transfer. The center island shows the first but the timers; the live places of a bar show each.
void Application::syncLiveActivity() {
  std::vector<LiveActivity> items;
  const bool watched = m_notificationManager.screenShared() || (m_screenRecorder != nullptr && m_screenRecorder->active());
  m_liveActivities.setWatched(watched);
  if (m_linkService != nullptr) {
    if (const auto call = m_linkService->activeCall(); call.has_value() && !(call->ringing && m_linkService->callHeld())) {
      LiveActivity activity{
          .key = "call",
          .glyph = "phone",
          .title = watched ? i18n::tr("live-activity.call") : call->caller,
          .subtitle = !call->ringing ? watched ? std::string() : call->device
              : watched              ? i18n::tr("live-activity.call-incoming")
                                     : i18n::tr("live-activity.call-ringing", "device", call->device),
          .nameless = watched,
          .open = [this](wl_output* output) {
            m_panelManager.openPanel("control-center", PanelOpenRequest{.output = output, .context = "detail-phone"});
          },
      };
      const LinkDeviceInfo* phone = m_linkService->info(call->deviceId);
      if (call->ringing && phone != nullptr && phone->callAnswer) {
        activity.subtitle = i18n::tr("live-activity.call-incoming");
        activity.actionGlyph = "phone";
        activity.action = [this, id = call->deviceId] { m_linkService->answerCall(id); };
        activity.actionGood = true;
        activity.secondaryGlyph = "phone-off";
        activity.secondaryAction = [this, id = call->deviceId] { m_linkService->declineCall(id); };
        activity.secondaryDestructive = true;
        activity.thirdGlyph = "bell-off";
        activity.thirdAction = [this, id = call->deviceId] { m_linkService->muteCall(id); };
        activity.overFullscreen = true;
      } else if (call->ringing) {
        activity.actionGlyph = "phone-off";
        activity.action = [this, id = call->deviceId] { m_linkService->declineCall(id); };
        activity.actionDestructive = true;
        activity.secondaryGlyph = "bell-off";
        activity.secondaryAction = [this, id = call->deviceId] { m_linkService->muteCall(id); };
        activity.overFullscreen = true;
      } else {
        activity.actionGlyph = "phone-off";
        activity.action = [this, id = call->deviceId] { m_linkService->declineCall(id); };
        activity.actionDestructive = true;
        activity.since = call->since;
      }
      items.push_back(std::move(activity));
    }
  }
  // What became of copied text answers the user's last act; a script download rests behind speech.
  const auto add = [&items, watched](std::string key, std::optional<LiveActivity> activity, bool card) {
    if (activity.has_value()) {
      activity->key = std::move(key);
      activity->card = card;
      if (watched && activity->ownText) {
        activity->subtitle.clear();
      }
      items.push_back(std::move(*activity));
    }
  };
  if (m_pictureText) {
    add("picture-text", m_pictureText->notice(), true);
  }
  if (m_speech) {
    add("speech", m_speech->activity(), true);
  }
  if (m_pictureText) {
    add("picture-text-download", m_pictureText->download(), false);
  }
  // The recording's own controls say the same.
  if (m_screenRecorder != nullptr && m_screenRecorder->active() && !m_recordingInterface.controlsShown()) {
    items.push_back(LiveActivity{
        .key = "recording",
        .glyph = "video",
        .title = i18n::tr("live-activity.recording"),
        .placeTitle = i18n::tr("live-activity.place-recording"),
        .actionGlyph = "player-stop",
        .action = [this] { (void)m_screenRecorder->toggle(); },
        .since = m_screenRecorder->recordingSince(),
        .compact = LiveActivity::Compact::Recording,
    });
  }
  // A session end that waits while the user saves in an open app (DESIGN.md D3): a click brings its sheet back.
  if (const auto& waiting = m_powerOverlay.waiting(); waiting.has_value()) {
    items.push_back(LiveActivity{
        .key = "session-end",
        .glyph = session_action::defaultGlyph(waiting->action),
        .title = i18n::trp("control-center.power-menu.end." + waiting->action + ".waiting",
                           static_cast<long>(waiting->apps)),
        .actionGlyph = "close",
        .action = [this] { m_powerOverlay.hide(); },
        .open = [this](wl_output* /*output*/) { m_powerOverlay.resumeEnd(); },
    });
  }
  // All timers of the user share one place, which says the next to end; the timer card has the others.
  if (std::vector<countdown::Item> timers = m_countdownService.timers().sorted(); !timers.empty()) {
    if (const auto held = std::ranges::find(timers, m_pausedInBar, &countdown::Item::id);
        held != timers.end() && held->state == countdown::State::Paused && timers.front().state != countdown::State::Done) {
      std::swap(timers.front(), *held);
    }
    const countdown::Item& first = timers.front();
    const bool done = first.state == countdown::State::Done;
    const bool paused = first.state == countdown::State::Paused;
    const std::string time = m_countdownService.endText(first);
    const std::string when = paused ? i18n::tr("timer.is-paused") : i18n::tr(done ? "timer.ended-at" : "timer.ends-at", "time", time);
    LiveActivity activity{
        .key = "timer",
        .glyph = done ? "bell-ringing" : "hourglass",
        .title = watched ? i18n::tr("timer.title") : CountdownService::title(first),
        .subtitle = timers.size() == 1
            ? when
            : i18n::tr("timer.after-more", "first", when, "count", std::to_string(timers.size() - 1)),
        .actionGlyph = done ? "check" : paused ? "player-play" : "player-pause",
        .action = [this, id = first.id, done, paused] {
          if (done) {
            (void)m_countdownService.stop(id);
          } else if (paused) {
            (void)m_countdownService.resume(id);
          } else {
            m_pausedInBar = id;
            m_pausedInBarEnd.start(std::chrono::seconds(4), [this] {
              m_pausedInBar = 0;
              syncLiveActivity();
            });
            (void)m_countdownService.pause(id);
          }
        },
        .timers = LiveActivity::Timers{.first = first, .count = timers.size()},
        .panel = "timer",
    };
    if (watched) {
      activity.timers->first.name.clear();
    }
    if (!done) {
      activity.secondaryGlyph = "close";
      activity.secondaryAction = [this, id = first.id] { (void)m_countdownService.stop(id); };
    }
    items.push_back(std::move(activity));
  }
  // Each resident notice (x-andromeda-resident, a paused job) rests here until its sender closes it, newest first.
  for (const Notification& notice : m_notificationManager.all() | std::views::reverse) {
    if (!notice.resident) {
      continue;
    }
    const auto glyphFor = [](const std::string& key) {
      return key == "resume" ? "player-play" : key == "stop" ? "player-stop" : "check";
    };
    LiveActivity activity{
        .key = std::format("notice-{}", notice.id),
        .glyph = "player-pause",
        .title = watched ? i18n::tr("live-activity.paused-job") : notice.summary,
        .subtitle = watched ? std::string() : notice.body,
        .open = [this](wl_output* output) {
          m_panelManager.openPanel("notification-center", PanelOpenRequest{.output = output});
        },
        .compact = LiveActivity::Compact::Status,
    };
    const auto invoke = [this, id = notice.id](std::string key) {
      return [this, id, key = std::move(key)] { (void)m_notificationManager.invokeAction(id, key, false); };
    };
    const std::vector<std::string>& actions = notice.actions;
    if (actions.size() >= 2) {
      activity.actionGlyph = glyphFor(actions[0]);
      activity.action = invoke(actions[0]);
    }
    if (actions.size() >= 4) {
      activity.secondaryGlyph = activity.actionGlyph;
      activity.secondaryAction = activity.action;
      activity.actionGlyph = glyphFor(actions[2]);
      activity.action = invoke(actions[2]);
      activity.actionDestructive = actions[2] == "stop";
    }
    items.push_back(std::move(activity));
  }
  if (m_powerConfigService != nullptr && m_powerConfigService->state().scheduledUsec > 0) {
    const PowerConfigState& power = m_powerConfigService->state();
    const auto at = static_cast<std::int64_t>(power.scheduledUsec / 1000000U);
    const bool reboot = power.scheduledAction == "reboot";
    items.push_back(LiveActivity{
        .key = "shutdown",
        .glyph = "clock",
        .title = i18n::tr(reboot ? "control-center.power-menu.scheduled-reboot" : "control-center.power-menu.scheduled-shutdown",
                          "time", formatLocalUnixTime(at, m_configService.config().shell.timeFormat)),
        .placeTitle = i18n::tr(reboot ? "live-activity.place-reboot" : "live-activity.place-shutdown"),
        .placeSubtitle = i18n::tr(
            "live-activity.place-at", "time", formatLocalUnixTime(at, m_configService.config().shell.timeFormat)
        ),
        .actionGlyph = "close",
        .action = [this] { m_powerConfigService->cancelScheduledShutdown(); },
    });
  }
  // Restart or Shut Down waiting behind a block inhibitor or an update ("When done", DESIGN.md D3).
  if (const std::string& queued = m_sessionGuard.queued(); !queued.empty()) {
    const bool updating = m_sessionGuard.updating();
    std::string subtitle;
    if (updating && m_softwareUpdateService != nullptr) {
      subtitle = m_softwareUpdateService->stagePackage().empty() ? m_softwareUpdateService->stage()
                                                                 : m_softwareUpdateService->stagePackage();
    } else if (!m_sessionGuard.blockers().empty()) {
      const SessionGuard::Blocker& first = m_sessionGuard.blockers().front();
      subtitle = watched ? std::string() : first.who + " · " + first.why;
    }
    items.push_back(LiveActivity{
        .key = "session",
        .glyph = updating ? "refresh" : "hourglass",
        .title = i18n::tr(updating ? "control-center.power-menu.waiting-update"
                                   : "control-center.power-menu.waiting-" + queued),
        .subtitle = std::move(subtitle),
        .placeTitle = i18n::tr(queued == "shutdown" ? "live-activity.place-shutdown" : "live-activity.place-reboot"),
        .placeSubtitle = i18n::tr(updating ? "live-activity.place-after-update" : "live-activity.place-when-done"),
        .actionGlyph = "close",
        .action = [this] { m_sessionGuard.cancel(); },
        .open = [this](wl_output* output) {
          m_panelManager.openPanel("control-center", PanelOpenRequest{.output = output, .context = "session"});
        },
    });
  }
  if (const DesktopFileOps* ops = m_desktopIcons.fileOps(); ops != nullptr) {
    for (const DesktopFileOps::Progress& job : ops->progress()) {
      LiveActivity activity = fileJobFace(job, watched);
      const bool paused = job.state == DesktopFileOps::State::Paused;
      activity.actionGlyph = paused ? "player-play" : "close";
      activity.action = [this, path = job.path, paused] {
        if (DesktopFileOps* running = m_desktopIcons.fileOps(); running != nullptr) {
          paused ? running->resume(path) : running->cancel(path);
        }
      };
      // Files holds the job's details and its question; without a window of it, the folder the files go to.
      activity.open = [this, destination = job.destination](wl_output*) {
        static constexpr auto kFiles = "dev.andromeda.Files";
        if (!m_compositorPlatform.windowsForApp(StringUtils::toLower(kFiles), StringUtils::toLower(kFiles)).empty()) {
          m_compositorPlatform.activateToplevelForAppId(kFiles);
        } else if (!destination.empty()) {
          (void)net::openFile(destination.string());
        }
      };
      items.push_back(std::move(activity));
    }
  }
  if (const auto installing = m_storeProvider != nullptr ? m_storeProvider->installing() : std::nullopt; installing.has_value()) {
    LiveActivity activity = storeInstallFace(*installing, watched);
    if (installing->count == 1 && installing->stops) {
      activity.actionGlyph = "close";
      activity.action = [this, id = installing->id] { m_storeProvider->cancel(id); };
    }
    if (m_storeProvider->hasWindow()) {
      activity.open = [this, id = installing->id](wl_output*) { m_storeProvider->show(id); };
    }
    items.push_back(std::move(activity));
  }
  if (m_linkService != nullptr) {
    if (const auto transfer = m_linkService->activeTransfer(); transfer.has_value()) {
      items.push_back(LiveActivity{
          .key = "transfer-" + transfer->transferId,
          .glyph = "device-mobile",
          .title = watched ? i18n::tr("live-activity.transfer") : transfer->title,
          .subtitle = transfer->subtitle,
          .progress = transfer->progress,
          .actionGlyph = "close",
          .action = [this, id = transfer->transferId] { m_linkService->cancelTransfer(id); },
      });
    }
  }
  if (m_cameBack.has_value()) {
    items.push_back(*m_cameBack);
    if (watched) {
      items.back().subtitle.clear();
    }
  }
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

void Application::syncNotificationDaemon() {
  if (m_bus == nullptr) {
    m_poll.notification.setDbusService(nullptr);
    m_notificationDbus.reset();
    m_notificationDaemonMode = NotificationDaemonMode::Unset;
    return;
  }

  if (!notificationSettings(m_configService.config()).enableDaemon) {
    if (m_notificationDaemonMode == NotificationDaemonMode::Owner) {
      kLog.info("notification daemon disabled by config");
    }
    m_poll.notification.setDbusService(nullptr);
    m_notificationDbus.reset();
    m_notificationDaemonMode = NotificationDaemonMode::Disabled;
    return;
  }

  if (m_notificationDaemonMode == NotificationDaemonMode::Owner) {
    if (m_notificationDbus->isHealthy()) {
      return;
    }
    kLog.info("notification daemon connection lost; re-registering");
    m_poll.notification.setDbusService(nullptr);
    m_notificationDbus.reset();
  }

  if (m_notificationDaemonMode == NotificationDaemonMode::Failed) {
    return;
  }

  try {
    m_notificationDbus =
        std::make_unique<NotificationService>(*m_bus, m_notificationManager, [](std::string_view page) {
          return settings::settingsPageFromId(page) != nullptr;
        });
    m_poll.notification.setDbusService(m_notificationDbus.get());
    m_notificationDaemonMode = NotificationDaemonMode::Owner;
    kLog.info("listening on org.freedesktop.Notifications");
  } catch (const std::exception& ownerError) {
    kLog.warn("notifications disabled: {}", ownerError.what());
    m_notificationDbus.reset();
    m_poll.notification.setDbusService(nullptr);
    m_notificationDaemonMode = NotificationDaemonMode::Failed;
    m_notificationManager.addInternal(
        kShellNotificationAppName, i18n::tr("notifications.internal.dbus-disabled"), ownerError.what(), Urgency::Low
    );
  }
}

void Application::installNotificationBusNameWatch() {
  if (m_notificationBusNameWatch || m_bus == nullptr) {
    return;
  }

  m_notificationBusNameWatch = NameOwnerWatch::changes(
      m_bus->connection(), notification_dbus::kFreedesktopNotificationsBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& /*newOwner*/) {
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (m_notificationDaemonMode == NotificationDaemonMode::Failed) {
            m_notificationDaemonMode = NotificationDaemonMode::Unset;
          }
          syncNotificationDaemon();
        });
      }
  );
}

security::SecretServiceConsumers Application::secretServiceConsumers() {
  return {
      .states =
          [this] {
            const calendar::CredentialState calendarState = m_calendarService.credentialState();
            return security::SecretConsumerStates{
                .storageKey = m_storageKeyProvider.state(),
                .calendarDeniedOrLocked = calendarState == calendar::CredentialState::DeniedOrLocked,
                .calendarRetryNeeded = calendarState == calendar::CredentialState::Unavailable
                    || calendarState == calendar::CredentialState::DeniedOrLocked
                    || m_calendarService.hasMissingRefreshTokens(),
            };
          },
      .retryStorageKey = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { m_storageKeyProvider.retry(); }); },
      .retryCalendar = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { m_calendarService.retryCredentialMigration(); }); },
  };
}

bool Application::likelySupportsInSessionPolkit() const noexcept {
  return polkit_session::likelySupportsInSessionPolkitAgent(m_logindService != nullptr);
}

void Application::handleAuthDialog(AuthDialogEvent event) {
  const AuthDialogActions actions = m_authDialog.handle(event);
  if (actions.clearInput && m_polkitPanel != nullptr) {
    m_polkitPanel->clearInput();
  }
  if ((actions.cancelAskpass || actions.refuseAskpass) && m_askpassBroker.hasPendingRequest()) {
    m_askpassBroker.cancelRequest();
  }
  if (actions.cancelPolkit && m_polkitAgent != nullptr && m_polkitAgent->hasPendingRequest()) {
    m_polkitAgent->cancelRequest();
  }
  if (actions.armIdleTimer) {
    m_polkitIdleCloseTimer.start(std::chrono::milliseconds(150), [this] {
      handleAuthDialog(AuthDialogEvent::IdleTimer);
    });
  }
  if (actions.syncPanel) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { syncAuthPanel(); });
  }
}

void Application::syncAuthPanel() {
  const bool open = m_panelManager.isOpenPanel("polkit") && !m_panelManager.isClosing();
  if (m_authDialog.mode() == AuthDialogMode::Closed) {
    if (open) {
      m_panelManager.close();
    }
    syncVpnPrompt();
    returnSetupWizard();
  } else if (!open) {
    openPromptPanel("polkit");
  } else {
    m_panelManager.refresh();
  }
}

void Application::openPromptPanel(const char* panelId) {
  if (m_setupWizard != nullptr && m_panelManager.isOpenPanel("setup-wizard") && !m_panelManager.isClosing()) {
    m_setupWizard->onPromptShown();
  }
  wl_output* output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
  m_panelManager.openPanel(panelId, PanelOpenRequest{.output = output});
}

void Application::returnSetupWizard() {
  if (m_setupWizard != nullptr && m_authDialog.mode() == AuthDialogMode::Closed && !m_panelManager.isOpen()) {
    m_setupWizard->onPromptGone();
  }
}

void Application::syncVpnPrompt() {
  NetworkSecretAgent* agent = networkSecretAgent();
  const auto* request = agent != nullptr ? agent->pendingRequest() : nullptr;
  if (m_panelManager.isOpenPanel(VpnPromptPanel::kPanelId)) {
    // A window asks for one request only. Its close comes back here and opens the next one.
    if (request == nullptr || request->id != m_vpnPromptPanel->shownRequest()) {
      m_panelManager.close();
    }
  } else if (request != nullptr && m_authDialog.mode() == AuthDialogMode::Closed) {
    // An open administrator prompt goes first; syncAuthPanel comes back here when it closes.
    openPromptPanel(VpnPromptPanel::kPanelId);
  }
}

// The control center page that answers a pairing question.
void Application::openBluetoothPage() {
  wl_output* output = m_compositorPlatform.preferredInteractiveOutput(std::chrono::milliseconds(1200));
  m_panelManager.openPanel("control-center", PanelOpenRequest{.output = output, .context = "detail-bluetooth"});
}

void Application::dropPolkitAgent() {
  m_poll.polkit.reset();
  m_polkitAgent.reset();
  handleAuthDialog(AuthDialogEvent::PolkitAgentRemoved);
}

bool Application::polkitAgentActive() const noexcept {
  return m_configService.config().shell.polkitAgent && m_polkitAgent != nullptr && m_polkitAgent->registered();
}

void Application::syncPolkitAgent() {
  if (m_systemBus == nullptr) {
    dropPolkitAgent();
    return;
  }

  if (!m_configService.config().shell.polkitAgent) {
    if (m_polkitAgent != nullptr) {
      kLog.info("polkit agent disabled by config");
    }
    dropPolkitAgent();
    return;
  }

  if (m_polkitAgent != nullptr) {
    return;
  }

  m_polkitAgent = std::make_unique<PolkitAgent>(*m_systemBus);
  m_polkitAgent->setReadyCallback([this](bool ok, const std::string& error) {
    if (!ok) {
      kLog.warn("polkit agent disabled: {}", error);
      DeferredCall::callLaterIfAlive(m_alive, [this, error] {
        if (polkit_session::isNoSessionForPidError(error)) {
          notify::error(
              kShellNotificationAppName, i18n::tr("notifications.internal.polkit-agent"),
              i18n::tr("notifications.internal.polkit-no-session")
          );
        }
        dropPolkitAgent();
      });
      return;
    }
    kLog.info("polkit authentication agent active");
  });
  m_polkitAgent->setStateCallback([this] {
    if (m_polkitAgent == nullptr) {
      return;
    }
    if (!m_polkitAgent->hasPendingRequest()) {
      handleAuthDialog(AuthDialogEvent::PolkitEnded);
      return;
    }
    // BeginAuthentication alone has no prompt yet; show-info and request both do.
    const bool hasContent = m_polkitAgent->isResponseRequired() || !m_polkitAgent->supplementaryMessage().empty();
    handleAuthDialog(hasContent ? AuthDialogEvent::PolkitReady : AuthDialogEvent::PolkitWaiting);
  });
  m_poll.polkit = std::make_unique<PolkitPollSource>(*m_polkitAgent);
  m_polkitAgent->start();
}

void Application::syncToolkitTheme() {
  if (m_configService.config().theme.toolkitThemes) {
    const auto& toolkit = m_themeService.toolkitColors();
    toolkit_theme::write(
        m_themeService.resolvedMode(), toolkit.accent, toolkit.accentText, toolkit.onAccent,
        m_configService.config().theme.pureBlackDark
    );
    syncGSettingsColorScheme(m_bus.get(), m_themeService.resolvedMode());
  } else {
    toolkit_theme::remove();
  }
}

void Application::applyPowerSourceProfile() {
  if (upower() == nullptr) {
    return;
  }
  const UPowerState& power = upower()->state();
  const bool onBattery = power.onBattery;
  m_idleManager.setOnBattery(onBattery);
  if (m_systemMonitor != nullptr) {
    m_systemMonitor->setOnBattery(onBattery);
  }
  if (m_profileAppliedOnBattery == onBattery) {
    return;
  }
  const bool sourceChanged = m_profileAppliedOnBattery.has_value();
  m_profileAppliedOnBattery = onBattery;
  // power.charger (docs/system-health.md §4.3): a text OSD in the center island when the charger is plugged or pulled.
  if (sourceChanged && power.isPresent) {
    m_osdOverlay.show(OsdContent{
        .kind = OsdKind::PowerProfile,
        .icon = batteryGlyphName(power.percentage, power.state),
        .value = i18n::tr(onBattery ? "osd.power.on-battery" : "osd.power.charging", "percent",
                          std::format("{:.0f}", power.percentage)),
        .showProgress = false,
    });
  }
  if (powerProfiles() == nullptr) {
    return;
  }
  const BatteryConfig& battery = m_configService.config().battery;
  const std::string& profile = onBattery ? battery.profileOnBattery : battery.profileOnAc;
  kLog.info("power source {}: holding profile {}", onBattery ? "battery" : "ac", profile.empty() ? "(none)" : profile);
  powerProfiles()->holdProfile(profile, onBattery ? "battery.profile_on_battery" : "battery.profile_on_ac");
}

void Application::syncScreenTimeService() {
  m_screenTimeService.setEnabled(m_configService.config().shell.screenTimeEnabled);
}

void Application::syncClipboardService() {
  const bool enabled = m_configService.config().shell.clipboardEnabled;
  const auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  // The live clipboard transport (read current selection + set selection)
  // stays active regardless of config so basic copy/paste keeps working in
  // every text field. The toggle only controls history retention/persistence
  // and the history UI.
  m_wayland.setClipboardService(&m_clipboardService);
  Input::setTextClipboard(&m_clipboardService);
  m_clipboardService.setPrimarySelectionSource(&m_wayland);
  m_clipboardService.setHistoryRetentionEnabled(enabled);
  // Taking the selection over when its owner exits belongs to that same live
  // transport, so it follows its own setting rather than history retention.
  m_clipboardService.setKeepFromClosedApps(true);
  m_clipboardService.setMaxHistoryEntries(
      static_cast<std::size_t>(m_configService.config().shell.clipboardHistoryMaxEntries)
  );

  if (!enabled) {
    if (m_panelManager.isOpenPanel("clipboard")) {
      m_panelManager.close();
    }
    kLog.info("clipboard history disabled by config (live copy/paste still active)");
  }

  m_bar.refresh();
  if (shouldRefreshControlCenter()) {
    m_panelManager.refresh();
  }
}

void Application::syncStorageKeyProvider() {
  const StorageConfig& storage = m_configService.config().storage;
  const bool encryptedDataExists = m_clipboardService.hasEncryptedPersistence()
      || m_calendarService.hasEncryptedCache()
      || m_notificationManager.hasEncryptedHistory();
  m_storageKeyProvider.configure(storage.keySource, storage.keyFile, encryptedDataExists);
}

void Application::initServices() {
  if (!security::initializeSecurityPrimitives()) {
    kLog.error("libsodium initialization failed; encrypted persistence is unavailable");
  }
  m_storageKeyProvider.setChangeCallback([this] {
    m_clipboardService.syncPersistence();
    m_calendarService.syncCachePersistence();
    m_notificationManager.syncHistoryPersistence(m_storageKeyProvider);
    m_settingsWindow.onExternalOptionsChanged();
    m_secretServiceWatch.consumerChanged();
  });
  syncStorageKeyProvider();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.storage; }, [this] { syncStorageKeyProvider(); }, "storage-key"
  );
  m_secretStore.retryAvailabilityCheck();
  initStyleThemeAndWayland();
  // initStyleThemeAndWayland() initialized i18n, so the early session bus failure
  // can now be reported with a translated message.
  if (m_earlySessionBusError.has_value()) {
    m_notificationManager.addInternal(
        kShellNotificationAppName, i18n::tr("notifications.internal.session-bus-unavailable"), *m_earlySessionBusError,
        Urgency::Low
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
  const bool fromWallpaper = m_configService.config().theme.accentSource == AccentSource::Wallpaper;
  if (!forSettingsRow) {
    m_liveAppearance.setAccentOrigin(
        fromWallpaper ? LiveAppearanceSync::AccentOrigin::Wallpaper : LiveAppearanceSync::AccentOrigin::Palette,
        m_wallpaperAccent
    );
  }
  const std::string path = m_configService.getPaletteWallpaperPath();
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
        if (!m_wallpaperAccent.empty() && m_configService.config().theme.accentSource == AccentSource::Wallpaper) {
          m_liveAppearance.setAccentOrigin(LiveAppearanceSync::AccentOrigin::Wallpaper, m_wallpaperAccent);
        }
        m_settingsWindow.onExternalOptionsChanged();
      }
  );
}

void Application::initStyleThemeAndWayland() {
  std::signal(SIGTERM, signal_handler);
  std::signal(SIGINT, signal_handler);

  auto applyStyleConfig = [this, lastCornerRadiusScale = std::optional<float>{}] mutable {
    const float corner = m_configService.config().shell.cornerRadiusScale;
    const bool cornerChanged =
        lastCornerRadiusScale.has_value() && std::abs(corner - *lastCornerRadiusScale) > 1.0e-4F;
    Style::setCornerRadiusScale(corner);
    m_liveAppearance.setCornerScale(corner);
    m_liveAppearance.setUiScale(m_configService.uiScale());
    const bool borders = m_configService.config().shell.borders;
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
    const auto style = m_configService.config().shell.passwordMaskStyle == PasswordMaskStyle::RandomIcons
        ? Input::PasswordMaskStyle::RandomIcons
        : Input::PasswordMaskStyle::CircleFilled;
    Input::setPasswordMaskStyle(style);
  };
  auto applyInputConfig = [] { Input::setReadlineShortcutsEnabled(false); };
  applyStyleConfig();
  applyPasswordMaskStyle();
  applyInputConfig();
  m_httpClient.setOfflineMode(m_configService.config().shell.offlineMode);
  m_scriptApi.setConfigSnapshot(m_configService.configTable());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(config.shell.cornerRadiusScale, config.shell.borders, config.accessibility.uiScale);
        });
      },
      applyStyleConfig, "style"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(config.shell.passwordMaskStyle); });
      },
      applyPasswordMaskStyle, "password-mask"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(config.shell.offlineMode); });
      },
      [this] { m_httpClient.setOfflineMode(m_configService.config().shell.offlineMode); }, "offline-mode"
  );
  // Plugin scripts read the whole table.
  m_configService.addReloadCallback(
      kEverySetting, [this] { m_scriptApi.setConfigSnapshot(m_configService.configTable()); }, "script-config"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(config.shell.clipboardEnabled, config.shell.clipboardHistoryMaxEntries);
        });
      },
      [this] { syncClipboardService(); }, "clipboard"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(config.shell.screenTimeEnabled); });
      },
      [this] { syncScreenTimeService(); }, "screen-time"
  );

  // i18n has no dependencies on other services and must be ready before any
  // UI construction reads a translated string.
  i18n::Service::instance().init(m_configService.config().shell.lang);
  setDesktopEntryLanguage(i18n::Service::instance().requestedLanguage());
  m_liveAppearance.setLanguage(i18n::Service::instance().language());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) { return std::tie(config.shell.lang); });
      },
      [this] {
        i18n::Service::instance().setLanguage(m_configService.config().shell.lang);
        setDesktopEntryLanguage(i18n::Service::instance().requestedLanguage());
        m_liveAppearance.setLanguage(i18n::Service::instance().language());
      },
      "language"
  );

  // Apply theme before any UI constructs palette-dependent scene nodes.
  auto syncScriptApiWallpaperDirectory = [this] {
    // Wallpapers are a shell surface, so they follow Noctalia's own mode.
    const ThemeMode mode = m_themeService.isLightMode() ? ThemeMode::Light : ThemeMode::Dark;
    m_scriptApi.setWallpaperDirectory(
        wallpaper::resolveGlobalWallpaperDirectory(m_configService.config().wallpaper, mode)
    );
  };

  auto syncScriptApiShellTimeFormats = [this] {
    m_scriptApi.setTimeFormat(m_configService.config().shell.timeFormat);
    m_scriptApi.setDateFormat(m_configService.config().shell.dateFormat);
  };

  // Publish the connected outputs to plugin scripts (noctalia.outputs()), refreshed on every
  // output change so the worker-thread binding reads a race-free copy.
  m_syncScriptApiOutputs = [this] {
    std::vector<scripting::ScriptOutputInfo> infos;
    std::unordered_map<std::string, std::string> wallpaperPaths;
    wl_output* const focused = m_compositorPlatform.preferredInteractiveOutput();
    for (const auto& out : m_wayland.outputs()) {
      if (!out.done || out.connectorName.empty()) {
        continue;
      }
      infos.push_back({
          .name = out.connectorName,
          .description = out.description,
          .width = out.effectiveLogicalWidth(),
          .height = out.effectiveLogicalHeight(),
          .x = out.logicalX,
          .y = out.logicalY,
          .scale = out.scale,
          .focused = out.output == focused,
      });
      wallpaperPaths.insert_or_assign(out.connectorName, m_configService.getWallpaperPath(out.connectorName));
    }
    m_scriptApi.setOutputs(std::move(infos));
    m_scriptApi.setWallpaperPaths(std::move(wallpaperPaths));
  };
  m_syncScriptApiOutputs();

  // Let a plugin (e.g. mpvpaper) take over an output's wallpaper surface.
  m_scriptApi.setWallpaperEnabledHook([this](std::uint64_t ownerId, const std::string& connector, bool enabled) {
    m_wallpaper.setOutputExternallyManaged(ownerId, connector, !enabled);
  });

  // Let a plugin apply a wallpaper image (e.g. wallhaven)
  m_scriptApi.setWallpaperHook([this](const std::string& connector, const std::string& path) {
    const std::optional<std::string> target = connector.empty() ? std::nullopt : std::optional<std::string>{connector};
    if (!m_wallpaper.applyWallpaperImage(target, path)) {
      kLog.warn("plugin setWallpaper failed for \"{}\"", path);
    }
  });

  m_scriptApi.setWallpaperMaskHook([this](
                                       std::uint64_t ownerId, const std::string& outputName, const std::string& path,
                                       const std::string& wallpaperPath
                                   ) {
    if (path.empty()) {
      m_desktopWidgetsController.setWallpaperMask(ownerId, outputName, std::nullopt);
      return;
    }
    m_desktopWidgetsController.setWallpaperMask(
        ownerId, outputName, OutputWallpaperMask{.ownerId = ownerId, .path = path, .wallpaperPath = wallpaperPath}
    );
  });
  m_scriptApi.setReleaseWallpaperHook([this](std::uint64_t ownerId) {
    m_desktopWidgetsController.clearWallpaperMasks(ownerId);
    m_wallpaper.releaseExternallyManagedOutputs(ownerId);
  });

  // Let a plugin toggle one of its own panels.
  m_scriptApi.setTogglePanelHook([this](const std::string& panelId) { m_panelManager.togglePanel(panelId); });

  m_scriptApi.setIdleWatchHook([this](
                                   std::uint64_t hostId, int watchId, std::uint32_t timeoutMs, bool ignoreInhibitors,
                                   scripting::ScriptApiContext::IdleWatchDelivery delivery
                               ) {
    m_pluginIdleWatches.watch(hostId, watchId, timeoutMs, ignoreInhibitors, std::move(delivery));
  });
  m_scriptApi.setIdleUnwatchHook([this](std::uint64_t hostId, int watchId) {
    m_pluginIdleWatches.unwatch(hostId, watchId);
  });
  m_scriptApi.setReleaseIdleWatchesHook([this](std::uint64_t hostId) { m_pluginIdleWatches.release(hostId); });
  m_scriptApi.setLayerCommandHook([this](
                                      scripting::PluginLayerCommand command, const std::string& entryId,
                                      const scripting::PluginLayerConfigPatch& patch
                                  ) { m_pluginLayerHost.command(command, entryId, patch); });

  m_scriptApi.setOpenPluginSettingsHook([this](const std::string& pluginId) {
    if (!m_panelManager.openPluginSettings(pluginId)) {
      kLog.warn("plugin openSettings ignored: \"{}\" has no settings", pluginId);
    }
  });

  m_themeService.setResolvedCallback([this, lastResolvedThemeMode = std::optional<std::string>{},
                                      lastGeneratedPalette = std::optional<noctalia::theme::GeneratedPalette>{},
                                      syncScriptApiWallpaperDirectory](
                                         const noctalia::theme::GeneratedPalette& generated, std::string_view mode
                                     ) mutable {
    const std::string resolvedMode(mode);
    const std::string configuredMode(enumToKey(kThemeModes, m_themeService.configuredMode()));
    m_scriptApi.setDarkMode(!m_themeService.isLightMode());
    syncScriptApiWallpaperDirectory();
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
        shellThemeMode(m_configService.config().theme) == ThemeMode::Auto ? LiveAppearanceSync::SchemeOrigin::Derived
                                                                           : LiveAppearanceSync::SchemeOrigin::Chosen,
        primary != shellTokens.end() ? formatRgbHex(rgbHex(primary->second)) : "",
        m_configService.config().theme.pureBlackDark
    );
    if (m_configService.config().theme.toolkitThemes) {
      syncGSettingsColorScheme(m_bus.get(), resolvedMode);
    }
    if (m_settingsPortal != nullptr) {
      m_settingsPortal->setDark(resolvedMode != "light");
      m_settingsPortal->setPureBlack(m_configService.config().theme.pureBlackDark);
      const Color accent = m_themeService.toolkitColors().accent;
      m_settingsPortal->setAccent(accent.r, accent.g, accent.b);
      m_settingsPortal->publish();
    }
    if (colorsChanged) {
      m_hookManager.fire(HookKind::ColorsChanged);
    }
    if (previousMode.has_value() && *previousMode != resolvedMode) {
      m_hookManager.fire(
          HookKind::ThemeModeChanged,
          {{"ANDROMEDA_THEME_MODE", resolvedMode},
           {"ANDROMEDA_THEME_MODE_PREVIOUS", *previousMode},
           {"ANDROMEDA_THEME_MODE_CONFIGURED", configuredMode}}
      );
    }
  });
  if (m_bus != nullptr) {
    try {
      m_settingsPortal = std::make_unique<SettingsPortal>(*m_bus);
    } catch (const sdbus::Error& e) {
      kLog.warn("settings portal disabled: {}", e.what());
    }
    try {
      m_appMenuRegistrar = std::make_unique<AppMenuRegistrar>(*m_bus);
    } catch (const sdbus::Error& e) {
      kLog.warn("app menu registrar disabled: {}", e.what());
    }
    try {
      m_notificationPortal = std::make_unique<NotificationPortal>(*m_bus, m_notificationManager);
    } catch (const sdbus::Error& e) {
      kLog.warn("notification portal disabled: {}", e.what());
    }
  }
  m_themeService.apply();
  if (m_settingsPortal != nullptr) {
    m_settingsPortal->setDark(!m_themeService.isLightMode());
    m_settingsPortal->setPureBlack(m_configService.config().theme.pureBlackDark);
    const Color accent = m_themeService.toolkitColors().accent;
    m_settingsPortal->setAccent(accent.r, accent.g, accent.b);
    const auto publishAppSettings = [this] {
      const auto& config = m_configService.config();
      m_settingsPortal->setScales(config.accessibility.uiScale, config.accessibility.textScale, config.shell.cornerRadiusScale);
      m_settingsPortal->setLanguage(config.shell.lang);
      m_settingsPortal->setClock(formatIs24Hour(config.shell.timeFormat));
      m_settingsPortal->setNoteReminders(config.notes.reminders);
      m_settingsPortal->setPictureText(config.shell.pictureText.keepLineBreaks, config.shell.pictureText.selectInViewer);
      m_settingsPortal->publish();
    };
    publishAppSettings();
    m_configService.addReloadCallback(
        [](const ConfigChangeSet& change) {
          return change.changed([](const Config& config) {
            return std::tie(
                config.accessibility.uiScale, config.accessibility.textScale, config.shell.cornerRadiusScale,
                config.shell.lang, config.shell.timeFormat, config.notes.reminders,
                config.shell.pictureText.keepLineBreaks, config.shell.pictureText.selectInViewer
            );
          });
        },
        publishAppSettings, "app-settings"
    );
  }
  syncToolkitTheme();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(config.theme.toolkitThemes, config.theme.pureBlackDark);
        });
      },
      [this] { syncToolkitTheme(); }, "toolkit-themes"
  );
  syncScriptApiWallpaperDirectory();
  syncScriptApiShellTimeFormats();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.theme
            || change.location
            || change.changed([](const Config& config) { return std::tie(config.accessibility.highContrast); });
      },
      [this] { m_themeService.onConfigReload(); }, "theme"
  );
  m_configService.addReloadCallback(
      // The directory follows the light or dark mode too.
      [](const ConfigChangeSet& change) { return change.wallpaper || change.theme || change.location; },
      syncScriptApiWallpaperDirectory, "wallpaper-directory"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(config.shell.timeFormat, config.shell.dateFormat);
        });
      },
      syncScriptApiShellTimeFormats, "shell-time-formats"
  );
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) {
        return change.changed([](const Config& config) {
          return std::tie(config.shell.appIconColorize, config.shell.appIconColor);
        });
      },
      [] { notifyShellAppIconColorizationChanged(); }, "app-icon-colorization"
  );

  startAudioServices();
  // EGL init loads Mesa (30 ms idle, 110 ms at login); it starts before the first round trip, which waits until the
  // compositor's loop runs, and joins in initUi. Mesa uses its own Wayland event queue, and no context is made current
  // on the worker.
  m_wayland.setDisplayHooks({
      .opened =
          [this, sharedGlContext = m_configService.config().shell.sharedGlContext](wl_display* display) {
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
  if (!m_wayland.connect()) {
    throw std::runtime_error("failed to connect to Wayland display");
  }
  // The hooks capture members that are destroyed before m_wayland.
  m_wayland.setDisplayHooks({});
  m_compositorPlatform.initialize();
  m_screenTimeService.initialize(&m_compositorPlatform);
  m_appOpened.initialize(&m_compositorPlatform);
  syncScreenTimeService();
  m_screenTimeService.setChangeCallback([this] {
    if (m_panelManager.isOpenPanel("control-center") && m_panelManager.isActivePanelContext("detail-screen-time")) {
      m_panelManager.refresh();
    }
  });
  if (m_configService.config().shell.disableMipmaps) {
    TextureManager::setGlobalMipmapsEnabled(false);
  }
  const bool sharedGlContext = m_configService.config().shell.sharedGlContext;
  // initialize() creates the root context or throws, so the config decides the share group up front.
  auto* sharedGlPtr = sharedGlContext ? &m_glShared : nullptr;
  m_sharedTextureCache.initialize(sharedGlPtr);
  m_asyncTextureCache.initialize(sharedGlPtr);
  m_asyncTextureCache.releaseUnusedOn(m_renderContext.unusedCacheRelease());
  m_renderContext.setAsyncTextures(&m_asyncTextureCache);
  m_wayland.setTextInputService(&m_textInputService);
  m_wayland.setVirtualKeyboardService(&m_virtualKeyboardService);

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

void Application::initWallpaperDepth() {
  const std::filesystem::path cacheDir = WallpaperDepth::defaultCacheDir();
  std::error_code ec;
  if (cacheDir.empty()
      || !std::filesystem::is_regular_file(kDepthHelper, ec)
      || !std::filesystem::is_regular_file(kDepthModel, ec)) {
    kLog.info("no wallpaper depth: needs {}, {} and a cache directory", kDepthHelper, kDepthModel);
    return;
  }
  m_wallpaperDepth = std::make_unique<WallpaperDepth>(
      kDepthHelper, kDepthModel, cacheDir,
      [](const std::vector<std::string>& args, process::RunCallbacks callbacks, process::RunOptions options) {
        return process::AsyncProcessManager::instance().start(args, std::move(callbacks), std::move(options));
      },
      [this] {
        if (const PowerProfilesService* profiles = powerProfiles();
            profiles != nullptr && profiles->powerSaverActive()) {
          return false;
        }
        const auto available = SystemMonitorService::availableMemoryKb();
        return available.has_value() && *available >= kDepthMinAvailableKb;
      }
  );
  m_wallpaperDepthChanged = m_wallpaperDepth->changed().connect([this] {
    m_lockScreen.onDepthMasksChanged();
    m_lockscreenWidgetsController.onDepthMasksChanged();
  });
  m_lockscreenWidgetsController.setLockEditorDepthCallback([this](const std::string& path) {
    m_editorDepthWallpaper = path;
    syncWallpaperDepth();
  });
  m_configService.addReloadCallback(
      // Accessibility and theme decide reduced transparency.
      [](const ConfigChangeSet& change) {
        return change.lockscreen || change.wallpaper || change.accessibility || change.theme;
      },
      [this] { syncWallpaperDepth(); }, "wallpaper-depth"
  );
  syncWallpaperDepth();
}

// The lock wallpapers of every output while the lock shows a glass clock over them sharp, and the editor's preview.
void Application::syncWallpaperDepth() {
  if (m_wallpaperDepth == nullptr) {
    return;
  }
  std::vector<std::string> paths;
  const LockscreenConfig& lock = m_configService.config().lockscreen;
  const ClockLayout clock = clockStyleById(lock.clockStyle).layout;
  if (m_configService.isLockScreenEnabled()
      && lock.theme != "ryoku"
      && lock.clockMaterial == "glass"
      && clock != ClockLayout::Analog
      && clock != ClockLayout::Orbit
      && !Style::reduceTransparency()) {
    for (const auto& output : m_wayland.outputs()) {
      std::string path = m_lockScreen.wallpaperPathForOutput(output.connectorName);
      if (!path.empty() && LockScreen::liveWallpaperType(path).empty()) {
        paths.push_back(std::move(path));
      }
    }
  }
  if (!m_editorDepthWallpaper.empty()) {
    paths.push_back(m_editorDepthWallpaper);
  }
  const bool wanted = !paths.empty();
  m_wallpaperDepth->setWallpapers(std::move(paths));
  m_wallpaperDepth->setWanted(wanted);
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
  m_hotCorners.onOutputChange();
  m_onScreenKeyboard.onOutputChange();
  m_lockScreen.onOutputChange();
  syncWallpaperDepth();
  m_idleGraceOverlay.onOutputChange();
  m_screenFlash.onOutputChange();
  m_idleInhibitor.onOutputChange();
  m_screenshotService.onOutputChange();
  m_recordingInterface.onOutputChange();
  m_liveActivity.onOutputChange();
  m_windowSwitcher.onOutputChange();
  m_powerOverlay.onOutputChange();
  m_gameView.onOutputChange();
  m_pluginLayerHost.onOutputChange();
  if (m_hoverClickPanel)
    m_hoverClickPanel->sync();
  if (m_speech)
    m_speech->onOutputsChanged();
}

void Application::initWaylandCallbacks() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  m_wayland.setOutputChangeCallback([this] {
    applyFocusTriggers();
    if (m_syncScriptApiOutputs) {
      m_syncScriptApiOutputs();
    }
    if (m_brightnessService != nullptr) {
      m_brightnessService->onOutputsChanged();
    }
    m_gammaService.onOutputsChanged();
    m_pluginServiceHost.onOutputChange();
    reconcileOutputSurfaces();
  });
  m_clipboardService.setChangeCallback([this] {
    m_scriptApi.setClipboardText(m_clipboardService.clipboardText());
    m_bar.refresh();
    if (m_clipboardProvider != nullptr) {
      m_clipboardProvider->warmThumbnails();
    }
    if (m_panelManager.isOpenPanel("clipboard")) {
      m_panelManager.refresh();
    }
  });
  m_scriptApi.setClipboardText(m_clipboardService.clipboardText());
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
    m_bar.refresh();
    m_windowSwitcher.onToplevelChange();
    m_recordingInterface.onWindowsChanged();
    m_powerOverlay.onToplevelChange();
  });
  m_compositorPlatform.setKeyboardLayoutChangeCallback([this] {
    m_bar.refresh();
    m_keyboardLayoutOsd.onLayoutChanged(m_compositorPlatform, m_configService.config());
    if (m_lockScreen.isActive()) {
      m_lockScreen.onKeyboardLayoutChanged();
    }
  });
  if (const auto [outputGlobal, outputVersion] = m_wayland.desktopOutputGlobal(); outputGlobal != 0) {
    m_outputState = std::make_unique<MirrorControl>(
        m_wayland.registry(), outputGlobal, outputVersion, [this, shouldRefreshControlCenter] {
          syncFullscreenOutputs();
          applyFocusTriggers();
          if (m_rotationLock.refresh() && shouldRefreshControlCenter()) {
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
    m_screenTimeService.onFocusChange();
    m_appOpened.onFocusChange();
    m_bar.scheduleHidingUpdate();
    m_dock.scheduleSmartAutoHideReevaluation();
    m_bar.refresh();
    m_dock.refresh();
    m_windowSwitcher.onToplevelChange();
    m_recordingInterface.onWindowsChanged();
    m_powerOverlay.onToplevelChange();
    syncFullscreenOutputs();
    applyFocusTriggers();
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
      m_bar.refresh();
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
          m_lockKeysOsd.onLockKeysChanged(previous, current);
          if (configHasLockKeysWidget(config)) {
            m_bar.refresh();
          }
        }
    );
  }
  m_idleInhibitor.initialize(m_wayland);
  m_idleInhibitor.setChangeCallback([this, shouldRefreshControlCenter] {
    m_idleManager.setCaffeine(m_idleInhibitor.enabled());
    syncAppIdleInhibit();
    m_osdOverlay.show(caffeineOsdContent(m_idleInhibitor.enabled()));
    m_bar.refresh();
    if (shouldRefreshControlCenter()) {
      m_panelManager.refresh();
    }
  });
  m_idleInhibitor.setLidChangeCallback([this, shouldRefreshControlCenter] {
    if (idleSettings(m_configService.config()).keepAwakeOnLid != m_idleInhibitor.lidKeepAwake()) {
      m_configService.setOverride({"idle", "keep_awake_on_lid"}, m_idleInhibitor.lidKeepAwake());
    }
    m_settingsWindow.onPowerChanged();
    if (shouldRefreshControlCenter()) {
      m_panelManager.refresh();
    }
  });
}

void Application::initAuxServicesAndHooks() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  m_hookManager.setCommandRunner([this](const std::string& command) { return runShellCommand(command); });
  m_hookManager.setBlockingCommandRunner([this](const std::string& command) {
    return runShellCommandBlocking(command);
  });
  m_hookManager.setUnitRunner(
      [](std::vector<std::string> argv, std::function<void(bool)> done) {
        process::RunOptions options;
        options.maxOutputBytes = 4 * 1024;
        // RuntimeMaxSec stops the unit; this stops a systemd-run that never returns.
        options.timeout = HookManager::kTimeout + std::chrono::seconds(5);
        process::RunCallbacks callbacks{.onExit = [done](process::RunResult result) { done(static_cast<bool>(result)); }};
        if (!process::runAsync(std::move(argv), std::move(callbacks), std::move(options))) {
          done(false);
        }
      },
      FileUtils::expandXdgBaseDir("$XDG_CONFIG_HOME/andromeda/hooks")
  );
  m_hookManager.setAsyncCommandRunner(HookManager::shellCommandRunner());
  m_hookManager.reload(m_configService.config().hooks);
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.hooks; },
      [this] { m_hookManager.reload(m_configService.config().hooks); }, "hooks"
  );
  m_gammaService.setLocationResolving(m_locationService.resolving());
  m_gammaService.reload(m_configService.config().nightlight, m_configService.config().location);
  m_gammaService.setModeWriter([this](bool enabled, bool force) {
    (void)m_configService.setOverrides({{{"nightlight", "enabled"}, enabled}, {{"nightlight", "force"}, force}});
  });
  m_gammaService.setChangeCallback([this, shouldRefreshControlCenter] {
    m_bar.refresh();
    if (shouldRefreshControlCenter()) {
      m_panelManager.refresh();
    }
  });
  m_gammaService.setStateFeedbackCallback([this] {
    m_osdOverlay.show(nightLightOsdContent(m_gammaService));
  });
  m_configService.addReloadCallback(
      // Automatic brightness decides with night light whether the sensor is followed.
      [](const ConfigChangeSet& change) { return change.nightlight || change.location || change.brightness; },
      [this] {
        m_gammaService.reload(m_configService.config().nightlight, m_configService.config().location);
        syncAmbientLight();
      },
      "night-light"
  );

  // Register all wallpaper consumers in the single-callback slot.
  refreshWallpaperAccent();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.theme; }, [this] { refreshWallpaperAccent(); },
      "wallpaper-accent"
  );
  m_configService.setWallpaperChangeCallback([this] {
    refreshWallpaperAccent();
    const auto wallpaperChanges = m_wallpaper.onStateChange();
    if (m_syncScriptApiOutputs) {
      m_syncScriptApiOutputs();
    }
    m_lockScreen.onWallpaperChanged();
    syncWallpaperDepth();
    if (m_panelManager.isOpenPanel("control-center")) {
      m_panelManager.refresh();
    }
    m_greeterSync.scheduleAuto();
    const auto fireWallpaperChangedHook = [this](const std::string& path, const std::string& connector) {
      m_hookManager.fire(
          HookKind::WallpaperChanged, {{"ANDROMEDA_WALLPAPER_PATH", path}, {"ANDROMEDA_WALLPAPER_CONNECTOR", connector}}
      );
    };
    if (wallpaperChanges.empty()) {
      fireWallpaperChangedHook(m_configService.getPaletteWallpaperPath(), {});
    } else {
      for (const auto& change : wallpaperChanges) {
        fireWallpaperChangedHook(change.path, change.connector);
      }
    }
  });

  m_themeService.setChangeCallback([this] {
    requestAllSurfacesRedraw();
    m_bar.refresh();
    m_lockScreen.onThemeChanged();
    m_onScreenKeyboard.onThemeChanged();
    ContextMenuPopup::relayoutOpen();
    m_settingsWindow.onThemeChanged();
    m_activityWindow.onThemeChanged();
    m_wallpaperWindow.onThemeChanged();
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
      [this, shouldRefreshControlCenter] {
        m_bar.refresh();
        m_desktopWidgetsController.requestLayout();
        if (shouldRefreshControlCenter()) {
          m_panelManager.refresh();
        }
      },
      "redraw"
  );
}

LockBeforeSleep::Hooks Application::lockBeforeSleepHooks() {
  return {
      .enabled = [this] { return m_configService.shouldLockBeforeSuspend(); },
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
    m_screenTimeService.setPaused(ScreenTimeService::Suspended, true);
    // The compositor holds the sleep until the lock is on screen or the hooks send sleep_ready.
    m_lockBeforeSleep.onPrepareForSleep(true);
    m_lockScreen.onSessionSleep(true);
    return;
  }
  m_screenTimeService.setPaused(ScreenTimeService::Suspended, false);
  m_lockBeforeSleep.onPrepareForSleep(false);
  m_lockScreen.onSessionSleep(false);
  if (m_powerConfigService != nullptr) {
    m_powerConfigService->onResumed();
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
  m_weatherService.requestRefresh();
  m_calendarService.requestRefresh();
  m_gammaService.reevaluateSchedule();
  m_notificationManager.onSystemResumed();
  scheduleFocusUpdate();
  m_countdownService.onSystemResumed();
  m_alarmService.onSystemResumed();
  wakeForAlarms();
  m_resumedAt = std::chrono::steady_clock::now();
  if (m_alarmService.needsAwake() && (m_awayWatch == nullptr || !m_awayWatch->away())) {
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

void Application::initSystemBusServices() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  try {
    m_systemBus = std::make_unique<SystemBus>();
    kLog.info("connected to system bus");
  } catch (const std::exception& e) {
    kLog.warn("system dbus disabled: {}", e.what());
    m_systemBus.reset();
  }

  if (m_systemBus != nullptr) {
    if (m_systemBus->nameHasOwner(LogindService::kBusName)) {
      try {
        m_logindService = std::make_unique<LogindService>(*m_systemBus);
        m_powerConfigService = std::make_unique<PowerConfigService>(*m_systemBus);
        // logind changes BlockInhibited on every inhibitor start and stop; System1 relays the change.
        m_system1Login = sdbus::createProxy(
            m_systemBus->connection(), sdbus::ServiceName{busname::kSystem1},
            sdbus::ObjectPath{"/org/andromeda/System1/Login"}
        );
        m_system1Login->uponSignal("ManagerPropertiesChanged")
            .onInterface("org.andromeda.System1.Login")
            .call([this](const std::vector<std::string>& names) {
              if (std::ranges::contains(names, "BlockInhibited")) {
                refreshSleepInhibitors();
              }
            });
        refreshSleepInhibitors();
        m_powerConfigService->setChangeCallback([this] {
          m_settingsWindow.onPowerChanged();
          syncScheduledShutdown();
        });
        m_powerOverlay.setPowerKeyHandling(m_logindService.get(), m_powerConfigService.get(), [this] {
          return m_lockScreen.isActive();
        });
        m_sessionGuard.initialize(m_systemBus.get(), &m_ipcService);
        m_powerOverlay.setSessionGuard(&m_sessionGuard);
        m_sessionGuard.setChangeCallback([this] {
          m_panelManager.refresh();
          m_powerOverlay.onGuardChanged();
          syncLiveActivity();
        });
        kLog.info("logind service active");
        m_idleInhibitor.setLogindService(m_logindService.get());
        m_alarmWake = std::make_unique<AlarmWake>(*m_systemBus, *m_logindService, [this](bool can) {
          m_alarmService.setCanWake(can);
        });
      } catch (const std::exception& e) {
        kLog.warn("logind service disabled: {}", e.what());
        m_logindService.reset();
      }
    } else {
      kLog.info("logind not available on system bus");
    }

    try {
      m_awayWatch = std::make_unique<AwayWatch>(*m_systemBus, [this](bool away) { onAway(away); });
      m_peopleService = std::make_unique<PeopleService>(*m_systemBus);
      m_peopleService->setChangeCallback([this] {
        m_lockScreen.setPeople(m_peopleService.get());
        m_panelManager.refresh();
      });
      m_lockScreen.setPeople(m_peopleService.get());
      m_peopleService->setRangCallback([this](std::uint32_t uid, const std::string& name, bool alarm) {
        onOthersRing(uid, name, alarm);
      });
      m_notificationManager.addInternalActionCallback(
          [this](std::uint32_t id, const std::string& key, const std::string&, const std::string&) {
            const auto ring = std::ranges::find_if(m_othersRings, [id](const auto& r) { return r.second.notification == id; });
            if (ring == m_othersRings.end() || key != "switch" || m_peopleService == nullptr) {
              return;
            }
            const auto& others = m_peopleService->others();
            if (const auto person = std::ranges::find(others, ring->first, &PeopleService::Person::uid);
                person != others.end()) {
              switchUser(person->login, person->name);
            }
          }
      );
      m_powerOverlay.setPeople(m_peopleService.get());
    } catch (const std::exception& e) {
      kLog.warn("switch user is not followed: {}", e.what());
    }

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


    {
      try {
        m_udisksService = std::make_unique<UDisksService>(*m_systemBus);
        m_udisksService->setAutomount(m_configService.config().shell.automountDrives);
        m_configService.addReloadCallback(
            [](const ConfigChangeSet& change) {
              return change.changed([](const Config& config) { return std::tie(config.shell.automountDrives); });
            },
            [this] {
              if (m_udisksService != nullptr) {
                m_udisksService->setAutomount(m_configService.config().shell.automountDrives);
              }
            },
            "automount"
        );
        m_udisksService->setMountedCallback([this](const UDisksService::Mounted& drive) {
          NotificationRequest request;
          request.appName = i18n::tr("notifications.internal.drive");
          request.summary = i18n::tr("notifications.internal.drive-mounted", "label", drive.label);
          request.body = drive.mountPoint;
          request.origin = NotificationOrigin::Internal;
          request.actions = {
              "default",
              i18n::tr("notifications.internal.drive-open"),
              "eject",
              i18n::tr("notifications.internal.drive-eject"),
          };
          const std::uint32_t id = m_notificationManager.addOrReplace(std::move(request));
          if (id != 0) {
            m_driveNotifications[id] = {drive.blockPath, drive.mountPoint};
          }
        });
        m_notificationManager.addInternalActionCallback([this](
                                                            std::uint32_t id, const std::string& actionKey,
                                                            const std::string& activationToken, const std::string&
                                                        ) {
          const auto it = m_driveNotifications.find(id);
          if (it == m_driveNotifications.end()) {
            return;
          }
          const auto [blockPath, mountPoint] = it->second;
          m_driveNotifications.erase(it);
          if (actionKey == "default") {
            (void)net::openInBrowser(uri::fileUri(mountPoint), activationToken);
          } else if (actionKey == "eject" && m_udisksService != nullptr) {
            m_udisksService->eject(blockPath);
          }
        });
      } catch (const std::exception& e) {
        kLog.warn("drive automount disabled: {}", e.what());
        m_udisksService.reset();
      }
    }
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
                [this, shouldRefreshControlCenter](const PowerProfilesState& state, PowerProfilesChangeOrigin origin) {
                  m_bar.refresh();
                  m_settingsWindow.onPowerChanged();
                  if (shouldRefreshControlCenter()) {
                    m_panelManager.refresh();
                  }
                  if (!state.activeProfile.empty()) {
                    onPowerProfileChangedForEvents(state, origin);
                  }
                  syncLockStreamPause();
                  if (m_wallpaperDepth != nullptr) {
                    m_wallpaperDepth->allowedChanged();
                  }
                },
        }
    );
    m_upowerModule = m_services.add<UPowerModule>(
        *m_systemBus,
        UPowerModule::Hooks{
            .started =
                [this, shouldRefreshControlCenter](UPowerService& service) {
                  const auto& initialPower = service.state();
                  m_batteryHookState.reset(initialPower);
                  m_prevBatteryPluggedForEvents =
                      initialPower.isPresent ? std::optional(initialPower.pluggedIn()) : std::nullopt;
                  m_batteryWarningMonitor.evaluate(m_configService.config().battery, service, m_notificationManager);
                  applyPowerSourceProfile();
                  // The first snapshot lands after startup: show it and give Bluetooth its peripheral batteries.
                  if (bluetooth() != nullptr) {
                    bluetooth()->refreshBatteryFromUPower();
                  }
                  m_bar.refresh();
                  m_settingsWindow.onExternalOptionsChanged();
                  if (shouldRefreshControlCenter()) {
                    m_panelManager.refresh();
                  }
                },
            .changed =
                [this, shouldRefreshControlCenter](const UPowerChange& change) {
                  m_settingsWindow.onPowerChanged();
                  if (change.origin != UPowerService::ChangeOrigin::DeviceState) {
                    if (shouldRefreshControlCenter()) {
                      m_panelManager.refresh();
                    }
                    return;
                  }
                  onUpowerStateChangedForHooks();
                  applyPowerSourceProfile();
                  m_batteryWarningMonitor.evaluate(m_configService.config().battery, *upower(), m_notificationManager);
                  sleepAfterTimers();
                  if (bluetooth() != nullptr) {
                    bluetooth()->refreshBatteryFromUPower();
                  }
                  m_bar.refresh();
                  if (change.deviceCatalogChanged) {
                    m_settingsWindow.onExternalOptionsChanged();
                  }
                  if (shouldRefreshControlCenter()) {
                    m_panelManager.refresh();
                  }
                },
            .batteryChanged =
                [this] {
                  m_profileAppliedOnBattery.reset();
                  applyPowerSourceProfile();
                  m_batteryWarningMonitor.evaluate(m_configService.config().battery, *upower(), m_notificationManager);
                  sleepAfterTimers();
                  m_bar.refresh();
                },
        }
    );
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
                [this, shouldRefreshControlCenter](const NetworkState& state, NetworkChangeOrigin origin) {
                  // NetworkManager leaving or returning is not a radio toggle.
                  if (network()->available()) {
                    onNetworkStateChangedForEvents(state, origin);
                  }
                  m_settingsWindow.onConnectivityChanged();
                  applyFocusTriggers();
                  m_bar.refresh();
                  if (shouldRefreshControlCenter()) {
                    m_panelManager.refresh();
                  }
                },
            // Deferred: the agent calls from inside a bus method or from the prompt's own button.
            .secretRequestChanged =
                [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { syncVpnPrompt(); }); },
        }
    );
    auto refreshBluetoothUi = [this, shouldRefreshControlCenter] {
      m_settingsWindow.onConnectivityChanged();
      m_bar.refresh();
      if (shouldRefreshControlCenter()) {
        m_panelManager.refresh();
      }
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
                [this, shouldRefreshControlCenter](const BluetoothPairingRequest& request) {
                  const auto show = [this, shouldRefreshControlCenter, request] {
                    if (shouldRefreshControlCenter()) {
                      m_panelManager.refresh();
                    }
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
                  if (request.kind == BluetoothPairingKind::Confirm && m_linkService != nullptr) {
                    const std::uint64_t id = request.id;
                    m_linkService->confirmBluetoothPairing(request.passkey, [this, show, id](bool confirmed) {
                      // The question may have ended, and another one come, while the phone was asked.
                      if (bluetoothAgent() == nullptr || bluetoothAgent()->pendingRequest().id != id) {
                        return;
                      }
                      if (confirmed) {
                        bluetoothAgent()->acceptConfirm(id);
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
    if (!m_services.start(m_configService.config())) {
      kLog.error("service modules: {}", m_services.error());
    }
    try {
      m_keyboardBacklightService = std::make_unique<KeyboardBacklightService>(*m_systemBus);
      m_keyboardBacklightService->setChangeCallback([this] {
        m_keyboardBacklightOsd.onBrightnessChanged(*m_keyboardBacklightService);
      });
    } catch (const std::exception& e) {
      kLog.warn("keyboard backlight disabled: {}", e.what());
      m_keyboardBacklightService.reset();
    }

    try {
      m_modemManagerService = std::make_unique<ModemManagerService>(*m_systemBus);
      m_modemManagerService->setChangeCallback([this, shouldRefreshControlCenter] {
        m_bar.refresh();
        if (shouldRefreshControlCenter()) {
          m_panelManager.refresh();
        }
      });
      kLog.info("modem manager service active");
    } catch (const std::exception& e) {
      kLog.warn("modem manager service disabled: {}", e.what());
      m_modemManagerService.reset();
    }

    m_configService.addReloadCallback(
        // An agent that failed to register is tried again at the next reload.
        [this](const ConfigChangeSet& change) {
          return (m_configService.config().shell.polkitAgent && m_polkitAgent == nullptr)
              || change.changed([](const Config& config) { return std::tie(config.shell.polkitAgent); });
        },
        [this] { syncPolkitAgent(); }, "polkit-agent"
    );
  }

  m_configService.addReloadCallback(
      [this](const ConfigChangeSet& change) { return m_services.reads(change); },
      [this] { m_services.reload(m_configService.config(), m_configService.lastChange()); }, "service-modules"
  );
}

// PipeWire and WirePlumber need no compositor: they connect before the first Wayland round trip, which waits until the
// compositor's event loop runs.
void Application::startAudioServices() {
  m_pipewireModule = m_services.add<PipeWireModule>();
  if (!m_services.start(m_configService.config())) {
    kLog.error("service modules: {}", m_services.error());
  }
  if (pipewire() == nullptr) {
    kLog.warn("pipewire disabled: {}", m_pipewireModule->startError());
    return;
  }
  try {
    m_wirePlumberMixer = std::make_unique<WirePlumberMixer>();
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
  if (m_configService.config().accessibility.flashScreenOnAlerts) {
    m_screenFlash.flash();
  }
}

void Application::initBrightnessAndPipewire() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  try {
    m_brightnessService = std::make_unique<BrightnessService>(
        m_systemBus.get(), m_compositorPlatform, m_configService.config().brightness, m_dirWatcher
    );
    m_brightnessService->setChangeCallback([this, shouldRefreshControlCenter] {
      giveBackOwedLevels();
      applyBrightnessStep();
      m_brightnessOsd.onBrightnessChanged(*m_brightnessService);
      m_settingsWindow.onBrightnessChanged();
      m_bar.refresh();
      if (shouldRefreshControlCenter()) {
        m_panelManager.refresh();
      }
    });
    m_configService.addReloadCallback(
        // The schedule also reads the sunrise and sunset settings.
        [](const ConfigChangeSet& change) { return change.brightness || change.location; },
        [this, shouldRefreshControlCenter] {
          if (m_brightnessService == nullptr) {
            return;
          }
          m_brightnessService->reload(m_configService.config().brightness);
          syncAmbientLight();
          applyBrightnessSchedule();
          m_bar.refresh();
          if (shouldRefreshControlCenter()) {
            m_panelManager.refresh();
          }
        },
        "brightness"
    );
  } catch (const std::exception& e) {
    kLog.warn("brightness service disabled: {}", e.what());
    m_brightnessService.reset();
  }
  if (std::ifstream file(dimmedLevelsPath()); file) {
    m_savedDimmedLevels.assign(std::istreambuf_iterator<char>(file), {});
    m_owedLevels.read(m_savedDimmedLevels);
    giveBackOwedLevels();
  }
  syncAmbientLight();
  applyBrightnessSchedule();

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
      const bool enabled = compositors::isAndromeda() && m_configService.config().shell.andromedaAudioProviderEnabled;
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
            return std::tie(config.shell.andromedaAudioProviderEnabled);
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

      const auto& audio = m_configService.config().audio;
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
        [](const ConfigChangeSet& change) { return change.audio; }, applySoundConfig, "sound"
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
    m_keyboardLayoutOsd.onTrayChanged(*m_trayService, m_configService.config(), true);
  });
  m_trayService->setMenuToggleCallback(
      [this](const std::string& itemId, float contentScale, const TrayMenuAnchor& anchor) {
        m_trayMenu.toggleForItem(itemId, contentScale, anchor);
      }
  );
  startTrayService();
}

// Low Power Mode dims each display one step (0.1, not below 0.1) and restores it when the hold ends, unless the user
// moved the brightness meanwhile. While the idle dim holds a display, the step changes the level it restores to.
void Application::applyBrightnessStep() {
  if (m_systemHealthService == nullptr || m_brightnessService == nullptr) {
    return;
  }
  const bool dim = m_systemHealthService->knob("display.brightness_step").value_or(0.0) < 0.0;
  if (!dim && !m_brightnessStep.has_value()) {
    return;
  }
  if (dim && !m_brightnessStep.has_value()) {
    m_brightnessStep.emplace();
  }
  const std::vector<BrightnessDisplay> displays = m_brightnessService->displays();
  for (const auto& d : displays) {
    // A display that appears while the step holds is dimmed once too.
    if (dim && !m_brightnessStep->insert(d.id).second) {
      continue;
    }
    const auto idle = m_idleDimmed.find(d.id);
    const float current = idle != m_idleDimmed.end() ? idle->second.from : m_brightnessService->settledBrightness(d);
    float target = current;
    if (dim) {
      if (!d.controllable || current <= DimmedLevels::kLowPowerStep) {
        continue;
      }
      m_dimmedFrom[d.id] = current;
      target = lowPowerLevel(current);
    } else {
      const auto it = m_dimmedFrom.find(d.id);
      if (it == m_dimmedFrom.end() || !DimmedLevels::untouched(current, lowPowerLevel(it->second))) {
        continue;
      }
      target = it->second;
    }
    if (idle != m_idleDimmed.end()) {
      idle->second.from = target;
    } else {
      m_brightnessOsd.suppressFor(std::chrono::seconds(2));
      m_brightnessService->setBrightness(d.id, target);
    }
  }
  if (!dim) {
    for (const auto& [id, from] : m_dimmedFrom) {
      if (!brightnessReachable(*m_brightnessService, id)) {
        m_owedLevels.add(id, {.from = from, .to = lowPowerLevel(from)});
      }
    }
    m_dimmedFrom.clear();
    m_brightnessStep.reset();
  }
  saveDimmedLevels(dimmedLevels());
}

float Application::lowPowerLevel(float from) const {
  return DimmedLevels::lowPower(from, m_configService.config().brightness.minimumBrightness);
}

DimmedLevels Application::dimmedLevels() const {
  DimmedLevels levels = m_owedLevels;
  for (const auto& [id, dim] : m_idleDimmed) {
    levels.add(id, {.from = dim.from, .to = dim.to});
  }
  for (const auto& [id, from] : m_dimmedFrom) {
    levels.add(id, {.from = from, .to = lowPowerLevel(from)});
  }
  return levels;
}

void Application::saveDimmedLevels(const DimmedLevels& levels) {
  const std::filesystem::path path = dimmedLevelsPath();
  std::string text = levels.text();
  if (path.empty() || text == m_savedDimmedLevels) {
    return;
  }
  m_savedDimmedLevels = std::move(text);
  std::error_code ec;
  if (levels.empty()) {
    std::filesystem::remove(path, ec);
  } else if (!andromeda::writeFileReplacing(path, m_savedDimmedLevels)) {
    kLog.warn("cannot save the brightness of the dimmed displays");
  }
}

// A display that is not there now, or that a dim holds, waits.
void Application::giveBackOwedLevels() {
  if (m_brightnessService == nullptr || m_owedLevels.empty() || idleDimHeld()) {
    return;
  }
  // A copy: a DDC display reports its new level while it is set, which comes back here.
  const std::vector<BrightnessDisplay> displays = m_brightnessService->displays();
  for (const auto& d : displays) {
    if (!d.controllable) {
      continue;
    }
    if (const auto level = m_owedLevels.take(d.id, m_brightnessService->settledBrightness(d)); level.has_value()) {
      m_brightnessOsd.suppressFor(std::chrono::seconds(2));
      m_brightnessService->fadeBrightness(d.id, *level, kUndimFade);
    }
  }
  saveDimmedLevels(dimmedLevels());
}

// The login screen and the next session start from the user's own levels, not from dimmed ones. What cannot be given
// back now stays saved for the next shell.
void Application::giveBackLevelsAtExit() {
  DimmedLevels levels = dimmedLevels();
  if (m_brightnessService == nullptr || levels.empty()) {
    return;
  }
  for (const auto& d : m_brightnessService->displays()) {
    if (!d.controllable) {
      continue;
    }
    const float left = m_brightnessService->settledBrightness(d);
    if (const auto level = levels.take(d.id, left);
        level.has_value() && !m_brightnessService->setBacklightNow(d.id, *level)) {
      levels.add(d.id, {.from = *level, .to = left});
    }
  }
  saveDimmedLevels(levels);
}

void Application::applyFocusTriggers() {
  // The compositor sees every capture (PipeWire, screencopy) and a mirrored output; PipeWire is the fallback
  // without it.
  const auto presenting = m_sessionActivity != nullptr ? m_sessionActivity->presenting() : std::nullopt;
  const bool screencast = presenting.has_value() ? *presenting
      : pipewire() != nullptr
          && std::ranges::any_of(pipewire()->privacyState().captures, [](const PrivacyCapture& capture) {
               return capture.kind == PrivacyCaptureKind::Screen;
             });
  if (m_notificationManager.screenShared() != screencast) {
    m_notificationManager.setScreenShared(screencast);
    syncLiveActivity(); // names go before anyone reads them
  }
  m_focusScheduleTimer.stop();
  if (m_focusTriggers.empty() && !m_focusTriggerState.applied.has_value()) {
    return;
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  focus::TriggerInputs in{
      .weekday = local.tm_wday,
      .minute = local.tm_hour * 60 + local.tm_min,
      .fullscreenApp = fullscreenApp(),
      .screencast = screencast,
  };
  for (const auto& output : m_wayland.outputs()) {
    in.outputs.push_back(output.connectorName);
  }
  if (network() != nullptr) {
    in.ssid = network()->state().ssid;
  }
  const focus::TriggerStep step = focus::arbitrate(
      m_focusTriggerState, focus::wanted(m_focusTriggers, in), m_notificationManager.focus().active()
  );
  if (step.action == focus::TriggerAction::Start
      && !m_notificationManager.startFocus(step.match.focusId, std::nullopt, step.match.startedBy)) {
    m_focusTriggerState.applied.reset();
  } else if (step.action == focus::TriggerAction::End) {
    endAutomaticFocus();
  }
  if (const auto minutes = focus::minutesToScheduleChange(m_focusTriggers, in); minutes.has_value()) {
    // The timer does not see a clock that is set, so it looks at the real one at least this often.
    constexpr std::chrono::seconds kLongestWait = std::chrono::minutes(10);
    m_focusScheduleTimer.start(std::min(std::chrono::seconds(*minutes * 60 - local.tm_sec), kLongestWait), [this] {
      scheduleFocusUpdate();
    });
  }
}

void Application::scheduleFocusUpdate() {
  m_focusUpdateTimer.start(std::chrono::milliseconds(0), [this] {
    applyFocusTriggers();
    applyFocusFilters();
  });
}

void Application::applyFocusFilters() {
  const auto active = m_notificationManager.focus().active();
  const auto& filters = notificationSettings(m_configService.config()).focusFilters;
  const auto it = active.has_value() ? std::ranges::find(filters, active->focusId, &FocusRules::name)
                                     : filters.end();
  const FocusRules next = it != filters.end() ? *it : FocusRules{};
  if (next == m_appliedFocusFilter) {
    return;
  }
  m_appliedFocusFilter = next;
  const std::string scheme = next.scheme == "light" || next.scheme == "dark" ? next.scheme : "";
  // The layer first: the publish that the override triggers must not reach the user's scheme.
  m_liveAppearance.setFocusScheme(scheme);
  m_themeService.setModeOverride(scheme);
  m_wallpaper.setFocusPath(next.wallpaper.empty() ? "" : FileUtils::expandUserPath(next.wallpaper).string());
  const auto focusBars = next.bars.empty() ? std::nullopt : std::optional(next.bars);
  m_bar.setFocusBars(focusBars);
  m_dock.setFocusBars(focusBars);
  m_notificationManager.setHideHeldBadges(next.hideBadges);
  m_dock.refresh();
}

// notifications.dnd (the Presenting mode): Do Not Disturb while the hold lasts. It turns off at the end only if the
// rule's own Focus is on.
void Application::applyRuleDoNotDisturb() {
  const bool hold = m_systemHealthService != nullptr
      && m_systemHealthService->knob("notifications.dnd").value_or(0.0) > 0.0;
  if (!hold) {
    const bool wasHeld = m_ruleDnd != RuleDnd::Off;
    m_ruleDnd = RuleDnd::Off;
    const auto& active = m_notificationManager.focus().active();
    if (wasHeld && active.has_value() && active->startedBy == "rule") {
      m_notificationManager.endFocus();
    }
    return;
  }
  if (m_ruleDnd != RuleDnd::Off) {
    return;
  }
  m_ruleDnd = RuleDnd::Held;
  m_notificationManager.setDoNotDisturb(true, "rule");
}

// Ends a timed, trigger or lock-screen Focus. A hold that still wants Do Not Disturb (a held rule, the lock screen
// while locked) takes over in the same change, so DND never drops in between and the end never reads as the user
// turning it off.
void Application::endAutomaticFocus() {
  if (m_ruleDnd == RuleDnd::Held) {
    (void)m_notificationManager.startFocus("dnd", std::nullopt, "rule");
  } else if (m_lockScreen.isActive() && m_configService.config().lockscreen.dnd) {
    (void)m_notificationManager.startFocus("dnd", std::nullopt, "lockscreen");
  } else {
    m_notificationManager.endFocus();
  }
}

void Application::onAway(bool away) {
  m_lockScreen.setAway(away); // the lock process follows it by itself; this is for a lock without one
  m_idleManager.setAway(away);
  m_refusedSleep.drop();
  if (PipeWireService* pipewire = this->pipewire(); pipewire != nullptr) {
    pipewire->setAway(away);
  }
  if (m_awayCameras == nullptr && m_bus != nullptr) {
    m_awayCameras = std::make_unique<AwayCameras>(m_bus->connection());
  }
  if (m_awayCameras != nullptr) {
    std::vector<std::uint32_t> clients;
    if (PipeWireService* pipewire = this->pipewire(); away && pipewire != nullptr) {
      for (const PrivacyCapture& capture : pipewire->privacyState().captures) {
        if (capture.kind == PrivacyCaptureKind::Camera) {
          clients.push_back(capture.processId);
        }
      }
    }
    m_awayCameras->setAway(away, std::move(clients));
  }
  if (!away) {
    if (!m_lockScreen.isActive()) {
      showCameBack(); // otherwise after the unlock
    }
    return;
  }
  LeftScreen& left = m_leftScreen.emplace(LeftScreen{.at = std::chrono::system_clock::now()});
  m_cameBack.reset();
  // Music and videos wait where they are; they do not start again by themselves.
  if (MprisService* mpris = this->mpris(); mpris != nullptr) {
    for (const MprisPlayerInfo& player : mpris->listPlayers()) {
      if (player.playbackStatus == PlaybackStatus::Playing) {
        if (left.player.empty()) {
          left.player = player.busName;
          left.playerTitle = player.title.empty() ? player.identity : player.title;
        }
        (void)mpris->pause(player.busName);
      }
    }
  }
  if (m_screenRecorder != nullptr && m_screenRecorder->active()) {
    (void)m_screenRecorder->toggle();
    left.recording = true;
  }
  if (m_linkService != nullptr) {
    left.remoteControl = !m_linkService->remoteControlDevices().empty();
    for (const auto& [id, name] : m_linkService->remoteControlDevices()) {
      m_linkService->stopRemoteControl(id);
    }
  }
}

void Application::showCameBack() {
  constexpr auto kShown = std::chrono::seconds(12);
  if (!m_leftScreen.has_value() || (m_awayWatch != nullptr && m_awayWatch->away())) {
    return;
  }
  const LeftScreen left = *std::exchange(m_leftScreen, std::nullopt);
  m_cameBack = cameBack(left, std::chrono::system_clock::now(), [this, player = left.player] {
    if (MprisService* mpris = this->mpris(); mpris != nullptr) {
      (void)mpris->play(player);
    }
    m_cameBack.reset();
    syncLiveActivity();
  });
  if (!m_cameBack.has_value()) {
    return;
  }
  syncLiveActivity();
  m_cameBackTimer.start(kShown, [this] {
    m_cameBack.reset();
    syncLiveActivity();
  });
}

void Application::onOthersRing(std::uint32_t uid, const std::string& name, bool alarm) {
  // The timer rings on in its own session until it is answered there; here it is one ring and one notification.
  constexpr auto kSameRing = std::chrono::seconds(60);
  if (m_awayWatch != nullptr && m_awayWatch->away()) {
    return;
  }
  // The computer woke for it: once that session stops asking, it goes back to sleep, unless someone came. The session
  // in the background may not do that itself.
  constexpr auto kWokeForIt = std::chrono::seconds(60);
  constexpr auto kRingsEnd = std::chrono::seconds(10); // it asks again every two seconds
  if (!m_sleepAfterTimers.has_value() && !m_othersRingEnd.active() && m_resumedAt.has_value()
      && std::chrono::steady_clock::now() - *m_resumedAt < kWokeForIt) {
    m_sleepAfterTimers = IdleActionRequest{.kind = IdleActionKind::Suspend, .command = {}};
  }
  m_othersRingEnd.start(kRingsEnd, [this] {
    m_othersRingEnd.stop(); // a timer still counts as active in its own callback
    sleepAfterTimers();
  });
  OthersRing& ring = m_othersRings[uid];
  const auto now = std::chrono::steady_clock::now();
  const bool again = ring.notification != 0 && now - ring.last < kSameRing;
  ring.last = now;
  if (again) {
    return;
  }
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.others-app");
  request.summary = i18n::tr(alarm ? "notifications.internal.others-alarm" : "notifications.internal.others-timer", "name", name);
  request.body = i18n::tr("notifications.internal.others-body", "name", name);
  request.origin = NotificationOrigin::Internal;
  request.actions = {"switch", i18n::tr("launcher.providers.people.switch-to", "name", name)};
  ring.notification = m_notificationManager.addOrReplace(std::move(request));
  if (m_soundPlayer != nullptr) {
    m_soundPlayer->playAlert(std::string(SoundPlayer::kEventAlarm));
  }
}

void Application::switchUser(const std::string& login, const std::string& name) {
  if (m_peopleService == nullptr) {
    return;
  }
  const auto go = [this, login, name] {
    m_peopleService->switchTo(login, [this, name](const std::string&) {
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

void Application::syncLockScreenDoNotDisturb() {
  const auto& active = m_notificationManager.focus().active();
  if (m_lockScreen.isActive() && m_configService.config().lockscreen.dnd) {
    // A Do Not Disturb that is already on stays the user's own, so unlock leaves it on.
    m_notificationManager.setDoNotDisturb(true, "lockscreen");
  } else if (active.has_value() && active->startedBy == "lockscreen") {
    endAutomaticFocus();
  }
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
      kShellNotificationAppName, i18n::tr("lockscreen.failed-unlocks.summary", "count", rejectedAtMs.size()),
      i18n::tr("lockscreen.failed-unlocks.body", "times", times), Urgency::Normal
  );
}

void Application::syncAmbientLight() {
  if (!m_configService.config().brightness.automatic) {
    // The schedule or the user moves the panels now; automatic brightness must not learn from that when it is back.
    m_ambientSet.clear();
    m_ambientLux = -1.0;
  }
  const bool want = m_systemBus != nullptr
      && ((m_brightnessService != nullptr && m_configService.config().brightness.automatic)
          || m_configService.config().nightlight.adaptive);
  if (want == (m_ambientLight != nullptr)) {
    return;
  }
  m_ambientSet.clear();
  m_ambientLux = -1.0;
  if (!want) {
    m_ambientLight.reset();
    m_gammaService.setAmbientKelvin(0);
    return;
  }
  try {
    const auto onReading = [this](double lux, int kelvin) {
      if (m_configService.config().brightness.automatic) {
        applyAmbientLight(lux);
      }
      m_gammaService.setAmbientKelvin(kelvin);
    };
    m_ambientLight =
        std::make_unique<AmbientLightService>(*m_systemBus, onReading, [this] { applyBrightnessSchedule(); });
    syncAmbientPause();
  } catch (const std::exception& e) {
    kLog.warn("automatic brightness disabled: {}", e.what());
  }
}

// While the idle dim holds, the levels stay; the low-power step stays 0.1 below the ambient level. The first reading
// after the dim comes while the display still fades back: the level it fades to counts, not the one on the way.
void Application::applyAmbientLight(double lux) {
  if (m_brightnessService == nullptr || idleDimHeld()) {
    return;
  }
  const float floor = m_configService.config().brightness.minimumBrightness;
  const std::vector<BrightnessDisplay> displays = m_brightnessService->displays();
  for (const auto& d : displays) {
    if (!d.controllable || !ambientSetsBrightness(d.id, true, true)) {
      continue;
    }
    const bool stepped = m_dimmedFrom.contains(d.id);
    const float settled = m_brightnessService->settledBrightness(d);
    const float level = stepped ? settled + DimmedLevels::kLowPowerStep : settled;
    const auto set = m_ambientSet.find(d.id);
    if (set != m_ambientSet.end() && m_ambientLux >= 0.0 && std::abs(level - set->second) >= 0.02F) {
      m_ambientModel.learn(m_ambientLux, level);
    }
    const float target = std::max(floor, m_ambientModel.target(lux));
    if (std::abs(target - level) < 0.04F) {
      m_ambientSet[d.id] = level;
      continue;
    }
    m_ambientSet[d.id] = target;
    m_brightnessOsd.suppressFor(std::chrono::seconds(3));
    if (stepped) {
      m_dimmedFrom[d.id] = target;
    }
    m_brightnessService->fadeBrightness(
        d.id, stepped ? lowPowerLevel(target) : target, std::chrono::milliseconds(2000)
    );
  }
  m_ambientLux = lux;
  saveDimmedLevels(dimmedLevels());
}

// Built-in panels stay with the ambient light while it sets their brightness, and no level changes under the idle dim
// or low-power step.
void Application::applyBrightnessSchedule() {
  const auto& config = m_configService.config();
  const LocationConfig& location = config.location;
  const auto resolved = m_locationService.resolvedLocation();
  const std::optional<double> lat = resolved ? std::optional(resolved->latitude) : std::nullopt;
  const std::optional<double> lon = resolved ? std::optional(resolved->longitude) : std::nullopt;
  const bool usable = day_night_schedule::isManualMode(location) ? day_night_schedule::hasUsableCustomTimes(location)
                                                                 : lat && lon;
  if (m_brightnessService == nullptr || !config.brightness.scheduled || !usable) {
    m_brightnessScheduleTimer.stop();
    return;
  }
  const auto at = day_night_schedule::evaluate(location, lat, lon);
  auto delay = brightness_schedule::nextDelay(at, config.brightness.scheduledDay, config.brightness.scheduledNight);
  if (!idleDimHeld()) {
    const bool sensor = m_ambientLight != nullptr && !m_ambientLight->noSensor();
    const std::vector<BrightnessDisplay> displays = m_brightnessService->displays();
    for (const auto& d : displays) {
      if (!d.controllable
          || ambientSetsBrightness(d.id, sensor, config.brightness.automatic)
          || m_dimmedFrom.contains(d.id)) {
        continue;
      }
      const auto [day, night] = m_brightnessService->scheduledLevels(d.id);
      delay = std::min(delay, brightness_schedule::nextDelay(at, day, night));
      const float target = brightness_schedule::level(at, day, night);
      if (std::abs(target - m_brightnessService->settledBrightness(d)) > 0.005F) {
        m_brightnessOsd.suppressFor(std::chrono::seconds(2));
        m_brightnessService->setBrightness(d.id, target);
      }
    }
  }
  m_brightnessScheduleTimer.start(delay, [this] { applyBrightnessSchedule(); });
}

void Application::syncPresenceSettings() {
  const auto& idle = idleSettings(m_configService.config());
  const bool bus = m_systemBus != nullptr;
  using Leave = PresenceWatch::Leave;
  Leave onLeave = idle.onLeave == "dim" ? Leave::Dim : idle.onLeave == "lock" ? Leave::Lock : Leave::Off;
  if (onLeave == Leave::Lock && !m_configService.isLockScreenEnabled()) {
    onLeave = Leave::Dim;
  }
  applyPresence(m_presenceWatch.setSettings({
      .onLeave = bus ? onLeave : Leave::Off,
      .wakeOnApproach = bus && idle.wakeOnApproach,
      .leaveDelaySeconds = idle.leaveDelaySeconds,
  }));
}

void Application::applyPresence(const PresenceWatch::Effects& effects) {
  if (effects.dimChanged) {
    applyIdleDim(IdleDimSource::Presence, m_presenceWatch.dimmed());
  }
  if (effects.lock && m_configService.isLockScreenEnabled()) {
    (void)m_sessionActionRunner.lock();
  }
  if (effects.wake) {
    (void)setOutputPower(true);
  }
  if (effects.rearm) {
    if (const auto delay = m_presenceWatch.timerDelay(); delay.has_value()) {
      m_presenceTimer.start(*delay, [this] { applyPresence(m_presenceWatch.timer(m_idleManager.liveIdleSeconds())); });
    } else {
      m_presenceTimer.stop();
    }
  }
  // Deferred: a change can come from the client's own D-Bus callback, which must not destroy the client.
  if (m_presenceWatch.claimed() != (m_presence != nullptr)) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { syncPresenceClaim(); });
  }
}

void Application::syncPresenceClaim() {
  if (m_presenceWatch.claimed() == (m_presence != nullptr)) {
    return;
  }
  if (!m_presenceWatch.claimed()) {
    m_presence.reset();
    return;
  }
  try {
    m_presence = std::make_unique<PresenceService>(*m_systemBus, [this](Presence presence) {
      applyPresence(m_presenceWatch.reading(presence));
    });
  } catch (const std::exception& e) {
    kLog.warn("presence sensing disabled: {}", e.what());
  }
}

// The idle "dim" behavior fades each display to half its brightness (presence finding nobody: to the floor, 0.05)
// and fades it back on input, unless the user moved the brightness meanwhile (a move ends the fade). Moving between
// half and the floor keeps each display's own level to come back to.
void Application::applyIdleDim(IdleDimSource source, bool dim) {
  (source == IdleDimSource::Presence ? m_idleDimSources.presence : m_idleDimSources.idle) = dim;
  const idle_dim::Level next = m_idleDimSources.level();
  if (m_brightnessService == nullptr || next == m_idleDimLevel) {
    return;
  }
  const idle_dim::Level previous = std::exchange(m_idleDimLevel, next);
  constexpr auto kDimFade = std::chrono::milliseconds(1500);
  const float minimum = m_configService.config().brightness.minimumBrightness;
  m_brightnessOsd.suppressFor(std::chrono::seconds(2));
  for (const auto& d : m_brightnessService->displays()) {
    if (previous == idle_dim::Level::None) {
      const float from = m_brightnessService->settledBrightness(d);
      if (d.controllable && from > idle_dim::kFloor) {
        const float to = idle_dim::target(next, from, minimum);
        m_idleDimmed[d.id] = {.from = from, .to = to};
        m_brightnessService->fadeBrightness(d.id, to, kDimFade);
      }
      continue;
    }
    const auto it = m_idleDimmed.find(d.id);
    // A display the user moved since the dim keeps the level they chose.
    if (it == m_idleDimmed.end()
        || !(m_brightnessService->fading(d.id) || std::abs(d.brightness - it->second.to) < 0.02F)) {
      continue;
    }
    it->second.to = idle_dim::target(next, it->second.from, minimum);
    const bool deeper = next == idle_dim::Level::Deep;
    m_brightnessService->fadeBrightness(d.id, it->second.to, deeper ? kDimFade : kUndimFade);
  }
  if (next == idle_dim::Level::None) {
    for (const auto& [id, dimmed] : m_idleDimmed) {
      if (!brightnessReachable(*m_brightnessService, id)) {
        m_owedLevels.add(id, {.from = dimmed.from, .to = dimmed.to});
      }
    }
    m_idleDimmed.clear();
    giveBackOwedLevels();
  }
  saveDimmedLevels(dimmedLevels());
  syncAmbientPause();
}

// applyAmbientLight ignores readings while dimmed, and nobody sees a screen that is off, so the sensor sleeps too.
void Application::syncAmbientPause() {
  if (m_ambientLight != nullptr) {
    m_ambientLight->setPaused(idleDimHeld() || m_compositorPlatform.allOutputsOff());
  }
}

void Application::initSessionBusServices() {
  auto shouldRefreshControlCenter = [this] { return m_panelManager.isOpenPanel("control-center"); };

  if (m_bus != nullptr) {
    try {
      m_sessionActivity = std::make_unique<SessionActivityWatch>(*m_bus);
      m_sessionActivity->addSleepListener([this](bool sleeping) { onSessionSleep(sleeping); });
      m_sessionActivity->addDriversListener([this](bool awake) {
        if (m_systemMonitor != nullptr) {
          m_systemMonitor->setDriversAwake(awake);
        }
      });
      m_sessionActivity->addChangeListener([this] { applyFocusTriggers(); });
      m_sessionActivity->addIdleListener([this](bool idle) { m_screenTimeService.setPaused(ScreenTimeService::Idle, idle); });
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
    try {
      m_andromedaShellService = std::make_unique<AndromedaShellService>(
          *m_bus, m_notificationManager, m_calculator, m_countdownService, m_alarmService, [this](bool on) { return setOutputPower(on); },
          [this] { return m_compositorPlatform.allOutputsOff(); },
          [this] { return m_lockScreen.lockFromPhone(); },
          AndromedaShellService::TextActions{
              .searchWeb =
                  [this](const std::string& text, const std::string& activationToken) {
                    if (m_lockScreen.isActive()) {
                      return false;
                    }
                    return WebSearchProvider(&m_compositorPlatform).search(text, activationToken);
                  },
              .readText =
                  [this](const std::string& text) {
                    if (m_lockScreen.isActive() || !m_speech) {
                      return false;
                    }
                    m_speech->readAloud(text);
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
        m_calendarBusService =
            std::make_unique<CalendarBusService>(*m_bus, m_calendarService, m_weatherService, m_configService);
      } catch (const std::exception& e) {
        kLog.warn("org.andromeda.Calendar1 disabled: {}", e.what());
      }
    }
    // On the name that Shell1 owns.
    if (m_andromedaShellService != nullptr) {
      try {
        m_alarmBusService = std::make_unique<AlarmBusService>(*m_bus, m_alarmService);
      } catch (const std::exception& e) {
        kLog.warn("org.andromeda.Alarms1 disabled: {}", e.what());
      }
    }
    try {
      m_systemHealthService = std::make_unique<SystemHealthService>(*m_bus);
      m_systemHealthService->setChangeCallback([this] {
        const SystemRule* critical = m_systemHealthService->rule("battery.critical");
        m_batteryWarningMonitor.setSystemCriticalAlertOwned(critical != nullptr && critical->enabled && critical->error.empty());
        m_settingsWindow.onPowerChanged();
      });
      m_systemHealthService->setKnobCallback([this] {
        applyBrightnessStep();
        applyRuleDoNotDisturb();
      });
    } catch (const std::exception& e) {
      kLog.warn("system health client disabled: {}", e.what());
      m_systemHealthService.reset();
    }

    try {
      m_inhibitPortal = std::make_unique<InhibitPortal>(*m_bus, m_logindService.get());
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
      });
      if (m_systemBus != nullptr) {
        m_hotspot = std::make_unique<NmHotspot>(*m_systemBus);
        m_hotspot->setChangeCallback([this, shouldRefreshControlCenter] {
          if (shouldRefreshControlCenter()) {
            m_panelManager.refresh();
          }
        });
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("inhibit, background or global shortcuts portal disabled: {}", e.what());
    }

    try {
      m_linkService = std::make_unique<LinkService>(*m_bus, m_notificationManager, m_clipboardService, m_soundPlayer);
      m_linkService->setChangeCallback([this, shouldRefreshControlCenter]() {
        m_bar.refresh();
        m_liveActivity.refresh();
        m_settingsWindow.onPhonesChanged();
        if (shouldRefreshControlCenter() || m_panelManager.isOpenPanel("phone")) {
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
      m_quickShareService = std::make_unique<QuickShareService>(*m_bus, m_notificationManager, m_clipboardService);
      m_quickShareService->setChangeCallback([this, shouldRefreshControlCenter]() {
        if (shouldRefreshControlCenter()) {
          m_panelManager.refresh();
        }
      });
    } catch (const sdbus::Error& e) {
      kLog.warn("link client disabled: {}", e.what());
    }

    m_mprisModule = m_services.add<MprisModule>(*m_bus);
    if (!m_services.start(m_configService.config())) {
      kLog.error("service modules: {}", m_services.error());
    }
    if (mpris() != nullptr) {
      mpris()->setChangeCallback([this, shouldRefreshControlCenter] {
        ipc_events::media(*mpris());
        m_leftBehind.setSong(mpris()->activePlayer());
        m_bar.refresh();
        m_panelManager.refreshPanel("live");
        m_liveActivity.refresh();
        m_desktopWidgetsController.requestUpdate();
        m_mediaOsd.onMprisChanged(*mpris());
        if (m_lockScreen.isActive()) {
          m_lockScreen.requestUpdate();
        }
        if (shouldRefreshControlCenter()) {
          m_panelManager.refresh();
        }
      });
      m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, mpris(), &m_weatherService, &m_httpClient);
      kLog.info("mpris discovery active");
    } else {
      const std::string& error = m_mprisModule->startError();
      kLog.warn("mpris disabled: {}", error);
      m_lockScreen.setLoginBoxServices(&m_sessionActionRunner, nullptr, &m_weatherService, &m_httpClient);
      m_notificationManager.addInternal(
          kShellNotificationAppName, i18n::tr("notifications.internal.mpris-disabled"), error, Urgency::Low
      );
    }

    installNotificationBusNameWatch();
    syncNotificationDaemon();
    m_configService.addReloadCallback(
        // A lost or never made bus registration is tried again at the next reload.
        [this](const ConfigChangeSet& change) {
          return change.changed<NotificationSettings>()
              || m_notificationDaemonMode == NotificationDaemonMode::Unset
              || (m_notificationDaemonMode == NotificationDaemonMode::Owner && !m_notificationDbus->isHealthy());
        },
        [this] { syncNotificationDaemon(); }, "notification-daemon"
    );
    m_secretServiceWatch.start(*m_bus, secretServiceConsumers());
  }

  m_locationService.setSystemBus(m_systemBus.get());
  m_locationService.initialize();
  m_weatherService.initialize();

  // Mirror the calendar snapshot into the script API so plugins can read it through
  // noctalia.calendarEvents(). Same pattern as the clipboard text mirror: converted once per sync on
  // the main thread, then read race-free from plugin states. Registered before initialize() so the
  // first sync is not missed.
  auto pushCalendar = [this] {
    const CalendarSnapshot& snapshot = m_calendarService.snapshot();
    if (!snapshot.valid) {
      m_scriptApi.setCalendarEvents(nullptr);
      return;
    }
    std::vector<scripting::ScriptCalendarEvent> events;
    events.reserve(snapshot.events.size());
    for (const CalendarEvent& event : snapshot.events) {
      events.push_back(
          scripting::ScriptCalendarEvent{
              .id = event.id,
              .title = event.title,
              .calendarName = event.calendarName,
              .colorHex = event.colorHex,
              .location = event.location,
              .url = event.url,
              .startMs = std::chrono::duration<double, std::milli>(event.start.time_since_epoch()).count(),
              .endMs = std::chrono::duration<double, std::milli>(event.end.time_since_epoch()).count(),
              .allDay = event.allDay,
          }
      );
    }
    m_scriptApi.setCalendarEvents(
        std::make_shared<const std::vector<scripting::ScriptCalendarEvent>>(std::move(events))
    );
  };
  (void)m_calendarService.addChangeCallback(pushCalendar);
  m_calendarService.initialize();
  pushCalendar();

  // Load the persisted fired set before the first evaluation, or a restart would re-notify.
  m_calendarReminderMonitor.initialize();
  (void)m_calendarService.addChangeCallback([this] {
    m_calendarReminderMonitor.onSnapshotChanged(m_calendarService.snapshot());
  });
  // initialize() already loaded the encrypted cache, so the snapshot can be valid before the first
  // network sync; seed from it so missed reminders fire at startup rather than after a refresh.
  m_calendarReminderMonitor.onSnapshotChanged(m_calendarService.snapshot());
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.calendar; },
      [this] { m_calendarReminderMonitor.onConfigReload(); }, "calendar-reminders"
  );
  if (m_calendarBusService != nullptr) {
    m_configService.addReloadCallback(
        // The Nepali calendar switch is one of the control center's.
        [](const ConfigChangeSet& change) { return change.controlCenter; },
        [this] { m_calendarBusService->changed(); }, "calendar-bus"
    );
    m_weatherService.addChangeCallback([this] { m_calendarBusService->changed(); });
  }

  // Somebody else is at the screen: they hear it once, and that it is this user's.
  const auto rangForOthers = [this](bool alarm) {
    if (m_awayWatch == nullptr || !m_awayWatch->away() || m_peopleService == nullptr) {
      return false;
    }
    m_peopleService->ring(alarm);
    return true;
  };
  // Before the callback that lets the computer sleep: the screen goes first.
  m_countdownService.addChangeCallback([this] { lightScreenForAlarms(); });
  m_countdownService.initialize({
      .ring =
          [this, rangForOthers] {
            if (!rangForOthers(false) && m_soundPlayer != nullptr) {
              m_soundPlayer->playAlert(std::string(SoundPlayer::kEventAlarm));
            }
          },
      .canPopUp = [this] { return !m_liveActivity.surfaces().empty(); },
  });
  m_countdownService.addChangeCallback([this] {
    sleepAfterTimers();
    syncLiveActivity();
  });
  m_alarmService.initialize({
      .ring =
          [this, rangForOthers](const std::string& event, float gain) {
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
      .canPopUp = [this] { return !m_liveActivity.surfaces().empty(); },
  });
  m_alarmService.addChangeCallback([this] {
    lightScreenForAlarms();
    wakeForAlarms();
    sleepAfterTimers();
  });
  wakeForAlarms();

  m_noteReminders.initialize();
  m_configService.addReloadCallback(
      [](const ConfigChangeSet& change) { return change.notes; }, [this] { m_noteReminders.onConfigReload(); },
      "note-reminders"
  );

  // LocationService is the single source of "where am I": push its resolved coordinates to the
  // weather service, night light, and theme auto mode. Fixed
  // sunrise/sunset live in [location] and reach night light/theme through their config reloads.
  auto pushLocation = [this] {
    m_gammaService.setLocationResolving(m_locationService.resolving());
    const auto location = m_locationService.resolvedLocation();
    if (location.has_value()) {
      m_weatherService.setLocation(
          WeatherCoordinates{.latitude = location->latitude, .longitude = location->longitude}, location->name,
          location->sourceLabel
      );
      m_gammaService.setResolvedCoordinates(location->latitude, location->longitude);
      m_themeService.setAutoCoordinates(location->latitude, location->longitude);
    } else {
      m_weatherService.setLocation(std::nullopt, {}, {});
      m_gammaService.setResolvedCoordinates(std::nullopt, std::nullopt);
      m_themeService.setAutoCoordinates(std::nullopt, std::nullopt);
    }
  };
  pushLocation();
  m_locationService.addChangeCallback([this, pushLocation, shouldRefreshControlCenter] {
    pushLocation();
    applyBrightnessSchedule();
    m_bar.refresh();
    m_desktopWidgetsController.requestLayout();
    if (shouldRefreshControlCenter()) {
      m_panelManager.refresh();
    }
  });
  m_weatherService.addChangeCallback([this, shouldRefreshControlCenter] {
    m_bar.refresh();
    m_desktopWidgetsController.requestLayout();
    if (m_lockScreen.isActive()) {
      m_lockScreen.requestUpdate();
    }
    if (shouldRefreshControlCenter()) {
      m_panelManager.refresh();
    }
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

LayerShellLayer Application::hotCornerLayerForOutput(wl_output* output) const noexcept {
  return m_bar.highestLayerForOutput(output);
}

void Application::triggerShellAction(const std::string& action, wl_output* output) {
  if (action == "launcher") {
    m_panelManager.togglePanel("launcher", PanelOpenRequest{.output = output});
  } else if (action == "control_center") {
    m_panelManager.togglePanel("control-center", PanelOpenRequest{.output = output});
  } else if (action == "overview") {
    (void)m_compositorPlatform.toggleOverview();
  } else if (action == "window_switcher") {
    m_windowSwitcher.show(output);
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
