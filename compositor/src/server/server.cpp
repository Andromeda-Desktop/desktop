#include "server/server.h"

#include "agent/sessions.h"
#include "assist/assist_pointer.h"
#include "assist/hover_clicker.h"
#include "assist/keyboard_lift.h"
#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "chrome/app_icons.h"
#include "chrome/config_banner.h"
#include "chrome/fps_overlay.h"
#include "chrome/hint_rect.h"
#include "chrome/launch_feedback.h"
#include "chrome/popup_motion.h"
#include "chrome/quit_confirm.h"
#include "chrome/screen_corners.h"
#include "chrome/shell_notice.h"
#include "chrome/ssd_frame.h"
#include "config/change.h"
#include "config/config.h"
#include "config/config_watcher.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/animation_loop.h"
#include "core/application_scope.h"
#include "core/cpu_boost.h"
#include "core/fdlimit.h"
#include "core/greeter_mode.h"
#include "core/log.h"
#include "core/process.h"
#include "core/relay_env.h"
#include "core/scanout_keeper.h"
#include "core/systemd_units.h"
#include "core/tracy.h"
#include "design_tokens.h"
#include "i18n/strings.h"
#include "input/agent_focus.h"
#include "input/assist_keyboard.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/input_capture.h"
#include "input/key_dispatch.h"
#include "input/large_text_reader.h"
#include "input/orientation_watch.h"
#include "input/screen_reader.h"
#include "input/seat.h"
#include "layer/layer_shell_permissions.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "output/display_layouts.h"
#include "output/output.h"
#include "output/output_configurator.h"
#include "output/stall_probe.h"
#include "overview/overview.h"
#include "overview/snap_assist.h"
#include "overview/snap_flyout.h"
#include "protocols/async_file_writer.h"
#include "protocols/file_text.h"
#include "protocols/glass_material.h"
#include "protocols/ipc_channel.h"
#include "protocols/window_list.h"
#include "protocols/xdg_dirs.h"
#include "provider/provider.h"
#include "qos/controller.h"
#include "qos/screen_activity_recorder.h"
#include "scene/effect_registry.h"
#include "scene/text_buffer.h"
#include "scene/update_batch.h"
#include "seat/desktop_settings_manager.h"
#include "seat/focus.h"
#include "seat/focus_grab.h"
#include "seat/global_shortcut_service.h"
#include "seat/keybinds.h"
#include "seat/keyboard.h"
#include "seat/keyboard_leds.h"
#include "seat/keyboards.h"
#include "seat/system_keymap.h"
#include "core/agent_session.h"
#include "server/allocator.h"
#include "server/app_menu.h"
#include "server/apps_bus.h"
#include "server/backend_manager.h"
#include "server/desktop_output_manager.h"
#include "server/event_pacer.h"
#include "server/server_events_internal.h"
#include "server/shm_residency_barrier.h"
#include "server/sleep_watch.h"
#include "server/socket_recovery.h"
#include "server/syncobj_acquire_barrier.h"
#include "server/syncobj_superseded_release.h"
#include "server/syncobj_unmap_release.h"
#include "server/toplevel_thumbnail.h"
#include "server/xdg_session.h"
#include "settings/config_diag.h"
#include "shell_link/client_trust.h"
#include "shell_link/clipboard_gate.h"
#include "shell_link/color_manager.h"
#include "shell_link/desktop_shell.h"
#include "shell_link/still_capture.h"
#include "surface/background_effect.h"
#include "surface/commit_timing.h"
#include "surface/dsk_surface.h"
#include "surface/fifo.h"
#include "util/main_loop_worker.h"
#include "util/private_state_file.h"
#include "util/surface_client.h"
#include "view/game_identity.h"
#include "view/close_snapshots.h"
#include "view/popup.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

extern "C" {
#include <andromedafx/render/effect.h>
}

#include <algorithm>
#include <initializer_list>
#include <format>
#include <array>
#include <cerrno>
#include <chrono>
#include <charconv>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <filesystem>
#include <memory>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/prctl.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#include <nlohmann/json.hpp>

namespace andromeda {

  namespace {
    void warmChromeText(std::span<const std::unique_ptr<Output>> outputs) {
      const double ui = config().appearance.uiScale;
      std::vector<double> scales;
      for (const auto& output : outputs) {
        scales.push_back(rasterScale(output->wlr()) * ui);
      }
      warmTextRendering(scales.empty() ? std::vector{ui} : std::move(scales));
    }

    // The executable a command line starts (skipping VAR=value and env), escaped for a unit name part:
    // app-andromeda-<it>-<n>.scope follows systemd.io/DESKTOP_ENVIRONMENTS, so the shell can name a windowless app.
    std::string scopeAppPart(std::string_view command) {
      std::size_t at = 0;
      while (at < command.size()) {
        at = command.find_first_not_of(" \t", at);
        if (at == std::string_view::npos) {
          return {};
        }
        const std::size_t end = std::min(command.find_first_of(" \t", at), command.size());
        std::string_view word = command.substr(at, end - at);
        at = end;
        if (word == "env" || word.find('=') != std::string_view::npos) {
          continue;
        }
        if (const std::size_t slash = word.rfind('/'); slash != std::string_view::npos) {
          word.remove_prefix(slash + 1);
        }
        std::string out;
        for (const char c : word) {
          const auto u = static_cast<unsigned char>(c);
          if (std::isalnum(u) != 0 || c == '_' || (c == '.' && !out.empty())) {
            out += c;
          } else {
            out += std::format("\\x{:02x}", u);
          }
        }
        return out;
      }
      return {};
    }

    constexpr Logger kLog("server");
    // Long enough for a resumed GPU and panel to show one frame; an output still silent then is stuck.
    constexpr int kResumeCheckMs = 5000;
    // A frame callback of a shown surface is answered within one refresh; one waiting this long is lost.
    constexpr int64_t kLockFrameStaleNs = 1'000'000'000;
    constexpr size_t kWaylandClientBufferSize = 1024 * 1024;
    // Security-context clients only receive reviewed, ordinary application
    // protocols. New globals stay unavailable until they are classified here.
    // [[security_context_rule]] widens the set for matching clients.
    // zwlr_layer_shell_v1 is listed because each app asks the user before its first layer surface maps.
    constexpr std::array<std::string_view, 42> kAllowedSecurityContextGlobals{
        "wl_shm",
        "zwlr_layer_shell_v1",
        "wl_drm",
        "zwp_linux_dmabuf_v1",
        "wp_linux_drm_syncobj_manager_v1",
        "wl_compositor",
        "wl_subcompositor",
        "wl_data_device_manager",
        "zwp_primary_selection_device_manager_v1",
        "wp_viewporter",
        "wp_fractional_scale_manager_v1",
        "wp_presentation",
        "wp_tearing_control_manager_v1",
        "wp_content_type_manager_v1",
        "wp_single_pixel_buffer_manager_v1",
        "wp_alpha_modifier_v1",
        "wp_fifo_manager_v1",
        // Menu addresses only (the macOS-layout top bar reads the menus over D-Bus).
        "org_kde_kwin_appmenu_manager",
        "gtk_shell1",
        "wp_commit_timing_manager_v1",
        "wl_output",
        "wp_color_manager_v1",
        "wp_color_representation_manager_v1",
        "xdg_wm_base",
        "xdg_toplevel_tag_manager_v1",
        "xdg_toplevel_icon_manager_v1",
        "xdg_system_bell_v1",
        "xdg_toplevel_drag_manager_v1",
        "zxdg_exporter_v2",
        "xdg_wm_dialog_v1",
        "zxdg_decoration_manager_v1",
        "org_kde_kwin_server_decoration_manager",
        "zwp_relative_pointer_manager_v1",
        "zwp_pointer_constraints_v1",
        "zwp_pointer_gestures_v1",
        "zwp_tablet_manager_v2",
        "zwp_idle_inhibit_manager_v1",
        "zwp_keyboard_shortcuts_inhibit_manager_v1",
        "xdg_activation_v1",
        "wl_seat",
        "wp_cursor_shape_manager_v1",
        "zwp_text_input_manager_v3",
    };

    bool isAllowedSecurityContextGlobal(std::string_view interface) {
      return std::ranges::find(kAllowedSecurityContextGlobals, interface) != kAllowedSecurityContextGlobals.end();
    }

    // An Android app's screen opened by another app sits on that app's window, as in one Android task. Importing takes
    // the other window's random handle, which only its own app can give away.
    bool androidRuntimeGlobal(const wlr_security_context_v1_state& context, std::string_view interface) {
      return interface == "zxdg_importer_v2" && context.sandbox_engine != nullptr
          && std::string_view(context.sandbox_engine) == "Droiduin";
    }

    struct ClientGlobalPolicy {
      wl_listener destroy{};
      bool advertiseDecorationManagers = true;
      bool advertisePrimarySelection = true;
      // Resolved on first use: security-context metadata is attached after the client-created signal.
      std::optional<std::vector<std::string>> securityContextGlobals;
      // Resolved on first use, then fixed for the connection: a restarted client connects again.
      std::optional<Grant> grant;
      // Resolved on first use, then fixed for the connection: the app id of the client's systemd unit, empty when
      // unknown (rule CB1 in client_trust.h). A walk that raced a process exit leaves it unset for the next ask.
      std::optional<std::string> appGroup;
    };

    // The process behind the client's socket, from SO_PEERPIDFD.
    std::optional<ipc::Peer> clientPeer(const wl_client* client) {
      const int fd = fcntl(wl_client_get_fd(const_cast<wl_client*>(client)), F_DUPFD_CLOEXEC, 0);
      if (fd < 0) {
        return std::nullopt;
      }
      return ipc::checkPeer(ipc::Fd(fd));
    }

    // A /proc read of the peer counts only while its pidfd still names a live process: a pid reused after the read
    // would name another process.
    bool processRunning(const ipc::Fd& pidfd) {
      return syscall(SYS_pidfd_send_signal, pidfd.get(), 0, nullptr, 0) == 0;
    }

    // No pidfd, no identity.
    std::string clientBinary(const wl_client* client) {
      const std::optional<ipc::Peer> peer = clientPeer(client);
      return peer ? peerBinary(*peer) : std::string{};
    }

    std::string readProcFile(pid_t pid, std::string_view name) {
      return file_text::readFile(std::format("/proc/{}/{}", pid, name));
    }

    // A program in a terminal tab sits a few processes under the terminal; the bound only stops a runaway walk.
    constexpr int kAppGroupAncestors = 16;

    // The app id of the client's systemd unit (/proc/<pid>/cgroup), read like clientBinary. When that unit names no
    // app, the unit of the first ancestor outside it decides, and no unit further up: kitty starts each tab in a scope
    // of its own (kitty-<pid>-<n>.scope) under its own process, so a program in the tab belongs to the terminal's app,
    // while a scope or service started by anything else (the user manager for a service) stays without one.
    // Empty when unknown; no value when a process of the walk exits during it, so the caller asks again.
    std::optional<std::string> clientAppGroup(const wl_client* client) {
      std::optional<ipc::Peer> peer = clientPeer(client);
      if (!peer) {
        return std::string{};
      }
      pid_t pid = peer->pid;
      ipc::Fd pidfd = std::move(peer->pidfd);
      std::string clientUnit;
      for (int depth = 0; depth <= kAppGroupAncestors; ++depth) {
        const std::string cgroup = readProcFile(pid, "cgroup");
        const std::string status = readProcFile(pid, "status");
        if (!processRunning(pidfd)) {
          return std::nullopt;
        }
        std::string unit = systemdUnitFromCgroup(cgroup);
        if (depth == 0) {
          if (std::string appId = appIdFromSystemdUnit(unit); !appId.empty()) {
            return appId;
          }
          clientUnit = std::move(unit);
        } else if (unit != clientUnit) {
          return appIdFromSystemdUnit(unit);
        }
        const pid_t parent = parentPidFromStatus(status);
        if (parent <= 1) {
          return std::string{};
        }
        ipc::Fd parentPidfd(static_cast<int>(syscall(SYS_pidfd_open, parent, 0)));
        // The pidfd names the parent only if the process still has that parent after the open: a parent that exited
        // first leaves it to a subreaper, and its pid may already name a new process.
        if (!parentPidfd || parentPidFromStatus(readProcFile(pid, "status")) != parent || !processRunning(pidfd)) {
          return std::nullopt;
        }
        pid = parent;
        pidfd = std::move(parentPidfd);
      }
      return std::string{};
    }

    Grant clientGrant(Server& server, const wl_client* client, ClientGlobalPolicy& policy) {
      if (!policy.grant) {
        const std::string exe = clientBinary(client);
        auto* capture = server.inputCapture();
        const std::vector<std::string> userBinaries =
            capture != nullptr ? capture->permissionStore().binaries() : std::vector<std::string>{};
        policy.grant = grantFor(
            {.exe = exe, .greeterMode = greeterMode(), .userBinaries = userBinaries, .testBinaries = testBinaries()}
        );
      }
      return *policy.grant;
    }

    void onClientGlobalPolicyDestroy(wl_listener* listener, void* /*data*/) {
      ClientGlobalPolicy* policy;
      policy = wl_container_of(listener, policy, destroy);
      wl_list_remove(&policy->destroy.link);
      delete policy;
    }

    ClientGlobalPolicy* attachClientGlobalPolicy(wl_client* client) {
      auto* policy = new ClientGlobalPolicy{};
      policy->advertiseDecorationManagers = config().appearance.preferNoCsd;
      policy->advertisePrimarySelection = config().input.middleClickPaste;
      policy->destroy.notify = onClientGlobalPolicyDestroy;
      wl_client_add_destroy_listener(client, &policy->destroy);
      return policy;
    }

    ClientGlobalPolicy* clientGlobalPolicy(const wl_client* client) {
      wl_listener* listener =
          wl_client_get_destroy_listener(const_cast<wl_client*>(client), onClientGlobalPolicyDestroy);
      if (listener == nullptr) {
        return attachClientGlobalPolicy(const_cast<wl_client*>(client));
      }
      ClientGlobalPolicy* policy;
      policy = wl_container_of(listener, policy, destroy);
      return policy;
    }

    std::string appGroupOf(wl_client* client) {
      ClientGlobalPolicy* policy = clientGlobalPolicy(client);
      if (!policy->appGroup) {
        policy->appGroup = clientAppGroup(client);
      }
      return policy->appGroup.value_or(std::string{});
    }

    // The data-control filter of both managers: rule CB1 in client_trust.h, asked on every selection, receive and set.
    bool dataControlFilter(wl_client* client, void* data) {
      auto* server = static_cast<Server*>(data);
      const wlr_seat_client* focused = server->seat()->wlr()->keyboard_state.focused_client;
      const std::string group = appGroupOf(client);
      const std::string focusedGroup = focused != nullptr ? appGroupOf(focused->client) : std::string{};
      return dataControlAllowed(clientGrant(*server, client, *clientGlobalPolicy(client)), group, focusedGroup);
    }

    // A copy that the filter refused: the shell asks the user about it.
    template <void (*End)(wl_resource*, wl_resource*, bool)>
    bool dataControlRefused(wl_resource* device, wl_resource* source, void* data) {
      DesktopShell* shell = static_cast<Server*>(data)->desktopShell();
      return shell != nullptr
          && shell->clipboardGate().refused(appGroupOf(wl_resource_get_client(source)), End, device, source);
    }

    bool denyAllDataControl(wl_client* /*client*/, void* /*data*/) { return false; }

    void onClientCreated(wl_listener* /*listener*/, void* data) {
      attachClientGlobalPolicy(static_cast<wl_client*>(data));
    }

    bool filterGlobal(const wl_client* client, const wl_global* global, void* data) {
      auto* server = static_cast<Server*>(data);
      const wl_interface* interface = wl_global_get_interface(global);
      if (interface == nullptr) {
        return true;
      }
      const std::string_view interfaceName(interface->name);
      // A global filter is consulted both when a global is advertised and when
      // it is bound, so each client's decisions must remain stable for its
      // entire connection.
      ClientGlobalPolicy* policy = clientGlobalPolicy(client);
      if (dataControlGlobal(interfaceName)) {
        // Shown to every client; dataControlFilter decides each request. A sandboxed client and the greeter session
        // never get it.
        return server->clientSecurityContext(client) == nullptr && !greeterMode();
      }
      if (privilegedGlobal(interfaceName)) {
        return server->clientSecurityContext(client) == nullptr && grantAllows(clientGrant(*server, client, *policy), interfaceName);
      }
      if (const wlr_security_context_v1_state* context = server->clientSecurityContext(client);
          context != nullptr
          && !isAllowedSecurityContextGlobal(interfaceName)
          && !androidRuntimeGlobal(*context, interfaceName)) {
        // Nested contexts stay blocked unconditionally: per-app grants are only
        // trustworthy while labels originate from unrestricted clients.
        if (interfaceName == "wp_security_context_manager_v1") {
          return false;
        }
        if (!policy->securityContextGlobals) {
          policy->securityContextGlobals =
              securityContextRuleGlobals(config(), context->sandbox_engine, context->app_id);
        }
        if (std::ranges::find(*policy->securityContextGlobals, interfaceName)
            == policy->securityContextGlobals->end()) {
          return false;
        }
      }
      if (interfaceName == "zwp_primary_selection_device_manager_v1") {
        return policy->advertisePrimarySelection;
      }
      if (interfaceName == "zxdg_decoration_manager_v1" || interfaceName == "org_kde_kwin_server_decoration_manager") {
        return policy->advertiseDecorationManagers;
      }
      if (interfaceName == "zxdg_output_manager_v1" && server->xwayland() != nullptr) {
        return server->xwayland()->advertiseOutputManager(client, global);
      }
      return true;
    }

    std::string shellQuote(std::string_view value) {
      std::string quoted("'");
      for (const char character : value) {
        if (character == '\'') {
          quoted += "'\\''";
        } else {
          quoted += character;
        }
      }
      quoted += '\'';
      return quoted;
    }

    void applyConfiguredEnvironment() {
      for (const auto& [name, value] : config().environment.variables) {
        if (setenv(name.c_str(), value.c_str(), 1) != 0) {
          kLog.warn("failed to export environment variable {}", name);
        }
      }
    }

    // Whether the bus is a login session's whose runtime directory is not ours: a compositor with a private runtime
    // directory (a test) that inherited the bus, whose session has a compositor of its own.
    bool busOfAnotherSession() {
      constexpr std::string_view kSessionBus = "unix:path=/run/user/";
      const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
      return bus != nullptr
          && std::string_view(bus).starts_with(kSessionBus)
          && !std::string_view(bus).starts_with("unix:path=" + xdg::runtimeDir() + "/");
    }

    std::string sessionEnvironmentCommand(bool managedReadiness) {
      std::string configuredAssignments;
      for (const auto& [name, value] : config().environment.variables) {
        configuredAssignments += ' ';
        configuredAssignments += shellQuote(name + "=" + value);
      }

      const std::string publishConfigured =
          configuredAssignments.empty() ? "" : " && systemctl --user set-environment" + configuredAssignments;
      std::string command =
          "variables='WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP XDG_SESSION_TYPE "
          "XCURSOR_THEME XCURSOR_SIZE ANDROMEDA_SOCKET QT_WAYLAND_RECONNECT GTK_USE_PORTAL QT_QPA_PLATFORMTHEME'; "
          "systemd_ready=false; "
          "if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then "
          "if systemctl --user import-environment $variables";
      command += publishConfigured;
      command += "; then systemd_ready=true; else "
                 "echo 'andromeda: failed to publish the session environment' >&2; exit 1; fi; fi; "
                 // This script runs before the event loop does. Without a bus address, libdbus autolaunches over
                 // X11, and DISPLAY names an Xwayland that only that loop can start. Use the
                 // user bus socket when the address is unset, and skip the update when there is no bus at all.
                 "if [ -z \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] && [ -S \"${XDG_RUNTIME_DIR:-}/bus\" ]; then "
                 "export DBUS_SESSION_BUS_ADDRESS=\"unix:path=$XDG_RUNTIME_DIR/bus\"; fi; "
                 "if [ -n \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] "
                 "&& command -v dbus-update-activation-environment >/dev/null 2>&1; then "
                 "dbus-update-activation-environment $variables || { "
                 "echo 'andromeda: failed to update the D-Bus activation environment' >&2; exit 1; }; fi; ";
      // Enqueue the shell before READY, but never wait for it: its Wayland round trip needs our event loop.
      // A repeated StartUnit for the same unit coalesces in the user manager. Retry a failed submission
      // once; after that, an explicit managed startup failure enters the compositor's normal supervisor.
      command += "if $systemd_ready; then "
                 "if ! systemctl --user start --no-block andromeda-shell.service; then "
                 "echo 'andromeda: shell start submission failed; retrying once' >&2; "
                 "if ! systemctl --user start --no-block andromeda-shell.service; then "
                 "echo 'andromeda: failed to queue andromeda-shell.service' >&2; ";
      command += managedReadiness ? "exit 1; " : "";
      command += "fi; fi; "
                 "systemctl --user start --no-block andromeda-lock.service || "
                 "echo 'andromeda: failed to queue andromeda-lock.service' >&2; fi; ";
      if (managedReadiness) {
        command += "$systemd_ready";
      } else {
        command += "if $systemd_ready; then systemctl --user start --no-block andromeda-session.target; fi";
      }
      return command;
    }

    // A holder takes down only its own page: hiding another holder's page would answer that request as dismissed.
    void hidePage(QuitConfirm* panel, std::initializer_list<QuitConfirm::Kind> kinds) {
      if (panel != nullptr && panel->visible() && std::ranges::find(kinds, panel->kind()) != kinds.end()) {
        panel->hide();
      }
    }

  } // namespace

  void Server::applyScreenCastConsent(ScreenCastConsentEvent event) {
    m_screenCastConsent = nextScreenCastConsent(m_screenCastConsent, event);
    if (m_screenCastConsent != ScreenCastConsent::Asking) {
      m_pendingScreenCastCommand.reset();
    }
  }

  void Server::publishScreenCastCommand(ScreenCastCommand command) {
    m_screenCastCommand.kind = command.kind;
    m_screenCastCommand.value = std::move(command.value);
    ++m_screenCastCommand.serial;
    m_frontDoor->notify(FrontDoor::Notice::ScreenCast);
  }

  void Server::setScreenCastActive(bool active) {
    if ((m_screenCastConsent != ScreenCastConsent::NoShare) == active) {
      return;
    }
    applyScreenCastConsent(active ? ScreenCastConsentEvent::ShareStarted : ScreenCastConsentEvent::ShareEnded);
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::ScreenCastDynamic});
  }

  void Server::clearScreenCastTarget() {
    if (m_quitConfirm != nullptr
        && m_quitConfirm->visible()
        && m_quitConfirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
      dismissConfirmation();
    }
    publishScreenCastCommand({.kind = ScreenCastCommandKind::Clear, .value = {}});
  }

  bool Server::requestScreenCastCommand(ScreenCastCommandKind kind, std::string value, std::string* error) {
    if (m_screenCastConsent == ScreenCastConsent::NoShare) {
      if (error != nullptr) {
        *error = "no active screencast";
      }
      return false;
    }

    ScreenCastCommand requested{.kind = kind, .value = std::move(value)};
    if (config().screenCast.disableDynamicConfirmation || m_screenCastConsent == ScreenCastConsent::Confirmed) {
      if (m_quitConfirm != nullptr
          && m_quitConfirm->visible()
          && m_quitConfirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
        dismissConfirmation();
      }
      publishScreenCastCommand(std::move(requested));
      return true;
    }

    if (m_quitConfirm == nullptr || sessionLocked()) {
      if (error != nullptr) {
        *error = "screencast target change confirmation is unavailable";
      }
      return false;
    }
    if (m_quitConfirm->visible() && m_quitConfirm->kind() != QuitConfirm::Kind::ScreenCastDynamic) {
      if (error != nullptr) {
        *error = "another confirmation is active";
      }
      return false;
    }

    // A request asks; it never confirms. Repeated while the warning shows, it only replaces the command the warning
    // asks about, so a client that can send actions cannot answer the panel for the user.
    applyScreenCastConsent(ScreenCastConsentEvent::Request);
    m_pendingScreenCastCommand = std::move(requested);
    if (!m_quitConfirm->visible()) {
      m_quitConfirm->show(QuitConfirm::Kind::ScreenCastDynamic);
    }
    return true;
  }

  bool Server::setScreenCastOutput(const Output& output, std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::SetOutput, output.wlr()->name, error);
  }

  bool Server::setScreenCastWindow(const View& view, std::string* error) {
    const char* identifier = view.extForeignIdentifier();
    if (identifier == nullptr) {
      if (error != nullptr) {
        *error = "window has no capture identifier";
      }
      return false;
    }
    return requestScreenCastCommand(ScreenCastCommandKind::SetWindow, identifier, error);
  }

  bool Server::followScreenCastWindow(std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::FollowWindow, {}, error);
  }

  bool Server::followScreenCastOutput(std::string* error) {
    return requestScreenCastCommand(ScreenCastCommandKind::FollowOutput, {}, error);
  }

  void Server::confirmScreenCastDynamic() {
    if (m_screenCastConsent != ScreenCastConsent::Asking || !m_pendingScreenCastCommand) {
      dismissConfirmation();
      return;
    }
    ScreenCastCommand requested = std::move(*m_pendingScreenCastCommand);
    applyScreenCastConsent(ScreenCastConsentEvent::Confirm);
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::ScreenCastDynamic});
    publishScreenCastCommand(std::move(requested));
  }

  void Server::dismissConfirmation() {
    const auto consent = std::exchange(m_consent, {});
    if (const auto* capture = std::get_if<ConsentCapture>(&consent); capture != nullptr && m_inputCapture != nullptr) {
      m_inputCapture->authorizeSession(capture->id, false);
    }
    if (const auto* input = std::get_if<ConsentInput>(&consent)) {
      kLog.info("input permission denied id={} app='{}'", input->id, input->name);
      if (m_eisInput != nullptr) {
        m_eisInput->authorizeClient(input->id, false);
      }
    }
    if (m_quitConfirm != nullptr
        && m_quitConfirm->visible()
        && m_quitConfirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
      applyScreenCastConsent(ScreenCastConsentEvent::Dismiss);
    }
    resolveLayerShellAccess(false);
    if (m_quitConfirm != nullptr) {
      m_quitConfirm->hide();
    }
  }

  void Server::promptLayerShellAccess() {
    if (m_sessionState.stopping()
        || m_pendingLayerShellApp
        || sessionLocked()
        || m_quitConfirm == nullptr
        || m_quitConfirm->visible()) {
      return;
    }
    const auto waiting =
        std::ranges::find_if(layerSurfaces(), [](const auto& layer) { return layer->awaitingAccess(); });
    if (waiting == layerSurfaces().end()) {
      return;
    }
    m_pendingLayerShellApp = (*waiting)->sandboxApp();
    const std::string_view app = *m_pendingLayerShellApp;
    std::string displayName;
    for (const unsigned char character : app.substr(app.find('/') + 1)) {
      displayName += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    kLog.info("layer-shell access requested app='{}'", app);
    m_quitConfirm->showLayerShell(displayName);
  }

  void Server::resolveLayerShellAccess(bool allow) {
    if (!m_pendingLayerShellApp) {
      return;
    }
    const std::string app = *std::exchange(m_pendingLayerShellApp, std::nullopt);
    (allow ? m_allowedLayerShellApps : m_deniedLayerShellApps).insert(app);
    kLog.info("layer-shell access {} app='{}'", allow ? "granted" : "denied", app);
    std::vector<LayerSurface*> waiting;
    for (const auto& layer : layerSurfaces()) {
      if (layer->awaitingAccess() && layer->sandboxApp() == app) {
        waiting.push_back(layer.get());
      }
    }
    for (LayerSurface* layer : waiting) {
      if (allow) {
        layer->grantAccess();
      } else {
        // Sends closed; the client stays connected.
        wlr_layer_surface_v1_destroy(layer->layerSurface());
      }
    }
  }

  void Server::confirmLayerShellAccess(bool remember) {
    if (sessionLocked()) {
      dismissConfirmation();
      return;
    }
    // Access is granted now; only the remembering waits for the save.
    if (remember && m_pendingLayerShellApp) {
      m_layerShellPermissions->remember(*m_pendingLayerShellApp, [app = *m_pendingLayerShellApp](bool saved) {
        if (!saved) {
          kLog.warn("layer-shell access for app='{}' is not remembered: state write failed", app);
        }
      });
    }
    resolveLayerShellAccess(true);
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::LayerShell});
  }

  void Server::revokeLayerShellAccess(std::string_view app, std::function<void(bool revoked)> done) {
    const bool all = app == "all";
    // The app loses access at once; only the reply waits for the save. A revoke also forgets a session deny, so the
    // app asks again.
    const std::string key(app);
    const bool session = all || m_allowedLayerShellApps.erase(key) + m_deniedLayerShellApps.erase(key) > 0;
    if (all) {
      m_allowedLayerShellApps.clear();
      m_deniedLayerShellApps.clear();
    }
    std::vector<wlr_layer_surface_v1*> closing;
    for (const auto& layer : layerSurfaces()) {
      if (!layer->sandboxApp().empty() && !layer->awaitingAccess() && (all || layer->sandboxApp() == app)) {
        closing.push_back(layer->layerSurface());
      }
    }
    for (wlr_layer_surface_v1* surface : closing) {
      wlr_layer_surface_v1_destroy(surface);
    }
    // A failed save may leave the app remembered on file, whatever this session allowed.
    m_layerShellPermissions->revoke(
        app, [app = std::string(app), session, done = std::move(done)](std::optional<bool> removed) {
          const bool revoked = removed.has_value() && (*removed || session);
          if (revoked) {
            kLog.info("layer-shell access revoked app='{}'", app);
          }
          done(revoked);
        }
    );
  }

  void Server::layerShellRequestGone(const std::string& app) {
    if (m_pendingLayerShellApp != app || std::ranges::any_of(layerSurfaces(), [&](const auto& layer) {
          return layer->awaitingAccess() && layer->sandboxApp() == app;
        })) {
      return;
    }
    m_pendingLayerShellApp.reset();
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::LayerShell});
  }

  void Server::requestInputEmulation(uint64_t id, std::string_view name) {
    // Each connection asks: the name comes from the X11 client's command line, which any X11 client can choose.
    const std::string application(name);
    if (application.empty()
        || application.size() > 256
        || sessionLocked()
        || m_quitConfirm == nullptr
        || m_quitConfirm->visible()) {
      m_eisInput->authorizeClient(id, false);
      return;
    }
    m_consent = ConsentInput{.id = id, .name = application};
    std::string displayName;
    for (const unsigned char character : application) {
      displayName += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    kLog.info("input permission requested id={} app='{}'", id, displayName);
    m_quitConfirm->showInputEmulation(displayName);
  }

  void Server::confirmInputEmulation() {
    const auto* pending = std::get_if<ConsentInput>(&m_consent);
    if (pending == nullptr || m_eisInput == nullptr || sessionLocked()) {
      dismissConfirmation();
      return;
    }
    const ConsentInput input = *pending;
    m_consent = {};
    kLog.info("input permission granted id={} app='{}'", input.id, input.name);
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::InputEmulation});
    m_eisInput->authorizeClient(input.id, true);
  }

  void Server::cancelInputEmulation(uint64_t id) {
    if (const auto* input = std::get_if<ConsentInput>(&m_consent); input == nullptr || input->id != id) {
      return;
    }
    m_consent = {};
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::InputEmulation});
  }

  nlohmann::json Server::runAction(std::string_view action) { return m_frontDoor->runMessage(action); }

  bool Server::hasActionHandler(KeybindAction action) const { return m_frontDoor->hasAction(action); }

  bool Server::runActionHandler(const Keybind& bind, std::string* error) { return m_frontDoor->runAction(bind, error); }

  bool Server::sessionActive() const { return m_device.session() == nullptr || m_device.session()->active; }

  void Server::confirmationHidden(bool globalShortcuts) {
    if (m_sessionState.stopping()) {
      return;
    }
    // A warning hidden by anything but its own confirm (a lock, another owner of the panel) leaves nothing asking.
    if (m_quitConfirm != nullptr && m_quitConfirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
      applyScreenCastConsent(ScreenCastConsentEvent::Dismiss);
    }
    if (m_globalShortcutService != nullptr) {
      if (globalShortcuts) {
        m_globalShortcutService->denyApproval();
      }
      // Deferred: a lock hides the panel before it sets the lock state.
      m_globalShortcutService->scheduleRefresh();
    }
    promptLayerShellAccess();
  }

  void Server::requestInputCapture(
      uint64_t id, std::string_view name, uint32_t persistMode, uint32_t capabilities, InputPermissionKind kind
  ) {
    if (m_sessionState.stopping()
        || m_sessionLock != nullptr
        || sessionLocked()
        || (m_device.session() != nullptr && !m_device.session()->active)
        || name.size() > 256
        || m_quitConfirm == nullptr
        || m_quitConfirm->visible()
        || (m_inputCapture != nullptr && m_inputCapture->active())) {
      m_inputCapture->authorizeSession(id, false);
      return;
    }
    m_consent = ConsentCapture{.id = id};
    std::string label;
    for (const unsigned char character : name) {
      label += character >= 32 && character < 127 ? static_cast<char>(character) : '?';
    }
    if (label.empty()) {
      label = "Unknown application";
    }
    if (kind == InputPermissionKind::Emulate) {
      m_quitConfirm->showRemoteInput(label, persistMode, (capabilities & 4U) != 0);
    } else {
      m_quitConfirm->showInputCapture(label, persistMode);
    }
    if (!m_quitConfirm->visible()) {
      dismissConfirmation();
    }
  }

  void Server::confirmInputCapture(bool remember) {
    const auto* pending = std::get_if<ConsentCapture>(&m_consent);
    if (pending == nullptr
        || m_inputCapture == nullptr
        || m_sessionLock != nullptr
        || sessionLocked()
        || (m_device.session() != nullptr && !m_device.session()->active)
        || (remember && (m_quitConfirm == nullptr || !m_quitConfirm->canRemember()))) {
      dismissConfirmation();
      return;
    }
    const uint64_t id = pending->id;
    m_consent = {};
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::InputCapture, QuitConfirm::Kind::RemoteInput});
    m_inputCapture->authorizeSession(id, true, remember);
  }

  void Server::cancelInputCapture(uint64_t id) {
    if (const auto* capture = std::get_if<ConsentCapture>(&m_consent); capture == nullptr || capture->id != id) {
      return;
    }
    m_consent = {};
    hidePage(m_quitConfirm.get(), {QuitConfirm::Kind::InputCapture, QuitConfirm::Kind::RemoteInput});
  }

  void Server::inputCaptureStateChanged(bool active) {
    if (m_sessionState.stopping()) {
      return;
    }
    const uint32_t capabilities = active ? m_inputCapture->capabilities() : m_inputCaptureCapabilities;
    m_inputCaptureCapabilities = active ? capabilities : 0;
    m_keybinds->cancelModifierTap();
    if (m_hoverClicker != nullptr) {
      m_hoverClicker->hold(HoverHold::Capture, active && (capabilities & 2U) != 0);
    }
    // The keys and the pointer go elsewhere.
    if (active && m_largeText != nullptr) {
      m_largeText->reset();
    }
    if (active && m_globalShortcutService != nullptr) {
      m_globalShortcutService->suspend();
    }
    if ((capabilities & 1U) != 0) {
      for (const auto& keyboard : m_keyboards->all()) {
        m_keyDispatch->prepareInputCapture(*keyboard, !active);
      }
      if (active) {
        m_keyboards->clearFocus();
        m_seat->notifyPointerModifiers(true);
      } else if (!sessionLocked()) {
        refocus();
        if (m_eisInput != nullptr) {
          if (wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat->wlr()); keyboard != nullptr) {
            m_eisInput->updateModifiers(keyboard->modifiers);
          }
        }
      }
    }
    if ((capabilities & 2U) != 0 && m_cursor != nullptr) {
      m_cursor->setInputCaptured(active);
    }
  }

  void Server::otherInputUsed() {
    m_keybinds->cancelModifierTap();
    if (m_assistKeyboard != nullptr) {
      m_assistKeyboard->interrupt();
    }
    if (m_largeText != nullptr) {
      m_largeText->otherInput();
    }
  }

  bool Server::physicalInputDevice(const wlr_input_device* device) const {
    return device != nullptr
        && (m_eisInput == nullptr || !m_eisInput->ownsDevice(device))
        && std::ranges::none_of(m_virtualPointers, [device](const auto& pointer) {
             return &pointer->vpointer->pointer.base == device;
           });
  }

  void Server::onSessionActive(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_sessionActive);
    if (!self->m_device.session()->active && self->m_sessionExit == SessionExit::Handoff) {
      kLog.info("the greeter took the display; ending the session");
      self->startSessionShutdown();
    }
    if (self->m_device.session()->active) {
      // A frame that failed while the session was inactive armed no retry (armFrameRetry): draw again now.
      self->markDirty(Dirty::None);
      self->lidSessionResumed();
      self->scheduleTabletUse();
      // After a sleep the session is active again before logind ends the sleep: a freeze between the two must show.
      requestLogSync();
      self->reopenSecondaryCards();
      self->checkFirstFrames();
    }
    // The orientation sensor belongs to the session in front.
    self->scheduleLidHoldReconcile();
    if (self->m_globalShortcutService != nullptr) {
      if (self->m_device.session()->active) {
        self->m_globalShortcutService->scheduleRefresh();
      } else {
        self->m_globalShortcutService->suspend();
      }
    }
    if (!self->m_device.session()->active) {
      // Before the forget below, so the releases it sends are still matched to their consumed presses.
      if (self->m_assistKeyboard != nullptr) {
        self->m_assistKeyboard->reset();
      }
      if (self->m_hoverClicker != nullptr) {
        self->m_hoverClicker->reset();
      }
      if (self->m_largeText != nullptr) {
        self->m_largeText->reset();
      }
      if (self->m_inputMethodRelay != nullptr) {
        self->m_inputMethodRelay->endDictation();
      }
      self->keyboards().forgetConsumedKeycodes();
      if (self->m_inputCapture != nullptr) {
        self->m_inputCapture->suspend();
      }
      if (std::holds_alternative<ConsentCapture>(self->m_consent)) {
        self->dismissConfirmation();
      }
    }
    if (self->m_inputCapture != nullptr) {
      self->m_inputCapture->refreshBlocked();
    }
  }

  void Server::stopFollowingScreenCast() {
    if (m_quitConfirm != nullptr
        && m_quitConfirm->visible()
        && m_quitConfirm->kind() == QuitConfirm::Kind::ScreenCastDynamic) {
      dismissConfirmation();
    }
    m_screenCastCommand.kind = ScreenCastCommandKind::FollowStop;
    m_screenCastCommand.value.clear();
    ++m_screenCastCommand.serial;
    m_frontDoor->notify(FrontDoor::Notice::ScreenCast);
  }

  void Server::syncCaptureExclusion(wlr_surface* changed) {
    if (m_protocols.dskSurfaces == nullptr) {
      return;
    }
    // A mark covers the whole surface a subsurface belongs to, and lands on the trees that draw it.
    const auto mark = [this](wlr_surface* surface) {
      wlr_surface* root = wlr_surface_get_root_surface(surface);
      const bool on = m_protocols.dskSurfaces->captureExcludedTree(root);
      const auto set = [on](wlr_scene_tree* tree) {
        if (tree != nullptr) {
          wlr_scene_node_set_capture_excluded(&tree->node, on);
        }
      };
      if (wlr_xdg_popup_try_from_wlr_surface(root) != nullptr) {
        set(Popup::treeOf(root));
        if (View* view = View::fromSurface(root)) {
          view->refreshCaptureHidden();
        }
      } else if (const LayerSurface* layer = LayerSurface::fromSurface(root)) {
        set(layer->scene() != nullptr ? layer->scene()->tree : nullptr);
        set(layer->popupTree());
      } else if (View* view = View::fromSurface(root)) {
        view->setCaptureExcluded(on);
      }
    };
    if (changed != nullptr) {
      mark(changed);
    }
    std::ranges::for_each(m_protocols.dskSurfaces->captureExcluded(), mark);
  }

  bool Server::isSessionShell(const wl_client* client) {
    if (!client || clientSecurityContext(client)) return false;
    // Binding dsk_shell_v1 alone does not suffice: the greeter and test tools can bind it too.
    return clientGrant(*this, client, *clientGlobalPolicy(client)) == Grant::Shell;
  }

  const wlr_security_context_v1_state* Server::clientSecurityContext(const wl_client* client) const {
    if (m_securityContextManager == nullptr) {
      return nullptr;
    }
    return wlr_security_context_manager_v1_lookup_client(m_securityContextManager, client);
  }

  ContentType Server::surfaceContentType(wlr_surface* surface) const {
    if (m_contentTypeManager == nullptr || surface == nullptr) {
      return ContentType::None;
    }
    switch (wlr_surface_get_content_type_v1(m_contentTypeManager, surface)) {
    case WP_CONTENT_TYPE_V1_TYPE_PHOTO:
      return ContentType::Photo;
    case WP_CONTENT_TYPE_V1_TYPE_VIDEO:
      return ContentType::Video;
    case WP_CONTENT_TYPE_V1_TYPE_GAME:
      return ContentType::Game;
    case WP_CONTENT_TYPE_V1_TYPE_NONE:
    default:
      return ContentType::None;
    }
  }

  Server::Server(FrontDoorFactory frontDoor)
      : m_frontDoor(frontDoor(*this)), m_nested(nestedSession()), m_focus(std::make_unique<FocusManager>(m_policy)),
        m_keybinds(std::make_unique<Keybinds>(m_policy)),
        m_keyDispatch(std::make_unique<KeyDispatch>(m_policy)), m_keyboards(std::make_unique<Keyboards>(m_policy)),
        m_animationLoop(std::make_unique<AnimationLoop>()),
        m_model{
            .device = m_device,
            .layers = m_layers,
            .screens = m_screens,
            .windows = m_windows,
            .layerSurfaces = m_layerSurfaces,
            .displaced = m_displaced,
            .session = m_sessionState,
            .animation = *m_animationLoop,
            .effects = m_effects,
            .effectSlots = m_effectSlots,
            .popupReturns = m_popupReturns,
            .protocols = m_protocols,
            .ports = m_ports,
        },
        m_policy{
            .model = m_model,
            .ports = m_ports,
            .parts =
                {
                    .agentFocus = m_agentFocus,
                    .assistKeyboard = m_assistKeyboard,
                    .colors = m_colorManager,
                    .cursor = m_cursor,
                    .desktopSettings = m_desktopSettingsManager,
                    .desktopShell = m_desktopShell,
                    .eisInput = m_eisInput,
                    .focusGrabs = m_focusGrabs,
                    .gestures = m_gestures,
                    .globalShortcuts = m_globalShortcutService,
                    .hoverClicker = m_hoverClicker,
                    .inputCapture = m_inputCapture,
                    .inputMethodRelay = m_inputMethodRelay,
                    .keyboardLift = m_keyboardLift,
                    .largeText = m_largeText,
                    .magnifier = m_magnifier,
                    .overview = m_overview,
                    .qos = m_qos,
                    .quitConfirm = m_quitConfirm,
                    .screenReader = m_screenReader,
                    .seat = m_seat,
                    .sessionLock = m_sessionLock,
                    .shellNotice = m_shellNotice,
                    .snapAssist = m_snapAssist,
                    .snapFlyout = m_snapFlyout,
                    .stillCapture = m_stillCapture,
                    .xwayland = m_xwayland,
                },
            .above =
                {
                    .agentFocus = m_agentFocus,
                    .cursor = m_cursor,
                    .desktopShell = m_desktopShell,
                    .eisInput = m_eisInput,
                    .gestures = m_gestures,
                    .globalShortcuts = m_globalShortcutService,
                    .inputCapture = m_inputCapture,
                    .inputMethodRelay = m_inputMethodRelay,
                    .largeText = m_largeText,
                    .overview = m_overview,
                    .seat = m_seat,
                    .xwayland = m_xwayland,
                },
            .focus = *m_focus,
            .keybinds = *m_keybinds,
            .keyboards = *m_keyboards,
            .requests = *this,
            .keys = *m_keyDispatch,
        } {
    m_ports.activity = this;
    m_ports.focus = m_focus.get();
    m_ports.events = this;
    m_ports.outputPolicy = this;
    m_ports.overlay = this;
    m_ports.screens = &m_screens;
    m_ports.effectScreens = &m_screens;
    m_ports.windowEffects = &m_windows;

    m_device.setDisplay(wl_display_create());
    if (m_device.display() == nullptr) {
      throw std::runtime_error("failed to create wl_display");
    }
    m_fileWriteDone = std::make_unique<MainLoopWorker>(wl_display_get_event_loop(m_device.display()), "andro-filedone");
    if (!m_fileWriteDone->ready()) {
      throw std::runtime_error("failed to attach the file write completion source");
    }
    setFileWriteDonePoster([worker = m_fileWriteDone.get()](std::function<void()> fn) { worker->postToLoop(std::move(fn)); });
    strings::setLanguageProvider([] { return config().appearance.language; });
    m_layerShellPermissions = std::make_unique<LayerShellPermissions>(
        wl_display_get_event_loop(m_device.display()), LayerShellPermissions::defaultPath()
    );
    m_protocolLogger = wl_display_add_protocol_logger(m_device.display(), onProtocolMessage, this);
    if (m_protocolLogger == nullptr) {
      throw std::runtime_error("failed to register Wayland protocol logger");
    }
    wl_display_set_default_max_buffer_size(m_device.display(), kWaylandClientBufferSize);
    m_clientCreated.notify = onClientCreated;
    wl_display_add_client_created_listener(m_device.display(), &m_clientCreated);

    m_backendManager = BackendManager::create(m_device.display(), config().drm);
    if (m_backendManager == nullptr) {
      throw std::runtime_error("failed to create wlr_backend");
    }
    m_backendManager->setDrmBackendRemovedHandler([this](const wlr_backend* backend) {
      m_connectorHdrState.forgetBackend(backend);
    });
    m_backend = m_backendManager->backend();
    m_device.setSession(m_backendManager->session());

    m_device.setRenderer(m_backendManager->createRenderer());
    if (m_device.renderer() == nullptr) {
      throw std::runtime_error("failed to create fx_renderer");
    }
    m_rendererLost.notify = onRendererLost;
    wl_signal_add(&m_device.renderer()->events.lost, &m_rendererLost);
    startRenderThread();

    if (!wlr_renderer_init_wl_shm(m_device.renderer(), m_device.display())) {
      throw std::runtime_error("failed to initialize wl_shm");
    }

    const int drmFd = wlr_renderer_get_drm_fd(m_device.renderer());
    wlr_linux_dmabuf_v1* linuxDmabuf = nullptr;
    if (wlr_renderer_get_texture_formats(m_device.renderer(), WLR_BUFFER_CAP_DMABUF) != nullptr && drmFd >= 0) {
      if (wlr_drm_create(m_device.display(), m_device.renderer()) == nullptr) {
        kLog.warn("failed to create legacy wl_drm global");
      }
      linuxDmabuf = wlr_linux_dmabuf_v1_create_with_renderer(m_device.display(), 4, m_device.renderer());
      if (linuxDmabuf == nullptr) {
        throw std::runtime_error("failed to create linux-dmabuf global");
      }
    }

    const bool explicitSync = drmFd >= 0 && m_device.renderer()->features.timeline && m_backend->features.timeline;
    if (explicitSync) {
      if (wlr_linux_drm_syncobj_manager_v1_create(m_device.display(), 1, drmFd) == nullptr) {
        throw std::runtime_error("failed to create linux-drm-syncobj manager");
      }
      kLog.info("explicit synchronization enabled");
    }

    m_device.setAllocator(createAllocator(m_backend, m_device.renderer()));
    if (m_device.allocator() == nullptr) {
      throw std::runtime_error("failed to create wlr_allocator");
    }
    if (!m_backendManager->verifyOpenDevices("after allocator creation")) {
      throw std::runtime_error("renderer or allocator opened an excluded GPU");
    }

    m_effectSlots.resolveCursor();
    effectRegistry().prepare(m_device.renderer());
    m_compositor = wlr_compositor_create(m_device.display(), 5, m_device.renderer());
    m_shmResidencyBarrier = std::make_unique<ShmResidencyBarrier>(m_device.display(), m_compositor);
    if (explicitSync) {
      const auto showing = [this](const wlr_surface* surface) -> const Output* {
        const auto output = std::ranges::find_if(outputs(), [surface](const auto& candidate) {
          return surface == candidate->scannedOutSurface();
        });
        return output != outputs().end() ? output->get() : nullptr;
      };
      m_syncobjAcquireBarrier = std::make_unique<SyncobjAcquireBarrier>(
          m_compositor, [showing](wlr_surface* surface) { return showing(surface) != nullptr; },
          [showing](wlr_surface* surface) {
            const Output* output = showing(surface);
            return output != nullptr && output->lateLatch().engaged();
          }
      );
      m_syncobjUnmapRelease = std::make_unique<SyncobjUnmapRelease>(m_compositor);
      m_syncobjSupersededRelease = std::make_unique<SyncobjSupersededRelease>(m_compositor);
    }
    wlr_subcompositor_create(m_device.display());
    wlr_data_device_manager_create(m_device.display());
    if (wlr_primary_selection_v1_device_manager_create(m_device.display()) == nullptr) {
      throw std::runtime_error("failed to create primary-selection manager");
    }
    m_securityContextManager = wlr_security_context_manager_v1_create(m_device.display());
    if (m_securityContextManager == nullptr) {
      throw std::runtime_error("failed to create security-context manager");
    }
    wl_display_set_global_filter(m_device.display(), filterGlobal, this);
    wlr_viewporter_create(m_device.display());
    wlr_fractional_scale_manager_v1_create(m_device.display(), 1);
    wlr_presentation_create(m_device.display(), m_backend, 2);
    m_protocols.tearingControl = wlr_tearing_control_manager_v1_create(m_device.display(), 1);
    if (m_protocols.tearingControl == nullptr) {
      throw std::runtime_error("failed to create tearing-control manager");
    }
    m_protocols.backgroundEffects = std::make_unique<BackgroundEffectManager>(m_device.display());
    m_protocols.dskSurfaces = std::make_unique<DskSurfaceManager>(m_device.display());
    m_protocols.dskSurfaces->setPresenceLookup([this](wlr_surface* surface) { return surfacePresence(surface); });
    m_protocols.dskSurfaces->setAttentionHandler([](wlr_surface* root) {
      View* view = root != nullptr ? View::fromSurface(root) : nullptr;
      if (view != nullptr && view->rootSurface() == root && view->toplevel() != nullptr
          && view->mapped() && !view->activated()) {
        view->setUrgent(true);
      }
    });
    m_protocols.dskSurfaces->setDocumentReceiverPolicy([this](wlr_surface* root) {
      const auto* view = root != nullptr ? View::fromSurface(root) : nullptr;
      return !sessionLocked() && view != nullptr && view->rootSurface() == root
          && view->toplevel() != nullptr && view->mapped() && !view->attached() && !view->pinned();
    });
    m_protocols.dskSurfaces->setDocumentOpenProvider(
        [this](wl_client& issuer, wlr_surface* root, std::string_view token, std::string_view receiver) {
          auto* view = root != nullptr ? View::fromSurface(root) : nullptr;
          return static_cast<uint32_t>(view != nullptr && view->rootSurface() == root
              ? markDocumentOpen(token, issuer, *view, receiver) : DocumentOffer::Rejected);
        },
        [this](wlr_surface* root, std::string_view token, const std::shared_ptr<FirstMapPlacementReply>& reply) {
          auto* view = root != nullptr ? View::fromSurface(root) : nullptr;
          return view != nullptr && view->rootSurface() == root && bindDocumentOpenPlacement(token, *view, reply);
        },
        [this] { return sessionActivityTicket(); }
    );
    m_protocols.dskSurfaces->setOriginLookup([](wlr_surface* surface) -> std::optional<std::pair<int, int>> {
      // A surface that maps with this commit is not mapped yet, but its layer node is already placed.
      const LayerSurface* layer = surface != nullptr ? LayerSurface::fromSurface(surface) : nullptr;
      int x = 0;
      int y = 0;
      if (layer == nullptr || layer->scene() == nullptr) {
        return std::nullopt;
      }
      wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
      return std::pair{x, y};
    });
    m_protocols.dskSurfaces->setSecureHandler([this](wlr_surface* surface, bool /*secure*/) {
      if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface))) {
        view->refreshCaptureHidden();
        // An agent may not use it now, or may again.
        scheduleIpcWindowsEvent();
      }
      if (m_overview != nullptr) {
        m_overview->guardDeckPictures();
      }
      // The screen stays as it is, but what a capture may show of it changed.
      for (const auto& output : outputs()) {
        if (outputCaptureListening(output->wlr())) {
          Output* shown = output->mirrorSource() != nullptr ? output->mirrorSource() : output.get();
          shown->scheduleFullFrame();
        }
      }
    });
    m_protocols.dskSurfaces->setCaptureExclusionPolicy([this](const wl_client* client) {
      return isSessionShell(client);
    });
    m_protocols.dskSurfaces->setCaptureExclusionHandler([this](wlr_surface* surface) {
      syncCaptureExclusion(surface);
      if (m_overview != nullptr) {
        m_overview->guardDeckPictures();
      }
    });
    m_protocols.dskSurfaces->setLaunchFromHandler(
        [this](wl_client* /*client*/, wlr_surface* surface, const wlr_box& box) { setLaunchFrom(surface, box); }
    );
    m_protocols.dskSurfaces->setWindowIconHandler(
        [this](wlr_surface* surface, std::string_view identifier, const wlr_box& box) {
          for (const auto& view : views()) {
            const char* id = view->extForeignIdentifier();
            if (id != nullptr && identifier == id) {
              view->setDockIconBox(LayerSurface::boxToLayout(surface, box));
              return;
            }
          }
        }
    );
    m_protocols.fifo = std::make_unique<FifoManager>(m_device.display(), &Output::requestFrameOn);
    {
      const std::string state = xdg::stateHome();
      const std::filesystem::path dir = state.empty() ? std::filesystem::path() : std::filesystem::path(state) / "andromeda";
      m_xdgSessions = std::make_unique<XdgSessionManager>(
          m_policy, m_device.display(), dir.empty() ? dir : dir / "xdg-sessions.json"
      );
    }
    m_appMenus = std::make_unique<AppMenuRegistry>(m_device.display(), [this] { scheduleIpcWindowsEvent(); });
    m_focusGrabs = std::make_unique<FocusGrabManager>(m_device.display());
    m_protocols.commitTiming = std::make_unique<CommitTimingManager>(m_device.display(), &Output::frameForTargetOf);
    if (wlr_single_pixel_buffer_manager_v1_create(m_device.display()) == nullptr) {
      throw std::runtime_error("failed to create single-pixel-buffer manager");
    }
    if (wlr_color_representation_manager_v1_create_with_renderer(m_device.display(), 1, m_device.renderer()) == nullptr) {
      throw std::runtime_error("failed to create color-representation manager");
    }
    if (wlr_alpha_modifier_v1_create(m_device.display()) == nullptr) {
      throw std::runtime_error("failed to create alpha-modifier global");
    }
    m_contentTypeManager = wlr_content_type_manager_v1_create(m_device.display(), 1);
    if (m_contentTypeManager == nullptr) {
      throw std::runtime_error("failed to create content-type manager");
    }
    m_extDataControlManager = wlr_ext_data_control_manager_v1_create(m_device.display(), 1);
    if (m_extDataControlManager == nullptr) {
      throw std::runtime_error("failed to create ext-data-control manager");
    }
    m_dataControlManager = wlr_data_control_manager_v1_create(m_device.display());
    if (m_dataControlManager == nullptr) {
      throw std::runtime_error("failed to create legacy data-control manager");
    }
    wlr_ext_data_control_manager_v1_set_filter(m_extDataControlManager, dataControlFilter, this);
    wlr_data_control_manager_v1_set_filter(m_dataControlManager, dataControlFilter, this);
    wlr_ext_data_control_manager_v1_set_refused(
        m_extDataControlManager, dataControlRefused<wlr_ext_data_control_device_v1_end_held>, this
    );
    wlr_data_control_manager_v1_set_refused(
        m_dataControlManager, dataControlRefused<wlr_data_control_device_v1_end_held>, this
    );

    wlr_output_layout* layout = wlr_output_layout_create(m_device.display());
    m_screens.setLayout(*layout);
    wlr_xdg_output_manager_v1_create(m_device.display(), layout);
    // A scene helper served by libwlroots allocates nodes too small for
    // andromedafx's trailing fields, which renders every surface black instead of
    // failing. Refuse to build a scene on top of that.
    if (const char* mismatch = andromedafx_scene_check_helpers(); mismatch != nullptr) {
      throw std::runtime_error(std::string("andromedafx scene helpers are not linked correctly: ") + mismatch);
    }
    wlr_scene* scene = wlr_scene_create();
    m_layers.create(*scene, *layout);
    m_windows.attachCloseSnapshots(std::make_unique<CloseSnapshots>(*m_animationLoop, m_effects, scene->tree));
    m_sceneBufferVisibility.notify = onSceneBufferVisibility;
    wl_signal_add(&scene->events.buffer_visibility, &m_sceneBufferVisibility);
    m_sceneInputRegion.notify = onSceneInputRegion;
    wl_signal_add(&scene->events.input_region, &m_sceneInputRegion);
    if (linuxDmabuf != nullptr) {
      wlr_scene_set_linux_dmabuf_v1(scene, linuxDmabuf);
    }
    if (m_device.renderer()->features.input_color_transform) {
      m_colorManager = std::make_unique<ColorManager>(m_policy);
      if (!m_colorManager->valid()) {
        throw std::runtime_error("failed to create color-management manager");
      }
    }
    applyBlurData();
    m_windows.attachScratchpads(
        std::make_unique<ScratchpadManager>(m_model, m_layers.scratchpads(), m_layers.raisedScratchpads())
    );
    m_effects.syncLightLayer();

    m_protocols.gamma = wlr_gamma_control_manager_v1_create(m_device.display());
    m_setGamma.notify = onSetGamma;
    wl_signal_add(&m_protocols.gamma->events.set_gamma, &m_setGamma);

    // Version 6 adds the suspended state hidden tabs are given. The window-manager capabilities version 5 sends default
    // to every capability, which is what a client assumed before, so no client sees a change in what it may ask for.
    m_xdgShell = wlr_xdg_shell_create(m_device.display(), 6);
    // Under the session end's 5 s close wait, so its blocker list already knows which windows hang.
    m_xdgShell->ping_timeout = 4000;
    m_newXdgToplevel.notify = onNewXdgToplevel;
    wl_signal_add(&m_xdgShell->events.new_toplevel, &m_newXdgToplevel);
    m_newXdgPopup.notify = onNewXdgPopup;
    wl_signal_add(&m_xdgShell->events.new_popup, &m_newXdgPopup);

    wlr_xdg_foreign_registry* foreignRegistry = wlr_xdg_foreign_registry_create(m_device.display());
    if (foreignRegistry == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign registry");
    }
    if (wlr_xdg_foreign_v2_create(m_device.display(), foreignRegistry) == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign global");
    }
    wlr_xdg_wm_dialog_v1* dialogManager = wlr_xdg_wm_dialog_v1_create(m_device.display(), 1);
    if (dialogManager == nullptr) {
      throw std::runtime_error("failed to create xdg-dialog global");
    }
    m_newXdgDialog.notify = onNewXdgDialog;
    wl_signal_add(&dialogManager->events.new_dialog, &m_newXdgDialog);

    m_xdgToplevelTagManager = wlr_xdg_toplevel_tag_manager_v1_create(m_device.display(), 1);
    if (m_xdgToplevelTagManager == nullptr) {
      throw std::runtime_error("failed to create XDG toplevel tag manager");
    }
    m_setXdgToplevelTag.notify = onSetXdgToplevelTag;
    wl_signal_add(&m_xdgToplevelTagManager->events.set_tag, &m_setXdgToplevelTag);

    wlr_xdg_toplevel_icon_manager_v1* iconManager = wlr_xdg_toplevel_icon_manager_v1_create(m_device.display(), 1);
    if (iconManager == nullptr) {
      throw std::runtime_error("failed to create xdg-toplevel-icon manager");
    }
    m_setXdgToplevelIcon.notify = onSetXdgToplevelIcon;
    wl_signal_add(&iconManager->events.set_icon, &m_setXdgToplevelIcon);
    wlr_xdg_system_bell_v1* systemBell = wlr_xdg_system_bell_v1_create(m_device.display(), 1);
    if (systemBell == nullptr) {
      throw std::runtime_error("failed to create xdg-system-bell global");
    }
    m_systemBellRing.notify = onSystemBellRing;
    wl_signal_add(&systemBell->events.ring, &m_systemBellRing);

    m_xdgDecorationManager = wlr_xdg_decoration_manager_v1_create(m_device.display());
    m_newXdgDecoration.notify = onNewXdgDecoration;
    wl_signal_add(&m_xdgDecorationManager->events.new_toplevel_decoration, &m_newXdgDecoration);

    m_serverDecorationManager = wlr_server_decoration_manager_create(m_device.display());
    m_newLegacyDecoration.notify = onNewLegacyDecoration;
    wl_signal_add(&m_serverDecorationManager->events.new_decoration, &m_newLegacyDecoration);
    wlr_server_decoration_manager_set_default_mode(
        m_serverDecorationManager, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER
    );

    m_layerShell = wlr_layer_shell_v1_create(m_device.display(), 4);
    m_newLayerSurface.notify = onNewLayerSurface;
    wl_signal_add(&m_layerShell->events.new_surface, &m_newLayerSurface);

    m_protocols.foreignToplevels = wlr_foreign_toplevel_manager_v1_create(m_device.display());
    m_protocols.extForeignToplevels = wlr_ext_foreign_toplevel_list_v1_create(m_device.display(), 1);
    m_toplevelCaptureSourceManager = wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(m_device.display(), 1);
    m_toplevelCaptureRequest.notify = onToplevelCaptureRequest;
    wl_signal_add(&m_toplevelCaptureSourceManager->events.new_request, &m_toplevelCaptureRequest);
    m_toplevelThumbnails = std::make_unique<ToplevelThumbnailManager>(m_policy);

    m_protocols.workspaces = wlr_ext_workspace_manager_v1_create(m_device.display(), 1);
    m_workspaceCommit.notify = onWorkspaceCommit;
    wl_signal_add(&m_protocols.workspaces->events.commit, &m_workspaceCommit);

    m_sessionLockManager = wlr_session_lock_manager_v1_create(m_device.display());
    m_newSessionLock.notify = onNewSessionLock;
    wl_signal_add(&m_sessionLockManager->events.new_lock, &m_newSessionLock);

    m_relativePointerManager = wlr_relative_pointer_manager_v1_create(m_device.display());
    m_pointerConstraints = wlr_pointer_constraints_v1_create(m_device.display());
    m_newPointerConstraint.notify = onNewPointerConstraint;
    wl_signal_add(&m_pointerConstraints->events.new_constraint, &m_newPointerConstraint);
    m_pointerGestures = wlr_pointer_gestures_v1_create(m_device.display());
    m_virtualKeyboardManager = wlr_virtual_keyboard_manager_v1_create(m_device.display());
    m_newVirtualKeyboard.notify = onNewVirtualKeyboard;
    wl_signal_add(&m_virtualKeyboardManager->events.new_virtual_keyboard, &m_newVirtualKeyboard);
    m_virtualPointerManager = wlr_virtual_pointer_manager_v1_create(m_device.display());
    m_newVirtualPointer.notify = onNewVirtualPointer;
    wl_signal_add(&m_virtualPointerManager->events.new_virtual_pointer, &m_newVirtualPointer);
    m_tabletManager = wlr_tablet_v2_create(m_device.display());

    m_idleNotifier = wlr_idle_notifier_v1_create(m_device.display());
    // Nested and headless (test) compositors keep their screen time in memory: they would overwrite the session's.
    const char* backends = std::getenv("WLR_BACKENDS");
    const bool sessionCompositor = !m_nested && (backends == nullptr || std::string_view(backends).contains("drm"));
    m_screenActivity =
        std::make_unique<ScreenActivityRecorder>(wl_display_get_event_loop(m_device.display()), sessionCompositor);
    m_screenActivity->setEventListener([this](SessionEvent event) { applyActivity(event); });
    bool holdsSleep = sessionCompositor;
#ifdef ANDROMEDA_TEST_IPC
    // Harness checks hold sleep on a private system bus (protocol/sleep_hold_bus).
    holdsSleep = holdsSleep || std::getenv("ANDROMEDA_TEST_SLEEP_HOLD") != nullptr;
#endif
    if (holdsSleep) {
      m_sleepWatch = std::make_unique<SleepWatch>(
          wl_display_get_event_loop(m_device.display()), [this](bool sleeping) { onPrepareForSleep(sleeping); },
          [this] {
            lockBehindBlank();
            // Nobody holds this lock yet: whoever serves the lock screen must put one on, now or after the resume.
            if (m_sessionLock == nullptr && m_desktopShell != nullptr) {
              m_desktopShell->sendRelock();
            }
          },
          [this] { darkenForSleep(true); },
          [this] { return std::ranges::all_of(outputs(), [](const auto& output) { return output->darkForSleep(); }); },
          [this] { m_backendManager->closeSecondaryCards(); }, [this] { reopenSecondaryCards(); },
          [this] {
            if (m_appsBus != nullptr) {
              m_appsBus->setDriversAwake(true);
            }
            reopenSecondaryCards();
          }
      );
      m_backendManager->setSecondaryCardHandler([this](const std::string& node, bool answers) {
        if (m_device.session() != nullptr && m_device.session()->active
            && (m_sleepWatch->systemAwake() || (answers && m_sleepWatch->resumeStalled()))) {
          m_backendManager->reopenSecondaryCard(node);
        }
      });
    }
    if (sessionCompositor) {
      m_orientationWatch = std::make_unique<OrientationWatch>(
          wl_display_get_event_loop(m_device.display()), [this] { scheduleLidHoldReconcile(); }
      );
    }
    m_idleInhibitManager = wlr_idle_inhibit_v1_create(m_device.display());
    m_newIdleInhibitor.notify = onNewIdleInhibitor;
    wl_signal_add(&m_idleInhibitManager->events.new_inhibitor, &m_newIdleInhibitor);
    m_shortcutsInhibitManager = wlr_keyboard_shortcuts_inhibit_v1_create(m_device.display());
    if (m_shortcutsInhibitManager == nullptr) {
      throw std::runtime_error("failed to create keyboard-shortcuts-inhibit manager");
    }
    m_keybinds->attachInhibitManager(m_shortcutsInhibitManager);

    m_screencopyManager = wlr_screencopy_manager_v1_create(m_device.display());
    m_protocols.exportDmabuf = wlr_export_dmabuf_manager_v1_create(m_device.display());
    wlr_ext_output_image_capture_source_manager_v1_create(m_device.display(), 1);
    wlr_ext_image_copy_capture_manager_v1* imageCopyManager =
        wlr_ext_image_copy_capture_manager_v1_create(m_device.display(), 1);
    if (imageCopyManager == nullptr) {
      throw std::runtime_error("failed to create image-copy-capture manager");
    }
    m_newImageCopySession.notify = onNewImageCopySession;
    wl_signal_add(&imageCopyManager->events.new_session, &m_newImageCopySession);

    // Create the manager so apply/test listeners stay wired, but leave heads empty (see updateOutputManagerConfig).
    // Advertising a full configuration on bind currently takes down the desktop shell from this flake.
    m_outputManager = wlr_output_manager_v1_create(m_device.display());
    m_outputConfigurator = server_events::createOutputConfigurator(*this);
    m_displayLayouts =
        std::make_unique<DisplayLayoutStore>(wl_display_get_event_loop(m_device.display()), DisplayLayoutStore::defaultPath());
    m_displayLayouts->load();
    m_desktopOutputManager = std::make_unique<DesktopOutputManager>(m_policy);
    m_desktopSettingsManager = std::make_unique<DesktopSettingsManager>(m_policy);
    m_desktopShell = std::make_unique<DesktopShell>(m_policy);
    m_stillCapture = std::make_unique<StillCapture>(m_policy);
    m_outputManagerApply.notify = onOutputManagerApply;
    wl_signal_add(&m_outputManager->events.apply, &m_outputManagerApply);
    wlr_output_power_manager_v1* outputPower = wlr_output_power_manager_v1_create(m_device.display());
    m_outputPowerSetMode.notify = onOutputPowerSetMode;
    wl_signal_add(&outputPower->events.set_mode, &m_outputPowerSetMode);
    m_outputManagerTest.notify = onOutputManagerTest;
    wl_signal_add(&m_outputManager->events.test, &m_outputManagerTest);

    m_xdgActivation = wlr_xdg_activation_v1_create(m_device.display());
    m_newActivationToken.notify = onNewActivationToken;
    wl_signal_add(&m_xdgActivation->events.new_token, &m_newActivationToken);
    m_requestActivate.notify = onRequestActivate;
    wl_signal_add(&m_xdgActivation->events.request_activate, &m_requestActivate);

    m_magnifier = std::make_unique<Magnifier>(m_policy);
    m_cursor = std::make_unique<Cursor>(
        m_policy,
        PointerProtocols{
            .constraints = m_pointerConstraints,
            .relativePointers = m_relativePointerManager,
            .tablets = m_tabletManager,
        }
    );
    // Registered after the cursor attaches to the layout: wlr_cursor's own listener clamps the pointer first.
    m_outputLayoutChange.notify = onOutputLayoutChange;
    wl_signal_add(&layout->events.change, &m_outputLayoutChange);
    m_seat = std::make_unique<Seat>(m_policy);
    m_padKeyboardFocusChange.notify = onPadKeyboardFocusChange;
    wl_signal_add(&m_seat->wlr()->keyboard_state.events.focus_change, &m_padKeyboardFocusChange);
    m_layerKeyboardFocusChange.notify = onLayerKeyboardFocusChange;
    wl_signal_add(&m_seat->wlr()->keyboard_state.events.focus_change, &m_layerKeyboardFocusChange);
    m_dataControlFocusChange.notify = onDataControlFocusChange;
    wl_signal_add(&m_seat->wlr()->keyboard_state.events.focus_change, &m_dataControlFocusChange);
    m_agentFocus = std::make_unique<AgentFocus>(m_policy);
    m_inputMethodRelay = std::make_unique<InputMethodRelay>(m_policy);
    m_keyboardLift = std::make_unique<KeyboardLift>(m_policy);
    m_keyboards->startLeds();
    m_gestures = std::make_unique<Gestures>(m_policy, m_pointerGestures);
    m_overview = std::make_unique<Overview>(m_policy);
    updateSeatCapabilities();

    m_newOutput.notify = onNewOutput;
    wl_signal_add(&m_backend->events.new_output, &m_newOutput);
    m_newInput.notify = onNewInput;
    wl_signal_add(&m_backend->events.new_input, &m_newInput);

    wlr_log(WLR_INFO, "mod key: %s (%s session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
    kLog.info("mod key: {} ({} session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
    m_teardownArmed = true;
  }
  namespace {
    // wlroots never announces ext-image-copy-capture cursor sessions and their struct is private, so the only
    // public trace of "this client asked for cursor metadata for this source" is the update listener the session
    // attaches to that source's cursor. Probing it per source keeps a cursor session bound to output A from
    // pacing the same client's pixel-only capture of output B. The seat is only what the interface takes; the
    // output source ignores it.
    constexpr std::string_view kSourceInterface = "ext_image_capture_source_v1";

    struct CursorSessionProbe {
      const wlr_output* output = nullptr;
      wlr_seat* seat = nullptr;
      bool found = false;
    };

    wl_iterator_result probeCursorSession(wl_resource* resource, void* data) {
      auto* probe = static_cast<CursorSessionProbe*>(data);
      const char* klass = wl_resource_get_class(resource);
      if (klass == nullptr || std::string_view(klass) != kSourceInterface) {
        return WL_ITERATOR_CONTINUE;
      }
      wlr_ext_image_capture_source_v1* source = wlr_ext_image_capture_source_v1_from_resource(resource);
      if (source == nullptr || wlr_output_try_from_ext_image_capture_source_v1(source) != probe->output) {
        return WL_ITERATOR_CONTINUE;
      }
      // Only a live cursor session for exactly this source has a listener here; its destroy path removes it.
      const wlr_ext_image_capture_source_v1_cursor* cursor = source->impl->get_pointer_cursor(source, probe->seat);
      if (cursor != nullptr && !wl_list_empty(&cursor->events.update.listener_list)) {
        probe->found = true;
        return WL_ITERATOR_STOP;
      }
      return WL_ITERATOR_CONTINUE;
    }
  } // namespace

  bool Server::hasCopyCaptureFor(const wlr_output* output) const {
    if (output == nullptr) {
      return false;
    }
    for (const auto& watch : m_imageCopySessions) {
      if (watch->session == nullptr || watch->output != output) {
        continue;
      }
      wl_client* client = wl_resource_get_client(watch->session->resource);
      if (client == nullptr) {
        continue;
      }
      CursorSessionProbe probe{.output = output, .seat = m_seat != nullptr ? m_seat->wlr() : nullptr};
      wl_client_for_each_resource(client, probeCursorSession, &probe);
      if (probe.found) {
        return true;
      }
    }
    return false;
  }

  void Server::updatePresenting() {
    if (m_appsBus == nullptr) {
      return;
    }
    const bool capture = std::ranges::any_of(m_imageCopySessions, [this](const std::unique_ptr<ImageCopySessionWatch>& w) {
      return w->session != nullptr
          && (m_desktopShell == nullptr || !m_desktopShell->boundBy(wl_resource_get_client(w->session->resource)));
    });
    const bool mirror = std::ranges::any_of(outputs(), [](const auto& o) { return o->mirrorSource() != nullptr; });
    m_appsBus->setPresenting(capture || mirror);
  }

  void Server::updateGame() {
    if (m_appsBus == nullptr || m_sessionState.stopping()) {
      return;
    }
    const View* game = fullscreenGame();
    const char* id = game != nullptr ? game->appId() : nullptr;
    if (m_appsBus->setGame(game == nullptr ? "" : id != nullptr && *id != '\0' ? id : "unknown") && m_qos != nullptr) {
      m_qos->schedule();
    }
  }

  void Server::findGameEntry(const std::string& appId) {
    if (m_sessionState.stopping()) {
      return;
    }
    if (m_gameEntries == nullptr) {
      m_gameEntries = std::make_unique<MainLoopWorker>(wl_display_get_event_loop(m_device.display()), "andro-games");
    }
    m_gameEntries->post<bool>([appId] { return desktopEntryIsGame(appId); }, [this, appId](bool found) {
      if (!found) {
        return;
      }
      for (const auto& view : views()) {
        view->gameEntryFound(appId);
      }
    });
  }

  View* Server::fullscreenGame() const {
    if (sessionLocked()) {
      return nullptr;
    }
    for (const auto& output : outputs()) {
      if (View* view = output->fullscreenGame(); view != nullptr) {
        return view;
      }
    }
    return nullptr;
  }

  Server::~Server() {
    m_sessionState.setStopping();
    if (m_outputConfigurator != nullptr) {
      m_outputConfigurator->stop();
    }
    if (m_lockFileManaged) {
      unlink((xdg::runtimeDir() + "/andromeda/running").c_str());
    }
    m_inputCapture.reset();
    m_globalShortcutService.reset();
    if (m_sessionActive.link.next != nullptr) {
      wl_list_remove(&m_sessionActive.link);
    }
    m_keyboards->stopLeds();
    // Their sources belong to the display's event loop, which is destroyed below.
    m_screenActivity.reset();
    m_keyboards->stopSystemKeymap();
    setFileWriteDonePoster({});
    m_fileWriteDone.reset();
    m_gameEntries.reset();
    m_layerShellPermissions.reset();
    scanout_keeper::finishRelease();
    if (m_cursor != nullptr) {
      m_cursor->finishToplevelDrag(false);
    }
    if (m_sessionExitResultSource != nullptr) {
      wl_event_source_remove(m_sessionExitResultSource);
    }
    if (m_sessionExitDeadline != nullptr) {
      wl_event_source_remove(m_sessionExitDeadline);
    }
    if (m_sessionExitResultFd >= 0) {
      close(m_sessionExitResultFd);
    }
    if (m_lidStateReconcileIdle != nullptr) {
      wl_event_source_remove(m_lidStateReconcileIdle);
      m_lidStateReconcileIdle = nullptr;
    }
    if (m_rendererRecoveryIdle != nullptr) {
      wl_event_source_remove(m_rendererRecoveryIdle);
      m_rendererRecoveryIdle = nullptr;
    }
    if (m_suspensionSyncIdle != nullptr) {
      wl_event_source_remove(m_suspensionSyncIdle);
      m_suspensionSyncIdle = nullptr;
    }
    if (m_loginFocusIdle != nullptr) {
      wl_event_source_remove(m_loginFocusIdle);
      m_loginFocusIdle = nullptr;
    }
    if (m_displayLayoutRestoreIdle != nullptr) {
      wl_event_source_remove(m_displayLayoutRestoreIdle);
      m_displayLayoutRestoreIdle = nullptr;
    }
    if (m_lidHoldReconcileIdle != nullptr) {
      wl_event_source_remove(m_lidHoldReconcileIdle);
      m_lidHoldReconcileIdle = nullptr;
    }
    if (m_lidResumeTimer != nullptr) {
      wl_event_source_remove(m_lidResumeTimer);
      m_lidResumeTimer = nullptr;
    }
    if (m_tabletUseTimer != nullptr) {
      wl_event_source_remove(m_tabletUseTimer);
      m_tabletUseTimer = nullptr;
    }
    if (m_protocolLogger != nullptr) {
      wl_protocol_logger_destroy(m_protocolLogger);
      m_protocolLogger = nullptr;
    }
    wl_list_remove(&m_clientCreated.link);
    wl_list_remove(&m_newOutput.link);
    wl_list_remove(&m_newInput.link);
    wl_list_remove(&m_newXdgToplevel.link);
    wl_list_remove(&m_setXdgToplevelTag.link);
    wl_list_remove(&m_setXdgToplevelIcon.link);
    wl_list_remove(&m_systemBellRing.link);
    wl_list_remove(&m_newXdgDialog.link);
    wl_list_remove(&m_newXdgPopup.link);
    wl_list_remove(&m_newXdgDecoration.link);
    wl_list_remove(&m_newLegacyDecoration.link);
    wl_list_remove(&m_newLayerSurface.link);
    wl_list_remove(&m_newSessionLock.link);
    wl_list_remove(&m_newPointerConstraint.link);
    wl_list_remove(&m_newVirtualKeyboard.link);
    wl_list_remove(&m_newVirtualPointer.link);
    wl_list_remove(&m_newIdleInhibitor.link);
    m_keybinds->detachInhibitManager();
    wl_list_remove(&m_newImageCopySession.link);
    // The manager listener is gone, so no new track can appear. Unlink each
    // session's destroy listener before freeing its track: otherwise a session
    // that outlives this point in teardown still holds a wl_listener pointing
    // into memory we're about to free, and its destroy signal firing later is a
    // use-after-free.
    for (const auto& track : m_imageCopySessions) {
      wl_list_remove(&track->destroy.link);
    }
    m_imageCopySessions.clear();
    wl_list_remove(&m_newActivationToken.link);
    wl_list_remove(&m_requestActivate.link);
    wl_list_remove(&m_workspaceCommit.link);
    wl_list_remove(&m_setGamma.link);
    wl_list_remove(&m_outputManagerApply.link);
    wl_list_remove(&m_outputPowerSetMode.link);
    wl_list_remove(&m_outputManagerTest.link);
    wl_list_remove(&m_outputLayoutChange.link);
    wl_list_remove(&m_rendererLost.link);
    wl_list_remove(&m_toplevelCaptureRequest.link);
    wl_list_remove(&m_padKeyboardFocusChange.link);
    wl_list_remove(&m_layerKeyboardFocusChange.link);
    wl_list_remove(&m_dataControlFocusChange.link);
    // The remaining teardown is the member order in the block at the end of server.h.
  }

  // Rule CB1 depends on which client holds the keyboard focus: every data-control device sees what it may now.
  void Server::onDataControlFocusChange(wl_listener* listener, void* data) {
    Server* self;
    self = wl_container_of(listener, self, m_dataControlFocusChange);
    const auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    const auto clientOf = [](const wlr_surface* surface) {
      return surface != nullptr && surface->resource != nullptr ? wl_resource_get_client(surface->resource) : nullptr;
    };
    if (clientOf(event->old_surface) == clientOf(event->new_surface)) {
      return;
    }
    if (wl_client* client = clientOf(event->new_surface); client != nullptr && self->m_desktopShell != nullptr) {
      self->m_desktopShell->clipboardGate().focused(appGroupOf(client));
    }
    wlr_ext_data_control_manager_v1_refresh(self->m_extDataControlManager);
    wlr_data_control_manager_v1_refresh(self->m_dataControlManager);
  }

  void Server::clearOutputs() { m_screens.clear(); }

  void Server::clearKeyboards() {
    m_hoverClicker.reset();
    m_largeText.reset();
    m_screenReader.reset();
    m_keyboards->clear();
    // After the listeners above, so its keyboard finishes unheard.
    m_assistKeyboard.reset();
    m_assistPointer.reset();
#ifdef ANDROMEDA_TEST_IPC
    m_seatKeyboardForTest.reset();
    m_touchForTest.reset();
    m_mouseForTest.reset();
    m_touchpadForTest.reset();
#endif
  }

  void Server::clearManualShortcutsInhibit() { m_keybinds->clearManualShortcutsInhibit(); }

  void Server::clearRegistry() { registry().clear(); }

  void Server::clearLayerSurfaces() { m_layerSurfaces.clear(); }

  void Server::dropScratchpads() { m_windows.dropScratchpads(); }

  void Server::closeControlSocket() { m_frontDoor->close(); }

  void Server::clearCloseSnapshots() {
    closeSnapshots().clear();
    m_popupReturns.clear();
    m_launchFeedback.clear();
    dropLaunchFrom();
  }

  void Server::dropMirrorSources() {
    for (const auto& output : outputs()) {
      output->dropMirrorSource();
    }
  }

  // The backend destroys physical input devices after the seat and cursor, so each device's watchers go first.
  void Server::unlinkPointers() {
    for (const auto& pointer : m_pointers) {
      wl_list_remove(&pointer->destroy.link);
    }
    m_pointers.clear();
  }

  void Server::unlinkTouchDevices() {
    for (const auto& touch : m_touchDevices) {
      wl_list_remove(&touch->destroy.link);
    }
    m_touchDevices.clear();
  }

  void Server::unlinkTabletPads() {
    for (const auto& pad : m_tabletPads) {
      wl_list_remove(&pad->destroy.link);
      wl_list_remove(&pad->button.link);
      wl_list_remove(&pad->ring.link);
      wl_list_remove(&pad->strip.link);
    }
    m_tabletPads.clear();
  }

  void Server::unlinkTabletDevices() {
    for (const auto& tablet : m_tabletDevices) {
      wl_list_remove(&tablet->destroy.link);
    }
    m_tabletDevices.clear();
  }

  void Server::unlinkSwitchDevices() {
    for (const auto& entry : m_switchDevices) {
      wl_list_remove(&entry->destroy.link);
      wl_list_remove(&entry->toggle.link);
    }
    m_switchDevices.clear();
  }

  // Event sources hold a Server pointer; they go once nothing that fires them is left.
  void Server::removeEventSources() {
    // Its bus fd and launch timer live on the display's event loop, which destroyDisplay frees.
    m_appsBus.reset();
    m_agentSessions.reset();
    m_qos.reset();
    m_cpuBoost.reset();
    m_systemdUnits.reset();
    if (m_launchBusyTimer != nullptr) {
      wl_event_source_remove(m_launchBusyTimer);
      m_launchBusyTimer = nullptr;
    }
    if (m_backgroundFrameTimer != nullptr) {
      wl_event_source_remove(m_backgroundFrameTimer);
      m_backgroundFrameTimer = nullptr;
    }
    if (m_backgroundRenderTimer != nullptr) {
      wl_event_source_remove(m_backgroundRenderTimer);
      m_backgroundRenderTimer = nullptr;
    }
    if (m_startupRulesTimer != nullptr) {
      wl_event_source_remove(m_startupRulesTimer);
      m_startupRulesTimer = nullptr;
    }
    if (m_inputStartTimer != nullptr) {
      wl_event_source_remove(m_inputStartTimer);
      m_inputStartTimer = nullptr;
    }
    m_sleepWatch.reset();
    m_orientationWatch.reset();
    if (m_watchdogTimer != nullptr) {
      wl_event_source_remove(m_watchdogTimer);
      m_watchdogTimer = nullptr;
    }
    m_hangWatch.reset();
    if (m_resumeCheckTimer != nullptr) {
      wl_event_source_remove(m_resumeCheckTimer);
      m_resumeCheckTimer = nullptr;
    }
    if (m_restartLockEscape != nullptr) {
      wl_event_source_remove(m_restartLockEscape);
      m_restartLockEscape = nullptr;
    }
    if (m_sessionSaveTimer != nullptr) {
      wl_event_source_remove(m_sessionSaveTimer);
      m_sessionSaveTimer = nullptr;
    }
    for (wl_event_source*& source : m_signalSources) {
      if (source != nullptr) {
        wl_event_source_remove(source);
        source = nullptr;
      }
    }
  }

  // dataControlFilter reads the seat; clients asking during their destruction come after it, and a dying session
  // hands its clipboard to no one.
  void Server::denyDataControl() {
    wlr_ext_data_control_manager_v1_set_filter(m_extDataControlManager, denyAllDataControl, nullptr);
    wlr_data_control_manager_v1_set_filter(m_dataControlManager, denyAllDataControl, nullptr);
    wlr_ext_data_control_manager_v1_set_refused(m_extDataControlManager, nullptr, nullptr);
    wlr_data_control_manager_v1_set_refused(m_dataControlManager, nullptr, nullptr);
  }

  // Runs after the desktop globals are gone and before the managers that clients still reference.
  void Server::destroyClients() {
    if (m_device.display() != nullptr) {
      wl_display_destroy_clients(m_device.display());
    }
  }

  // wlroots objects are not owned by a member; chrome and managers above are already gone, so the scene is free to die.
  void Server::destroyWlrCore() {
    if (wlr_scene* scene = m_layers.scene(); scene != nullptr) {
      wl_list_remove(&m_sceneBufferVisibility.link);
      wl_list_remove(&m_sceneInputRegion.link);
      wlr_scene_node_destroy(&scene->tree.node);
    }
    if (m_device.allocator() != nullptr) {
      wlr_allocator_destroy(m_device.allocator());
    }
    effectRegistry().clear();
    if (m_device.renderer() != nullptr) {
      wlr_renderer_destroy(m_device.renderer());
    }
  }

  // Last step: wl_display_destroy frees every global, so every member above must already be gone.
  void Server::destroyDisplay() {
    m_socketRecovery.reset();
    m_ipcWindowsPacer.reset();
    m_ipcWorkspacesPacer.reset();
    m_ipcLayersPacer.reset();
    m_ipcOutputsPacer.reset();
    m_backend = nullptr;
    m_device.setSession(nullptr);
    if (m_device.display() != nullptr) {
      wl_display_destroy(m_device.display());
    }
    if (m_waylandLockFd >= 0) {
      close(m_waylandLockFd);
    }
    // A window still open redraws its title while it goes, so the text thread outlives every window.
    stopTextRendering();
  }

  std::string Server::waylandSocketPath(std::string_view suffix) const {
    return xdg::runtimeDir() + "/" + m_socketName + std::string(suffix);
  }

  // The lock libwayland takes before it binds a name: while this process holds it, another compositor's
  // wl_display_add_socket_auto skips the name instead of unlinking our socket file and binding its own.
  bool Server::claimWaylandLock() {
    const std::string lockPath = waylandSocketPath(".lock");
    struct stat lock {};
    const int fd = open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0 || fstat(fd, &lock) != 0) {
      kLog.error("{} is held by another process", lockPath);
      if (fd >= 0) {
        close(fd);
      }
      return false;
    }
    if (m_waylandLockFd >= 0) {
      close(m_waylandLockFd);
    }
    m_waylandLockFd = fd;
    m_waylandLockIno = lock.st_ino;
    return true;
  }

  bool Server::recoverWaylandSocket() {
    struct stat lock {};
    const bool held = stat(waylandSocketPath(".lock").c_str(), &lock) == 0 && lock.st_ino == m_waylandLockIno;
    // A systemd socket's name is owned by its unit: it is recreated even when the lock cannot be taken back.
    if (!held && !claimWaylandLock() && !m_waylandSocketAdopted) {
      kLog.error("not recreating {}: another process owns the name", m_socketName);
      return false;
    }
    const std::string path = waylandSocketPath("");
    const int fd = ipc::listenUnix(path, SOCK_STREAM | SOCK_NONBLOCK, 128, 0, ipc::Stale::Keep).release();
    if (fd < 0) {
      kLog.error("Wayland socket {}: {}", path, std::strerror(errno));
      return false;
    }
    if (wl_display_add_socket_fd(m_device.display(), fd) != 0) {
      close(fd);
      unlink(path.c_str());
      return false;
    }
    return true;
  }

  void Server::applyBlurData() {
    const AppearanceSettings::Blur& blur = config().appearance.blur;
    // Glass shows the backdrop's own light: no noise, brightness or contrast change.
    wlr_scene_set_blur_data(
        m_layers.scene(), blur.passes, blur.radius, 0.0F, 1.0F, 1.0F, static_cast<float>(blur.saturation)
    );
  }

  namespace {
    // Socket activation (andromeda.socket): the listening socket is fd 3 and outlives a compositor restart, so
    // clients keep the same WAYLAND_DISPLAY. Returns the socket name, nullopt when not socket-activated, or an
    // empty name when fd 3 cannot be used: then systemd owns a name no compositor serves, so the start must fail.
    std::optional<std::string> adoptListenSocket(wl_display* display) {
      const char* pid = std::getenv("LISTEN_PID");
      const char* fds = std::getenv("LISTEN_FDS");
      const bool ours = pid != nullptr && fds != nullptr && std::strtol(pid, nullptr, 10) == getpid()
                        && std::strtol(fds, nullptr, 10) >= 1;
      unsetenv("LISTEN_PID");
      unsetenv("LISTEN_FDS");
      unsetenv("LISTEN_FDNAMES");
      if (!ours) {
        return std::nullopt;
      }
      constexpr int kListenFd = 3;
      sockaddr_un address{};
      socklen_t length = sizeof(address);
      // systemd does not set FD_CLOEXEC, and spawned apps must not inherit the listening socket.
      if (fcntl(kListenFd, F_SETFD, FD_CLOEXEC) != 0
          || getsockname(kListenFd, reinterpret_cast<sockaddr*>(&address), &length) != 0
          || address.sun_family != AF_UNIX || address.sun_path[0] == '\0') {
        kLog.error("socket activation: fd 3 is not a Unix path socket: {}", std::strerror(errno));
        return std::string();
      }
      if (wl_display_add_socket_fd(display, kListenFd) != 0) {
        kLog.error("socket activation: wl_display_add_socket_fd failed");
        return std::string();
      }
      const std::string_view path(address.sun_path);
      return std::string(path.substr(path.rfind('/') + 1));
    }
  } // namespace

  // The event loop pings systemd and the hang watch, so a hung loop counts as a crash and restarts.
  void Server::startWatchdog(const std::string& notifySocket) {
    const char* usec = std::getenv("WATCHDOG_USEC");
    const char* pid = std::getenv("WATCHDOG_PID");
    const long long interval = usec != nullptr ? std::strtoll(usec, nullptr, 10) : 0;
    const bool ours = pid == nullptr || std::strtol(pid, nullptr, 10) == getpid();
    unsetenv("WATCHDOG_USEC");
    unsetenv("WATCHDOG_PID");
    if (notifySocket.empty() || interval <= 0 || !ours) {
      return;
    }
    m_notifySocket = notifySocket;
    m_watchdogUsec = interval;
    m_watchdogIntervalMs = static_cast<int>(std::clamp(interval / 2000, 1LL, 2500LL));
    m_hangWatch = std::make_unique<HangWatch>(notifySocket);
    m_watchdogTimer = wl_event_loop_add_timer(
        wl_display_get_event_loop(m_device.display()),
        [](void* data) {
          auto* server = static_cast<Server*>(data);
          // systemd kills a loop that misses two pings: its freeze report must be on disk before.
          StallProbe::loopAlive(std::chrono::milliseconds(server->m_watchdogIntervalMs * 8LL / 5));
          // A render thread stuck in one GPU submit will not come back: let systemd restart the session. In a machine
          // out of memory it can: the submit waits for the kernel to free some (SubmitWatch).
          const auto busySince = static_cast<uint64_t>(fx_renderer_busy_since_ns(server->m_device.renderer()));
          timespec now{};
          clock_gettime(CLOCK_MONOTONIC, &now);
          const uint64_t nowNs = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
          server->m_hangWatch->alive();
          (void)notifyService(server->m_notifySocket, "WATCHDOG=1");
          if (!server->m_submitWatch.look(busySince, nowNs, busySince != 0 ? memoryWaitUs() : -1)) {
            server->m_stuckSubmitReported = false;
          } else if (!std::exchange(server->m_stuckSubmitReported, true)) {
            kLog.error(
                "render thread stuck in one GPU submit for {} s; systemd restarts the session",
                (nowNs - busySince) / 1'000'000'000
            );
            (void)notifyService(server->m_notifySocket, "WATCHDOG=trigger");
          }
          wl_event_source_timer_update(server->m_watchdogTimer, server->m_watchdogIntervalMs);
          return 0;
        },
        this
    );
    wl_event_source_timer_update(m_watchdogTimer, m_watchdogIntervalMs);
    m_hangWatch->alive();
  }

  void Server::checkFirstFrames() {
    for (const auto& output : outputs()) {
      output->noteResume();
    }
    if (m_resumeCheckTimer == nullptr) {
      m_resumeCheckTimer = wl_event_loop_add_timer(
          wl_display_get_event_loop(m_device.display()),
          [](void* data) {
            auto* server = static_cast<Server*>(data);
            // An inactive session holds no DRM master: its outputs cannot present until it is active again.
            if (server->m_device.session() != nullptr && !server->m_device.session()->active) {
              kLog.info("resume check: the session is not active {} ms after the sleep ended", kResumeCheckMs);
              requestLogSync();
              return 0;
            }
            bool stalled = false;
            bool restarted = false;
            for (const auto& output : server->outputs()) {
              if (const std::optional<std::string> stall = output->resumeStall()) {
                stalled = true;
                kLog.warn(
                    "output '{}': no frame presented {} ms after resume ({}, render_busy={})",
                    output->wlr()->name, kResumeCheckMs, *stall, fx_renderer_busy_since_ns(server->m_device.renderer()) != 0
                );
                if (!server->m_resumeRestarted && output->restartFlips()) {
                  kLog.warn("output '{}': its page flip was lost; switched it off and on", output->wlr()->name);
                  restarted = true;
                }
              }
            }
            // A lock client that waits on an unanswered frame callback never draws again: a frozen lock screen.
            if (const SessionLock* lock = server->sessionLock()) {
              const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch()
              )
                                        .count();
              for (const auto& surface : lock->surfaces()) {
                const Output* output = server->outputFromWlr(surface->output());
                if (output == nullptr || !output->wlr()->enabled || output->dpmsOff() || output->resumeStall()) {
                  continue;
                }
                if (const std::optional<std::string> stale = surface->staleFrameCallback(nowNs, kLockFrameStaleNs)) {
                  kLog.warn("output '{}': lock surface frame callback unanswered ({})", output->wlr()->name, *stale);
                }
              }
            }
            if (!stalled) {
              kLog.info("resume check: every shown output presented a frame");
            }
            requestLogSync();
            if (restarted) {
              server->m_resumeRestarted = true;
              wl_event_source_timer_update(server->m_resumeCheckTimer, kResumeCheckMs);
            } else if (stalled && greeterMode()) {
              // Nobody is logged in here, so a new greeter loses nothing: greetd starts one when this one ends.
              kLog.error("the login screen is stuck; ending it for a new one");
              wl_display_terminate(server->m_device.display());
            }
            return 0;
          },
          this
      );
    }
    m_resumeRestarted = false;
    wl_event_source_timer_update(m_resumeCheckTimer, kResumeCheckMs);
  }

  void Server::onPrepareForSleep(bool sleeping) {
    if (sleeping && m_appsBus != nullptr) {
      m_appsBus->setDriversAwake(false);
    }
    applyActivity(sleeping ? SessionEvent::Sleep : SessionEvent::Resume);
    if (sleeping && greeterMode() && m_sleepWatch != nullptr) {
      // The login screen has no session to lock and no lock client that would say so: the sleep must not wait for one.
      m_sleepWatch->ready();
    }
    if (!sleeping) {
      if (m_device.session() == nullptr || m_device.session()->active) {
        replaceLostRenderer();
      }
      darkenForSleep(false);
      checkFirstFrames();
    }
    if (m_notifySocket.empty()) {
      return;
    }
    // systemd-sleep freezes this process but not the user manager, which then kills it at resume.
    (void)notifyService(m_notifySocket, sleeping ? "WATCHDOG_USEC=0" : std::format("WATCHDOG_USEC={}", m_watchdogUsec));
    if (!sleeping) {
      (void)notifyService(m_notifySocket, "WATCHDOG=1");
    }
  }

  void Server::loadRestorePlacements(const std::filesystem::path& crashList) {
    for (const auto& window : readWindowList(crashList)) {
      const auto appId = window.is_object() ? window.find("app_id") : window.end();
      const auto saved = window.is_object() ? window.find("placement") : window.end();
      if (appId == window.end() || !appId->is_string() || appId->get_ref<const std::string&>().empty()
          || saved == window.end()) {
        continue;
      }
      if (std::optional<SessionPlacement> placement = sessionPlacementFrom(*saved)) {
        m_restorePlacements.push_back({.appId = appId->get<std::string>(), .placement = std::move(*placement)});
      }
    }
    m_restorePlacementDeadlineMs = m_animationLoop->uptimeMs() + 120000;
  }

  void Server::applyRestorePlacement(std::string_view appId, ResolvedWindowRule& rule, bool consume) {
    if (m_restorePlacements.empty() || m_animationLoop->uptimeMs() > m_restorePlacementDeadlineMs) {
      m_restorePlacements.clear();
      return;
    }
    const auto it = std::ranges::find(m_restorePlacements, appId, &RestorePlacement::appId);
    if (it == m_restorePlacements.end()) {
      return;
    }
    applySessionPlacement(it->placement, rule);
    if (consume) {
      m_restorePlacements.erase(it);
    }
  }

  void Server::xdgSessionWindowUnmapping(wlr_xdg_toplevel* toplevel) {
    if (toplevel != nullptr && m_xdgSessions != nullptr) {
      m_xdgSessions->windowUnmapping(toplevel);
    }
  }

  void Server::applyXdgSessionPlacement(wlr_xdg_toplevel* toplevel, ResolvedWindowRule& rule, bool consume) {
    if (toplevel == nullptr || m_xdgSessions == nullptr) {
      return;
    }
    if (const std::optional<SessionPlacement> placement = m_xdgSessions->placementFor(toplevel, consume)) {
      applySessionPlacement(*placement, rule);
    }
  }

  std::string Server::lockFilePath() {
    return xdg::runtimeDir() + "/andromeda/locked";
  }

  // The previous compositor stopped while the session was locked: the lock blank covers every output from its first
  // frame and only a lock client's unlock ends it. Without a lock client in 10 s the session ends. Any other exit
  // (a failed start, SIGTERM, a lost DRM backend) keeps the lock file, so the next start is locked too.
  void Server::enterRestartLock() {
    kLog.warn("the session was locked when the compositor stopped; it stays locked until a lock client unlocks");
    applyActivity(SessionEvent::RestartLock);
    // No layout exists yet; until updateLockBlank sizes the blank to it, cover any position an output can take.
    m_layers.coverWithLockBlank();
    m_layers.setLockBlankEnabled(true);
    m_desktopShell->sendRelock();
  }

  namespace {
    // Lets the output present the frame with the shell's first surfaces before a slow device blocks the loop.
    constexpr int kInputStartAfterFrameMs = 50;
    constexpr int kInputStartFallbackMs = 1500;
  } // namespace

  void Server::scheduleInputStart(int delayMs) {
    if (m_inputStartTimer == nullptr) {
      m_inputStartTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onInputStartTimer, this);
    }
    wl_event_source_timer_update(m_inputStartTimer, delayMs);
  }

  void Server::layerSurfaceMapped() {
    if (m_inputStart != InputStart::Started && !m_shellFrameSeen) {
      m_shellFrameSeen = true;
      scheduleInputStart(kInputStartAfterFrameMs);
    }
  }

  void Server::firstPictureShown() {
    m_firstPictureShown = true;
    if (m_inputStart == InputStart::Deferred) {
      startInput(true);
    }
  }

  void Server::loginPictureLeft() {
    if (desktopCovered()) {
      return;
    }
    m_cursor->leaveLoginPlace();
    // An output can drop its picture in the middle of a commit, and a focus change decides about HDR and draws anew.
    if (!m_sessionState.stopping() && m_loginFocusIdle == nullptr) {
      m_loginFocusIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_device.display()), onLoginFocusIdle, this);
      if (m_loginFocusIdle == nullptr) {
        kLog.error("failed to register the idle source that gives the keyboard after the login picture");
      }
    }
  }

  void Server::onLoginFocusIdle(void* data) {
    auto* self = static_cast<Server*>(data);
    self->m_loginFocusIdle = nullptr;
    self->giveLoginFocus();
  }

  void Server::giveLoginFocus() {
    if (m_loginFocusIdle != nullptr) {
      wl_event_source_remove(m_loginFocusIdle);
      m_loginFocusIdle = nullptr;
    }
    if (desktopCovered() || sessionLocked()) {
      return;
    }
    // Whoever took the keyboard since the picture left keeps it.
    if (m_seat->wlr()->keyboard_state.focused_surface == nullptr
        && (exclusiveKeyboardLayer() != nullptr || !m_keyboards->enterWaiting())) {
      refocus();
    }
    if (wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat->wlr()); keyboard != nullptr && m_eisInput != nullptr) {
      m_eisInput->updateModifiers(keyboard->modifiers);
    }
  }

  int Server::onInputStartTimer(void* data) {
    auto* self = static_cast<Server*>(data);
    if (self->m_inputStart == InputStart::Deferred) {
      self->startInput(false);
    } else if (self->m_inputStart == InputStart::PointersOnly) {
      self->m_inputStart = InputStart::Started;
      wlr_libinput_backend_pointers_only(self->m_libinputBackend, false);
    }
    if (!self->desktopCovered()) {
      self->m_cursor->leaveLoginPlace();
    }
    return 0;
  }

  void Server::startInput(bool pointersOnly) {
    wlr_libinput_backend_pointers_only(m_libinputBackend, pointersOnly);
    const bool ok = wlr_backend_start(m_libinputBackend);
    m_inputStart = ok && pointersOnly ? InputStart::PointersOnly : InputStart::Started;
    if (!ok) {
      wlr_log(WLR_ERROR, "failed to start the libinput backend; input devices are unavailable");
    }
    m_inputSettled.notify = onInputSettled;
    if (!ok || wlr_libinput_backend_add_settled_listener(m_libinputBackend, &m_inputSettled)) {
      inputSettled();
    }
  }

  void Server::onInputSettled(wl_listener* listener, void* /*data*/) {
    Server* self = wl_container_of(listener, self, m_inputSettled);
    wl_list_remove(&listener->link);
    self->inputSettled();
  }

  // The lid switch reported its initial position while its device was added: publish the settled aggregate now.
  void Server::inputSettled() {
    m_lidState.setReady();
    reconcileLidState();
    warmChromeText(outputs());
  }

  bool Server::start(const char* startupCmd) {
    // Glass programs hold ~10 MB of driver memory; with reduce_transparency nothing draws them, so they link on first use.
    m_lockFileManaged = !m_nested && isDirectSystemdService(getpid(), std::getenv("SYSTEMD_EXEC_PID"));
    if (m_lockFileManaged) {
      // Present from start to clean exit: finding it means the previous compositor crashed.
      const std::string running = xdg::runtimeDir() + "/andromeda/running";
      if (access(running.c_str(), F_OK) == 0) {
        m_desktopShell->setRestarted();
        // The first save after start overwrites session.json; restore reads the list from before the crash.
        const std::filesystem::path dir = std::filesystem::path(xdg::stateHome()) / "andromeda";
        std::error_code error;
        std::filesystem::copy_file(
            dir / "session.json", dir / "session-crash.json", std::filesystem::copy_options::overwrite_existing, error
        );
        loadRestorePlacements(dir / "session-crash.json");
      }
      if (const std::string state = xdg::stateHome(); !state.empty()) {
        m_windowList = openWindowList(std::filesystem::path(state) / "andromeda" / "session.json");
      }
      mkdir(running.substr(0, running.rfind('/')).c_str(), 0700);
      if (const int fd = open(running.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600); fd >= 0) {
        close(fd);
      }
    }
    if (std::ifstream file(lockFilePath()); m_lockFileManaged && file) {
      // A new login authenticated at the greeter; a lock file from an earlier login is stale.
      std::string session;
      std::getline(file, session);
      if (session.empty() || session == (std::getenv("XDG_SESSION_ID") ?: "")) {
        enterRestartLock();
      } else {
        unlink(lockFilePath().c_str());
      }
    }
    if (const std::optional<std::string> name = adoptListenSocket(m_device.display())) {
      if (name->empty()) {
        return false;
      }
      m_socketName = *name;
      m_waylandSocketAdopted = true;
      if (!claimWaylandLock()) {
        kLog.warn("another compositor holds the lock of {}: it may take the name from systemd's socket", m_socketName);
      }
      // systemd passes the same listening socket after a restart even when its path was deleted meanwhile.
      if (const std::string path = waylandSocketPath(""); !ipc::unixPathListens(path)) {
        struct stat st {};
        if (lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
          unlink(path.c_str());
        }
        if (recoverWaylandSocket()) {
          kLog.warn("{} had no listener: recreated", path);
        } else {
          kLog.error("{} has no listener and could not be recreated; new clients cannot connect", path);
        }
      }
    } else if (const std::optional<uint32_t> session = agentSession()) {
      m_socketName = std::format("wayland-agent-{}", *session);
      if (wl_display_add_socket(m_device.display(), m_socketName.c_str()) != 0) {
        wlr_log(WLR_ERROR, "failed to add Wayland socket %s", m_socketName.c_str());
        return false;
      }
    } else {
      const char* socket = wl_display_add_socket_auto(m_device.display());
      if (socket == nullptr) {
        wlr_log(WLR_ERROR, "failed to add Wayland socket");
        return false;
      }
      m_socketName = socket;
      struct stat lock {};
      // The lock libwayland holds for this name: a recovery may reuse it.
      if (stat(waylandSocketPath(".lock").c_str(), &lock) == 0) {
        m_waylandLockIno = lock.st_ino;
      }
    }

    // Under systemd readiness the environment import (~85 ms at login) forks before the backend starts: it overlaps VT
    // activation, DRM and EGL setup. It needs every exported variable, DISPLAY included.
    m_applicationScopesRequired = !m_nested && isDirectSystemdService(getpid(), std::getenv("SYSTEMD_EXEC_PID"));
    const char* inheritedNotifySocket = std::getenv("NOTIFY_SOCKET");
    const std::string notifySocket =
        m_applicationScopesRequired && inheritedNotifySocket != nullptr ? inheritedNotifySocket : "";
    unsetenv("NOTIFY_SOCKET");
    m_notifySocket = notifySocket;
    // Point new clients at us. Drop WAYLAND_SOCKET so children do not keep the
    // parent compositor connection (libwayland prefers it over WAYLAND_DISPLAY).
    setenv("WAYLAND_DISPLAY", m_socketName.c_str(), true);
    unsetenv("WAYLAND_SOCKET");
    kLog.info("running on WAYLAND_DISPLAY={}", m_socketName);

    setenv(
        "ANDROMEDA_SOCKET",
        (xdg::runtimeDir() + "/andromeda-" + m_socketName + ".sock").c_str(), true
    );
    setenv("XDG_CURRENT_DESKTOP", "andromeda", 1);
    setenv("XDG_SESSION_DESKTOP", "andromeda", 1);
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    // Qt 6.6+ apps reconnect to a restarted compositor and keep their windows (docs/resilience.md §2).
    setenv("QT_WAYLAND_RECONNECT", "1", 0);
    // Every toolkit uses the portal, so file pickers are ours (mockup files-v2-live §13): GTK 3, Firefox and Electron
    // read GTK_USE_PORTAL, GTK 4 GDK_DEBUG=portals, Qt 5/6 the xdgdesktopportal platform theme; Chromium uses the
    // FileChooser portal on its own when the portal is there. A value the user set wins.
    setenv("GTK_USE_PORTAL", "1", 0);
    setenv("GDK_DEBUG", "portals", 0);
    setenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal", 0);

    // Export cursor settings so X11 clients and toolkit clients pick up the
    // compositor's configured cursor.
    const auto& cursorCfg = config().input.cursor;
    const std::string cursorSize = std::to_string(cursorCfg.size);
    setenv("XCURSOR_SIZE", cursorSize.c_str(), 1);
    if (!cursorCfg.theme.empty()) {
      setenv("XCURSOR_THEME", cursorCfg.theme.c_str(), 1);
    }

    // Create the Xwayland server before session services and autostart so X11
    // applications can connect. It starts lazily: the X display socket exists
    // now, and Xwayland itself spawns when the first X client connects.
    // EisInput serves the Xwayland input socket and the granted RemoteDesktop sessions, so it exists without Xwayland.
    m_eisInput = std::make_unique<EisInput>(m_policy);
    if (sessionLocked()) {
      m_eisInput->setSessionLocked(true);
    }
    m_eisInput->setAuthenticate([this](pid_t peer) {
      return m_xwayland != nullptr && m_xwayland->authenticateInputPeer(peer);
    });
    m_eisInput->setAuthorize([this](uint64_t id, std::string_view name) { requestInputEmulation(id, name); });
    m_eisInput->setAuthorizationCancelled([this](uint64_t id) { cancelInputEmulation(id); });
    if (config().general.xwayland) {
      m_xwayland = std::make_unique<Xwayland>(m_policy, m_compositor);
      if (m_xwayland->available() && m_xwayland->setInputSocket(m_eisInput->socketFd())) {
        setenv("DISPLAY", m_xwayland->displayName(), 1);
      } else {
        m_xwayland.reset();
      }
    }

    // Under systemd readiness the import starts here. Otherwise its script starts andromeda-session.target, so it
    // starts after the backend and IPC are up.
    if (!notifySocket.empty() && !startEnvironmentImport()) {
      return false;
    }
    // After the import fork: the child must not inherit the locks of a thread that links.
    if (!fx_renderer_warm_programs(m_device.renderer(), !config().appearance.reduceTransparency)) {
      kLog.warn("could not start to link the glass and texture shaders; they link on first draw");
    }

    // These are delivered through the event loop, not a signal handler, so the shutdown path is ordinary code. Note the
    // side effect: wl_event_loop_add_signal blocks the signal process-wide, and a blocked mask survives fork and exec,
    // so every fork below must clear it before handing off to a child.
    wl_event_loop* loop = wl_display_get_event_loop(m_device.display());
    m_signalSources[0] = wl_event_loop_add_signal(loop, SIGINT, onTerminateSignal, this);
    m_signalSources[1] = wl_event_loop_add_signal(loop, SIGTERM, onTerminateSignal, this);
    if (m_applicationScopesRequired) {
      m_systemdRunExecutable = resolveExecutable("systemd-run");
      m_systemctlExecutable = resolveExecutable("systemctl");
      m_systemdControlEnvironment = captureSystemdControlEnvironment();
      const std::string ownerUnit = currentSystemdUnit();
      m_sessionShutdownAvailable = ownerUnit == "andromeda.service" && !m_systemctlExecutable.empty();
      if (m_systemdRunExecutable.empty()) {
        kLog.warn("application scope isolation unavailable: systemd-run was not found on PATH");
      } else if (ownerUnit.empty()) {
        kLog.warn("application scope isolation unavailable: cannot identify the compositor unit");
      } else {
        m_applicationScopePartOfProperty = "--property=PartOf=andromeda-session.target";
        m_applicationScopeAfterProperty = "--property=After=" + ownerUnit;
        m_applicationScopeEnvironmentArguments = applicationScopeEnvironmentArguments(config().environment.variables);
        kLog.info("application processes will use transient scopes under app.slice");
      }
    }

    // See kBackgroundFrameIntervalMs and Server::onBackgroundFrameTimer.
    m_backgroundFrameTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onBackgroundFrameTimer, this);
    armBackgroundFrameTimer();
    m_launchBusyTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onLaunchBusyTimer, this);
    m_systemdUnits = std::make_unique<SystemdUnits>(wl_display_get_event_loop(m_device.display()));
    // ANDROMEDA_QOS_DISABLE=1: no QoS tiers, for the with/without measurement (tests/qos-contention.sh).
    const char* qosDisable = std::getenv("ANDROMEDA_QOS_DISABLE");
    if (m_systemdUnits->active() && (qosDisable == nullptr || std::string_view(qosDisable) != "1")) {
      m_qos = std::make_unique<qos::Controller>(wl_display_get_event_loop(m_device.display()), *m_systemdUnits, m_applicationScopesRequired, [this] {
        qos::Snapshot snapshot;
        snapshot.game = fullscreenGame() != nullptr;
        for (const auto& view : views()) {
          if (view->mapped()) {
            snapshot.windows.push_back(
                {.pid = view->pid(),
                 .hidden = !view->presenceFacts().drawsFrames,
                 .screenCast = viewCaptured(*view),
                 .rule = view->qosRule(),
                 .adoptable = !view->xwayland() && view->rootSurface() != nullptr
                     && (m_desktopShell == nullptr
                         || !m_desktopShell->boundBy(wl_resource_get_client(view->rootSurface()->resource))),
                 .thawShown = m_windowSwitchers > 0
                     || (view->workspace() != nullptr && view->workspace()->group()->slideShows(view->workspace())),
                 .appId = view->appId() != nullptr ? view->appId() : ""}
            );
          }
        }
        if (m_idleInhibitManager != nullptr) {
          wlr_idle_inhibitor_v1* inhibitor;
          wl_list_for_each(inhibitor, &m_idleInhibitManager->inhibitors, link) {
            View* view = View::fromSurface(wlr_surface_get_root_surface(inhibitor->surface));
            snapshot.idleInhibitorPids.push_back(view != nullptr ? view->pid() : surfaceClientPid(inhibitor->surface));
          }
        }
        if (m_desktopShell != nullptr) {
          snapshot.shellPids = m_desktopShell->clientPids();
        }
        // A frozen screen reader leaves its user with nothing, so its scope is never tracked either.
        if (m_screenReader != nullptr && m_screenReader->pid() > 0) {
          snapshot.shellPids.push_back(m_screenReader->pid());
        }
        if (m_desktopShell != nullptr) {
          for (const auto& [pid, flags] : m_desktopShell->appActivities()) {
            snapshot.activity.push_back(
                {.pid = static_cast<pid_t>(pid),
                 .audio = (flags & DesktopShell::kActivityAudio) != 0,
                 .call = (flags & DesktopShell::kActivityCall) != 0,
                 .userWork = (flags & DesktopShell::kActivityUserWork) != 0,
                 .trayItem = (flags & DesktopShell::kActivityTrayItem) != 0}
            );
          }
        }
        if (m_xdgActivation != nullptr) {
          wlr_xdg_activation_token_v1* token;
          wl_list_for_each(token, &m_xdgActivation->tokens, link) {
            if (const auto* watch = static_cast<const ActivationTokenWatch*>(token->data);
                watch != nullptr) {
              snapshot.opensUnknown = snapshot.opensUnknown || watch->opensUnknown;
              if (!watch->openTarget.empty()) {
                snapshot.openTargets.push_back(watch->openTarget);
              }
            }
          }
        }
        snapshot.freezeBackgroundApps = config().general.freezeBackgroundApps;
        snapshot.freezeHiddenApps = config().general.freezeHiddenApps;
        snapshot.optimizeBackgroundApps = config().general.optimizeBackgroundApps;
        return snapshot;
      });
      m_appsBus = std::make_unique<AppsBus>(
          m_device.display(), [this] { handleConfigReload(reloadConfig()); },
          [this] {
            for (const auto& output : outputs()) {
              output->applyRefreshCap();
            }
          }
      );
      if (m_screenActivity != nullptr) {
        m_appsBus->setIdle(m_screenActivity->idle());
        m_appsBus->setActivity(activityName(m_sessionState.activity()));
        m_screenActivity->setIdleListener([this](bool idle) {
          if (m_appsBus != nullptr) {
            m_appsBus->setIdle(idle);
          }
        });
      }
      if (m_applicationScopesRequired) {
        // The reply comes after autostart spawns: their launch weight stays.
        m_qos->resetAppUnits([this](const std::string& unit) {
          return m_cpuBoost != nullptr && m_cpuBoost->launching(unit);
        });
      }
    }
    m_cpuBoost = std::make_unique<CpuBoost>(
        wl_display_get_event_loop(m_device.display()), *m_systemdUnits,
        [this](const std::string& unit) { return m_qos != nullptr && m_qos->launchEnded(unit); }
    );
    // Armed only while a hidden window has a background_render rule (see Server::armBackgroundRenderTimer).
    m_backgroundRenderTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onBackgroundRenderTimer, this);
    if (!greeterMode() && !agentSession()) {
      m_agentSessions = std::make_unique<agent::Sessions>(m_policy, m_systemdUnits.get(), m_socketName);
    }
    // The login screen exposes no control socket.
    if (!greeterMode()) {
      m_frontDoor->listen(m_socketName);
      m_provider = std::make_unique<Provider>(m_policy, m_socketName);
      if (const std::string runtimeDir = xdg::runtimeDir(); !runtimeDir.empty()) {
        m_socketRecovery = std::make_unique<SocketRecovery>(wl_display_get_event_loop(m_device.display()), runtimeDir);
        if (m_waylandLockIno != 0 || m_waylandSocketAdopted) {
          m_socketRecovery->watch(m_socketName, [this] { return recoverWaylandSocket(); });
        }
        m_socketRecovery->watch("andromeda-" + m_socketName + ".sock", [this] { return m_frontDoor->rebind(); });
      }
      // A pointer or animation can change a snapshot every frame; subscribers hear about it at most once per 16 ms.
      constexpr int kIpcSnapshotIntervalMs = 16;
      wl_event_loop* loop = wl_display_get_event_loop(m_device.display());
      m_ipcWindowsPacer = std::make_unique<EventPacer>(loop, kIpcSnapshotIntervalMs, [this] { emitIpcWindowsEvent(); });
      m_ipcWorkspacesPacer =
          std::make_unique<EventPacer>(loop, kIpcSnapshotIntervalMs, [this] { emitIpcWorkspacesEvent(); });
      m_ipcLayersPacer = std::make_unique<EventPacer>(loop, kIpcSnapshotIntervalMs, [this] { emitIpcLayersEvent(); });
      m_ipcOutputsPacer = std::make_unique<EventPacer>(loop, kIpcSnapshotIntervalMs, [this] { emitIpcOutputsEvent(); });
    }
    // Under systemd readiness READY goes out before the backend starts, once IPC is bound and the import is done:
    // the shell starts while VT, DRM and EGL come up, and its first Wayland round trip waits for the event loop.
    if (!notifySocket.empty() && !reportReady()) {
      return false;
    }

    // The localed read can bus-activate localed (~75 ms at login): keyboards start on the default keymap and the
    // worker result reapplies them.
    m_keyboards->refreshSystemKeymap();
    if (!m_backendManager->activateHandoffSession()) {
      wlr_log(WLR_ERROR, "the session did not become active");
      return false;
    }
    struct StartChildren {
      wlr_backend* libinput = nullptr;
      bool ok = true;
    } children;
    if (wlr_backend_is_multi(m_backend)) {
      wlr_multi_for_each_backend(
          m_backend,
          [](wlr_backend* child, void* data) {
            auto* state = static_cast<StartChildren*>(data);
            if (wlr_backend_is_libinput(child)) {
              state->libinput = child;
            } else if (state->ok) {
              state->ok = wlr_backend_start(child);
            }
          },
          &children
      );
    } else {
      children.ok = wlr_backend_start(m_backend);
    }
    m_libinputBackend = children.libinput;
    if (!children.ok) {
      wlr_log(WLR_ERROR, "failed to start backend");
      return false;
    }
    m_backendManager->markStarted();
    if (m_libinputBackend != nullptr) {
      m_inputStart = InputStart::Deferred;
      scheduleInputStart(kInputStartFallbackMs);
    } else {
      warmChromeText(outputs());
    }

    // Move the mouse cursor to the first output with "focus_at_startup" enabled, if any.
    // A pointer the login screen left stays where it is.
    for (const auto& output : outputs()) {
      const OutputRule* rule = findOutputRule(config(), output->identity());
      if (rule == nullptr || !rule->focusAtStartup || !output->desktopEnabled() || m_cursor->hasLoginPlace()) {
        continue;
      }
      wlr_box box{};
      wlr_output_layout_get_box(outputLayout(), output->wlr(), &box);
      if (box.width <= 0 || box.height <= 0) {
        continue;
      }
      m_cursor->warpToPreservingFocus(box.x + box.width / 2.0, box.y + box.height / 2.0);
      break;
    }

    applyAssistConfig();
    m_magnifier->configure();
    m_globalShortcutService = std::make_unique<GlobalShortcutService>(m_policy);
    m_inputCapture = std::make_unique<InputCapture>(m_policy);
    m_inputCapture->setAuthorize([this](
                                     uint64_t id, std::string_view name, uint32_t persistMode, uint32_t capabilities,
                                     InputPermissionKind kind
                                 ) { requestInputCapture(id, name, persistMode, capabilities, kind); });
    m_inputCapture->setAuthorizationCancelled([this](uint64_t id) { cancelInputCapture(id); });
    m_inputCapture->setActiveChanged([this](bool active) { inputCaptureStateChanged(active); });
    for (const auto& keyboard : m_keyboards->all()) {
      if (!keyboard->virtualDevice()) {
        m_inputCapture->addKeyboard(keyboard->wlr());
      }
    }
    if (m_device.session() != nullptr) {
      m_sessionActive.notify = onSessionActive;
      wl_signal_add(&m_device.session()->events.active, &m_sessionActive);
    }

    if (notifySocket.empty() && !startEnvironmentImport()) {
      return false;
    }
    applyConfiguredEnvironment();

    if (m_inputStart == InputStart::Started) {
      m_lidState.setReady();
      reconcileLidState();
    }

    m_animationLoop->markStarted();
    m_startupRulesTimer = wl_event_loop_add_timer(loop, onStartupRulesTimer, this);
    if (m_startupRulesTimer != nullptr) {
      wl_event_source_timer_update(m_startupRulesTimer, kStartupRuleDurationMs);
    }

    m_configWatcher = std::make_unique<ConfigWatcher>(wl_display_get_event_loop(m_device.display()), [this] {
      if (const std::optional<ConfigReloadResult> result = reloadConfigIfChanged()) {
        handleConfigReload(*result);
      }
      refreshColorProfiles();
      watchFiles();
    });
    m_configBanner = std::make_unique<ConfigBanner>(m_device, m_screens, m_layers.banner());
    m_shellNotice = std::make_unique<ShellNotice>(m_policy, m_layers.banner(), m_nested);
    if (m_lockFileManaged && !greeterMode()) {
      m_shellNotice->shellMissing();
    }
    m_fpsOverlay = std::make_unique<FpsOverlay>(m_device, m_screens, m_layers.banner());
    m_screenCorners = std::make_unique<ScreenCorners>(m_screens, m_layers.screenCorners());
    watchFiles();
    showConfigDiagnostics();
    m_quitConfirm = std::make_unique<QuitConfirm>(m_policy, m_layers.quitConfirm());
    m_snapFlyout = std::make_unique<SnapFlyout>(m_policy, m_layers.snapFlyout());
    m_titleBarMotion = std::make_unique<TitleBarMotion>(*m_animationLoop, m_screens);
    m_snapAssist = std::make_unique<SnapAssist>(m_policy, m_layers.snapAssist());
    m_snapFlyout->setOnSnapped([this](View& view, SnapZone zone) { m_snapAssist->start(view, zone); });
    m_startupCmd = startupCmd;
    return m_startPhase == StartPhase::ImportingEnvironment || finishStart();
  }

  bool Server::startEnvironmentImport() {
    // A compositor in another user unit (a headless test or bench) must not overwrite the session's environment.
    std::string sessionUnit = "andromeda.service";
#ifdef ANDROMEDA_TEST_IPC
    if (const char* testUnit = std::getenv("ANDROMEDA_TEST_SESSION_UNIT"); testUnit != nullptr) {
      sessionUnit = testUnit;
    }
#endif
    if (m_nested || busOfAnotherSession() || (m_applicationScopesRequired && currentSystemdUnit() != sessionUnit)) {
      return true;
    }
    // The child keeps the inherited PATH and bus addresses: applyConfiguredEnvironment() runs after the fork.
    const int completion = startShellCommand(sessionEnvironmentCommand(!m_notifySocket.empty()));
    if (completion >= 0 && !m_notifySocket.empty()) {
      // reportReady() waits for it.
      m_environmentImportFd = completion;
      return true;
    }
    if (completion >= 0) {
      m_environmentImport = wl_event_loop_add_fd(
          wl_display_get_event_loop(m_device.display()), completion, WL_EVENT_READABLE, onEnvironmentImported, this
      );
      if (m_environmentImport == nullptr) {
        close(completion);
        errno = ENOMEM;
      }
    }
    if (m_environmentImport != nullptr) {
      m_startPhase = StartPhase::ImportingEnvironment;
      return true;
    }
    kLog.error("session environment synchronization failed: {}", std::strerror(errno));
    return m_notifySocket.empty();
  }

  bool Server::reportReady() {
    if (m_environmentImportFd >= 0 && !shellCommandSucceeded(std::exchange(m_environmentImportFd, -1))) {
      kLog.error("managed session setup failed before reporting readiness: {}", std::strerror(errno));
      return false;
    }
    if (!notifyServiceReady(m_notifySocket)) {
      kLog.error("failed to report session readiness: {}", std::strerror(errno));
      return false;
    }
    startWatchdog(m_notifySocket);
    return true;
  }

  int Server::onEnvironmentImported(int fd, uint32_t /*mask*/, void* data) {
    auto* server = static_cast<Server*>(data);
    const bool imported = shellCommandSucceeded(fd);
    const int importError = errno;
    wl_event_source_remove(std::exchange(server->m_environmentImport, nullptr));
    if (!imported) {
      kLog.error("session environment synchronization failed: {}", std::strerror(importError));
    }
    if (!server->finishStart()) {
      server->m_startPhase = StartPhase::Failed;
      wl_display_terminate(server->m_device.display());
    }
    return 0;
  }

  bool Server::finishStart() {
    m_startPhase = StartPhase::Started;
    const char* startupCmd = m_startupCmd;
    if (greeterMode()) {
      // The greeter session runs the greeter alone and ends with it; config autostart does not apply.
      // Under greetd's hand-off the greeter stays up after its client finishes, until greetd ends the greeter session
      // once the user session drew its first frame: exiting earlier leaves no DRM master, and the kernel puts its
      // console back on screen. The session process is our parent, so its exit ends us.
      // A greeter that failed started no session, so greetd ends nobody: staying would leave its last frame on screen
      // with no pointer and no way to log in. Ending here makes greetd start a new greeter.
      const bool handoff = std::getenv("GREETD_HANDOFF") != nullptr;
      if (handoff) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
      }
      m_greeterChild = std::make_unique<GreeterChild>(
          wl_display_get_event_loop(m_device.display()), startupCmd, [this, handoff](bool endedWell) {
            if (!handoff || !endedWell) {
              wl_display_terminate(m_device.display());
            }
          }
      );
      return m_greeterChild->running();
    }
    if (startupCmd != nullptr) {
      spawn(startupCmd);
    }
    for (const std::string& command : config().general.autostart) {
      spawn(command.c_str());
    }
    return true;
  }

  void Server::reloadUserConfig() {
    const bool plain = configStore().plain();
    configStore().setPlain(false);
    const ConfigReloadResult result = reloadConfig();
    // Settings that do not load leave the plain ones in place.
    configStore().setPlain(plain && !result.success);
    handleConfigReload(result);
    if (configuredWorkPending()) {
      // Also for what an earlier reload read: this one found nothing changed, and it is not on screen yet.
      noteConfiguredRequest();
    }
    if (!plain || !result.success) {
      return;
    }
    kLog.info("the user's settings are back after a plain start");
    if (m_desktopShell != nullptr) {
      (void)m_desktopShell->sendAction("plain-start off", KeybindSource::Program);
    }
    for (const std::string& command : config().general.autostart) {
      spawn(command.c_str());
    }
  }

  void Server::showConfigDiagnostics() {
    std::vector<ConfigDiagnostic> diagnostics = configDiagnostics();
    if (config().general.xwayland && m_xwayland == nullptr) {
      ConfigDiagnostic diagnostic;
      diagnostic.severity = ConfigDiagnostic::Severity::Warning;
      diagnostic.message =
          "general.xwayland is enabled, but the Xwayland server could not be created; X11 applications will not work";
      diagnostics.push_back(std::move(diagnostic));
    }
    if (m_screenReader != nullptr && !m_screenReader->notice().empty()) {
      ConfigDiagnostic diagnostic;
      diagnostic.severity = ConfigDiagnostic::Severity::Warning;
      diagnostic.message = m_screenReader->notice();
      diagnostics.push_back(std::move(diagnostic));
    }
    for (const auto& output : outputs()) {
      const OutputIdentity identity = output->identity();
      for (const std::string& table : shadowedRootOutputTables(config(), configRootOutputTables(), identity)) {
        ConfigDiagnostic diagnostic;
        diagnostic.severity = ConfigDiagnostic::Severity::Warning;
        diagnostic.file = configRootPath().string();
        diagnostic.message = std::format(
            "[output.{0}] sets nothing: [output.'{1}'] names this display by descriptor and wins whole; rename "
            "[output.{0}] to [output.'{1}']",
            table, outputDescriptor(identity)
        );
        diagnostics.push_back(std::move(diagnostic));
      }
    }
    if (m_desktopShell != nullptr && m_desktopShell->sendAction(configDiagnosticsAction(diagnostics), KeybindSource::Program)) {
      m_configBanner->hide();
      return;
    }
    m_configBanner->show(diagnostics);
  }

  void Server::markDirty(Dirty what) {
    m_dirty |= what;
    // Recording is only useful if a frame follows, so ask for one. Marking work
    // that nothing then flushes would simply never happen.
    for (const auto& output : outputs()) {
      if (output->wlr() != nullptr) {
        output->requestFrame();
      }
    }
  }

  void Server::relayoutBanner() {
    if (m_configBanner != nullptr) {
      m_configBanner->relayout();
    }
    if (m_shellNotice != nullptr) {
      m_shellNotice->relayout();
    }
  }

  void Server::relayoutQuitConfirm() {
    if (m_quitConfirm != nullptr) {
      m_quitConfirm->relayout();
    }
  }

  int Server::onTerminateSignal(int signal, void* data) {
    kLog.info("received signal {}, shutting down", signal);
    static_cast<Server*>(data)->stop();
    return 0;
  }

  bool Server::run() {
    StallProbe::setDeveloper(config().general.developerDiagnostics);
    const LoopThreadScope loopThread;
    wl_display_run(m_device.display());
    return m_startPhase != StartPhase::Failed;
  }

  void Server::stop() {
    if (!m_sessionState.stopping() && m_xdgSessions != nullptr) {
      m_xdgSessions->flush();
    }
    m_sessionState.setStopping();
    wl_display_terminate(m_device.display());
  }

  void Server::requestSessionExit() {
    if (m_sessionState.stopping() || m_sessionExit != SessionExit::Idle) {
      return;
    }
    if (!m_sessionShutdownAvailable) {
      stop();
      return;
    }
    if (m_sessionSavePending) {
      wl_event_source_timer_update(m_sessionSaveTimer, 0);
      saveSession();
    }
    // Logout hand-off (session/greetd patches): greetd starts the greeter in the background, and it takes the VT from
    // this session in one logind step. The desktop stays on screen until then; the shutdown runs while inactive.
    if (m_device.session() != nullptr && m_device.session()->active && scanout_keeper::requestLogout()
        && enterSessionExit(SessionExit::Handoff)) {
      return;
    }
    startSessionShutdown();
  }

  bool Server::enterSessionExit(SessionExit next) {
    if (next <= m_sessionExit) {
      kLog.error("session exit cannot go back from phase {} to {}", std::to_underlying(m_sessionExit),
                 std::to_underlying(next));
      return false;
    }
    m_sessionExit = next;
    if (m_sessionExitDeadline == nullptr) {
      m_sessionExitDeadline = wl_event_loop_add_timer(wl_display_get_event_loop(m_device.display()), onSessionExitDeadline, this);
      if (m_sessionExitDeadline == nullptr) {
        return false;
      }
    }
    // Handoff: the greeter starts in about a second; Requested: systemctl --no-block returns at once; Started: the
    // target stops the session units first.
    const int ms = next == SessionExit::Handoff ? 10'000 : next == SessionExit::Requested ? 5'000 : 30'000;
    wl_event_source_timer_update(m_sessionExitDeadline, ms);
    return true;
  }

  int Server::onSessionExitDeadline(void* data) {
    auto* self = static_cast<Server*>(data);
    switch (self->m_sessionExit) {
    case SessionExit::Idle:
      break;
    case SessionExit::Handoff:
      kLog.warn("the greeter did not take the display in 10 s; ending the session");
      self->startSessionShutdown();
      break;
    case SessionExit::Requested:
      kLog.error("systemctl did not answer the session shutdown request in 5 s; stopping the compositor directly");
      self->closeSessionExitResult();
      self->stop();
      break;
    case SessionExit::Started:
      kLog.error("the shutdown target did not stop the compositor in 30 s; stopping it directly");
      self->stop();
      break;
    }
    return 0;
  }

  void Server::closeSessionExitResult() {
    if (m_sessionExitResultSource != nullptr) {
      wl_event_source_remove(std::exchange(m_sessionExitResultSource, nullptr));
    }
    if (m_sessionExitResultFd >= 0) {
      close(std::exchange(m_sessionExitResultFd, -1));
    }
  }

  void Server::startSessionShutdown() {
    if (!enterSessionExit(SessionExit::Requested)) {
      stop();
      return;
    }
    int resultPipe[2]{-1, -1};
    if (pipe2(resultPipe, O_CLOEXEC | O_NONBLOCK) != 0) {
      kLog.error("cannot create session shutdown pipe: {}", std::strerror(errno));
      stop();
      return;
    }
    m_sessionExitResultSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(m_device.display()), resultPipe[0], WL_EVENT_READABLE,
        [](int fd, uint32_t mask, void* data) {
          auto* server = static_cast<Server*>(data);
          char result = 0;
          ssize_t size = 0;
          do {
            size = read(fd, &result, sizeof(result));
          } while (size < 0 && errno == EINTR);
          if (size < 0 && errno == EAGAIN && (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) == 0) {
            return 0;
          }
          server->closeSessionExitResult();
          if (size != 1 || result != 'x' || !server->enterSessionExit(SessionExit::Started)) {
            kLog.error("session shutdown request failed; stopping the compositor directly");
            server->stop();
          }
          return 0;
        },
        this
    );
    if (m_sessionExitResultSource == nullptr) {
      close(resultPipe[0]);
      close(resultPipe[1]);
      kLog.error("cannot monitor the session shutdown request");
      stop();
      return;
    }
    m_sessionExitResultFd = resultPipe[0];
    const std::string command = shellQuote(m_systemctlExecutable)
        + " --user start --job-mode=replace-irreversibly --no-block andromeda-shutdown.target 1>&2 && printf x";
    const pid_t pid = forkChild([&] {
      close(resultPipe[0]);
      if (dup2(resultPipe[1], STDOUT_FILENO) < 0
          || fcntl(STDOUT_FILENO, F_SETFD, 0) < 0
          || !closeChildFileDescriptors()
          || !restoreSystemdControlEnvironment(m_systemdControlEnvironment)) {
        _exit(1);
      }
      execShell(command.c_str());
      _exit(1);
    });
    if (pid < 0) {
      kLog.error("cannot fork the session shutdown request: {}", std::strerror(errno));
      stop();
    }
    close(resultPipe[1]);
  }

  HintRect& Server::insertHint() {
    if (m_insertHint == nullptr) {
      m_insertHint = std::make_unique<HintRect>(*m_animationLoop, m_layers.drag(), HintOrder::Bottom);
    }
    return *m_insertHint;
  }

  void Server::hideInsertHint() {
    if (m_insertHint != nullptr) {
      m_insertHint->hide();
    }
  }

  void Server::spawn(const char* command, const char* description, bool withActivationToken) {
    if (m_socketName.empty()) {
      wlr_log(WLR_ERROR, "cannot spawn before the Wayland socket exists");
      return;
    }

    const bool scopeRequired = m_applicationScopesRequired;
    if (scopeRequired
        && (m_systemdRunExecutable.empty()
            || m_applicationScopePartOfProperty.empty()
            || m_applicationScopeAfterProperty.empty())) {
      kLog.error("cannot launch application because systemd scope isolation is unavailable");
      return;
    }
    // A random suffix: a counter restarts with the compositor and collides with scopes that outlived it.
    const std::optional<std::string> scopeSuffix = scopeRequired ? private_state::randomHex(16) : std::string{};
    if (!scopeSuffix) {
      kLog.error("cannot launch application: no random scope name");
      return;
    }
    const std::string scopeUnitArgument = scopeRequired
        ? "--unit=app-andromeda-"
              + [&] {
                  const std::string app = scopeAppPart(command);
                  return app.empty() ? std::to_string(getpid()) : app;
                }()
              + "-" + *scopeSuffix + ".scope"
        : "";

    wlr_xdg_activation_token_v1* launchToken = nullptr;
    std::string launchTokenName;
    if (withActivationToken && m_xdgActivation != nullptr) {
      launchToken = wlr_xdg_activation_token_v1_create(m_xdgActivation);
      if (launchToken != nullptr) {
        trackActivationToken(launchToken, true);
        const char* name = wlr_xdg_activation_token_v1_get_name(launchToken);
        if (name != nullptr) {
          launchTokenName = name;
        }
      }
    }

    const char* launchWeight =
        !launchTokenName.empty() && m_cpuBoost != nullptr && m_cpuBoost->active() ? kLaunchWeightProperty : nullptr;
    const std::string scopeUnit = scopeRequired ? scopeUnitArgument.substr(std::string_view("--unit=").size()) : "";
    // The scope starts over the compositor's own bus connection; systemd-run is the fallback without one.
    std::array<int, 2> gate{-1, -1};
    const bool scopeOverBus = scopeRequired && m_systemdUnits != nullptr && m_systemdUnits->active()
        && pipe2(gate.data(), O_CLOEXEC) == 0;
    const relay_proxy::Environment proxyEnvironment = relayProxyEnvironment();
    const auto requested = std::chrono::steady_clock::now();
    const pid_t pid = forkChild([&] {
      if (scopeOverBus) {
        close(gate[1]);
        if (!awaitApplicationScope(gate[0], scopeUnit.c_str())) {
          _exit(1);
        }
      }
      if (scopeRequired) {
        if (!closeChildFileDescriptors() || !restoreSystemdControlEnvironment(m_systemdControlEnvironment)) {
          _exit(1);
        }
      }
      setenv("WAYLAND_DISPLAY", m_socketName.c_str(), 1);
      unsetenv("WAYLAND_SOCKET");
      unsetenv("LIBEI_SOCKET");
      if (m_xwayland != nullptr) {
        setenv("DISPLAY", m_xwayland->displayName(), 1);
      } else {
        // Avoid X11/XWayland fallback into the parent session.
        unsetenv("DISPLAY");
      }
      if (!launchTokenName.empty()) {
        setenv("XDG_ACTIVATION_TOKEN", launchTokenName.c_str(), 1);
        setenv("DESKTOP_STARTUP_ID", launchTokenName.c_str(), 1);
        setenv(kLaunchTokenEnvironment.data(), launchTokenName.c_str(), 1);
      } else {
        unsetenv("XDG_ACTIVATION_TOKEN");
        unsetenv("DESKTOP_STARTUP_ID");
        unsetenv(kLaunchTokenEnvironment.data());
      }
      for (const auto& [name, value] : proxyEnvironment) {
        setenv(name, value.c_str(), 1);
      }
      if (scopeOverBus) {
        applyApplicationScopeEnvironment(m_applicationScopeEnvironmentArguments);
      } else if (scopeRequired) {
        execApplicationInScope(
            m_systemdRunExecutable.c_str(), scopeUnitArgument.c_str(), m_applicationScopePartOfProperty.c_str(),
            m_applicationScopeAfterProperty.c_str(),
            m_applicationScopeEnvironmentArguments, command, launchWeight
        );
      }
      execShell(command);
      _exit(1);
    });
    if (pid < 0) {
      if (scopeOverBus) {
        close(gate[0]);
        close(gate[1]);
      }
      if (launchToken != nullptr) {
        wlr_xdg_activation_token_v1_destroy(launchToken);
      }
      wlr_log(WLR_ERROR, "fork failed");
      return;
    }
    if (launchToken != nullptr) {
      static_cast<ActivationTokenWatch*>(launchToken->data)->launchPid = pid;
    }

    if (scopeOverBus) {
      close(gate[0]);
      // Without a result byte the child exits: no scope, no launch.
      std::optional<std::uint64_t> cpuWeight;
      if (launchWeight != nullptr) {
        cpuWeight = kLaunchWeight;
      }
      startGatedScope(scopeUnit, pid, gate[1], "Andromeda application", cpuWeight, requested);
    }
    if (scopeRequired && launchWeight != nullptr) {
      m_cpuBoost->beginLaunch(launchTokenName, scopeUnitArgument.substr(std::string_view("--unit=").size()));
    }
    // A command line can hold a file name; the description names the app.
    const std::string what = description != nullptr ? description : std::format("{}", Private{command});
    kLog.info("{} '{}' on WAYLAND_DISPLAY={}", scopeRequired ? "launch requested for" : "spawned", what, m_socketName);
  }

  // Closes `gateWrite` once systemd answered; the child reads the result there, or end of file.
  void Server::startGatedScope(
      const std::string& unit, pid_t pid, int gateWrite, const char* description,
      std::optional<std::uint64_t> cpuWeight, std::chrono::steady_clock::time_point requested
  ) {
    const auto release = std::shared_ptr<int>(new int(gateWrite), [](const int* fd) {
      close(*fd);
      delete fd;
    });
    const SystemdUnits::ScopeOptions options{
        .description = description,
        .partOf = {"andromeda-session.target"},
        .after = {m_applicationScopeAfterProperty.substr(std::string_view("--property=After=").size())},
        .cpuWeight = cpuWeight,
    };
    const bool sent = m_systemdUnits->startScope(
        unit, pid,
        [release, unit, requested](bool ok) {
          const char result = ok ? '1' : '0';
          if (write(*release, &result, 1) != 1 || !ok) {
            kLog.error("cannot start application scope {}", unit);
            return;
          }
          const auto elapsed = std::chrono::steady_clock::now() - requested;
          kLog.info(
              "application scope {} started in {} us", unit,
              std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()
          );
        },
        options
    );
    if (!sent) {
      kLog.error("cannot request application scope {}", unit);
    }
  }

  pid_t Server::forkInOwnScope(
      std::string_view name, const char* description, const std::function<void()>& child, std::string* scope
  ) {
    std::string unit;
    std::array<int, 2> gate{-1, -1};
    if (m_applicationScopesRequired) {
      const std::optional<std::string> suffix = private_state::randomHex(16);
      if (suffix && m_systemdUnits != nullptr && m_systemdUnits->active() && !m_applicationScopeAfterProperty.empty()
          && pipe2(gate.data(), O_CLOEXEC) == 0) {
        unit = std::format("app-andromeda-{}-{}.scope", name, *suffix);
      } else {
        kLog.error("{} runs without a scope of its own: none can be requested", name);
      }
    }
    const auto requested = std::chrono::steady_clock::now();
    const pid_t pid = forkChild([&] {
      if (!unit.empty()) {
        close(gate[1]);
        // The program runs either way; the wait keeps what it starts inside the scope.
        (void)awaitApplicationScope(gate[0], unit.c_str());
      }
      child();
    });
    if (!unit.empty()) {
      close(gate[0]);
      if (pid < 0) {
        close(gate[1]);
      } else {
        startGatedScope(unit, pid, gate[1], description, std::nullopt, requested);
      }
    }
    if (scope != nullptr) {
      *scope = unit;
    }
    return pid;
  }

  void Server::updateSeatCapabilities() {
    // Backend teardown in ~Server destroys input devices after m_seat is gone.
    if (m_seat == nullptr) {
      return;
    }
    m_seat->updateCapabilities(!m_touchDevices.empty());
    if (m_inputMethodRelay != nullptr) {
      m_inputMethodRelay->touchScreensChanged();
    }
    inputDevicesChanged();
  }

  void Server::reconcileDynamicWorkspaces() {
    for (const auto& output : outputs()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->reconcileDynamic();
      }
    }
  }

  bool Server::tickAnimations(double nowMsec) {
    ANDROMEDA_ZONE("Server::tickAnimations");
    if (!m_animationLoop->begin(nowMsec)) {
      return m_animationLoop->active();
    }

    bool active = false;
    // No owner may go during the pass, and none does: finished pictures are freed below rather than from their own tick,
    // and no owner destroys another. The phase order is what makes that hold, since finishing the overview calls
    // focusView, which reorders the view registry after every view has already ticked.
    {
      const SceneUpdateBatch batch(m_layers.scene());
      active = m_animationLoop->tick(nowMsec, wlr_scene_hit_serial(m_layers.scene()));
    }

    std::erase_if(m_launchFeedback, [](const auto& entry) { return entry.second->finished(); });
    m_popupReturns.reap();
    closeSnapshots().reap();
    return active;
  }

#ifdef ANDROMEDA_TEST_IPC
  void Server::freezeAnimationClock() {
    // Ticking the frozen instant once more lets views re-sync their effects' clockAdvancing on the next frame.
    m_animationLoop->freeze();
    for (const auto& output : outputs()) {
      output->requestFrame();
    }
  }

  bool Server::advanceAnimationClock(uint64_t ms) {
    if (!m_animationLoop->frozen()) {
      return false;
    }
    // An action taken while frozen may have left its arrange for the next frame; run it now so the motion it starts
    // belongs to this instant. Every frame since the freeze ticked the same instant, which the tick skips as a repeat,
    // so an animation that began meanwhile has no start time yet. Tick once more at that instant to give it one.
    for (const auto& output : outputs()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->flushArrange();
      }
    }
    m_animationLoop->allowRepeat();
    tickAnimations(static_cast<double>(m_animationLoop->clockMsec()));
    m_animationLoop->advance(ms);
    for (const auto& output : outputs()) {
      output->requestFrame();
    }
    return true;
  }

  void Server::resumeAnimationClock() {
    m_animationLoop->resume();
    for (const auto& output : outputs()) {
      output->requestFrame();
    }
  }

  void Server::emitRendererLostForTest() { wl_signal_emit_mutable(&m_device.renderer()->events.lost, nullptr); }

  bool Server::injectPlaneCursor(std::string_view spec, std::string* error) {
    std::istringstream stream{std::string(spec)};
    std::string name;
    double x = 0.0;
    double y = 0.0;
    int visible = 0;
    std::uint64_t image = 0;
    // Geometry and hotspot default to the 24x24 hotspot-0 cursor, so existing checks keep working unchanged.
    int width = 24;
    int height = 24;
    int hotspotX = 0;
    int hotspotY = 0;
    if (!(stream >> name >> x >> y >> visible >> image)) {
      *error = "plane-cursor needs '<output> <x> <y> <visible> <image> [width height hotspot_x hotspot_y]'";
      return false;
    }
    if (!(stream >> width >> height >> hotspotX >> hotspotY)) {
      width = 24;
      height = 24;
      hotspotX = 0;
      hotspotY = 0;
    }
    for (const auto& output : outputs()) {
      if (name != output->wlr()->name) {
        continue;
      }
      output->setSyntheticPlaneCursorForTest(
          x, y, visible != 0, static_cast<std::uintptr_t>(image), width, height, hotspotX, hotspotY
      );
      wl_signal_emit_mutable(&output->wlr()->events.needs_frame, nullptr);
      return true;
    }
    *error = "no such output: " + name;
    return false;
  }
#endif

  bool Server::configuredWorkPending() const {
    return m_outputConfigurator->pending()
        || m_outputConfigurator->configWaiting()
        || std::ranges::any_of(outputs(), [](const auto& output) { return output->configuredWorkPending(); });
  }

  bool Server::settled() const {
    if (configuredWorkPending() || m_effects.preparing()) {
      return false;
    }
    if (m_animationLoop->active()) {
      return false;
    }
    for (const auto& view : views()) {
      if (view->effectSelectionPending() || !configureSettled(view->configureState())) {
        return false;
      }
    }
    for (const auto& output : outputs()) {
      // A dark output draws no frame, and its workspaces are arranged by the first one after it lights up.
      if (!output->wlr()->enabled) {
        continue;
      }
      if (fx_renderer_redraw_pending(m_device.renderer(), output->wlr()) || output->effectFrameLeft()) {
        return false;
      }
      const WorkspaceGroup* group = output->workspaceGroup();
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (const Workspace* workspace = group->workspaceAt(index);
            workspace != nullptr && workspace->arrangePending()) {
          return false;
        }
      }
    }
    return true;
  }

  void Server::dismissSnapChrome() {
    if (m_snapFlyout != nullptr && m_snapFlyout->active()) {
      m_snapFlyout->close(false);
    }
    if (m_snapAssist != nullptr) {
      m_snapAssist->end(false);
    }
  }

  std::vector<View*> Server::snapGroupMates(const View* view) {
    return m_snapAssist != nullptr ? m_snapAssist->groupMates(view) : std::vector<View*>{};
  }

  void Server::viewUnmapped(const View* view) {
    // The flyout's view reference clears later in the unmap; left open it would keep the sheet and its keys with no
    // window.
    if (m_snapFlyout != nullptr && m_snapFlyout->active() && m_snapFlyout->view() == view) {
      m_snapFlyout->close(false);
    }
  }

  void Server::viewHidden(const View* view) {
    if (m_desktopShell != nullptr) {
      m_desktopShell->viewHidden(view);
    }
  }

  void Server::showWindowMenu(const View& view, double lx, double ly) {
    if (m_desktopShell != nullptr) {
      m_desktopShell->showWindowMenu(view, lx, ly);
    }
  }

  void Server::outputFrozen() {
    if (m_desktopShell != nullptr) {
      m_desktopShell->outputFrozen();
    }
  }

  void Server::outputPresented(wlr_output* output, const wlr_output_event_present& event) {
    if (m_fpsOverlay != nullptr && m_fpsOverlay->visible()) {
      m_fpsOverlay->onPresent(output, event);
    }
  }

  const wlr_surface* Server::keyboardSurface() const {
    return m_keyboardLift != nullptr ? m_keyboardLift->surface() : nullptr;
  }

  std::optional<wlr_box> Server::settleKeyboard(const Output& output) {
    return m_keyboardLift != nullptr ? m_keyboardLift->settle(output) : std::nullopt;
  }

  void Server::showScreenCorners(const wlr_output* output, bool shown) {
    if (m_screenCorners != nullptr) {
      m_screenCorners->setShown(output, shown);
    }
  }

  std::string_view Server::tearingBlocker() const {
    if (m_configBanner != nullptr && m_configBanner->visible()) {
      return "configuration banner visible";
    }
    if (m_shellNotice != nullptr && m_shellNotice->visible()) {
      return "missing shell notice visible";
    }
    if (m_quitConfirm != nullptr && m_quitConfirm->visible()) {
      return "quit confirmation visible";
    }
    return {};
  }

  void Server::openSnapLayouts(View& view, bool keyboard, std::optional<std::pair<int, int>> at) {
    if (m_snapFlyout == nullptr || !view.canSnap()) {
      return;
    }
    const wlr_box usable = view.floatingUsableArea();
    const wlr_box& box = view.presentedBox();
    // Rulebook 9.9: the popover hangs below the maximize button, centred on it, clamped to the output.
    const int offset = scaledChrome(Tokens::componentPopoverOffset);
    const auto button = view.ssdButtonBox(TitleBarButton::Maximize);
    const auto [x, y] = at.value_or(
        button ? std::pair{button->x + button->width / 2, button->y + button->height + offset}
               : std::pair{box.x + box.width / 2, box.y + offset}
    );
    m_snapFlyout->open(view, x, y, usable, keyboard);
  }
} // namespace andromeda

namespace andromeda {

  FocusPort& Server::focusPort() const { return *m_focus; }
  void Server::focusView(View* view, FocusReason reason) { m_focus->focusView(view, reason); }
  void Server::restoreActivatedViewKeyboardFocus() { m_focus->restoreActivatedViewKeyboardFocus(); }
  View* Server::viewAt(double lx, double ly, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer) {
    return m_focus->viewAt(lx, ly, surface, sx, sy, layer);
  }
  std::optional<SsdFrameHit> Server::ssdFrameAt(double lx, double ly) const { return m_focus->ssdFrameAt(lx, ly); }
  void Server::refocus() { m_focus->refocus(); }
  void Server::refocus(Output* preferred) { m_focus->refocus(preferred); }
  void Server::refocusExplicit(Output* preferred) { m_focus->refocusExplicit(preferred); }
  void Server::clearKeyboardFocus() { m_focus->clearKeyboardFocus(); }
  void Server::clearNormalFocus() { m_focus->clearNormalFocus(); }
  void Server::deactivateViews(View* except) { m_focus->deactivateViews(except); }
  LayerSurface* Server::exclusiveKeyboardLayer() const { return m_focus->exclusiveKeyboardLayer(); }

} // namespace andromeda
