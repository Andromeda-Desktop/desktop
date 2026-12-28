#pragma once

#include "compositors/keyboard_backend.h"
#include "compositors/output_backend.h"
#include "compositors/workspace_backend.h"
#include "compositors/shell_wayland_connection.h"
#include "core/signal.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct wl_output;
struct wl_surface;
struct ext_workspace_manager_v1;
struct zwlr_foreign_toplevel_handle_v1;
struct ext_foreign_toplevel_handle_v1;
class OutputProbe;
class SessionBus;
class WaylandWorkspaces;

namespace compositors {
  class CompositorRuntimeRegistry;
  class FocusedOutputBackend;
  class OutputPowerBackend;
  namespace andromeda {
    class AndromedaRuntime;
  }
} // namespace compositors

class WorkspaceAlertService;

class CompositorPlatform {
public:
  using ChangeCallback = std::function<void()>;

  // Lock builds only the backends the lock screen reads, so its event stream stays small.
  enum class Role : std::uint8_t { Shell, Lock };

  explicit CompositorPlatform(ShellWaylandConnection& wayland, Role role = Role::Shell);
  ~CompositorPlatform();

  CompositorPlatform(const CompositorPlatform&) = delete;
  CompositorPlatform& operator=(const CompositorPlatform&) = delete;

  void initialize();
  void cleanup();

  [[nodiscard]] ShellWaylandConnection& wayland() noexcept { return m_wayland; }
  [[nodiscard]] const ShellWaylandConnection& wayland() const noexcept { return m_wayland; }
  [[nodiscard]] wl_display* display() const noexcept;
  [[nodiscard]] bool hasXdgShell() const noexcept;
  [[nodiscard]] bool hasXdgActivation() const noexcept;
  [[nodiscard]] std::string requestActivationToken(wl_surface* surface, const std::string& appId = {}) const;
  void requestActivationTokenAsync(
      wl_surface* surface, const std::string& appId, std::function<void(std::string token)> done
  ) const;
  [[nodiscard]] bool hasGammaControl() const noexcept;
  [[nodiscard]] const std::vector<WaylandOutput>& outputs() const noexcept;
  [[nodiscard]] const WaylandOutput* findOutputByWl(wl_output* output) const;
  [[nodiscard]] wl_output* outputForSurface(wl_surface* surface) const noexcept;
  [[nodiscard]] FocusGrabService* focusGrabService() const noexcept;
  [[nodiscard]] bool hasPointerPosition() const noexcept;
  [[nodiscard]] bool hasTouchScreen() const noexcept;
  [[nodiscard]] wl_surface* lastPointerSurface() const noexcept;
  [[nodiscard]] wl_surface* lastKeyboardSurface() const noexcept;
  [[nodiscard]] double lastPointerX() const noexcept;
  [[nodiscard]] double lastPointerY() const noexcept;
  [[nodiscard]] std::uint32_t lastInputSerial() const noexcept;
  [[nodiscard]] zwlr_layer_surface_v1* layerSurfaceFor(wl_surface* surface) const noexcept;
  void stopKeyRepeat();
  void setCursorShape(std::uint32_t serial, std::uint32_t shape);

  // Output resolved from a real focus source (compositor IPC, focused-output
  // backend, active toplevel, keyboard/fresh-pointer surface). Returns nullptr
  // when no such source is available — callers that need an output regardless
  // should use preferredInteractiveOutput() or probeFocusedOutput().
  [[nodiscard]] wl_output*
  focusedInteractiveOutput(std::chrono::milliseconds pointerMaxAge = std::chrono::milliseconds(1200)) const;

  [[nodiscard]] wl_output*
  preferredInteractiveOutput(std::chrono::milliseconds pointerMaxAge = std::chrono::milliseconds(1200)) const;

  // Asks the compositor which output a NULL-output layer surface lands on (the
  // focused one) by mapping a throwaway 1x1 probe surface, then reports it. For
  // compositors with no focus source, where focusedInteractiveOutput() is null.
  // The callback receives the probed output, or nullptr on timeout. Only one
  // probe runs at a time; a new call cancels any in-flight probe.
  void probeFocusedOutput(std::function<void(wl_output*)> callback, std::chrono::milliseconds timeout);

  [[nodiscard]] std::optional<ActiveToplevel> activeToplevel() const;
  [[nodiscard]] wl_output* activeToplevelOutput() const;
  [[nodiscard]] std::vector<std::string> runningAppIds(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo>
  windowsForApp(const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo> windowsWithoutAppId(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<ToplevelInfo> enrichedWindowsForApp(
      const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter = nullptr
  ) const;
  [[nodiscard]] std::vector<ToplevelInfo> enrichedWindowsWithoutAppId(wl_output* outputFilter = nullptr) const;
  // True when taskbar windows carry exact compositor-assigned identities.
  [[nodiscard]] bool hasExactWindowIdentity() const noexcept;
  [[nodiscard]] bool containsWlrToplevelHandle(zwlr_foreign_toplevel_handle_v1* handle) const;
  void activateToplevel(zwlr_foreign_toplevel_handle_v1* handle);
  void activateToplevelForAppId(std::string_view appId);
  compositors::WindowActionResult activateToplevelInfo(const ToplevelInfo& window);
  // Primary click on one window; multi-window cycling continues to use activation.
  compositors::WindowActionResult activateOrMinimizeToplevelInfo(const ToplevelInfo& window);
  [[nodiscard]] std::optional<WindowMinimizeState> windowMinimizeState(const ToplevelInfo& window) const;
  [[nodiscard]] bool minimizeToplevelInfo(const ToplevelInfo& window);
  [[nodiscard]] std::optional<bool> hasUnminimizedToplevels(wl_output* outputFilter) const;
  void closeToplevel(zwlr_foreign_toplevel_handle_v1* handle);
  void closeToplevelInfo(const ToplevelInfo& window);
  void focusCompositorWindow(const std::string& windowId, bool warpPointer = false) const;
  // Acts on one window by its compositor id, focused or not. False when the compositor has no such command or refused.
  enum class WindowCommand : std::uint8_t { Close, Minimize, ToggleFloating, Kill };
  bool commandWindow(const std::string& windowId, WindowCommand command) const;
  // Where the window can go, its own output first; empty when the compositor cannot move a window by its id.
  [[nodiscard]] std::vector<WindowWorkspace> workspacesForWindow(std::string_view windowId) const;
  bool moveWindowToWorkspace(const std::string& windowId, const WindowWorkspace& target) const;
  [[nodiscard]] std::optional<WindowMinimizeState> windowMinimizeState(std::string_view windowId) const;

  // Removed in D2b.
  void prepareAppLaunchOnOutput(wl_output* output);

  // Removed in D2b.
  void moveToplevelToOutput(const ToplevelInfo& window, wl_output* output);


  void setToplevelChangeCallback(ChangeCallback callback);
  void setToplevelTitleCallback(std::function<void(bool active)> callback);
  [[nodiscard]] std::optional<std::string> compositorWindowIdForToplevel(zwlr_foreign_toplevel_handle_v1* handle) const;
  [[nodiscard]] std::optional<std::string>
  compositorWindowIdForExtToplevel(ext_foreign_toplevel_handle_v1* handle) const;
  [[nodiscard]] std::optional<std::string> compositorWindowIdForToplevelInfo(const ToplevelInfo& info) const;
  [[nodiscard]] zwlr_foreign_toplevel_handle_v1* toplevelHandleForCompositorWindowId(std::string_view windowId) const;
  [[nodiscard]] bool isCompositorWindowIdKnown(std::string_view windowId) const;
  [[nodiscard]] std::optional<std::string> focusedCompositorWindowId() const;
  // Live ext handle for a compositor window id (Hyprland mapping, or the committed ext identifier
  // on compositors that publish one), nullptr when unknown.
  [[nodiscard]] ext_foreign_toplevel_handle_v1* extHandleForCompositorWindowId(std::string_view windowId) const;
  // Focused window's ext-foreign-toplevel identifier. Separate from focusedCompositorWindowId(),
  // whose values drive focus/close actions and the taskbar's active-window match.
  [[nodiscard]] std::optional<std::string> focusedExtToplevelIdentifier() const;
  struct SnapGroupMember {
    ToplevelInfo window;
    // Zone as fractions of the work area (x, y, w, h).
    std::array<float, 4> zone{};
  };
  // The snap group of the first window in `windows` that has one (Andromeda only), members in zone order; empty when none.
  [[nodiscard]] std::vector<SnapGroupMember> snapGroupFor(const std::vector<ToplevelInfo>& windows) const;
  [[nodiscard]] std::optional<WorkspaceWindow> menuWindow(std::string_view windowId) const;
  // True when the focused window can be named exactly, so a failed lookup means the join is
  // still pending rather than that the title fallback should be tried.
  [[nodiscard]] bool hasExactExtToplevelIdentity() const noexcept;

  void setWorkspaceChangeCallback(ChangeCallback callback);
  void setOverviewChangeCallback(ChangeCallback callback);
  void activateWorkspace(const std::string& id);
  void activateWorkspace(wl_output* output, const std::string& id);
  void activateWorkspace(wl_output* output, const Workspace& workspace);
  std::size_t addWorkspacePollFds(std::vector<pollfd>& fds) const;
  [[nodiscard]] int workspacePollTimeoutMs() const noexcept;
  void dispatchWorkspacePoll(const std::vector<pollfd>& fds, std::size_t startIdx);
  void addEventStreamPollFds(std::vector<pollfd>& fds) const;
  [[nodiscard]] int eventStreamPollTimeoutMs() const noexcept;
  void dispatchEventStreamPoll(const std::vector<pollfd>& fds, std::size_t startIdx);
  [[nodiscard]] std::vector<Workspace> workspaces() const;
  [[nodiscard]] std::vector<Workspace> workspaces(wl_output* output) const;
  [[nodiscard]] std::unordered_map<std::string, std::vector<std::string>>
  appIdsByWorkspace(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<std::string> workspaceDisplayKeys(wl_output* outputFilter = nullptr) const;
  [[nodiscard]] std::vector<WorkspaceWindowAssignment>
  workspaceWindowAssignments(wl_output* outputFilter = nullptr) const;
  // Workspace keys of the overlay workspaces currently open on `outputFilter`
  // (nullptr = every output). Empty unless the active workspace backend tracks them.
  [[nodiscard]] std::vector<std::string> openOverlayWorkspaceKeys(wl_output* outputFilter = nullptr) const;

  // Workspace alerts: user-requested "attention" markers overlaid onto the
  // workspace model by reusing Workspace::id (no new per-backend identifier).
  void setWorkspaceAlertService(WorkspaceAlertService* service) noexcept;
  [[nodiscard]] bool isKnownWorkspaceAlertKey(std::string_view workspaceId) const;
  [[nodiscard]] std::optional<std::string> workspaceAlertKeyForWindow(std::string_view windowId) const;
  [[nodiscard]] std::size_t clearActiveWorkspaceAlerts(wl_output* output);
  [[nodiscard]] std::size_t clearActiveWorkspaceAlerts();
  [[nodiscard]] TaskbarAssignmentMode taskbarAssignmentMode() const noexcept;
  [[nodiscard]] bool supportsTaskbarWorkspaceGrouping() const noexcept;
  [[nodiscard]] std::unordered_map<std::uintptr_t, WorkspaceWindow>
  assignTaskbarWindows(const std::vector<TaskbarWindowCandidate>& windows, wl_output* outputFilter = nullptr) const;
  [[nodiscard]] const char* workspaceBackendName() const noexcept;
  // PID and app_id of every window the compositor reports a PID for (Andromeda IPC).
  [[nodiscard]] std::vector<WindowProcess> windowPids() const;

  [[nodiscard]] bool cycleKeyboardLayout() const;
  [[nodiscard]] bool setKeyboardLayout(const std::string& name) const;
  [[nodiscard]] bool hasKeyboardLayoutBackend() const noexcept;
  [[nodiscard]] std::optional<KeyboardLayoutState> keyboardLayoutState() const;
  [[nodiscard]] std::string currentKeyboardLayoutName() const;
  [[nodiscard]] std::vector<std::string> keyboardLayoutNames() const;

  void setKeyboardLayoutChangeCallback(ChangeCallback callback);
  void addKeyboardLayoutPollFds(std::vector<pollfd>& fds) const;
  void dispatchKeyboardLayoutPoll(const std::vector<pollfd>& fds, std::size_t startIdx);

  [[nodiscard]] bool requestSessionExit() const;
  [[nodiscard]] bool setOutputPower(bool on) const;
  // Connector name -> powered on, for the outputs the compositor reports.
  [[nodiscard]] std::unordered_map<std::string, bool> outputPowerStates() const;
  // True when the compositor reports outputs and every one is off.
  [[nodiscard]] bool allOutputsOff() const;
  void setOutputPowerOffPending(bool pending) noexcept { m_outputPowerOffPending = pending; }
  // True when this session runs on the physical displays (the compositor's DRM backend), asked of the compositor each
  // time. False for headless, nested and agent sessions, and when no compositor answers.
  [[nodiscard]] bool drivesPhysicalDisplays() const;
  [[nodiscard]] bool shouldSuppressLockTransition() const;
  void setOutputPowerChangeCallback(const ChangeCallback& callback);
  // False where the compositor reports no work areas and every output is usable whole.
  [[nodiscard]] bool tracksOutputWorkAreas() const noexcept;
  // Connector name -> work area as last reported; nullopt before the first report.
  [[nodiscard]] std::optional<std::unordered_map<std::string, OutputWorkArea>> outputWorkAreas() const;
  void setOutputWorkAreaChangeCallback(const ChangeCallback& callback);
  // Asks for the work areas as of now; `done` runs once outputWorkAreas() holds the answer. Where work areas are
  // tracked only.
  void requestOutputWorkAreas(const ChangeCallback& done);
  // Runs while the removed wl_output is still bound, before the output change callback.
  void setOutputRemovedCallback(std::function<void(wl_output*)> callback) { m_outputRemovedCallback = std::move(callback); }

  [[nodiscard]] bool tracksOverviewState() const noexcept;
  [[nodiscard]] bool hasOverviewState() const noexcept;
  [[nodiscard]] bool isOverviewOpen() const noexcept;
  // The Andromeda overview is open: the dock and the side bar islands step aside; the center island rest pill fades out.
  [[nodiscard]] bool overviewStepsChromeAside() const noexcept;
  // The finger's progress (0 closed, 1 open) while a swipe drives the Andromeda overview: chrome follows it.
  [[nodiscard]] std::optional<float> overviewGestureProgress() const noexcept;
  // The workspace slide running on `output` (Andromeda only); workspaceSlideChanged fires once per compositor frame
  // while any output slides, and once when a slide ends.
  [[nodiscard]] std::optional<WorkspaceSlide> workspaceSlide(wl_output* output) const;
  [[nodiscard]] Signal<>& workspaceSlideChanged() noexcept { return m_workspaceSlideChanged; }

  [[nodiscard]] bool closeOverview() const;
  // Opens or closes the compositor overview; false when the compositor has no overview action.
  bool toggleOverview() const;
  // Minimizes every window on the focused workspace, or brings them back (Andromeda only).
  bool toggleShowDesktop() const;

  [[nodiscard]] compositors::andromeda::AndromedaRuntime& andromedaRuntime() noexcept;
  [[nodiscard]] const compositors::andromeda::AndromedaRuntime& andromedaRuntime() const noexcept;

private:
  struct WorkspaceModelSnapshot {
    std::uint32_t outputName = 0;
    std::vector<Workspace> workspaces;
    std::vector<WorkspaceWindowAssignment> assignments;
  };

  void bindExtWorkspace(ext_workspace_manager_v1* manager);
  void notifyToplevelsChanged();
  void onOutputAdded(wl_output* output);
  void onOutputRemoved(wl_output* output);
  [[nodiscard]] wl_output* resolveOutputName(const std::string& outputName) const;
  [[nodiscard]] std::string connectorNameForOutput(wl_output* output) const;
  [[nodiscard]] std::vector<WorkspaceModelSnapshot> workspaceModelSnapshot() const;
  [[nodiscard]] static bool sameWorkspaceModelSnapshot(
      const std::vector<WorkspaceModelSnapshot>& lhs, const std::vector<WorkspaceModelSnapshot>& rhs
  );
  [[nodiscard]] bool extToplevelIsLive(const ext_foreign_toplevel_handle_v1* handle) const;

  ShellWaylandConnection& m_wayland;
  WorkspaceAlertService* m_workspaceAlertService = nullptr;
  std::unique_ptr<compositors::CompositorRuntimeRegistry> m_runtimeRegistry;
  std::unique_ptr<WaylandWorkspaces> m_workspaces;
  std::unique_ptr<compositors::WorkspaceMetadataBackend> m_workspaceMetadataBackend;
  std::vector<std::unique_ptr<compositors::FocusedOutputBackend>> m_focusedOutputBackends;
  std::unique_ptr<compositors::OutputPowerBackend> m_outputPowerBackend;
  mutable std::optional<bool> m_lastRequestedOutputPowerState;
  bool m_outputPowerOffPending = false;
  std::unique_ptr<KeyboardLayoutBackend> m_keyboardLayoutBackend;
  ChangeCallback m_workspaceChangeCallback;
  ChangeCallback m_overviewChangeCallback;
  Signal<> m_workspaceSlideChanged;
  ChangeCallback m_keyboardLayoutChangeCallback;
  ChangeCallback m_toplevelChangeCallback;
  std::function<void(bool active)> m_toplevelTitleCallback;
  std::function<void(wl_output*)> m_outputRemovedCallback;
  std::unique_ptr<OutputProbe> m_outputProbe;
  std::vector<WorkspaceModelSnapshot> m_lastWorkspaceModelSnapshot;
  std::optional<std::string> m_lastFocusedCompositorWindowId;
  bool m_initialized = false;
};
