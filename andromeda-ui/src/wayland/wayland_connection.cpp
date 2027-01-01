#include "wayland/wayland_connection.h"

#include "core/log.h"
#include "core/process/process_fds.h"
#include "core/deferred_call.h"
#include "cursor-shape-v1-client-protocol.h"
#include "pointer-gestures-unstable-v1-client-protocol.h"
#include "dsk-app-menu-v1-client-protocol.h"
#include "dsk-surface-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "ext-idle-notify-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "hyprland-focus-grab-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "protocols/xdg_dirs.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "util/string_utils.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "wayland/drag_and_drop.h"
#include "wayland/drag_icon_surface.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/popup_surface.h"
#include "wayland/subsurface.h"
#include "wayland/toplevel_surface.h"
#include "wayland/primary_selection.h"
#include "primary-selection-unstable-v1-client-protocol.h"
#include "wayland/hyprland/focus_grab_service.h"
#include "wayland/layer_surface.h"
#include "wayland/text_input_service.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-system-bell-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-toplevel-tag-v1-client-protocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace {

  constexpr std::uint32_t kCompositorVersion = 4;
  // 9: wl_pointer.axis_relative_direction.
  constexpr std::uint32_t kSeatVersion = 9;
  constexpr std::uint32_t kShmVersion = 1;
  constexpr std::uint32_t kSubcompositorVersion = 1;
  constexpr std::uint32_t kLayerShellVersion = 4;
  constexpr std::uint32_t kXdgOutputManagerVersion = 3;
  constexpr std::uint32_t kXdgWmBaseVersion = 6;
  constexpr std::uint32_t kCursorShapeManagerVersion = 1;
  constexpr std::uint32_t kXdgActivationVersion = 1;
  constexpr std::uint32_t kExtIdleNotifierVersion = 2;
  constexpr std::uint32_t kIdleInhibitManagerVersion = 1;
  constexpr std::uint32_t kShortcutsInhibitManagerVersion = 1;
  constexpr std::uint32_t kExtBackgroundEffectManagerVersion = 1;
  // REMOVEME(wayland-protocols-1.45): Use the generated mask after requiring wayland-protocols >= 1.46;
  // version 1.45 generates zero for blur although the corrected v1 wire mask is 1.
  constexpr std::uint32_t kExtBackgroundEffectBlurCapabilityMask = 1U;
  constexpr std::uint32_t kFractionalScaleManagerVersion = 1;
  constexpr std::uint32_t kHyprlandFocusGrabManagerVersion = 1;
  constexpr std::uint32_t kViewporterVersion = 1;
  constexpr std::uint32_t kOutputVersion = 4;
  constexpr std::uint32_t kTextInputManagerVersion = 2;
  constexpr std::uint32_t kOutputManagerVersion = 4;
  constexpr std::uint32_t kOutputManagerMinVersion = 3;

  const wl_registry_listener kRegistryListener = {
      .global = &WaylandConnection::handleGlobal,
      .global_remove = &WaylandConnection::handleGlobalRemove,
  };

  std::string errnoText(int value) {
    if (value == 0) {
      return "none";
    }
    const char* text = std::strerror(value);
    return text != nullptr ? std::string(text) : std::string("unknown");
  }

  struct DetectedOutputScale {
    double scale = 0.0;
    bool rotated = false;
    bool available = false;
  };

  DetectedOutputScale detectOutputScale(const WaylandOutput& output) {
    const wayland::DetectedScale detected =
        wayland::detectScaleFromDimensions(output.width, output.height, output.logicalWidth, output.logicalHeight);
    return {.scale = detected.scale, .rotated = detected.rotated, .available = detected.available};
  }

  std::string outputLabel(const WaylandOutput& output) {
    if (!output.connectorName.empty()) {
      return output.connectorName;
    }
    return std::format("#{}", output.name);
  }

  void
  backgroundEffectCapabilities(void* data, ext_background_effect_manager_v1* /*manager*/, std::uint32_t capabilities) {
    auto* self = static_cast<WaylandConnection*>(data);
    self->onBackgroundEffectCapabilities(capabilities);
  }

  const ext_background_effect_manager_v1_listener kBackgroundEffectListener = {
      .capabilities = &backgroundEffectCapabilities,
  };

  const dsk_surface_manager_v1_listener kDskSurfaceManagerListener = {
      .interface_scale =
          [](void* data, dsk_surface_manager_v1* /*manager*/, std::uint32_t scale) {
            static_cast<WaylandConnection*>(data)->onInterfaceScale(scale / 10000.0);
          },
  };

  void outputGeometry(
      void* data, wl_output* wlOut, int32_t /*x*/, int32_t /*y*/, int32_t /*physW*/, int32_t /*physH*/,
      int32_t /*subpixel*/, const char* /*make*/, const char* /*model*/, int32_t transform
  ) {
    auto* out = static_cast<WaylandConnection*>(data)->findOutputByWl(wlOut);
    if (out != nullptr) {
      out->transform = transform;
    }
  }

  void outputMode(void* data, wl_output* wlOut, uint32_t flags, int32_t w, int32_t h, int32_t /*refresh*/) {
    if ((flags & WL_OUTPUT_MODE_CURRENT) == 0) {
      return;
    }
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByWl(wlOut);
    if (out != nullptr) {
      out->width = w;
      out->height = h;
      self->recomputeConfiguredScale(*out);
    }
  }

  void outputDone(void* data, wl_output* wlOut) {
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByWl(wlOut);
    if (out == nullptr) {
      return;
    }
    // A hot-plugged output's first done precedes its xdg-output logical size.
    if (out->xdgOutput != nullptr && out->logicalWidth <= 0) {
      return;
    }
    out->done = true;
    self->notifyOutputReady(wlOut);
  }

  void outputScale(void* data, wl_output* wlOut, int32_t factor) {
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByWl(wlOut);
    if (out != nullptr) {
      out->scale = factor;
      self->recomputeConfiguredScale(*out);
    }
  }

  void outputName(void* data, wl_output* wlOut, const char* name) {
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByWl(wlOut);
    if (out != nullptr && name != nullptr) {
      const std::string nextName = name;
      if (out->connectorName == nextName) {
        return;
      }
      out->connectorName = nextName;
      self->matchPendingOutputHeads();

      // The change callback can re-enter dispatch and reallocate m_outputs.
      out = self->findOutputByWl(wlOut);
      if (out != nullptr && out->done) {
        self->notifyOutputReady(wlOut);
      }
    }
  }

  void outputDescription(void* data, wl_output* wlOut, const char* desc) {
    auto* out = static_cast<WaylandConnection*>(data)->findOutputByWl(wlOut);
    if (out != nullptr) {
      out->description = desc;
    }
  }

  const wl_output_listener kOutputListener = {
      .geometry = outputGeometry,
      .mode = outputMode,
      .done = outputDone,
      .scale = outputScale,
      .name = outputName,
      .description = outputDescription,
  };

  void xdgOutputLogicalPosition(void* data, zxdg_output_v1* xdgOutput, int32_t x, int32_t y) {
    auto* out = static_cast<WaylandConnection*>(data)->findOutputByXdg(xdgOutput);
    if (out != nullptr) {
      out->logicalX = x;
      out->logicalY = y;
    }
  }

  void xdgOutputLogicalSize(void* data, zxdg_output_v1* xdgOutput, int32_t w, int32_t h) {
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByXdg(xdgOutput);
    if (out != nullptr) {
      out->logicalWidth = w;
      out->logicalHeight = h;
      self->recomputeConfiguredScale(*out);
    }
  }

  void xdgOutputDone(void* data, zxdg_output_v1* xdgOutput) {
    auto* self = static_cast<WaylandConnection*>(data);
    auto* out = self->findOutputByXdg(xdgOutput);
    if (out != nullptr && out->output != nullptr) {
      out->done = true;
      self->notifyOutputReady(out->output);
    }
  }

  void xdgOutputName(void* /*data*/, zxdg_output_v1* /*xdgOutput*/, const char* /*name*/) {}

  void xdgOutputDescription(void* /*data*/, zxdg_output_v1* /*xdgOutput*/, const char* /*desc*/) {}

  const zxdg_output_v1_listener kXdgOutputListener = {
      .logical_position = xdgOutputLogicalPosition,
      .logical_size = xdgOutputLogicalSize,
      .done = xdgOutputDone,
      .name = xdgOutputName,
      .description = xdgOutputDescription,
  };

  void outputHeadName(void* data, zwlr_output_head_v1* head, const char* name) {
    static_cast<WaylandConnection*>(data)->onOutputHeadName(head, name);
  }

  void outputHeadMake(void* data, zwlr_output_head_v1* head, const char* make) {
    static_cast<WaylandConnection*>(data)->onOutputHeadMake(head, make);
  }

  void outputHeadModel(void* data, zwlr_output_head_v1* head, const char* model) {
    static_cast<WaylandConnection*>(data)->onOutputHeadModel(head, model);
  }

  void outputHeadSerialNumber(void* data, zwlr_output_head_v1* head, const char* serialNumber) {
    static_cast<WaylandConnection*>(data)->onOutputHeadSerialNumber(head, serialNumber);
  }

  void outputModeFinished(void* data, zwlr_output_mode_v1* mode) {
    static_cast<WaylandConnection*>(data)->onOutputModeFinished(mode);
  }

  const zwlr_output_mode_v1_listener kOutputModeListener = {
      .size = [](void*, zwlr_output_mode_v1*, int32_t, int32_t) {},
      .refresh = [](void*, zwlr_output_mode_v1*, int32_t) {},
      .preferred = [](void*, zwlr_output_mode_v1*) {},
      .finished = outputModeFinished,
  };

  void outputHeadMode(void* data, zwlr_output_head_v1* head, zwlr_output_mode_v1* mode) {
    static_cast<WaylandConnection*>(data)->onOutputHeadMode(head, mode);
  }

  void outputHeadFinished(void* data, zwlr_output_head_v1* head) {
    static_cast<WaylandConnection*>(data)->onOutputHeadFinished(head);
  }

  void outputHeadScale(void* data, zwlr_output_head_v1* head, wl_fixed_t scale) {
    static_cast<WaylandConnection*>(data)->onOutputHeadScale(head, wl_fixed_to_double(scale));
  }

  void outputHeadTransform(void* data, zwlr_output_head_v1* head, int32_t transform) {
    static_cast<WaylandConnection*>(data)->onOutputHeadTransform(head, transform);
  }

  // libwayland aborts on an event with a null listener slot, even one we don't need.
  const zwlr_output_head_v1_listener kOutputHeadListener = {
      .name = outputHeadName,
      .description = [](void*, zwlr_output_head_v1*, const char*) {},
      .physical_size = [](void*, zwlr_output_head_v1*, int32_t, int32_t) {},
      .mode = outputHeadMode,
      .enabled = [](void*, zwlr_output_head_v1*, int32_t) {},
      .current_mode = [](void*, zwlr_output_head_v1*, zwlr_output_mode_v1*) {},
      .position = [](void*, zwlr_output_head_v1*, int32_t, int32_t) {},
      .transform = outputHeadTransform,
      .scale = outputHeadScale,
      .finished = outputHeadFinished,
      .make = outputHeadMake,
      .model = outputHeadModel,
      .serial_number = outputHeadSerialNumber,
      .adaptive_sync = [](void*, zwlr_output_head_v1*, uint32_t) {},
  };

  void outputManagerHead(void* data, zwlr_output_manager_v1* /*manager*/, zwlr_output_head_v1* head) {
    auto* self = static_cast<WaylandConnection*>(data);
    self->onOutputManagerHead(head);
    zwlr_output_head_v1_add_listener(head, &kOutputHeadListener, data);
  }

  void outputManagerDone(void* data, zwlr_output_manager_v1* /*manager*/, std::uint32_t /*serial*/) {
    static_cast<WaylandConnection*>(data)->onOutputManagerDone();
  }

  void outputManagerFinished(void* data, zwlr_output_manager_v1* manager) {
    static_cast<WaylandConnection*>(data)->onOutputManagerFinished(manager);
  }

  const zwlr_output_manager_v1_listener kOutputManagerListener = {
      .head = outputManagerHead,
      .done = outputManagerDone,
      .finished = outputManagerFinished,
  };

  constexpr Logger kLog("wayland");

  void xdgWmBasePing(void* /*data*/, xdg_wm_base* wmBase, std::uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }

  const xdg_wm_base_listener kXdgWmBaseListener = {
      .ping = xdgWmBasePing,
  };

} // namespace

namespace wayland {

  DispatchResult dispatchUntil(
      std::span<const DispatchTarget> targets, std::chrono::steady_clock::time_point deadline,
      const std::function<bool()>& completed
  ) {
    std::vector<DispatchTarget> activeTargets;
    activeTargets.reserve(targets.size());
    for (const auto& target : targets) {
      if (target.connection != nullptr) {
        activeTargets.push_back(target);
      }
    }

    if (completed()) {
      return {};
    }
    if (activeTargets.empty()) {
      return {
          .status = DispatchStatus::PollFailed,
          .error = "no Wayland connections available for event dispatch",
      };
    }

    std::vector<bool> prepared(activeTargets.size(), false);
    std::vector<pollfd> pollFds(activeTargets.size());
    auto cancelPreparedReads = [&] {
      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        if (prepared[i]) {
          wl_display_cancel_read(activeTargets[i].connection->display());
          prepared[i] = false;
        }
      }
    };
    auto connectionFailure = [&activeTargets](std::size_t index, std::string_view operation, int operationErrno) {
      WaylandConnection* connection = activeTargets[index].connection;
      return DispatchResult{
          .status = DispatchStatus::ConnectionFailed,
          .failedConnection = connection,
          .error = std::format(
              "{} on {} Wayland connection: {}", operation, activeTargets[index].role,
              connection->describeDisplayError(operationErrno)
          ),
      };
    };

    while (!completed()) {
      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        wl_display* display = activeTargets[i].connection->display();
        if (wl_display_dispatch_pending(display) < 0) {
          return connectionFailure(i, "Wayland dispatch failed", errno);
        }
        if (completed()) {
          return {};
        }
      }

      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        wl_display* display = activeTargets[i].connection->display();
        while (wl_display_prepare_read(display) != 0) {
          if (wl_display_dispatch_pending(display) < 0) {
            const int dispatchErrno = errno;
            cancelPreparedReads();
            return connectionFailure(i, "Wayland dispatch failed", dispatchErrno);
          }
          if (completed()) {
            cancelPreparedReads();
            return {};
          }
        }
        prepared[i] = true;
      }

      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        int flushResult = 0;
        do {
          flushResult = wl_display_flush(activeTargets[i].connection->display());
        } while (flushResult < 0 && errno == EINTR);
        const int flushErrno = errno;
        if (flushResult < 0 && flushErrno != EAGAIN && flushErrno != EPIPE) {
          cancelPreparedReads();
          return connectionFailure(i, "Wayland flush failed", flushErrno);
        }
        pollFds[i] = pollfd{
            .fd = wl_display_get_fd(activeTargets[i].connection->display()),
            .events = static_cast<short>(POLLIN | (flushResult < 0 && flushErrno == EAGAIN ? POLLOUT : 0)),
            .revents = 0,
        };
      }

      int ready = 0;
      while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          ready = 0;
          break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        ready = ::poll(
            pollFds.data(), static_cast<nfds_t>(pollFds.size()), std::max(1, static_cast<int>(remaining.count()))
        );
        if (ready >= 0 || errno != EINTR) {
          break;
        }
      }

      if (ready == 0) {
        cancelPreparedReads();
        return {
            .status = DispatchStatus::TimedOut,
            .error = "Wayland event wait timed out",
        };
      }
      if (ready < 0) {
        const int pollErrno = errno;
        cancelPreparedReads();
        return {
            .status = DispatchStatus::PollFailed,
            .error = std::format("Wayland poll failed: {}", errnoText(pollErrno)),
        };
      }

      std::optional<std::pair<std::size_t, int>> readFailure;
      std::optional<std::size_t> transportFailure;
      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        if (!prepared[i]) {
          continue;
        }
        if ((pollFds[i].revents & POLLIN) != 0) {
          if (wl_display_read_events(activeTargets[i].connection->display()) < 0 && !readFailure.has_value()) {
            readFailure = std::pair{i, errno};
          }
        } else {
          wl_display_cancel_read(activeTargets[i].connection->display());
        }
        prepared[i] = false;
        if ((pollFds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && !transportFailure.has_value()) {
          transportFailure = i;
        }
      }

      if (readFailure.has_value()) {
        return connectionFailure(readFailure->first, "Wayland event read failed", readFailure->second);
      }

      for (std::size_t i = 0; i < activeTargets.size(); ++i) {
        if (wl_display_dispatch_pending(activeTargets[i].connection->display()) < 0) {
          return connectionFailure(i, "Wayland dispatch failed", errno);
        }
      }

      if (transportFailure.has_value()) {
        const std::size_t i = *transportFailure;
        const int displayError = wl_display_get_error(activeTargets[i].connection->display());
        return connectionFailure(
            i, "Wayland connection failed during event wait", displayError != 0 ? displayError : EPIPE
        );
      }
    }

    return {};
  }

} // namespace wayland

namespace {

  struct InitialSyncState {
    wl_callback* callback = nullptr;
    bool done = false;
  };

  void initialSyncDone(void* data, wl_callback* callback, std::uint32_t /*callbackData*/) {
    auto* state = static_cast<InitialSyncState*>(data);
    state->callback = nullptr;
    state->done = true;
    wl_callback_destroy(callback);
  }

  const wl_callback_listener kInitialSyncListener = {
      .done = initialSyncDone,
  };

  [[nodiscard]] wl_display* connectSiblingDisplay(
      const WaylandConnection& primary, std::chrono::steady_clock::time_point deadline, std::string& error
  ) {
    if (primary.display() == nullptr) {
      error = "primary Wayland connection is unavailable";
      return nullptr;
    }

    sockaddr_un peer{};
    socklen_t peerLength = sizeof(peer);
    if (getpeername(wl_display_get_fd(primary.display()), reinterpret_cast<sockaddr*>(&peer), &peerLength) < 0) {
      error = std::format("failed to identify the primary Wayland endpoint: {}", errnoText(errno));
      return nullptr;
    }
    if (peer.sun_family != AF_UNIX || peerLength <= offsetof(sockaddr_un, sun_path)) {
      error = "primary Wayland connection has no reconnectable endpoint";
      return nullptr;
    }

    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
      error = std::format("failed to create a Wayland capture socket: {}", errnoText(errno));
      return nullptr;
    }

    bool connectionPending = false;
    while (true) {
      const int connectResult = ::connect(fd, reinterpret_cast<const sockaddr*>(&peer), peerLength);
      if (connectResult == 0 || (connectResult < 0 && errno == EISCONN)) {
        break;
      }

      const int connectErrno = errno;
      if (connectErrno == EINPROGRESS || connectErrno == EINTR || connectErrno == EALREADY) {
        connectionPending = true;
        break;
      }
      if (connectErrno != EAGAIN) {
        error = std::format("failed to connect the Wayland capture socket: {}", errnoText(connectErrno));
        close(fd);
        return nullptr;
      }

      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        error = "Wayland capture socket connection timed out";
        close(fd);
        return nullptr;
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
      const int retryDelay = std::min(10, std::max(1, static_cast<int>(remaining.count())));
      int retryResult = 0;
      do {
        retryResult = ::poll(nullptr, 0, retryDelay);
      } while (retryResult < 0 && errno == EINTR);
      if (retryResult < 0) {
        error = std::format("failed while retrying the Wayland capture socket: {}", errnoText(errno));
        close(fd);
        return nullptr;
      }
    }

    if (connectionPending) {
      pollfd pollFd{
          .fd = fd,
          .events = POLLOUT,
          .revents = 0,
      };
      while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          error = "Wayland capture socket connection timed out";
          close(fd);
          return nullptr;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const int ready = ::poll(&pollFd, 1, std::max(1, static_cast<int>(remaining.count())));
        if (ready > 0) {
          break;
        }
        if (ready == 0) {
          error = "Wayland capture socket connection timed out";
          close(fd);
          return nullptr;
        }
        if (errno != EINTR) {
          error = std::format("failed while connecting the Wayland capture socket: {}", errnoText(errno));
          close(fd);
          return nullptr;
        }
      }

      int socketError = 0;
      socklen_t socketErrorLength = sizeof(socketError);
      if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socketError, &socketErrorLength) < 0) {
        error = std::format("failed to inspect the Wayland capture socket: {}", errnoText(errno));
        close(fd);
        return nullptr;
      }
      if (socketError != 0) {
        error = std::format("failed to connect the Wayland capture socket: {}", errnoText(socketError));
        close(fd);
        return nullptr;
      }
    }

    wl_display* display = wl_display_connect_to_fd(fd);
    if (display == nullptr) {
      error = std::format("failed to initialize the Wayland capture connection: {}", errnoText(errno));
    }
    return display;
  }

  [[nodiscard]] bool waitForInitialSync(
      WaylandConnection& connection, WaylandConnection* eventConnection, std::chrono::steady_clock::time_point deadline,
      std::string_view phase, std::string& error
  ) {
    if (std::chrono::steady_clock::now() >= deadline) {
      error = std::format("{} timed out", phase);
      return false;
    }

    InitialSyncState state;
    state.callback = wl_display_sync(connection.display());
    if (state.callback == nullptr) {
      error = std::format("{} failed: {}", phase, connection.describeDisplayError(errno));
      return false;
    }
    if (wl_callback_add_listener(state.callback, &kInitialSyncListener, &state) != 0) {
      const int listenerErrno = errno;
      wl_callback_destroy(state.callback);
      state.callback = nullptr;
      error = std::format("{} listener setup failed: {}", phase, errnoText(listenerErrno));
      return false;
    }

    const std::array targets{
        wayland::DispatchTarget{
            .connection = eventConnection != &connection ? eventConnection : nullptr,
            .role = "primary",
        },
        wayland::DispatchTarget{
            .connection = &connection,
            .role = "capture",
        },
    };
    const wayland::DispatchResult result = wayland::dispatchUntil(targets, deadline, [&state] { return state.done; });
    if (state.callback != nullptr) {
      wl_callback_destroy(state.callback);
      state.callback = nullptr;
    }
    if (result.status != wayland::DispatchStatus::Completed) {
      error = std::format("{}: {}", phase, result.error);
      return false;
    }
    return true;
  }

} // namespace

WaylandConnection::WaylandConnection(Purpose purpose) : m_purpose(purpose) {
  m_seatHandler.setKeyboardFocusCallback([this](wl_surface* surface, bool entered) {
    if (m_textInputService != nullptr) {
      m_textInputService->onKeyboardFocusSurface(surface, entered);
    }
    m_keyboardFocusChanged.emit(surface, entered);
  });
}

WaylandConnection::~WaylandConnection() { cleanup(); }

bool WaylandConnection::setupDisplay(wl_display* display, std::string& error) {
  if (m_display != nullptr) {
    return true;
  }

  if (display == nullptr) {
    error = "failed to connect to Wayland display";
    return false;
  }
  m_display = display;

  m_registry = wl_display_get_registry(m_display);
  if (m_registry == nullptr) {
    error = "failed to acquire Wayland registry";
    cleanup();
    return false;
  }

  if (wl_registry_add_listener(m_registry, &kRegistryListener, this) != 0) {
    error = "failed to add Wayland registry listener";
    cleanup();
    return false;
  }
  return true;
}

bool WaylandConnection::displayClosed(int operationErrno) noexcept {
  return operationErrno == EPIPE || operationErrno == ECONNRESET;
}

bool WaylandConnection::displayGone() const noexcept {
  return m_gone || (m_display != nullptr && displayClosed(wl_display_get_error(m_display)));
}

bool WaylandConnection::openDisplay() {
  if (m_display != nullptr) {
    return true;
  }
  m_gone = false;
  if (m_purpose != Purpose::Shell) {
    throw std::runtime_error("screencopy Wayland connections require a bounded primary connection");
  }

  wl_display* display = wl_display_connect(nullptr);
  if (const int connectErrno = errno;
      display == nullptr && (connectErrno == ENOENT || connectErrno == ECONNREFUSED || displayClosed(connectErrno))) {
    m_gone = true;
    kLog.warn("no compositor answers on the Wayland socket: {}", errnoText(connectErrno));
    return false;
  }
  std::string setupError;
  if (!setupDisplay(display, setupError)) {
    throw std::runtime_error(setupError);
  }
  if (m_displayHooks.opened) {
    m_displayHooks.opened(m_display);
  }
  m_openOnly = true;
  return true;
}

bool WaylandConnection::connect(std::optional<std::chrono::steady_clock::time_point> deadline) {
  if (m_display != nullptr && !m_openOnly) {
    return true;
  }
  if (!openDisplay()) {
    return false;
  }
  m_openOnly = false;

  const auto roundtrip = [this](std::string_view phase) {
    if (wl_display_roundtrip(m_display) >= 0) {
      return true;
    }
    const int roundtripErrno = errno;
    const std::string detail = describeDisplayError(roundtripErrno);
    cleanup();
    if (!displayClosed(roundtripErrno)) {
      throw std::runtime_error(std::format("failed during Wayland {} roundtrip: {}", phase, detail));
    }
    m_gone = true;
    kLog.warn("the compositor closed the display during the {} roundtrip: {}", phase, detail);
    return false;
  };

  if (deadline) {
    std::string error;
    if (!waitForInitialSync(*this, this, *deadline, "Wayland registry discovery", error)
        || !waitForInitialSync(*this, this, *deadline, "Wayland output discovery", error)) {
      cleanup();
      throw std::runtime_error(error);
    }
  } else if (!roundtrip("registry") || !roundtrip("output discovery")) {
    return false;
  }

  if (m_purpose == Purpose::Shell) {
    m_focusGrabService = std::make_unique<FocusGrabService>();
    m_focusGrabService->initialize(m_hyprlandFocusGrabManager);

    logStartupSummary();
  }
  return true;
}

bool WaylandConnection::connectUntil(
    std::chrono::steady_clock::time_point deadline, WaylandConnection* eventConnection, std::string& error
) {
  error.clear();
  if (m_display != nullptr) {
    return true;
  }
  if (m_purpose != Purpose::Screencopy) {
    error = "bounded sibling connection is only available for screencopy";
    return false;
  }
  if (eventConnection == nullptr || eventConnection->display() == nullptr) {
    error = "primary Wayland connection is unavailable";
    return false;
  }

  wl_display* siblingDisplay = connectSiblingDisplay(*eventConnection, deadline, error);
  if (siblingDisplay == nullptr || !setupDisplay(siblingDisplay, error)) {
    return false;
  }

  if (!waitForInitialSync(*this, eventConnection, deadline, "Wayland registry discovery", error)
      || !waitForInitialSync(*this, eventConnection, deadline, "Wayland output discovery", error)) {
    cleanup();
    return false;
  }

  return true;
}

void WaylandConnection::setOutputChangeCallback(ChangeCallback callback) {
  m_outputChangeCallback = std::move(callback);
}

void WaylandConnection::setOutputLifecycleCallbacks(
    std::function<void(wl_output*)> added, std::function<void(wl_output*)> removed
) {
  m_outputAddedCallback = std::move(added);
  m_outputRemovedCallback = std::move(removed);
}

void WaylandConnection::setIdleCapabilitiesReadyCallback(ChangeCallback callback) {
  m_idleCapabilitiesReadyCallback = std::move(callback);
  notifyIdleCapabilitiesReady();
}

void WaylandConnection::notifyIdleCapabilitiesReady() {
  if (m_idleNotifier == nullptr || m_seat == nullptr || !m_idleCapabilitiesReadyCallback) {
    return;
  }
  m_idleCapabilitiesReadyCallback();
}

void WaylandConnection::setTouchEventCallback(WaylandSeat::TouchEventCallback callback) {
  m_seatHandler.setTouchEventCallback(std::move(callback));
}

void WaylandConnection::setPinchEventCallback(WaylandSeat::PinchEventCallback callback) {
  m_seatHandler.setPinchEventCallback(std::move(callback));
}

void WaylandConnection::setAxisStopCallback(WaylandSeat::AxisStopCallback callback) {
  m_seatHandler.setAxisStopCallback(std::move(callback));
}

void WaylandConnection::setPointerEventCallback(WaylandSeat::PointerEventCallback callback) {
  m_pointerEventCallback = std::move(callback);
  m_seatHandler.setPointerEventCallback([this](const PointerEvent& event) {
    const auto it = m_surfaceOutputMap.find(static_cast<wl_surface*>(event.nativeSurface));
    if (it != m_surfaceOutputMap.end() && it->second != nullptr) {
      m_lastPointerOutput = it->second;
      m_lastPointerOutputAt = std::chrono::steady_clock::now();
    }
    if (m_pointerEventCallback) {
      m_pointerEventCallback(event);
    }
  });
}

void WaylandConnection::registerSurfaceOutput(wl_surface* surface, wl_output* output) {
  if (surface == nullptr || output == nullptr) {
    return;
  }
  m_surfaceOutputMap[surface] = output;
}

void WaylandConnection::notifySurfaceOutputEnter(wl_surface* surface, wl_output* output) {
  if (surface == nullptr || output == nullptr) {
    return;
  }
  auto& outputs = m_surfaceOutputs[surface];
  if (!std::ranges::contains(outputs, output)) {
    outputs.push_back(output);
  }
  m_surfaceOutputMap[surface] = output;
}

void WaylandConnection::forgetOutput(wl_output* output) {
  // The leave events of a removed output arrive without it. Its address may come back as another output's.
  std::vector<wl_surface*> surfaces;
  for (const auto& [surface, current] : m_surfaceOutputMap) {
    if (current == output) {
      surfaces.push_back(surface);
    }
  }
  for (const auto& [surface, outputs] : m_surfaceOutputs) {
    if (std::ranges::contains(outputs, output) && !std::ranges::contains(surfaces, surface)) {
      surfaces.push_back(surface);
    }
  }
  for (wl_surface* surface : surfaces) {
    notifySurfaceOutputLeave(surface, output);
  }
  if (m_lastPointerOutput == output) {
    m_lastPointerOutput = nullptr;
  }
}

void WaylandConnection::notifySurfaceOutputLeave(wl_surface* surface, wl_output* output) {
  if (surface == nullptr || output == nullptr) {
    return;
  }

  auto it = m_surfaceOutputs.find(surface);
  if (it != m_surfaceOutputs.end()) {
    auto& outputs = it->second;
    std::erase(outputs, output);
    if (outputs.empty()) {
      m_surfaceOutputs.erase(it);
    } else if (
        auto current = m_surfaceOutputMap.find(surface);
        current != m_surfaceOutputMap.end() && current->second == output
    ) {
      current->second = outputs.back();
    }
  }

  const auto current = m_surfaceOutputMap.find(surface);
  if (current != m_surfaceOutputMap.end() && current->second == output) {
    m_surfaceOutputMap.erase(current);
  }
}

void WaylandConnection::registerLayerSurface(const LayerSurface& layerSurface) {
  if (layerSurface.wlSurface() != nullptr && layerSurface.layerSurface() != nullptr) {
    m_layerSurfaceMap[layerSurface.wlSurface()] = &layerSurface;
  }
}

void WaylandConnection::unregisterSurface(wl_surface* surface) {
  if (surface != nullptr) {
    if (WaylandSurface* owner = WaylandSurface::fromWl(surface); owner != nullptr) {
      owner->ending().emit();
    }
    m_seatHandler.forgetSurface(surface);
    if (m_dragAndDrop != nullptr) {
      m_dragAndDrop->clearTarget(surface);
    }
    m_surfaceOutputMap.erase(surface);
    m_surfaceOutputs.erase(surface);
    m_layerSurfaceMap.erase(surface);
    checkReservations();
    if (m_lastPointerOutput != nullptr) {
      // Clear last pointer output only if it was from this surface
      // (we don't track which surface set it, so just leave it — it's a hint anyway)
    }
  }
}

void WaylandConnection::whenReservationsShown(wl_output* output, std::function<void()> done) {
  m_reservationWaits.emplace_back(output, std::move(done));
  checkReservations();
}

void WaylandConnection::checkReservations() {
  if (m_reservationWaits.empty()) {
    return;
  }
  // Deferred: an owner replacing a surface destroys the old one before it makes the new one.
  DeferredCall::callLaterIfAlive(m_reservationAlive, [this] {
    std::vector<std::function<void()>> ready;
    std::erase_if(m_reservationWaits, [this, &ready](auto& wait) {
      if (std::ranges::any_of(m_layerSurfaceMap, [&wait](const auto& entry) {
            return entry.second->reservationPending(wait.first);
          })) {
        return false;
      }
      ready.push_back(std::move(wait.second));
      return true;
    });
    for (const auto& done : ready) {
      done();
    }
  });
}

zwlr_layer_surface_v1* WaylandConnection::layerSurfaceFor(wl_surface* surface) const noexcept {
  const LayerSurface* owner = layerSurfaceOwnerFor(surface);
  return owner != nullptr ? owner->layerSurface() : nullptr;
}

const LayerSurface* WaylandConnection::layerSurfaceOwnerFor(wl_surface* surface) const noexcept {
  if (surface == nullptr) {
    return nullptr;
  }
  const auto it = m_layerSurfaceMap.find(surface);
  return it != m_layerSurfaceMap.end() ? it->second : nullptr;
}

void WaylandConnection::notifyOutputReady(wl_output* output) {
  if (output == nullptr || m_outputChangeCallback == nullptr) {
    return;
  }
  m_outputChangeCallback();
}

wl_output* WaylandConnection::lastPointerOutput() const noexcept { return m_lastPointerOutput; }
wl_surface* WaylandConnection::lastPointerSurface() const noexcept { return m_seatHandler.lastPointerSurface(); }
wl_surface* WaylandConnection::lastKeyboardSurface() const noexcept { return m_seatHandler.lastKeyboardSurface(); }
std::uint32_t WaylandConnection::keyboardModifiers() const noexcept { return m_seatHandler.keyboardModifiers(); }
bool WaylandConnection::hasPointerPosition() const noexcept { return m_seatHandler.hasPointerPosition(); }
double WaylandConnection::lastPointerX() const noexcept { return m_seatHandler.lastPointerX(); }
double WaylandConnection::lastPointerY() const noexcept { return m_seatHandler.lastPointerY(); }
WaylandSeat::InputSource WaylandConnection::lastInputSource() const noexcept { return m_seatHandler.lastInputSource(); }
std::string WaylandConnection::currentKeyboardLayoutName() const { return m_seatHandler.currentLayoutName(); }
std::vector<std::string> WaylandConnection::keyboardLayoutNames() const { return m_seatHandler.layoutNames(); }
WaylandSeat::LockKeysState WaylandConnection::keyboardLockKeysState() const { return m_seatHandler.lockKeysState(); }
std::uint32_t WaylandConnection::lastInputSerial() const noexcept { return m_seatHandler.lastSerial(); }

double WaylandConnection::userIdleSeconds() const noexcept { return m_seatHandler.userIdleSeconds(); }

bool WaylandConnection::hasFreshPointerOutput(std::chrono::milliseconds maxAge) const noexcept {
  if (m_lastPointerOutput == nullptr || m_lastPointerOutputAt.time_since_epoch().count() == 0) {
    return false;
  }
  return std::chrono::steady_clock::now() - m_lastPointerOutputAt <= maxAge;
}

wl_output* WaylandConnection::outputForSurface(wl_surface* surface) const noexcept {
  if (surface == nullptr) {
    return nullptr;
  }
  const auto it = m_surfaceOutputMap.find(surface);
  return it != m_surfaceOutputMap.end() ? it->second : nullptr;
}

void WaylandConnection::setKeyboardEventCallback(WaylandSeat::KeyboardEventCallback callback) {
  m_seatHandler.setKeyboardEventCallback(std::move(callback));
}

void WaylandConnection::setKeyboardModifiersCallback(WaylandSeat::KeyboardModifiersCallback callback) {
  m_seatHandler.setKeyboardModifiersCallback(std::move(callback));
}

void WaylandConnection::setLockKeysChangeCallback(WaylandSeat::LockKeysChangeCallback callback) {
  m_seatHandler.setLockKeysChangeCallback(std::move(callback));
}

void WaylandConnection::setKeyboardLayoutChangeCallback(WaylandSeat::KeyboardLayoutChangeCallback callback) {
  m_seatHandler.setKeyboardLayoutChangeCallback(std::move(callback));
}

TextInputService* WaylandConnection::textInputService() const noexcept { return m_textInputService; }

void WaylandConnection::setTextInputService(TextInputService* service) {
  // A Wayland display only ever gets the Wayland service.
  auto* textInputService = static_cast<WaylandTextInputService*>(service);
  m_textInputService = textInputService;
  bindTextInputService();
}

int WaylandConnection::repeatPollTimeoutMs() const { return m_seatHandler.repeatPollTimeoutMs(); }

void WaylandConnection::repeatTick() { m_seatHandler.repeatTick(); }

void WaylandConnection::stopKeyRepeat() { m_seatHandler.stopKeyRepeat(); }

void WaylandConnection::setCursorShape(std::uint32_t serial, std::uint32_t shape) {
  m_seatHandler.setCursorShape(serial, shape);
}

bool WaylandConnection::isConnected() const noexcept { return m_display != nullptr; }

bool WaylandConnection::hasRequiredGlobals() const noexcept {
  return m_compositor != nullptr && m_shm != nullptr && m_layerShell != nullptr;
}

bool WaylandConnection::hasLayerShell() const noexcept { return m_hasLayerShellGlobal; }
bool WaylandConnection::hasSubcompositor() const noexcept { return m_subcompositor != nullptr; }

bool WaylandConnection::hasXdgOutputManager() const noexcept { return m_xdgOutputManager != nullptr; }
bool WaylandConnection::hasXdgShell() const noexcept { return m_xdgWmBase != nullptr; }
bool WaylandConnection::hasIdleNotifier() const noexcept { return m_idleNotifier != nullptr; }
bool WaylandConnection::hasIdleInhibitManager() const noexcept { return m_idleInhibitManager != nullptr; }
bool WaylandConnection::hasXdgActivation() const noexcept { return m_xdgActivation != nullptr; }

void WaylandConnection::ringBell(wl_surface* surface) const {
  if (m_systemBell != nullptr) {
    xdg_system_bell_v1_ring(m_systemBell, surface);
  }
}
bool WaylandConnection::hasFractionalScale() const noexcept {
  return m_fractionalScaleManager != nullptr && m_viewporter != nullptr;
}
bool WaylandConnection::hasOutputManagement() const noexcept { return m_outputManager != nullptr; }

void WaylandConnection::activateSurface(wl_surface* surface, const std::string& token) const {
  if (m_xdgActivation != nullptr && surface != nullptr && !token.empty()) {
    xdg_activation_v1_activate(m_xdgActivation, token.c_str(), surface);
  }
}

std::string WaylandConnection::requestActivationToken(wl_surface* surface, const std::string& appId) const {
  if (m_xdgActivation == nullptr || m_display == nullptr) {
    return {};
  }

  struct TokenData {
    std::string token;
  } tokenData;

  auto* token = xdg_activation_v1_get_activation_token(m_xdgActivation);

  static const xdg_activation_token_v1_listener tokenListener = {
      .done = [](void* data, xdg_activation_token_v1* /*token*/, const char* tokenStr) {
        auto* td = static_cast<TokenData*>(data);
        td->token = tokenStr;
      },
  };

  xdg_activation_token_v1_add_listener(token, &tokenListener, &tokenData);
  xdg_activation_token_v1_set_serial(token, m_seatHandler.activationSerial(), m_seatHandler.seat());
  if (surface != nullptr) {
    xdg_activation_token_v1_set_surface(token, surface);
  }
  if (!appId.empty()) {
    xdg_activation_token_v1_set_app_id(token, appId.c_str());
  }
  xdg_activation_token_v1_commit(token);
  wl_display_roundtrip(m_display);
  xdg_activation_token_v1_destroy(token);

  return tokenData.token;
}

void WaylandConnection::requestTokenAsync(
    wl_surface* surface, const std::string& appId, std::optional<std::uint32_t> serial,
    std::function<void(std::string token)> done
) const {
  if (m_xdgActivation == nullptr || m_display == nullptr || (serial && m_seatHandler.seat() == nullptr)) {
    done({});
    return;
  }
  auto* token = xdg_activation_v1_get_activation_token(m_xdgActivation);
  if (token == nullptr) {
    done({});
    return;
  }
  static const xdg_activation_token_v1_listener tokenListener = {
      .done = [](void* data, xdg_activation_token_v1* activationToken, const char* tokenStr) {
        static_cast<wayland::ActivationRequests*>(data)->finish(activationToken, tokenStr);
      },
  };
  // A stalled token is no more authority than a missing protocol. Never issue a fresh one on timeout.
  m_tokenRequests.add(token, xdg_activation_token_v1_destroy, std::move(done));
  if (xdg_activation_token_v1_add_listener(token, &tokenListener, &m_tokenRequests) != 0) {
    m_tokenRequests.finish(token, {});
    return;
  }
  if (serial) {
    xdg_activation_token_v1_set_serial(token, *serial, m_seatHandler.seat());
  }
  if (surface != nullptr) {
    xdg_activation_token_v1_set_surface(token, surface);
  }
  if (!appId.empty()) {
    xdg_activation_token_v1_set_app_id(token, appId.c_str());
  }
  xdg_activation_token_v1_commit(token);
  wl_display_flush(m_display);
}

void WaylandConnection::requestActivationTokenAsync(
    wl_surface* surface, const std::string& appId, std::function<void(std::string token)> done
) const {
  requestTokenAsync(surface, appId, m_seatHandler.activationSerial(), std::move(done));
}

void WaylandConnection::requestActivationTokenFromPress(
    wl_surface* surface, std::uint32_t pressSerial, std::function<void(std::string token)> done
) const {
  if (surface == nullptr || surface != m_seatHandler.lastPointerSurface() || m_seatHandler.seat() == nullptr
      || pressSerial == 0 || pressSerial != m_seatHandler.lastPressSerial()
      || pressSerial != m_seatHandler.activationSerial()) {
    done({});
    return;
  }
  requestTokenAsync(surface, {}, pressSerial, std::move(done));
}

void WaylandConnection::activateSurface(wl_surface* surface) {
  if (m_xdgActivation == nullptr || surface == nullptr) {
    return;
  }
  auto token = requestActivationToken(surface);
  if (!token.empty()) {
    xdg_activation_v1_activate(m_xdgActivation, token.c_str(), surface);
  }
}

wl_display* WaylandConnection::display() const noexcept { return m_display; }

namespace {
  // A C++ exception must not unwind through libwayland's C dispatch.
  int dispatchGuarded(wl_display* display) {
    try {
      return wl_display_dispatch_pending(display);
    } catch (const std::exception& e) {
      kLog.error("exception in Wayland event handler ({}); continuing", e.what());
    } catch (...) {
      kLog.error("unknown exception in Wayland event handler; continuing");
    }
    return 0;
  }

  int flushRetrying(wl_display* display) {
    int flushed = 0;
    do {
      flushed = wl_display_flush(display);
    } while (flushed < 0 && errno == EINTR);
    return flushed;
  }
} // namespace

PumpResult WaylandConnection::pumpFailure(const char* what, int err) const {
  if (err == EPIPE || err == ECONNRESET || err == ENOTCONN || err == EBADF) {
    kLog.info("compositor closed the connection during {}", what);
    return PumpResult::Lost;
  }
  kLog.error("{} failed: {}", what, describeDisplayError(err));
  return PumpResult::Error;
}

int WaylandConnection::pollFd() const noexcept { return wl_display_get_fd(m_display); }

PollPrep WaylandConnection::preparePoll() {
  while (wl_display_prepare_read(m_display) != 0) {
    if (dispatchGuarded(m_display) < 0) {
      return {.result = pumpFailure("Wayland dispatch", errno)};
    }
  }
  if (flushRetrying(m_display) < 0) {
    const int err = errno;
    if (err != EAGAIN) {
      wl_display_cancel_read(m_display);
      return {.result = pumpFailure("Wayland flush", err)};
    }
    return {.events = static_cast<short>(POLLIN | POLLOUT)};
  }
  return {.events = POLLIN};
}

PumpResult WaylandConnection::finishPoll(short revents) {
  if ((revents & POLLOUT) != 0 && flushRetrying(m_display) < 0 && errno != EAGAIN) {
    const int err = errno;
    wl_display_cancel_read(m_display);
    return pumpFailure("Wayland flush", err);
  }
  if ((revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
    if (wl_display_read_events(m_display) < 0) {
      return pumpFailure("Wayland read", errno);
    }
  } else {
    wl_display_cancel_read(m_display);
  }
  if (dispatchGuarded(m_display) < 0) {
    return pumpFailure("Wayland dispatch", errno);
  }
  if ((revents & (POLLHUP | POLLERR)) != 0) {
    kLog.info("compositor closed the connection");
    return PumpResult::Lost;
  }
  return PumpResult::Ok;
}

void WaylandConnection::cancelPoll() { wl_display_cancel_read(m_display); }

std::string WaylandConnection::describeDisplayError(int operationErrno) const {
  if (m_display == nullptr) {
    if (operationErrno != 0) {
      return std::format("display=null, operation_errno={} ({})", operationErrno, errnoText(operationErrno));
    }
    return "display=null";
  }

  const int displayError = wl_display_get_error(m_display);
  std::string detail = std::format("display_error={} ({})", displayError, errnoText(displayError));
  if (operationErrno != 0 && operationErrno != displayError) {
    detail += std::format(", operation_errno={} ({})", operationErrno, errnoText(operationErrno));
  }

  if (displayError == EMFILE || displayError == ENFILE || operationErrno == EMFILE || operationErrno == ENFILE) {
    detail += std::format(", {}", ProcessFds::describeOpenFileDescriptors());
  }

  if (displayError == EPROTO) {
    const wl_interface* interface = nullptr;
    std::uint32_t objectId = 0;
    const std::uint32_t code = wl_display_get_protocol_error(m_display, &interface, &objectId);
    const char* interfaceName = interface != nullptr && interface->name != nullptr ? interface->name : "unknown";
    detail += std::format(", protocol_error.interface={}, object_id={}, code={}", interfaceName, objectId, code);
  }

  return detail;
}

wl_compositor* WaylandConnection::compositor() const noexcept { return m_compositor; }

wl_seat* WaylandConnection::seat() const noexcept { return m_seatHandler.seat(); }

wl_pointer* WaylandConnection::pointer() const noexcept { return m_seatHandler.pointer(); }

wl_shm* WaylandConnection::shm() const noexcept { return m_shm; }

wl_subcompositor* WaylandConnection::subcompositor() const noexcept { return m_subcompositor; }

zwlr_layer_shell_v1* WaylandConnection::layerShell() const noexcept { return m_layerShell; }
xdg_wm_base* WaylandConnection::xdgWmBase() const noexcept { return m_xdgWmBase; }

ext_idle_notifier_v1* WaylandConnection::idleNotifier() const noexcept { return m_idleNotifier; }

ext_idle_notification_v1* WaylandConnection::createIdleNotification(std::uint32_t timeoutMs) const {
  wl_seat* const seat = this->seat();
  if (m_idleNotifier == nullptr || seat == nullptr) {
    return nullptr;
  }

  return ext_idle_notifier_v1_get_idle_notification(m_idleNotifier, timeoutMs, seat);
}

ext_idle_notification_v1* WaylandConnection::createInputIdleNotification(std::uint32_t timeoutMs) const {
  wl_seat* const seat = this->seat();
  if (m_idleNotifier == nullptr
      || seat == nullptr
      || ext_idle_notifier_v1_get_version(m_idleNotifier)
          < EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION) {
    return nullptr;
  }

  return ext_idle_notifier_v1_get_input_idle_notification(m_idleNotifier, timeoutMs, seat);
}

zwp_idle_inhibit_manager_v1* WaylandConnection::idleInhibitManager() const noexcept { return m_idleInhibitManager; }

zwp_keyboard_shortcuts_inhibitor_v1* WaylandConnection::inhibitShortcuts(wl_surface* surface) const {
  if (m_shortcutsInhibitManager == nullptr || m_seat == nullptr || surface == nullptr) {
    return nullptr;
  }
  return zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(m_shortcutsInhibitManager, surface, m_seat);
}
bool WaylandConnection::hasBackgroundEffectBlur() const noexcept { return m_backgroundEffectBlurSupported; }
ext_background_effect_manager_v1* WaylandConnection::backgroundEffectManager() const noexcept {
  return m_backgroundEffectManager;
}
wp_fractional_scale_manager_v1* WaylandConnection::fractionalScaleManager() const noexcept {
  return m_fractionalScaleManager;
}

hyprland_focus_grab_manager_v1* WaylandConnection::hyprlandFocusGrabManager() const noexcept {
  return m_hyprlandFocusGrabManager;
}
FocusGrabService* WaylandConnection::focusGrabService() const noexcept { return m_focusGrabService.get(); }
wp_viewporter* WaylandConnection::viewporter() const noexcept { return m_viewporter; }

void WaylandConnection::onBackgroundEffectCapabilities(std::uint32_t capabilities) noexcept {
  m_backgroundEffectBlurSupported = (capabilities & kExtBackgroundEffectBlurCapabilityMask) != 0U;
}

void WaylandConnection::onInterfaceScale(double scale) {
  if (std::exchange(m_interfaceScale, scale) != scale && m_interfaceScaleChanged) {
    m_interfaceScaleChanged(scale);
  }
}

void WaylandConnection::onOutputManagerHead(zwlr_output_head_v1* head) { m_outputHeads.try_emplace(head); }

void WaylandConnection::onOutputHeadName(zwlr_output_head_v1* head, const char* name) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end() && name != nullptr) {
    it->second.name = name;
  }
}

void WaylandConnection::onOutputHeadMake(zwlr_output_head_v1* head, const char* make) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end() && make != nullptr) {
    it->second.make = make;
  }
}

void WaylandConnection::onOutputHeadModel(zwlr_output_head_v1* head, const char* model) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end() && model != nullptr) {
    it->second.model = model;
  }
}

void WaylandConnection::onOutputHeadSerialNumber(zwlr_output_head_v1* head, const char* serialNumber) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end() && serialNumber != nullptr) {
    it->second.serialNumber = serialNumber;
  }
}

void WaylandConnection::onOutputHeadScale(zwlr_output_head_v1* head, double scaleFactor) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end()) {
    it->second.scaleFactor = scaleFactor;
  }
}

void WaylandConnection::onOutputHeadTransform(zwlr_output_head_v1* head, std::int32_t transform) {
  auto it = m_outputHeads.find(head);
  if (it != m_outputHeads.end()) {
    it->second.transform = transform;
  }
}

void WaylandConnection::onOutputHeadMode(zwlr_output_head_v1* /*head*/, zwlr_output_mode_v1* mode) {
  if (mode == nullptr) {
    return;
  }
  m_outputModes.insert(mode);
  zwlr_output_mode_v1_add_listener(mode, &kOutputModeListener, this);
}

void WaylandConnection::onOutputModeFinished(zwlr_output_mode_v1* mode) {
  if (m_outputModes.erase(mode) > 0) {
    zwlr_output_mode_v1_release(mode);
  }
}

void WaylandConnection::onOutputHeadFinished(zwlr_output_head_v1* head) {
  m_outputHeads.erase(head);
  zwlr_output_head_v1_release(head);
}

void WaylandConnection::onOutputManagerDone() { matchPendingOutputHeads(); }

void WaylandConnection::matchPendingOutputHeads() {
  bool changed = false;
  for (const auto& [head, info] : m_outputHeads) {
    if (info.name.empty()) {
      continue;
    }
    // A head's name equals its wl_output connector name per protocol.
    auto it = std::ranges::find_if(m_outputs, [&info](const WaylandOutput& output) {
      return output.connectorName == info.name;
    });
    if (it == m_outputs.end()) {
      continue;
    }
    if (it->make != info.make || it->model != info.model || it->serialNumber != info.serialNumber) {
      it->make = info.make;
      it->model = info.model;
      it->serialNumber = info.serialNumber;
      changed = true;
    }
    it->headScaleFactor = info.scaleFactor;
    if (it->headTransform != info.transform) {
      it->headTransform = info.transform;
      changed = true;
    }
    if (recomputeConfiguredScale(*it)) {
      changed = true;
    }
  }
  if (changed && m_outputChangeCallback) {
    m_outputChangeCallback();
  }
}

bool WaylandConnection::recomputeConfiguredScale(WaylandOutput& out) {
  const DetectedOutputScale detected = detectOutputScale(out);
  const double detectedFactor = detected.available ? detected.scale : 0.0;
  const std::int32_t numerator =
      wayland::resolveConfiguredScaleNumerator(out.headScaleFactor, detectedFactor, out.scale);
  if (numerator == out.configuredScaleNumerator) {
    return false;
  }
  out.configuredScaleNumerator = numerator;
  return true;
}

void WaylandConnection::onOutputManagerFinished(zwlr_output_manager_v1* manager) {
  for (auto* mode : m_outputModes) {
    zwlr_output_mode_v1_release(mode);
  }
  m_outputModes.clear();
  for (const auto& entry : m_outputHeads) {
    zwlr_output_head_v1_release(entry.first);
  }
  m_outputHeads.clear();
  zwlr_output_manager_v1_destroy(manager);
  m_outputManager = nullptr;
}

const std::vector<WaylandOutput>& WaylandConnection::outputs() const noexcept { return m_outputs; }

WaylandOutput* WaylandConnection::findOutputByWl(wl_output* wlOutput) {
  for (auto& out : m_outputs) {
    if (out.output == wlOutput) {
      return &out;
    }
  }
  return nullptr;
}

namespace {
  // Every Surface on a Wayland connection is a WaylandSurface.
  wl_surface* wlSurfaceOf(const Surface& surface) {
    return dynamic_cast<const WaylandSurface&>(surface).wlSurface();
  }
} // namespace

std::unique_ptr<Toplevel> WaylandConnection::createToplevel() { return std::make_unique<ToplevelSurface>(*this); }

std::unique_ptr<Popup> WaylandConnection::createPopup() { return std::make_unique<PopupSurface>(*this); }

std::unique_ptr<Subsurface> WaylandConnection::createSubsurface() { return std::make_unique<WaylandSubsurface>(*this); }

OutputId WaylandConnection::firstOutputId() const noexcept {
  return m_outputs.empty() ? OutputId::None : outputId(m_outputs.front().output);
}

OutputId WaylandConnection::lastPointerOutputId() const noexcept { return outputId(lastPointerOutput()); }

std::optional<OutputInfo> WaylandConnection::outputInfo(OutputId output) const {
  const auto* out = findOutputByWl(wlOutput(output));
  if (out == nullptr) {
    return std::nullopt;
  }
  return OutputInfo{
      .logicalWidth = out->logicalWidth > 0 ? out->logicalWidth : out->width / std::max(1, out->scale),
      .logicalHeight = out->logicalHeight > 0 ? out->logicalHeight : out->height / std::max(1, out->scale),
      .scale = out->configuredScale(),
  };
}

Surface* WaylandConnection::pointerSurface() const noexcept { return WaylandSurface::fromWl(lastPointerSurface()); }

Surface* WaylandConnection::keyboardSurface() const noexcept { return WaylandSurface::fromWl(lastKeyboardSurface()); }

bool WaylandConnection::isLive(const Surface* surface) const noexcept { return WaylandSurface::isLive(surface); }

OutputId WaylandConnection::outputForSurface(const Surface& surface) const noexcept {
  return outputId(outputForSurface(wlSurfaceOf(surface)));
}

void WaylandConnection::ringBell(const Surface& surface) const { ringBell(wlSurfaceOf(surface)); }

std::unique_ptr<Display> createDisplay() { return std::make_unique<WaylandConnection>(); }

bool WaylandConnection::serverPresent() const {
  const char* name = std::getenv("WAYLAND_DISPLAY");
  const std::filesystem::path socket = name != nullptr && *name != '\0' ? name : "wayland-0";
  if (socket.is_absolute()) {
    return std::filesystem::exists(socket);
  }
  const std::string runtime = xdg::runtimeDir();
  return !runtime.empty() && std::filesystem::exists(std::filesystem::path(runtime) / socket);
}

std::unique_ptr<TextInputService> WaylandConnection::createTextInputService() {
  return std::make_unique<WaylandTextInputService>();
}

bool WaylandConnection::setDropTarget(const Surface& surface, std::vector<std::string> acceptedTypes, DropTarget target) {
  DragAndDrop* dnd = dragAndDrop();
  if (dnd == nullptr) {
    return false;
  }
  dnd->setAcceptedTypes(std::move(acceptedTypes));
  dnd->setTarget(wlSurfaceOf(surface), std::move(target));
  return true;
}

void WaylandConnection::clearDropTarget(const Surface& surface) {
  if (DragAndDrop* dnd = dragAndDrop(); dnd != nullptr) {
    dnd->clearTarget(wlSurfaceOf(surface));
  }
}

bool WaylandConnection::startDrag(const Surface& origin, DragOffer source) {
  DragAndDrop* dnd = dragAndDrop();
  return dnd != nullptr && dnd->startDrag(wlSurfaceOf(origin), m_seatHandler.lastPressSerial(),
                                          {.mimeTypes = std::move(source.mimeTypes),
                                           .data = std::move(source.data),
                                           .dataLater = std::move(source.dataLater),
                                           .actions = source.actions,
                                           .icon = source.icon != nullptr ? wlSurfaceOf(*source.icon) : nullptr,
                                           .finished = std::move(source.finished)});
}

std::unique_ptr<Surface> WaylandConnection::createDragIcon(std::uint32_t width, std::uint32_t height, std::int32_t bufferScale) {
  return std::make_unique<DragIconSurface>(*this, width, height, bufferScale);
}

std::string WaylandConnection::requestActivationToken(const Surface& surface, const std::string& appId) const {
  return requestActivationToken(wlSurfaceOf(surface), appId);
}

void WaylandConnection::activateSurface(const Surface& surface, const std::string& token) const {
  activateSurface(wlSurfaceOf(surface), token);
}

void WaylandConnection::requestAttention(const Surface& surface) const {
  wl_surface* const wl = wlSurfaceOf(surface);
  if (m_dskSurfaceManager != nullptr) {
    // An Andromeda compositor without request_attention would focus on a serial-less token; it gets nothing.
    WaylandSurface* owner = WaylandSurface::fromWl(wl);
    if (DskSurfaceClient* dsk = owner != nullptr ? owner->dsk() : nullptr; dsk != nullptr) {
      dsk->requestAttention();
    }
    return;
  }
  // Other compositors mark a window that activates with a token no input backs.
  requestTokenAsync(wl, {}, std::nullopt, [this, target = &surface, wl](std::string token) {
    if (isLive(target) && wlSurfaceOf(*target) == wl) {
      activateSurface(wl, token);
    }
  });
}

wl_output* WaylandConnection::wlOutput(OutputId id) const noexcept {
  for (const auto& out : m_outputs) {
    if (OutputId{out.name} == id && id != OutputId::None) {
      return out.output;
    }
  }
  return nullptr;
}

OutputId WaylandConnection::outputId(wl_output* output) const noexcept {
  const auto* out = output != nullptr ? findOutputByWl(output) : nullptr;
  return out != nullptr ? OutputId{out->name} : OutputId::None;
}

const WaylandOutput* WaylandConnection::findOutputByWl(wl_output* wlOutput) const {
  for (const auto& out : m_outputs) {
    if (out.output == wlOutput) {
      return &out;
    }
  }
  return nullptr;
}

WaylandOutput* WaylandConnection::findOutputByXdg(zxdg_output_v1* xdgOutput) {
  for (auto& out : m_outputs) {
    if (out.xdgOutput == xdgOutput) {
      return &out;
    }
  }
  return nullptr;
}

void WaylandConnection::handleGlobal(
    void* data, wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t version
) {
  auto* self = static_cast<WaylandConnection*>(data);
  self->bindGlobal(registry, name, interface, version);
}

void WaylandConnection::handleGlobalRemove(void* data, wl_registry* /*registry*/, std::uint32_t name) {
  auto* self = static_cast<WaylandConnection*>(data);
  auto it = std::ranges::find_if(self->m_outputs, [name](const WaylandOutput& output) { return output.name == name; });
  if (it == self->m_outputs.end()) {
    return;
  }

  // Detach the entry from m_outputs before running any callbacks: m_outputRemovedCallback runs
  // shell code that reads m_outputs (and may re-enter Wayland dispatch), so the container must be
  // in a consistent state — never observed or mutated mid-removal.
  WaylandOutput output = std::move(*it);
  self->m_outputs.erase(it);

  if (self->m_outputRemovedCallback && output.output != nullptr) {
    self->m_outputRemovedCallback(output.output);
  }
  self->forgetOutput(output.output);
  if (output.xdgOutput != nullptr) {
    zxdg_output_v1_destroy(output.xdgOutput);
  }
  if (output.output != nullptr) {
    if (wl_output_get_version(output.output) >= WL_OUTPUT_RELEASE_SINCE_VERSION) {
      wl_output_release(output.output);
    } else {
      wl_output_destroy(output.output);
    }
  }
  if (self->m_outputChangeCallback) {
    self->m_outputChangeCallback();
  }
}

void WaylandConnection::bindGlobal(
    wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t version
) {
  const std::string interfaceName = interface;

  if (m_purpose == Purpose::Screencopy && interfaceName != wl_shm_interface.name
      && interfaceName != wl_output_interface.name) {
    (void)bindExtensionGlobal(registry, name, interfaceName, version);
    return;
  }
  if (bindExtensionGlobal(registry, name, interfaceName, version)) {
    return;
  }

  if (interfaceName == wl_compositor_interface.name) {
    const auto bindVersion = std::min(version, kCompositorVersion);
    m_compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, bindVersion));
    return;
  }

  if (interfaceName == wl_seat_interface.name) {
    const auto bindVersion = std::min(version, kSeatVersion);
    m_seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, bindVersion));
    m_seatHandler.bind(m_seat);
    bindTextInputService();
    onSeatBound();
    notifyIdleCapabilitiesReady();
    return;
  }

  if (interfaceName == wl_shm_interface.name) {
    const auto bindVersion = std::min(version, kShmVersion);
    m_shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, bindVersion));
    return;
  }

  if (interfaceName == wl_subcompositor_interface.name) {
    const auto bindVersion = std::min(version, kSubcompositorVersion);
    m_subcompositor =
        static_cast<wl_subcompositor*>(wl_registry_bind(registry, name, &wl_subcompositor_interface, bindVersion));
    return;
  }

  if (interfaceName == "zwlr_layer_shell_v1") {
    m_hasLayerShellGlobal = true;
    const auto bindVersion = std::min(version, kLayerShellVersion);
    m_layerShell = static_cast<zwlr_layer_shell_v1*>(
        wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == zxdg_output_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kXdgOutputManagerVersion);
    m_xdgOutputManager = static_cast<zxdg_output_manager_v1*>(
        wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == xdg_wm_base_interface.name) {
    const auto bindVersion = std::min(version, kXdgWmBaseVersion);
    m_xdgWmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, bindVersion));
    xdg_wm_base_add_listener(m_xdgWmBase, &kXdgWmBaseListener, this);
    return;
  }

  if (interfaceName == zwp_pointer_gestures_v1_interface.name) {
    m_pointerGestures = static_cast<zwp_pointer_gestures_v1*>(
        wl_registry_bind(registry, name, &zwp_pointer_gestures_v1_interface, 1)
    );
    m_seatHandler.setPointerGestures(m_pointerGestures);
    return;
  }

  if (interfaceName == wp_cursor_shape_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kCursorShapeManagerVersion);
    m_cursorShapeManager = static_cast<wp_cursor_shape_manager_v1*>(
        wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, bindVersion)
    );
    m_seatHandler.setCursorShapeManager(m_cursorShapeManager);
    return;
  }

  if (interfaceName == zxdg_decoration_manager_v1_interface.name) {
    m_decorationManager = static_cast<zxdg_decoration_manager_v1*>(
        wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1)
    );
    return;
  }

  if (interfaceName == xdg_system_bell_v1_interface.name) {
    m_systemBell = static_cast<xdg_system_bell_v1*>(wl_registry_bind(registry, name, &xdg_system_bell_v1_interface, 1));
    return;
  }

  if (interfaceName == xdg_toplevel_tag_manager_v1_interface.name) {
    m_toplevelTagManager = static_cast<xdg_toplevel_tag_manager_v1*>(
        wl_registry_bind(registry, name, &xdg_toplevel_tag_manager_v1_interface, 1)
    );
    return;
  }

  if (interfaceName == xdg_activation_v1_interface.name) {
    const auto bindVersion = std::min(version, kXdgActivationVersion);
    m_xdgActivation =
        static_cast<xdg_activation_v1*>(wl_registry_bind(registry, name, &xdg_activation_v1_interface, bindVersion));
    return;
  }

  if (interfaceName == ext_idle_notifier_v1_interface.name) {
    const auto bindVersion = std::min(version, kExtIdleNotifierVersion);
    m_idleNotifier = static_cast<ext_idle_notifier_v1*>(
        wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, bindVersion)
    );
    notifyIdleCapabilitiesReady();
    return;
  }

  if (interfaceName == zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kShortcutsInhibitManagerVersion);
    m_shortcutsInhibitManager = static_cast<zwp_keyboard_shortcuts_inhibit_manager_v1*>(
        wl_registry_bind(registry, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == zwp_idle_inhibit_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kIdleInhibitManagerVersion);
    m_idleInhibitManager = static_cast<zwp_idle_inhibit_manager_v1*>(
        wl_registry_bind(registry, name, &zwp_idle_inhibit_manager_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == zxdg_exporter_v2_interface.name) {
    m_foreignExporter = static_cast<zxdg_exporter_v2*>(wl_registry_bind(registry, name, &zxdg_exporter_v2_interface, 1));
    return;
  }

  if (interfaceName == zxdg_importer_v2_interface.name) {
    m_foreignImporter = static_cast<zxdg_importer_v2*>(wl_registry_bind(registry, name, &zxdg_importer_v2_interface, 1));
    return;
  }

  if (interfaceName == dsk_app_menu_manager_v1_interface.name) {
    m_dskAppMenuManager = static_cast<dsk_app_menu_manager_v1*>(
        wl_registry_bind(registry, name, &dsk_app_menu_manager_v1_interface, std::min(version, 1U))
    );
    return;
  }
  if (interfaceName == dsk_surface_manager_v1_interface.name) {
    m_dskSurfaceManager = static_cast<dsk_surface_manager_v1*>(
        wl_registry_bind(registry, name, &dsk_surface_manager_v1_interface, std::min(version, 42U))
    );
    dsk_surface_manager_v1_add_listener(m_dskSurfaceManager, &kDskSurfaceManagerListener, this);
    return;
  }

  if (interfaceName == ext_background_effect_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kExtBackgroundEffectManagerVersion);
    m_backgroundEffectManager = static_cast<ext_background_effect_manager_v1*>(
        wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, bindVersion)
    );
    ext_background_effect_manager_v1_add_listener(m_backgroundEffectManager, &kBackgroundEffectListener, this);
    return;
  }

  if (interfaceName == wp_fractional_scale_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kFractionalScaleManagerVersion);
    m_fractionalScaleManager = static_cast<wp_fractional_scale_manager_v1*>(
        wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == zwp_primary_selection_device_manager_v1_interface.name) {
    m_primarySelectionManager = static_cast<zwp_primary_selection_device_manager_v1*>(
        wl_registry_bind(registry, name, &zwp_primary_selection_device_manager_v1_interface, 1));
    return;
  }

  if (interfaceName == wl_data_device_manager_interface.name) {
    m_dataDeviceManager = static_cast<wl_data_device_manager*>(
        wl_registry_bind(registry, name, &wl_data_device_manager_interface, std::min(version, 3U)));
    return;
  }

  if (interfaceName == wp_presentation_interface.name) {
    m_presentation = static_cast<wp_presentation*>(wl_registry_bind(registry, name, &wp_presentation_interface, 1));
    return;
  }

  if (interfaceName == wp_viewporter_interface.name) {
    const auto bindVersion = std::min(version, kViewporterVersion);
    m_viewporter = static_cast<wp_viewporter*>(wl_registry_bind(registry, name, &wp_viewporter_interface, bindVersion));
    return;
  }

  if (interfaceName == wp_single_pixel_buffer_manager_v1_interface.name) {
    m_singlePixelBuffers = static_cast<wp_single_pixel_buffer_manager_v1*>(
        wl_registry_bind(registry, name, &wp_single_pixel_buffer_manager_v1_interface, 1)
    );
    return;
  }

  if (interfaceName == hyprland_focus_grab_manager_v1_interface.name) {
    const auto bindVersion = std::min(version, kHyprlandFocusGrabManagerVersion);
    m_hyprlandFocusGrabManager = static_cast<hyprland_focus_grab_manager_v1*>(
        wl_registry_bind(registry, name, &hyprland_focus_grab_manager_v1_interface, bindVersion)
    );
    return;
  }

  if (interfaceName == zwp_text_input_manager_v3_interface.name) {
    const auto bindVersion = std::min(version, kTextInputManagerVersion);
    m_textInputManager = static_cast<zwp_text_input_manager_v3*>(
        wl_registry_bind(registry, name, &zwp_text_input_manager_v3_interface, bindVersion)
    );
    bindTextInputService();
    return;
  }

  if (interfaceName == zwlr_output_manager_v1_interface.name) {
    // head/mode release requests need v3; nothing useful to bind below that anyway.
    if (version < kOutputManagerMinVersion) {
      return;
    }
    const auto bindVersion = std::min(version, kOutputManagerVersion);
    m_outputManagerGlobalName = name;
    m_outputManagerGlobalVersion = bindVersion;
    m_outputManager = static_cast<zwlr_output_manager_v1*>(
        wl_registry_bind(registry, name, &zwlr_output_manager_v1_interface, bindVersion)
    );
    zwlr_output_manager_v1_add_listener(m_outputManager, &kOutputManagerListener, this);
    return;
  }

  if (interfaceName == wl_output_interface.name) {
    const auto bindVersion = std::min(version, kOutputVersion);
    auto* output = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, bindVersion));
    m_outputs.push_back(
        WaylandOutput{
            .name = name,
            .interfaceName = interfaceName,
            .connectorName = {},
            .description = {},
            .version = version,
            .output = output,
        }
    );
    wl_output_add_listener(output, &kOutputListener, this);
    if (m_xdgOutputManager != nullptr) {
      auto* xdgOut = zxdg_output_manager_v1_get_xdg_output(m_xdgOutputManager, output);
      m_outputs.back().xdgOutput = xdgOut;
      zxdg_output_v1_add_listener(xdgOut, &kXdgOutputListener, this);
    }
    // Notify the shell only after m_outputs is fully populated for this output: the callback runs
    // shell code that may mutate m_outputs, which would invalidate the back() access above.
    if (m_outputAddedCallback) {
      m_outputAddedCallback(output);
    }
  }
}

void WaylandConnection::bindTextInputService() {
  if (m_textInputService == nullptr) {
    return;
  }
  if (m_textInputManager == nullptr || m_seat == nullptr) {
    return;
  }
  m_textInputService->bind(m_textInputManager, m_seat);
}

void WaylandConnection::cleanup() {
  if (m_display != nullptr && m_displayHooks.closing) {
    m_displayHooks.closing();
  }
  cleanupExtensions();
  if (m_textInputService != nullptr) {
    m_textInputService->cleanup();
  }

  for (auto& out : m_outputs) {
    if (out.xdgOutput != nullptr) {
      zxdg_output_v1_destroy(out.xdgOutput);
      out.xdgOutput = nullptr;
    }
  }

  if (m_xdgOutputManager != nullptr) {
    zxdg_output_manager_v1_destroy(m_xdgOutputManager);
    m_xdgOutputManager = nullptr;
  }

  if (m_xdgWmBase != nullptr) {
    xdg_wm_base_destroy(m_xdgWmBase);
    m_xdgWmBase = nullptr;
  }

  if (m_layerShell != nullptr) {
    zwlr_layer_shell_v1_destroy(m_layerShell);
    m_layerShell = nullptr;
  }

  m_seatHandler.cleanup();

  if (m_decorationManager != nullptr) {
    zxdg_decoration_manager_v1_destroy(m_decorationManager);
    m_decorationManager = nullptr;
  }

  m_tokenRequests.clear();
  if (m_xdgActivation != nullptr) {
    xdg_activation_v1_destroy(m_xdgActivation);
    m_xdgActivation = nullptr;
  }
  if (m_systemBell != nullptr) {
    xdg_system_bell_v1_destroy(m_systemBell);
    m_systemBell = nullptr;
  }
  if (m_toplevelTagManager != nullptr) {
    xdg_toplevel_tag_manager_v1_destroy(m_toplevelTagManager);
    m_toplevelTagManager = nullptr;
  }

  if (m_idleNotifier != nullptr) {
    ext_idle_notifier_v1_destroy(m_idleNotifier);
    m_idleNotifier = nullptr;
  }
  if (m_shortcutsInhibitManager != nullptr) {
    zwp_keyboard_shortcuts_inhibit_manager_v1_destroy(m_shortcutsInhibitManager);
    m_shortcutsInhibitManager = nullptr;
  }
  if (m_idleInhibitManager != nullptr) {
    zwp_idle_inhibit_manager_v1_destroy(m_idleInhibitManager);
    m_idleInhibitManager = nullptr;
  }
  if (m_dskAppMenuManager != nullptr) {
    dsk_app_menu_manager_v1_destroy(m_dskAppMenuManager);
    m_dskAppMenuManager = nullptr;
  }
  if (m_dskSurfaceManager != nullptr) {
    dsk_surface_manager_v1_destroy(m_dskSurfaceManager);
    m_dskSurfaceManager = nullptr;
  }
  if (m_foreignExporter != nullptr) {
    zxdg_exporter_v2_destroy(m_foreignExporter);
    m_foreignExporter = nullptr;
  }
  if (m_foreignImporter != nullptr) {
    zxdg_importer_v2_destroy(m_foreignImporter);
    m_foreignImporter = nullptr;
  }
  if (m_backgroundEffectManager != nullptr) {
    ext_background_effect_manager_v1_destroy(m_backgroundEffectManager);
    m_backgroundEffectManager = nullptr;
    m_backgroundEffectBlurSupported = false;
  }

  if (m_fractionalScaleManager != nullptr) {
    wp_fractional_scale_manager_v1_destroy(m_fractionalScaleManager);
    m_fractionalScaleManager = nullptr;
  }

  if (m_hyprlandFocusGrabManager != nullptr) {
    hyprland_focus_grab_manager_v1_destroy(m_hyprlandFocusGrabManager);
    m_hyprlandFocusGrabManager = nullptr;
  }

  for (auto* mode : m_outputModes) {
    zwlr_output_mode_v1_release(mode);
  }
  m_outputModes.clear();
  for (const auto& entry : m_outputHeads) {
    zwlr_output_head_v1_release(entry.first);
  }
  m_outputHeads.clear();
  if (m_outputManager != nullptr) {
    zwlr_output_manager_v1_destroy(m_outputManager);
    m_outputManager = nullptr;
  }

  m_dragAndDrop.reset();
  m_primarySelection.reset();
  if (m_primarySelectionManager != nullptr) {
    zwp_primary_selection_device_manager_v1_destroy(m_primarySelectionManager);
    m_primarySelectionManager = nullptr;
  }
  if (m_dataDeviceManager != nullptr) {
    wl_data_device_manager_destroy(m_dataDeviceManager);
    m_dataDeviceManager = nullptr;
  }
  if (m_presentation != nullptr) {
    wp_presentation_destroy(m_presentation);
    m_presentation = nullptr;
  }

  if (m_viewporter != nullptr) {
    wp_viewporter_destroy(m_viewporter);
    m_viewporter = nullptr;
  }

  if (m_singlePixelBuffers != nullptr) {
    wp_single_pixel_buffer_manager_v1_destroy(m_singlePixelBuffers);
    m_singlePixelBuffers = nullptr;
  }

  if (m_textInputManager != nullptr) {
    zwp_text_input_manager_v3_destroy(m_textInputManager);
    m_textInputManager = nullptr;
  }

  if (m_cursorShapeManager != nullptr) {
    wp_cursor_shape_manager_v1_destroy(m_cursorShapeManager);
    m_cursorShapeManager = nullptr;
  }
  if (m_pointerGestures != nullptr) {
    zwp_pointer_gestures_v1_destroy(m_pointerGestures);
    m_pointerGestures = nullptr;
  }

  if (m_seat != nullptr) {
    wl_seat_destroy(m_seat);
    m_seat = nullptr;
  }

  if (m_shm != nullptr) {
    wl_shm_destroy(m_shm);
    m_shm = nullptr;
  }

  if (m_subcompositor != nullptr) {
    wl_subcompositor_destroy(m_subcompositor);
    m_subcompositor = nullptr;
  }

  if (m_compositor != nullptr) {
    wl_compositor_destroy(m_compositor);
    m_compositor = nullptr;
  }

  for (auto& output : m_outputs) {
    if (output.output != nullptr) {
      if (m_outputRemovedCallback) {
        m_outputRemovedCallback(output.output);
      }
      wl_output_destroy(output.output);
      output.output = nullptr;
    }
  }

  if (m_registry != nullptr) {
    wl_registry_destroy(m_registry);
    m_registry = nullptr;
  }

  if (m_display != nullptr) {
    wl_display_disconnect(m_display);
    m_display = nullptr;
  }

  m_outputs.clear();
  m_surfaceOutputMap.clear();
  m_surfaceOutputs.clear();
  m_layerSurfaceMap.clear();
  m_reservationWaits.clear();
  m_hasLayerShellGlobal = false;
  m_lastPointerOutput = nullptr;
  m_outputAddedCallback = nullptr;
  m_outputRemovedCallback = nullptr;
}

void WaylandConnection::logStartupSummary() const {
  kLog.info(
      "connected compositor={} shm={} layer-shell={} xdg-shell={} xdg-output={} fractional-scale={} "
      "output-management={} outputs={}",
      m_compositor != nullptr ? "yes" : "no", m_shm != nullptr ? "yes" : "no", hasLayerShell() ? "yes" : "no",
      hasXdgShell() ? "yes" : "no", hasXdgOutputManager() ? "yes" : "no", hasFractionalScale() ? "yes" : "no",
      hasOutputManagement() ? "yes" : "no", m_outputs.size()
  );
  logExtensionSummary();

  for (const auto& output : m_outputs) {
    const DetectedOutputScale detectedScale = detectOutputScale(output);
    if (detectedScale.available) {
      kLog.info(
          "output {} global={} wl_scale={} detected_fractional_scale={:.3F} logical={}x{} mode={}x{} orientation={} "
          "desc=\"{}\"",
          outputLabel(output), output.name, output.scale, detectedScale.scale, output.logicalWidth,
          output.logicalHeight, output.width, output.height, detectedScale.rotated ? "rotated" : "normal",
          output.description
      );
    } else {
      kLog.info(
          "output {} global={} wl_scale={} detected_fractional_scale=unavailable logical={}x{} mode={}x{} desc=\"{}\"",
          outputLabel(output), output.name, output.scale, output.logicalWidth, output.logicalHeight, output.width,
          output.height, output.description
      );
    }
  }
}

PrimarySelection* WaylandConnection::primarySelection() {
  if (m_primarySelection == nullptr && m_primarySelectionManager != nullptr && seat() != nullptr) {
    m_primarySelection = std::make_unique<PrimarySelection>(*this, m_primarySelectionManager);
  }
  return m_primarySelection.get();
}

DragAndDrop* WaylandConnection::dragAndDrop() {
  if (m_dragAndDrop == nullptr && m_dataDeviceManager != nullptr && seat() != nullptr) {
    m_dragAndDrop = DragAndDrop::create(*this, m_dataDeviceManager);
  }
  return m_dragAndDrop.get();
}

void WaylandConnection::setClipboardChangedCallback(std::function<void()> changed) {
  if (DragAndDrop* dnd = dragAndDrop()) {
    dnd->setSelectionChanged(std::move(changed));
  }
  (void)primarySelection(); // its device must exist to hear selections before the first middle click
}

std::vector<std::string> WaylandConnection::clipboardTypes() {
  DragAndDrop* dnd = dragAndDrop();
  return dnd != nullptr ? dnd->selectionTypes() : std::vector<std::string>{};
}

void WaylandConnection::readClipboard(
    const std::vector<std::string>& accepted, std::function<void(const std::string& mime, std::string bytes)> done,
    std::size_t maxBytes
) {
  if (DragAndDrop* dnd = dragAndDrop()) {
    dnd->readSelection(accepted, std::move(done), maxBytes);
  } else {
    done({}, {});
  }
}

bool WaylandConnection::setClipboard(
    std::uint32_t serial, std::vector<std::string> mimeTypes, std::function<std::string(const std::string& mime)> data
) {
  DragAndDrop* dnd = dragAndDrop();
  return dnd != nullptr && dnd->setSelection(serial, {.mimeTypes = std::move(mimeTypes), .data = std::move(data)});
}

std::optional<std::string> WaylandConnection::primaryText() {
  PrimarySelection* primary = primarySelection();
  return primary != nullptr ? primary->text() : std::nullopt;
}

void WaylandConnection::setPrimaryText(std::uint32_t serial, std::string text) {
  if (PrimarySelection* primary = primarySelection()) {
    primary->setText(serial, std::move(text));
  }
}

void WaylandConnection::whenPrimaryText(std::function<void(std::optional<std::string>)> done) {
  if (PrimarySelection* primary = primarySelection()) {
    primary->whenText(std::move(done));
  } else {
    done(std::nullopt);
  }
}
