#pragma once

#include "compositors/window_state.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct wl_output;
struct ext_workspace_manager_v1;

struct Workspace {
  std::string id;
  std::string name;
  std::vector<std::uint32_t> coordinates;
  std::uint32_t index = 0;
  bool active = false;
  bool urgent = false;
  bool occupied = false;
};

// Where a window's menus live (Andromeda IPC "app_menu").
struct WindowAppMenu {
  // DbusMenu: com.canonical.dbusmenu; Gtk: org.gtk.Menus + org.gtk.Actions; Dsk: dsk_app_menu_v1, read over IPC.
  enum class Kind : std::uint8_t { DbusMenu, Gtk, Dsk };
  Kind kind = Kind::DbusMenu;
  // Dsk: the window and its tree's serial.
  std::string windowId;
  std::uint64_t serial = 0;
  std::string service;
  std::string path;
  std::string applicationPath;
  std::string windowPath;
  bool operator==(const WindowAppMenu&) const = default;
};

// A window's process, for mapping windows to units (Activity) and for whether it still answers.
struct WindowProcess {
  std::int32_t pid = 0;
  std::string appId;
  bool notResponding = false;
  std::string windowId;
};

struct WorkspaceWindow {
  std::string windowId;
  std::string workspaceKey;
  std::string appId;
  std::string title;
  std::int32_t x = 0;
  std::int32_t y = 0;
  // 0 when the backend does not report a size.
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::string outputName;
  std::optional<WindowMinimizeState> minimizeState;
  std::int32_t pid = 0; // 0 when the backend does not report it
  bool notResponding = false; // the client missed the compositor's last ping
  std::optional<std::uint32_t> snapGroup;
  // The window's snap zone as fractions of the work area (x, y, w, h); set only with snapGroup.
  std::array<float, 4> snapZone{};
  std::optional<WindowAppMenu> appMenu;
  std::uint32_t x11WindowId = 0; // XWayland windows only
  bool floating = false;
  bool pinned = false;
  bool fullscreen = false;
  bool maximized = false;        // within the gaps, or a full-width column
  bool maximizedToEdges = false; // without them
};

// A running workspace slide on one output (Andromeda IPC "workspace_slide"): the screen shows `progress` of the way
// from workspace `from` to workspace `to` (ids as in Workspace::id).
struct WorkspaceSlide {
  enum class Phase : std::uint8_t { Tracking, Settling };
  Phase phase = Phase::Settling;
  std::string from;
  std::string to;
  double progress = 0.0;
  double timeMs = 0.0; // the compositor's animation clock at the frame
  bool operator==(const WorkspaceSlide&) const = default;
};

struct WorkspaceWindowAssignment {
  std::string windowId;
  std::string workspaceKey;
  std::string appId;
  std::string title;
  std::int32_t x = 0;
  std::int32_t y = 0;
  // 0 when the backend does not report a size.
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::optional<WindowMinimizeState> minimizeState;
};

// A workspace a window can be on, in the compositor's order.
struct WindowWorkspace {
  std::string output;
  std::string name; // empty for one that only has a position
  std::size_t position = 1;
  bool current = false; // the window is on it
};

struct TaskbarWindowCandidate {
  std::uintptr_t handleKey = 0;
  std::vector<std::string> appIds;
  std::string title;
};

enum class TaskbarAssignmentMode {
  Generic,
  WorkspaceOccurrenceTitle,
};

class WorkspaceBackend {
public:
  using ChangeCallback = std::function<void()>;

  virtual ~WorkspaceBackend() = default;

  [[nodiscard]] virtual const char* backendName() const = 0;
  [[nodiscard]] virtual bool isAvailable() const noexcept = 0;
  virtual void setChangeCallback(ChangeCallback callback) = 0;
  virtual void activate(const std::string& id) = 0;
  virtual void activateForOutput(wl_output* output, const std::string& id) = 0;
  virtual void activateForOutput(wl_output* output, const Workspace& workspace) = 0;
  [[nodiscard]] virtual std::vector<Workspace> all() const = 0;
  [[nodiscard]] virtual std::vector<Workspace> forOutput(wl_output* output) const = 0;
  [[nodiscard]] virtual std::unordered_map<std::string, std::vector<std::string>>
  appIdsByWorkspace(wl_output* /*output*/) const {
    return {};
  }
  [[nodiscard]] virtual TaskbarAssignmentMode taskbarAssignmentMode() const noexcept {
    return TaskbarAssignmentMode::Generic;
  }
  [[nodiscard]] virtual std::unordered_map<std::uintptr_t, WorkspaceWindow>
  assignTaskbarWindows(const std::vector<TaskbarWindowCandidate>& /*windows*/, wl_output* /*output*/) const {
    return {};
  }
  [[nodiscard]] virtual std::vector<WorkspaceWindow> workspaceWindows(wl_output* /*output*/) const { return {}; }
  // Workspace keys of the overlay workspaces currently open on `output` (nullptr = every
  // output), which backends hide from all()/forOutput().
  // Non-empty means the overlay supersedes the reported active workspace. Keys use the
  // WorkspaceWindow::workspaceKey namespace.
  [[nodiscard]] virtual std::vector<std::string> openOverlayWorkspaceKeys(wl_output* /*output*/) const { return {}; }
  virtual void focusWindow(const std::string& /*windowId*/) {}
  // Ext-foreign-toplevel identifier of the focused window, for compositors that publish one in
  // their IPC tree. Window capture itself needs sway >= 1.12, where
  // ext_foreign_toplevel_image_capture_source_manager_v1 landed. Separate namespace from
  // focusedWindowId(): sway's node ids drive focus/close actions, while this joins the
  // compositor-assigned ext capture source. Read together with publishesExtToplevelIdentity():
  // a nullopt here with true there means the compositor publishes one but has none right now,
  // whereas false there means it never will and callers may fall back.
  [[nodiscard]] virtual std::optional<std::string> focusedExtToplevelIdentifier() const { return std::nullopt; }
  // True only when this compositor is connected and observed publishing the identifier.
  [[nodiscard]] virtual bool publishesExtToplevelIdentity() const noexcept { return false; }
  virtual void cleanup() = 0;

  [[nodiscard]] virtual int pollFd() const noexcept { return -1; }
  [[nodiscard]] virtual short pollEvents() const noexcept { return POLLIN | POLLHUP | POLLERR; }
  [[nodiscard]] virtual int pollTimeoutMs() const noexcept { return -1; }
  virtual void dispatchPoll(short /*revents*/) {}
};

class ExtWorkspaceProtocolBinder {
public:
  virtual ~ExtWorkspaceProtocolBinder() = default;
  virtual void bindExtWorkspace(ext_workspace_manager_v1* manager) = 0;
};

class WorkspaceOutputNameResolver {
public:
  using Resolver = std::function<std::string(wl_output*)>;

  virtual ~WorkspaceOutputNameResolver() = default;
  virtual void setOutputNameResolver(Resolver resolver) = 0;
};

class WorkspaceSocketConnector {
public:
  virtual ~WorkspaceSocketConnector() = default;
  [[nodiscard]] virtual bool connectSocket() = 0;
};

namespace compositors {

  enum class WindowActionResult { Submitted, Minimized, Missing, Unconfirmed };

  // Only an explicit rejection naming the requested ext identifier permits a launch instead.
  inline WindowActionResult classifyFocusError(const std::string& windowId, const std::string& error) {
    return !windowId.empty() && error == "unknown window: " + windowId
        ? WindowActionResult::Missing : WindowActionResult::Unconfirmed;
  }

  class WorkspaceMetadataBackend {
  public:
    using ChangeCallback = std::function<void()>;

    virtual ~WorkspaceMetadataBackend() = default;
    virtual void setChangeCallback(ChangeCallback callback) = 0;
    // Overrides take ownership of the callback.
    // NOLINTNEXTLINE(performance-unnecessary-value-param)
    virtual void setWindowChangeCallback(ChangeCallback callback) { (void)callback; }
    // Overrides take ownership of the callback.
    // NOLINTNEXTLINE(performance-unnecessary-value-param)
    virtual void setOverviewChangeCallback(ChangeCallback callback) { (void)callback; }
    [[nodiscard]] virtual int pollFd() const noexcept { return -1; }
    [[nodiscard]] virtual short pollEvents() const noexcept { return POLLIN | POLLHUP | POLLERR; }
    [[nodiscard]] virtual int pollTimeoutMs() const noexcept { return -1; }
    virtual void dispatchPoll(short /*revents*/) {}
    virtual void apply(std::vector<Workspace>& /*workspaces*/, const std::string& /*outputName*/ = {}) const {}
    [[nodiscard]] virtual std::vector<std::string> workspaceKeys(const std::string& /*outputName*/ = {}) const {
      return {};
    }
    [[nodiscard]] virtual std::unordered_map<std::string, std::vector<std::string>>
    appIdsByWorkspace(const std::string& /*outputName*/ = {}) const {
      return {};
    }
    [[nodiscard]] virtual std::vector<WorkspaceWindow> workspaceWindows(const std::string& /*outputName*/ = {}) const {
      return {};
    }
    // True when ext-foreign-toplevel identifiers produced by this compositor
    // are exact compositor window IDs suitable for focus/close actions and
    // stable taskbar identity. Backends return true when they can join those
    // identifiers with their own IPC window model.
    [[nodiscard]] virtual bool hasExactWindowIdentity() const noexcept { return false; }
    [[nodiscard]] virtual std::optional<std::string> focusedWindowId() const { return std::nullopt; }
    // Focus a window by its compositor-specific id. Returns true if the backend
    // handled the request (so the caller can skip other focus paths). Named
    // distinctly from WorkspaceBackend::focusWindow so backends that implement
    // both interfaces don't hit a conflicting-return-type override.
    virtual bool focusWindowById(const std::string& /*windowId*/, bool /*warpPointer*/ = false) { return false; }
    virtual WindowActionResult requestExactFocus(const std::string& id) {
      return focusWindowById(id) ? WindowActionResult::Submitted : WindowActionResult::Unconfirmed;
    }
    virtual bool closeWindowById(const std::string& /*windowId*/) { return false; }
    [[nodiscard]] virtual std::optional<WindowMinimizeState> windowMinimizeState(std::string_view /*windowId*/) const {
      return std::nullopt;
    }
    virtual bool minimizeWindowById(const std::string& /*windowId*/) { return false; }
    virtual bool toggleFloatingById(const std::string& /*windowId*/) { return false; }
    // The workspaces of the window's own output first; empty when the compositor cannot move a window by its id.
    [[nodiscard]] virtual std::vector<WindowWorkspace> workspacesForWindow(std::string_view /*windowId*/) const {
      return {};
    }
    // Moves the window without following it.
    virtual bool moveWindowToWorkspace(const std::string& /*windowId*/, const WindowWorkspace& /*target*/) {
      return false;
    }
    // Ends the window's client at once; unsaved work is lost.
    virtual bool killWindowById(const std::string& /*windowId*/) { return false; }
    [[nodiscard]] virtual bool canTrackOverviewState() const noexcept { return false; }
    [[nodiscard]] virtual bool hasOverviewState() const noexcept { return false; }
    [[nodiscard]] virtual bool isOverviewOpen() const noexcept { return true; }
    // The finger's progress while a swipe drives the overview, else nullopt.
    [[nodiscard]] virtual std::optional<float> overviewGestureProgress() const noexcept { return std::nullopt; }
    // Overrides take ownership of the callback.
    // NOLINTNEXTLINE(performance-unnecessary-value-param)
    virtual void setSlideChangeCallback(ChangeCallback callback) { (void)callback; }
    // The slide running on `outputName`, else nullopt.
    [[nodiscard]] virtual std::optional<WorkspaceSlide> workspaceSlide(const std::string& /*outputName*/) const {
      return std::nullopt;
    }
    virtual void cleanup() = 0;
  };

} // namespace compositors
