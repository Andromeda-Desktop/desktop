#include "compositors/compositor_platform.h"

#include "compositors/andromeda/andromeda_keyboard_backend.h"
#include "compositors/andromeda/andromeda_output_backend.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/andromeda/andromeda_workspace_backend.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_runtime.h"
#include "compositors/ext_workspace/ext_workspace_output_backend.h"
#include "compositors/workspace_alert_service.h"
#include "core/log.h"
#include "core/process/process.h"
#include "util/string_utils.h"
#include "wayland/output_probe.h"
#include "compositors/shell_wayland_connection.h"
#include "compositors/wayland_workspaces.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <sys/types.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace compositors {

  class FocusedOutputBackend {
  public:
    virtual ~FocusedOutputBackend() = default;
    [[nodiscard]] virtual std::optional<std::string> focusedOutputName() const = 0;
    [[nodiscard]] virtual std::unordered_map<std::string, bool> outputPowerStates() const = 0;
    virtual void setOutputPowerChangeCallback(CompositorPlatform::ChangeCallback callback) = 0;
    [[nodiscard]] virtual std::optional<std::unordered_map<std::string, OutputWorkArea>> outputWorkAreas() const = 0;
    virtual void setOutputWorkAreaChangeCallback(CompositorPlatform::ChangeCallback callback) = 0;
    virtual void requestOutputWorkAreas(CompositorPlatform::ChangeCallback done) = 0;
  };

  class OutputPowerBackend {
  public:
    virtual ~OutputPowerBackend() = default;
    [[nodiscard]] virtual bool setOutputPower(ShellWaylandConnection& wayland, bool on) const = 0;
    [[nodiscard]] virtual bool isPerOutputTargeted() const noexcept { return false; }
  };

} // namespace compositors

namespace {

  constexpr Logger kLog("compositor_platform");

  [[nodiscard]] std::unordered_set<std::string>
  windowIdsFromAssignments(const std::vector<WorkspaceWindowAssignment>& assignments) {
    std::unordered_set<std::string> windowIds;
    windowIds.reserve(assignments.size());
    for (const auto& assignment : assignments) {
      if (!assignment.windowId.empty()) {
        windowIds.insert(assignment.windowId);
      }
    }
    return windowIds;
  }

  void
  retainToplevelsWithWindowIds(std::vector<ToplevelInfo>& windows, const std::unordered_set<std::string>& windowIds) {
    std::erase_if(windows, [&](const ToplevelInfo& window) { return !windowIds.contains(window.identifier); });
  }

  [[nodiscard]] const char* valueOrUnset(const char* value) {
    return value != nullptr && value[0] != '\0' ? value : "<unset>";
  }

  void logSessionExitContext(compositors::CompositorKind compositor) {
    kLog.info(
        "logout requested: compositor={} env_hint=\"{}\" xdg_session_id={} user={}", compositors::name(compositor),
        compositors::envHint(), valueOrUnset(std::getenv("XDG_SESSION_ID")), Private{valueOrUnset(std::getenv("USER"))}
    );
  }

  [[nodiscard]] bool requestLoginSessionExit() {
    if (const char* sessionId = std::getenv("XDG_SESSION_ID"); sessionId != nullptr
        && sessionId[0] != '\0'
        && process::launchFirstAvailable({{"loginctl", "terminate-session", sessionId}})) {
      return true;
    }

    if (process::launchFirstAvailable({{"systemctl", "--user", "stop", "graphical-session.target"}})) {
      return true;
    }
    if (const char* user = std::getenv("USER");
        user != nullptr && user[0] != '\0' && process::launchFirstAvailable({{"loginctl", "terminate-user", user}})) {
      return true;
    }

    return false;
  }

  template <typename BackendT> class FocusedOutputAdapter final : public compositors::FocusedOutputBackend {
  public:
    FocusedOutputAdapter() = default;

    template <typename... Args>
    explicit FocusedOutputAdapter(Args&&... args) : m_backend(std::forward<Args>(args)...) {}

    [[nodiscard]] std::optional<std::string> focusedOutputName() const override {
      return m_backend.focusedOutputName();
    }

    [[nodiscard]] std::unordered_map<std::string, bool> outputPowerStates() const override {
      if constexpr (requires { m_backend.outputPowerStates(); }) {
        return m_backend.outputPowerStates();
      }
      return {};
    }

    void setOutputPowerChangeCallback(CompositorPlatform::ChangeCallback callback) override {
      if constexpr (requires { m_backend.setOutputPowerChangeCallback(std::move(callback)); }) {
        m_backend.setOutputPowerChangeCallback(std::move(callback));
      }
    }

    [[nodiscard]] std::optional<std::unordered_map<std::string, OutputWorkArea>> outputWorkAreas() const override {
      if constexpr (requires { m_backend.outputWorkAreas(); }) {
        return m_backend.outputWorkAreas();
      }
      return std::nullopt;
    }

    void setOutputWorkAreaChangeCallback(CompositorPlatform::ChangeCallback callback) override {
      if constexpr (requires { m_backend.setOutputWorkAreaChangeCallback(std::move(callback)); }) {
        m_backend.setOutputWorkAreaChangeCallback(std::move(callback));
      }
    }

    void requestOutputWorkAreas(CompositorPlatform::ChangeCallback done) override {
      if constexpr (requires { m_backend.requestOutputWorkAreas(std::move(done)); }) {
        m_backend.requestOutputWorkAreas(std::move(done));
      }
    }

  private:
    BackendT m_backend;
  };

  template <typename BackendT> class KeyboardLayoutBackendAdapter final : public KeyboardLayoutBackend {
  public:
    KeyboardLayoutBackendAdapter() = default;

    template <typename... Args>
    explicit KeyboardLayoutBackendAdapter(Args&&... args) : m_backend(std::forward<Args>(args)...) {}

    [[nodiscard]] bool isAvailable() const noexcept override { return m_backend.isAvailable(); }
    [[nodiscard]] bool cycleLayout() const override { return m_backend.cycleLayout(); }
    [[nodiscard]] bool setLayout(const std::string& name) const override { return m_backend.setLayout(name); }
    [[nodiscard]] std::optional<KeyboardLayoutState> layoutState() const override { return m_backend.layoutState(); }
    [[nodiscard]] std::optional<std::string> currentLayoutName() const override {
      return m_backend.currentLayoutName();
    }

    bool connectSocket() override {
      if constexpr (requires { m_backend.connectSocket(); }) {
        return m_backend.connectSocket();
      }
      return false;
    }
    void setChangeCallback(ChangeCallback callback) override {
      if constexpr (requires { m_backend.setChangeCallback(std::move(callback)); }) {
        m_backend.setChangeCallback(std::move(callback));
      }
    }
    [[nodiscard]] int pollFd() const noexcept override {
      if constexpr (requires { m_backend.pollFd(); }) {
        return m_backend.pollFd();
      }
      return -1;
    }
    void dispatchPoll(short revents) override {
      if constexpr (requires { m_backend.dispatchPoll(revents); }) {
        m_backend.dispatchPoll(revents);
      }
    }
    void cleanup() override {
      if constexpr (requires { m_backend.cleanup(); }) {
        m_backend.cleanup();
      }
    }

  private:
    BackendT m_backend;
  };

  class LambdaOutputPowerBackend final : public compositors::OutputPowerBackend {
  public:
    using Callback = std::function<bool(ShellWaylandConnection&, bool)>;

    explicit LambdaOutputPowerBackend(Callback callback, bool perOutputTargeted = false)
        : m_callback(std::move(callback)), m_perOutputTargeted(perOutputTargeted) {}

    [[nodiscard]] bool setOutputPower(ShellWaylandConnection& wayland, bool on) const override {
      return m_callback && m_callback(wayland, on);
    }
    [[nodiscard]] bool isPerOutputTargeted() const noexcept override { return m_perOutputTargeted; }

  private:
    Callback m_callback;
    bool m_perOutputTargeted = false;
  };

  [[nodiscard]] bool setGenericOutputPower(ShellWaylandConnection& wayland, bool on) {
    return wayland.setOutputsPower(on) || compositors::ext_workspace::setOutputPower(on);
  }

  [[nodiscard]] std::unique_ptr<compositors::OutputPowerBackend>
  createOutputPowerBackend(compositors::CompositorRuntimeRegistry& runtimeRegistry) {
    if (!compositors::isAndromeda()) {
      return std::make_unique<LambdaOutputPowerBackend>(&setGenericOutputPower);
    }
    return std::make_unique<LambdaOutputPowerBackend>(
        [&runtime = runtimeRegistry.andromeda()](ShellWaylandConnection& wayland, bool on) {
          return wayland.setOutputsPower(on) || compositors::andromeda::setOutputPower(runtime, on);
        }
    );
  }

  [[nodiscard]] std::unique_ptr<compositors::FocusedOutputBackend>
  createFocusedOutputBackend(compositors::CompositorRuntimeRegistry& runtimeRegistry) {
    if (!compositors::isAndromeda()) {
      return nullptr;
    }
    return std::make_unique<FocusedOutputAdapter<AndromedaOutputBackend>>(runtimeRegistry.andromeda());
  }

  [[nodiscard]] std::unique_ptr<compositors::WorkspaceMetadataBackend>
  createWorkspaceMetadataBackend(compositors::CompositorRuntimeRegistry& runtimeRegistry) {
    if (!compositors::isAndromeda()) {
      return nullptr;
    }
    return std::make_unique<AndromedaWorkspaceBackend>(runtimeRegistry.andromeda());
  }

  [[nodiscard]] std::unique_ptr<KeyboardLayoutBackend>
  createKeyboardLayoutBackend(compositors::CompositorRuntimeRegistry& runtimeRegistry) {
    if (!compositors::isAndromeda()) {
      return nullptr;
    }
    return std::make_unique<KeyboardLayoutBackendAdapter<AndromedaKeyboardBackend>>(runtimeRegistry.andromeda());
  }

} // namespace

CompositorPlatform::CompositorPlatform(ShellWaylandConnection& wayland, Role role)
    : m_wayland(wayland), m_runtimeRegistry(std::make_unique<compositors::CompositorRuntimeRegistry>()),
      m_workspaces(std::make_unique<WaylandWorkspaces>()) {
  if (role == Role::Shell) {
    m_workspaceMetadataBackend = createWorkspaceMetadataBackend(*m_runtimeRegistry);
  }
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->setWindowChangeCallback([this] { notifyToplevelsChanged(); });
    m_workspaceMetadataBackend->setSlideChangeCallback([this] { m_workspaceSlideChanged.emit(); });
  }
  if (auto focusedOutputBackend = createFocusedOutputBackend(*m_runtimeRegistry); focusedOutputBackend != nullptr) {
    m_focusedOutputBackends.push_back(std::move(focusedOutputBackend));
  }
  m_outputPowerBackend = createOutputPowerBackend(*m_runtimeRegistry);
  m_keyboardLayoutBackend = createKeyboardLayoutBackend(*m_runtimeRegistry);

  m_workspaces->setOutputNameResolver([this](wl_output* output) { return connectorNameForOutput(output); });

  m_wayland.setWorkspaceManagerCallbacks([this](ext_workspace_manager_v1* manager) { bindExtWorkspace(manager); });
  m_wayland.setToplevelChangeCallback([this] { notifyToplevelsChanged(); });
  m_wayland.setToplevelTitleCallback([this](bool active) {
    if (m_toplevelTitleCallback) {
      m_toplevelTitleCallback(active);
    } else {
      notifyToplevelsChanged();
    }
  });
  m_wayland.setOutputLifecycleCallbacks(
      [this](wl_output* output) { onOutputAdded(output); }, [this](wl_output* output) { onOutputRemoved(output); }
  );
}

CompositorPlatform::~CompositorPlatform() {
  m_toplevelChangeCallback = {};
  m_workspaceChangeCallback = {};
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->setChangeCallback({});
    m_workspaceMetadataBackend->setWindowChangeCallback({});
    m_workspaceMetadataBackend->setOverviewChangeCallback({});
    m_workspaceMetadataBackend->setSlideChangeCallback({});
  }
  cleanup();
  m_wayland.setOutputLifecycleCallbacks({}, {});
  m_wayland.setWorkspaceManagerCallbacks({});
  m_wayland.setToplevelChangeCallback({});
  m_wayland.setToplevelTitleCallback({});
  m_wayland.setKeyboardLayoutChangeCallback({});
}

void CompositorPlatform::initialize() {
  if (m_initialized) {
    return;
  }
  m_initialized = true;

  m_workspaces->initialize();
  for (const auto& output : m_wayland.outputs()) {
    if (output.output != nullptr) {
      m_workspaces->onOutputAdded(output.output);
    }
  }
}

void CompositorPlatform::cleanup() {
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->cleanup();
  }
  if (m_workspaces != nullptr) {
    m_workspaces->cleanup();
  }
  m_initialized = false;
}

wl_display* CompositorPlatform::display() const noexcept { return m_wayland.display(); }

compositors::andromeda::AndromedaRuntime& CompositorPlatform::andromedaRuntime() noexcept {
  return m_runtimeRegistry->andromeda();
}

const compositors::andromeda::AndromedaRuntime& CompositorPlatform::andromedaRuntime() const noexcept {
  return m_runtimeRegistry->andromeda();
}

bool CompositorPlatform::hasXdgShell() const noexcept { return m_wayland.hasXdgShell(); }

bool CompositorPlatform::hasXdgActivation() const noexcept { return m_wayland.hasXdgActivation(); }

std::string CompositorPlatform::requestActivationToken(wl_surface* surface, const std::string& appId) const {
  return m_wayland.requestActivationToken(surface, appId);
}

void CompositorPlatform::requestActivationTokenAsync(
    wl_surface* surface, const std::string& appId, std::function<void(std::string token)> done
) const {
  m_wayland.requestActivationTokenAsync(surface, appId, std::move(done));
}

bool CompositorPlatform::hasGammaControl() const noexcept { return m_wayland.hasGammaControl(); }

const std::vector<WaylandOutput>& CompositorPlatform::outputs() const noexcept { return m_wayland.outputs(); }

const WaylandOutput* CompositorPlatform::findOutputByWl(wl_output* output) const {
  return m_wayland.findOutputByWl(output);
}

wl_output* CompositorPlatform::outputForSurface(wl_surface* surface) const noexcept {
  return m_wayland.outputForSurface(surface);
}

FocusGrabService* CompositorPlatform::focusGrabService() const noexcept { return m_wayland.focusGrabService(); }

bool CompositorPlatform::hasTouchScreen() const noexcept { return m_wayland.hasTouchScreen(); }

bool CompositorPlatform::hasPointerPosition() const noexcept { return m_wayland.hasPointerPosition(); }

wl_surface* CompositorPlatform::lastPointerSurface() const noexcept { return m_wayland.lastPointerSurface(); }

wl_surface* CompositorPlatform::lastKeyboardSurface() const noexcept { return m_wayland.lastKeyboardSurface(); }

double CompositorPlatform::lastPointerX() const noexcept { return m_wayland.lastPointerX(); }

double CompositorPlatform::lastPointerY() const noexcept { return m_wayland.lastPointerY(); }

std::uint32_t CompositorPlatform::lastInputSerial() const noexcept { return m_wayland.lastInputSerial(); }

zwlr_layer_surface_v1* CompositorPlatform::layerSurfaceFor(wl_surface* surface) const noexcept {
  return m_wayland.layerSurfaceFor(surface);
}

void CompositorPlatform::stopKeyRepeat() { m_wayland.stopKeyRepeat(); }

void CompositorPlatform::setCursorShape(std::uint32_t serial, std::uint32_t shape) {
  m_wayland.setCursorShape(serial, shape);
}

wl_output* CompositorPlatform::focusedInteractiveOutput(std::chrono::milliseconds pointerMaxAge) const {
  const auto outputReady = [this](wl_output* output) {
    const auto* info = m_wayland.findOutputByWl(output);
    return info != nullptr && info->done && info->output != nullptr && info->hasUsableGeometry();
  };

  for (const auto& backend : m_focusedOutputBackends) {
    if (backend == nullptr) {
      continue;
    }
    if (const auto focusedName = backend->focusedOutputName(); focusedName.has_value()) {
      if (wl_output* output = resolveOutputName(*focusedName); output != nullptr && outputReady(output)) {
        return output;
      }
    }
  }

  if (wl_output* output = m_wayland.activeToplevelOutput(); output != nullptr && outputReady(output)) {
    return output;
  }

  if (wl_surface* keyboardSurface = m_wayland.lastKeyboardSurface(); keyboardSurface != nullptr) {
    if (wl_output* output = m_wayland.outputForSurface(keyboardSurface); output != nullptr && outputReady(output)) {
      return output;
    }
  }

  if (m_wayland.hasFreshPointerOutput(pointerMaxAge)) {
    if (wl_output* output = m_wayland.lastPointerOutput(); outputReady(output)) {
      return output;
    }
  }

  return nullptr;
}

wl_output* CompositorPlatform::preferredInteractiveOutput(std::chrono::milliseconds pointerMaxAge) const {
  if (wl_output* focused = focusedInteractiveOutput(pointerMaxAge); focused != nullptr) {
    return focused;
  }

  const auto& outputs = m_wayland.outputs();
  const auto it = std::ranges::find_if(outputs, [](const WaylandOutput& output) {
    return output.done && output.output != nullptr && output.hasUsableGeometry();
  });
  return it != outputs.end() ? it->output : nullptr;
}

void CompositorPlatform::probeFocusedOutput(
    std::function<void(wl_output*)> callback, std::chrono::milliseconds timeout
) {
  // Replace any in-flight probe; only the latest request matters. A finished
  // probe goes inert (surface torn down, timer stopped) and lingers here until
  // the next probe or destruction replaces it.
  m_outputProbe = std::make_unique<OutputProbe>(m_wayland, timeout, std::move(callback));
}

std::optional<ActiveToplevel> CompositorPlatform::activeToplevel() const {
  return m_wayland.activeToplevel();
}

wl_output* CompositorPlatform::activeToplevelOutput() const {
  return m_wayland.activeToplevelOutput();
}

std::vector<std::string> CompositorPlatform::runningAppIds(wl_output* outputFilter) const {
  if (compositors::isAndromeda() && hasExactWindowIdentity()) {
    std::vector<std::string> ids;
    for (const auto& window : m_workspaceMetadataBackend->workspaceWindows(connectorNameForOutput(outputFilter))) {
      if (!window.appId.empty()
          && !std::ranges::contains(ids, window.appId)
          && m_wayland.extHandleForIdentifier(window.windowId) != nullptr) {
        ids.push_back(window.appId);
      }
    }
    return ids;
  }
  return m_wayland.runningAppIds(outputFilter);
}

std::vector<ToplevelInfo> CompositorPlatform::windowsForApp(
    const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter
) const {
  if (compositors::isAndromeda() && hasExactWindowIdentity()) {
    return enrichedWindowsForApp(idLower, wmClassLower, outputFilter);
  }
  auto windows = m_wayland.windowsForApp(idLower, wmClassLower, outputFilter);
  for (auto& window : windows) {
    window.minimizeState = windowMinimizeState(window);
  }
  return windows;
}

std::vector<ToplevelInfo> CompositorPlatform::windowsWithoutAppId(wl_output* outputFilter) const {
  if (compositors::isAndromeda() && hasExactWindowIdentity()) {
    return enrichedWindowsWithoutAppId(outputFilter);
  }
  auto windows = m_wayland.windowsWithoutAppId(outputFilter);
  for (auto& window : windows) {
    window.minimizeState = windowMinimizeState(window);
  }
  return windows;
}

std::vector<ToplevelInfo> CompositorPlatform::enrichedWindowsForApp(
    const std::string& idLower, const std::string& wmClassLower, wl_output* outputFilter
) const {
  if (m_workspaceMetadataBackend != nullptr
      && m_workspaceMetadataBackend->hasExactWindowIdentity()
      && m_wayland.hasExtForeignToplevelList()) {
    auto windows = m_wayland.extWindowsForApp(idLower, wmClassLower);
    for (auto& w : windows) {
      w.exactIdentity = true;
      w.minimizeState = windowMinimizeState(w);
    }
    if (!windows.empty()) {
      retainToplevelsWithWindowIds(windows, windowIdsFromAssignments(workspaceWindowAssignments(outputFilter)));
    }
    // Do not fall back to title/app-id matching while one side of the exact
    // identity join is still pending. The ext `done` or IPC update will retry.
    return windows;
  }
  return windowsForApp(idLower, wmClassLower, outputFilter);
}

std::vector<ToplevelInfo> CompositorPlatform::enrichedWindowsWithoutAppId(wl_output* outputFilter) const {
  if (m_workspaceMetadataBackend != nullptr
      && m_workspaceMetadataBackend->hasExactWindowIdentity()
      && m_wayland.hasExtForeignToplevelList()) {
    auto windows = m_wayland.extWindowsWithoutAppId();
    for (auto& w : windows) {
      w.exactIdentity = true;
      w.minimizeState = windowMinimizeState(w);
    }
    if (!windows.empty()) {
      retainToplevelsWithWindowIds(windows, windowIdsFromAssignments(workspaceWindowAssignments(outputFilter)));
    }
    return windows;
  }
  return windowsWithoutAppId(outputFilter);
}

bool CompositorPlatform::hasExactWindowIdentity() const noexcept {
  return m_workspaceMetadataBackend != nullptr
      && m_workspaceMetadataBackend->hasExactWindowIdentity()
      && m_wayland.hasExtForeignToplevelList();
}

void CompositorPlatform::activateToplevel(zwlr_foreign_toplevel_handle_v1* handle) {
  m_wayland.activateToplevel(handle);
}

void CompositorPlatform::activateToplevelForAppId(std::string_view appId) {
  if (appId.empty()) {
    return;
  }
  const std::string idLower = StringUtils::toLower(appId);
  const auto windows = windowsForApp(idLower, idLower);
  if (windows.empty()) {
    return;
  }
  activateToplevelInfo(windows.back());
}

compositors::WindowActionResult CompositorPlatform::activateToplevelInfo(const ToplevelInfo& window) {
  using enum compositors::WindowActionResult;
  if (window.exactIdentity && !window.identifier.empty() && m_workspaceMetadataBackend != nullptr) {
    if (window.extHandle != nullptr && m_wayland.extHandleForIdentifier(window.identifier) != window.extHandle) {
      return Unconfirmed; // A broken identity join alone does not prove the window is gone.
    }
    return m_workspaceMetadataBackend->requestExactFocus(window.identifier);
  }
  if (window.handle != nullptr) {
    activateToplevel(window.handle);
    return Submitted;
  }
  if (!window.identifier.empty()) {
    focusCompositorWindow(window.identifier);
    return Submitted;
  }
  return Unconfirmed;
}

std::optional<WindowMinimizeState> CompositorPlatform::windowMinimizeState(const ToplevelInfo& window) const {
  if (compositors::isAndromeda()
      && m_workspaceMetadataBackend != nullptr
      && window.exactIdentity
      && m_wayland.extHandleForIdentifier(window.identifier) != nullptr) {
    return m_workspaceMetadataBackend->windowMinimizeState(window.identifier);
  }
  return std::nullopt;
}

std::optional<WindowMinimizeState> CompositorPlatform::windowMinimizeState(std::string_view windowId) const {
  return m_workspaceMetadataBackend != nullptr ? m_workspaceMetadataBackend->windowMinimizeState(windowId) : std::nullopt;
}

bool CompositorPlatform::commandWindow(const std::string& windowId, WindowCommand command) const {
  if (m_workspaceMetadataBackend == nullptr || windowId.empty()) {
    return false;
  }
  switch (command) {
  case WindowCommand::Close:
    return m_workspaceMetadataBackend->closeWindowById(windowId);
  case WindowCommand::Minimize:
    return m_workspaceMetadataBackend->minimizeWindowById(windowId);
  case WindowCommand::ToggleFloating:
    return m_workspaceMetadataBackend->toggleFloatingById(windowId);
  case WindowCommand::Kill:
    return m_workspaceMetadataBackend->killWindowById(windowId);
  }
  return false;
}

std::vector<WindowWorkspace> CompositorPlatform::workspacesForWindow(std::string_view windowId) const {
  return m_workspaceMetadataBackend != nullptr ? m_workspaceMetadataBackend->workspacesForWindow(windowId)
                                               : std::vector<WindowWorkspace>{};
}

bool CompositorPlatform::moveWindowToWorkspace(const std::string& windowId, const WindowWorkspace& target) const {
  return m_workspaceMetadataBackend != nullptr && m_workspaceMetadataBackend->moveWindowToWorkspace(windowId, target);
}

bool CompositorPlatform::minimizeToplevelInfo(const ToplevelInfo& window) {
  const auto state = windowMinimizeState(window);
  if (!state.has_value() || !state->minimizable || state->minimized) {
    return false;
  }
  return m_workspaceMetadataBackend->minimizeWindowById(window.identifier);
}

compositors::WindowActionResult CompositorPlatform::activateOrMinimizeToplevelInfo(const ToplevelInfo& window) {
  const auto state = windowMinimizeState(window);
  const auto active = activeToplevel();
  const bool focused = window.handle != nullptr ? active.has_value() && active->handle == window.handle
      : window.exactIdentity
      ? focusedCompositorWindowId() == std::optional(window.identifier)
      : active.has_value() && !window.identifier.empty() && active->identifier == window.identifier;
  if (state.has_value() && !state->minimized && state->minimizable && focused) {
    return minimizeToplevelInfo(window) ? compositors::WindowActionResult::Minimized
                                        : compositors::WindowActionResult::Unconfirmed;
  }
  return activateToplevelInfo(window);
}

std::optional<bool> CompositorPlatform::hasUnminimizedToplevels(wl_output* outputFilter) const {
  bool sawWindow = false;
  bool unknown = false;
  const auto inspect = [&](const std::vector<ToplevelInfo>& windows) {
    for (const auto& window : windows) {
      sawWindow = true;
      if (!window.minimizeState.has_value()) {
        unknown = true;
      } else if (!window.minimizeState->minimized) {
        return true;
      }
    }
    return false;
  };
  for (const auto& appId : runningAppIds(outputFilter)) {
    const auto lower = StringUtils::toLower(appId);
    if (inspect(enrichedWindowsForApp(lower, lower, outputFilter))) {
      return true;
    }
  }
  if (inspect(enrichedWindowsWithoutAppId(outputFilter))) {
    return true;
  }
  return sawWindow && !unknown ? std::optional(false) : std::nullopt;
}

void CompositorPlatform::closeToplevel(zwlr_foreign_toplevel_handle_v1* handle) { m_wayland.closeToplevel(handle); }

void CompositorPlatform::closeToplevelInfo(const ToplevelInfo& window) {
  if (window.handle != nullptr) {
    closeToplevel(window.handle);
    return;
  }
  if (window.exactIdentity && !window.identifier.empty() && m_workspaceMetadataBackend != nullptr) {
    (void)m_workspaceMetadataBackend->closeWindowById(window.identifier);
  }
}

bool CompositorPlatform::containsWlrToplevelHandle(zwlr_foreign_toplevel_handle_v1* handle) const {
  return m_wayland.containsWlrToplevelHandle(handle);
}

void CompositorPlatform::setToplevelChangeCallback(ChangeCallback callback) {
  m_toplevelChangeCallback = std::move(callback);
}

void CompositorPlatform::setToplevelTitleCallback(std::function<void(bool active)> callback) {
  m_toplevelTitleCallback = std::move(callback);
}

void CompositorPlatform::notifyToplevelsChanged() {
  if (m_toplevelChangeCallback) {
    m_toplevelChangeCallback();
  }
}

// Removed in D2b.
std::optional<std::string>
CompositorPlatform::compositorWindowIdForToplevel(zwlr_foreign_toplevel_handle_v1* /*handle*/) const {
  return std::nullopt;
}

// Removed in D2b.
std::optional<std::string>
CompositorPlatform::compositorWindowIdForExtToplevel(ext_foreign_toplevel_handle_v1* /*handle*/) const {
  return std::nullopt;
}

std::optional<std::string> CompositorPlatform::compositorWindowIdForToplevelInfo(const ToplevelInfo& info) const {
  // An exact ext-toplevel identifier is the compositor window id, as
  // extHandleForCompositorWindowId assumes in the other direction.
  if (!info.identifier.empty() && hasExactExtToplevelIdentity()
      && (info.exactIdentity
          || (info.extHandle != nullptr && m_wayland.extHandleForIdentifier(info.identifier) == info.extHandle))) {
    return info.identifier;
  }
  return std::nullopt;
}

zwlr_foreign_toplevel_handle_v1*
CompositorPlatform::toplevelHandleForCompositorWindowId(const std::string_view /*windowId*/) const {
  return nullptr;
}

// Removed in D2b.
bool CompositorPlatform::isCompositorWindowIdKnown(const std::string_view /*windowId*/) const { return false; }

std::optional<std::string> CompositorPlatform::focusedCompositorWindowId() const {
  if (m_workspaceMetadataBackend != nullptr) {
    if (auto id = m_workspaceMetadataBackend->focusedWindowId(); id.has_value() && !id->empty()) {
      return id;
    }
  }
  return std::nullopt;
}

ext_foreign_toplevel_handle_v1*
CompositorPlatform::extHandleForCompositorWindowId(const std::string_view windowId) const {
  ext_foreign_toplevel_handle_v1* extHandle =
      hasExactExtToplevelIdentity() ? m_wayland.extHandleForIdentifier(windowId) : nullptr;
  if (extHandle == nullptr) {
    return nullptr;
  }
  return extToplevelIsLive(extHandle) ? extHandle : nullptr;
}

bool CompositorPlatform::extToplevelIsLive(const ext_foreign_toplevel_handle_v1* handle) const {
  bool live = false;
  m_wayland.visitExtToplevelHandles([&](ext_foreign_toplevel_handle_v1* candidate) {
    if (candidate == handle) {
      live = true;
    }
  });
  return live;
}

std::optional<std::string> CompositorPlatform::focusedExtToplevelIdentifier() const {
  return std::nullopt;
}

bool CompositorPlatform::hasExactExtToplevelIdentity() const noexcept {
  return hasExactWindowIdentity();
}

void CompositorPlatform::setWorkspaceChangeCallback(ChangeCallback callback) {
  m_workspaceChangeCallback = std::move(callback);
  m_lastWorkspaceModelSnapshot = workspaceModelSnapshot();
  m_lastFocusedCompositorWindowId = focusedCompositorWindowId();
  auto wrapper = [this] {
    auto nextSnapshot = workspaceModelSnapshot();
    auto nextFocused = focusedCompositorWindowId();
    if (sameWorkspaceModelSnapshot(nextSnapshot, m_lastWorkspaceModelSnapshot)
        && nextFocused == m_lastFocusedCompositorWindowId) {
      return;
    }
    m_lastWorkspaceModelSnapshot = std::move(nextSnapshot);
    m_lastFocusedCompositorWindowId = std::move(nextFocused);
    if (m_workspaceChangeCallback) {
      m_workspaceChangeCallback();
    }
  };

  if (m_workspaces != nullptr) {
    m_workspaces->setChangeCallback(wrapper);
  }
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->setChangeCallback(wrapper);
  }
}

void CompositorPlatform::setOverviewChangeCallback(ChangeCallback callback) {
  m_overviewChangeCallback = std::move(callback);
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->setOverviewChangeCallback(m_overviewChangeCallback);
  }
}

void CompositorPlatform::activateWorkspace(const std::string& id) {
  if (m_workspaces != nullptr) {
    m_workspaces->activate(id);
  }
}

void CompositorPlatform::activateWorkspace(wl_output* output, const std::string& id) {
  if (m_workspaces != nullptr) {
    m_workspaces->activateForOutput(output, id);
  }
}

void CompositorPlatform::activateWorkspace(wl_output* output, const Workspace& workspace) {
  if (m_workspaces != nullptr) {
    m_workspaces->activateForOutput(output, workspace);
  }
}

std::size_t CompositorPlatform::addWorkspacePollFds(std::vector<pollfd>& fds) const {
  const auto start = fds.size();
  if (m_workspaces != nullptr && m_workspaces->pollFd() >= 0) {
    fds.push_back({.fd = m_workspaces->pollFd(), .events = m_workspaces->pollEvents(), .revents = 0});
  }
  if (m_workspaceMetadataBackend != nullptr && m_workspaceMetadataBackend->pollFd() >= 0) {
    fds.push_back(
        {.fd = m_workspaceMetadataBackend->pollFd(), .events = m_workspaceMetadataBackend->pollEvents(), .revents = 0}
    );
  }
  return start;
}

int CompositorPlatform::workspacePollTimeoutMs() const noexcept {
  int timeout = m_workspaces != nullptr ? m_workspaces->pollTimeoutMs() : -1;
  if (m_workspaceMetadataBackend != nullptr) {
    const int trackerTimeout = m_workspaceMetadataBackend->pollTimeoutMs();
    if (trackerTimeout >= 0 && (timeout < 0 || trackerTimeout < timeout)) {
      timeout = trackerTimeout;
    }
  }
  return timeout;
}

void CompositorPlatform::dispatchWorkspacePoll(const std::vector<pollfd>& fds, std::size_t startIdx) {
  std::size_t index = startIdx;
  if (m_workspaces != nullptr
      && m_workspaces->pollFd() >= 0
      && index < fds.size()
      && fds[index].fd == m_workspaces->pollFd()) {
    m_workspaces->dispatchPoll(fds[index].revents);
    ++index;
  }

  if (m_workspaceMetadataBackend != nullptr) {
    short revents = 0;
    if (m_workspaceMetadataBackend->pollFd() >= 0
        && index < fds.size()
        && fds[index].fd == m_workspaceMetadataBackend->pollFd()) {
      revents = fds[index].revents;
    }
    m_workspaceMetadataBackend->dispatchPoll(revents);
  }
}

void CompositorPlatform::addEventStreamPollFds(std::vector<pollfd>& fds) const {
  if (const auto& runtime = m_runtimeRegistry->andromeda(); runtime.pollFd() >= 0) {
    fds.push_back({.fd = runtime.pollFd(), .events = runtime.pollEvents(), .revents = 0});
  }
}

int CompositorPlatform::eventStreamPollTimeoutMs() const noexcept {
  return compositors::isAndromeda() ? m_runtimeRegistry->andromeda().pollTimeoutMs() : -1;
}

void CompositorPlatform::dispatchEventStreamPoll(const std::vector<pollfd>& fds, std::size_t startIdx) {
  auto& runtime = m_runtimeRegistry->andromeda();
  const bool polled = runtime.pollFd() >= 0 && startIdx < fds.size() && fds[startIdx].fd == runtime.pollFd();
  runtime.dispatchPoll(polled ? fds[startIdx].revents : 0);
}

std::vector<Workspace> CompositorPlatform::workspaces() const {
  auto current = m_workspaces != nullptr ? m_workspaces->all() : std::vector<Workspace>{};
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->apply(current);
  }
  if (m_workspaceAlertService != nullptr) {
    m_workspaceAlertService->applyOverlay(current);
  }
  return current;
}

std::vector<Workspace> CompositorPlatform::workspaces(wl_output* output) const {
  auto current = m_workspaces != nullptr ? m_workspaces->forOutput(output) : std::vector<Workspace>{};
  if (m_workspaceMetadataBackend != nullptr) {
    m_workspaceMetadataBackend->apply(current, connectorNameForOutput(output));
  }
  if (m_workspaceAlertService != nullptr) {
    m_workspaceAlertService->applyOverlay(current);
  }
  return current;
}

void CompositorPlatform::setWorkspaceAlertService(WorkspaceAlertService* service) noexcept {
  m_workspaceAlertService = service;
}

bool CompositorPlatform::isKnownWorkspaceAlertKey(std::string_view workspaceId) const {
  if (workspaceId.empty()) {
    return false;
  }
  const auto& outputs = m_wayland.outputs();
  if (outputs.empty()) {
    return WorkspaceAlertService::isKnownWorkspaceToken(workspaceId, workspaces());
  }
  return std::ranges::any_of(outputs, [&](const auto& output) {
    return WorkspaceAlertService::isKnownWorkspaceToken(workspaceId, workspaces(output.output));
  });
}

std::optional<std::string> CompositorPlatform::workspaceAlertKeyForWindow(std::string_view windowId) const {
  if (windowId.empty()) {
    return std::nullopt;
  }
  // The assignment key is the backend's own workspace handle; the alert overlay
  // matches it against a workspace's id/name/index, so store it directly once
  // it resolves to a current workspace.
  const auto resolveForOutput = [this, windowId](wl_output* output) -> std::optional<std::string> {
    auto token = WorkspaceAlertService::workspaceTokenForWindow(windowId, workspaceWindowAssignments(output));
    if (token.has_value() && WorkspaceAlertService::isKnownWorkspaceToken(*token, workspaces(output))) {
      return token;
    }
    return std::nullopt;
  };

  const auto& outputs = m_wayland.outputs();
  if (outputs.empty()) {
    return resolveForOutput(nullptr);
  }
  for (const auto& output : outputs) {
    if (auto token = resolveForOutput(output.output); token.has_value()) {
      return token;
    }
  }
  return std::nullopt;
}

std::size_t CompositorPlatform::clearActiveWorkspaceAlerts(wl_output* output) {
  if (m_workspaceAlertService == nullptr || m_workspaceAlertService->empty()) {
    return 0;
  }
  return m_workspaceAlertService->clearActive(workspaces(output));
}

std::size_t CompositorPlatform::clearActiveWorkspaceAlerts() {
  if (m_workspaceAlertService == nullptr || m_workspaceAlertService->empty()) {
    return 0;
  }
  std::size_t cleared = 0;
  const auto& outputs = m_wayland.outputs();
  if (outputs.empty()) {
    return m_workspaceAlertService->clearActive(workspaces());
  }
  for (const auto& output : outputs) {
    cleared += m_workspaceAlertService->clearActive(workspaces(output.output));
  }
  return cleared;
}

std::unordered_map<std::string, std::vector<std::string>>
CompositorPlatform::appIdsByWorkspace(wl_output* outputFilter) const {
  if (m_workspaceMetadataBackend != nullptr) {
    const auto fromMetadata = m_workspaceMetadataBackend->appIdsByWorkspace(connectorNameForOutput(outputFilter));
    if (!fromMetadata.empty()) {
      return fromMetadata;
    }
  }
  return m_workspaces != nullptr ? m_workspaces->appIdsByWorkspace(outputFilter)
                                 : std::unordered_map<std::string, std::vector<std::string>>{};
}

std::vector<std::string> CompositorPlatform::workspaceDisplayKeys(wl_output* outputFilter) const {
  if (m_workspaceMetadataBackend != nullptr) {
    return m_workspaceMetadataBackend->workspaceKeys(connectorNameForOutput(outputFilter));
  }
  return {};
}

std::vector<WorkspaceWindowAssignment> CompositorPlatform::workspaceWindowAssignments(wl_output* outputFilter) const {
  std::vector<WorkspaceWindow> windows;
  if (m_workspaceMetadataBackend != nullptr) {
    windows = m_workspaceMetadataBackend->workspaceWindows(connectorNameForOutput(outputFilter));
  }
  if (windows.empty() && m_workspaces != nullptr) {
    windows = m_workspaces->workspaceWindows(outputFilter);
  }

  std::vector<WorkspaceWindowAssignment> result;
  result.reserve(windows.size());
  for (const auto& window : windows) {
    result.push_back(
        WorkspaceWindowAssignment{
            .windowId = window.windowId,
            .workspaceKey = window.workspaceKey,
            .appId = window.appId,
            .title = window.title,
            .x = window.x,
            .y = window.y,
            .width = window.width,
            .height = window.height,
            .minimizeState = window.minimizeState,
        }
    );
  }
  return result;
}

std::vector<std::string> CompositorPlatform::openOverlayWorkspaceKeys(wl_output* outputFilter) const {
  return m_workspaces != nullptr ? m_workspaces->openOverlayWorkspaceKeys(outputFilter) : std::vector<std::string>{};
}

TaskbarAssignmentMode CompositorPlatform::taskbarAssignmentMode() const noexcept {
  return m_workspaces != nullptr ? m_workspaces->taskbarAssignmentMode() : TaskbarAssignmentMode::Generic;
}

bool CompositorPlatform::supportsTaskbarWorkspaceGrouping() const noexcept {
  if (taskbarAssignmentMode() == TaskbarAssignmentMode::WorkspaceOccurrenceTitle) {
    return true;
  }

  if (m_workspaces != nullptr && std::string_view(m_workspaces->backendName()) != "none") {
    return true;
  }
  if (m_workspaceMetadataBackend != nullptr && !m_workspaceMetadataBackend->workspaceKeys({}).empty()) {
    return true;
  }
  return false;
}

std::unordered_map<std::uintptr_t, WorkspaceWindow> CompositorPlatform::assignTaskbarWindows(
    const std::vector<TaskbarWindowCandidate>& windows, wl_output* outputFilter
) const {
  return m_workspaces != nullptr ? m_workspaces->assignTaskbarWindows(windows, outputFilter)
                                 : std::unordered_map<std::uintptr_t, WorkspaceWindow>{};
}

const char* CompositorPlatform::workspaceBackendName() const noexcept {
  return m_workspaces != nullptr ? m_workspaces->backendName() : "none";
}

void CompositorPlatform::focusCompositorWindow(const std::string& windowId, bool warpPointer) const {
  if (m_workspaceMetadataBackend != nullptr && m_workspaceMetadataBackend->focusWindowById(windowId, warpPointer)) {
    return;
  }
  if (m_workspaces != nullptr) {
    m_workspaces->focusWindow(windowId);
  }
}

// Removed in D2b.
void CompositorPlatform::prepareAppLaunchOnOutput(wl_output* /*output*/) {}

// Removed in D2b.
void CompositorPlatform::moveToplevelToOutput(const ToplevelInfo& /*window*/, wl_output* /*output*/) {}

bool CompositorPlatform::cycleKeyboardLayout() const {
  return m_keyboardLayoutBackend != nullptr && m_keyboardLayoutBackend->cycleLayout();
}

bool CompositorPlatform::setKeyboardLayout(const std::string& name) const {
  return m_keyboardLayoutBackend != nullptr && m_keyboardLayoutBackend->setLayout(name);
}

bool CompositorPlatform::hasKeyboardLayoutBackend() const noexcept {
  return m_keyboardLayoutBackend != nullptr && m_keyboardLayoutBackend->isAvailable();
}

std::optional<KeyboardLayoutState> CompositorPlatform::keyboardLayoutState() const {
  if (m_keyboardLayoutBackend == nullptr) {
    return std::nullopt;
  }
  return m_keyboardLayoutBackend->layoutState();
}

std::string CompositorPlatform::currentKeyboardLayoutName() const {
  if (m_keyboardLayoutBackend != nullptr) {
    if (auto backendName = m_keyboardLayoutBackend->currentLayoutName();
        backendName.has_value() && !backendName->empty()) {
      return *backendName;
    }
  }
  return m_wayland.currentKeyboardLayoutName();
}

std::vector<std::string> CompositorPlatform::keyboardLayoutNames() const {
  if (m_keyboardLayoutBackend != nullptr) {
    if (const auto state = m_keyboardLayoutBackend->layoutState(); state.has_value() && !state->names.empty()) {
      if (state->names.size() > 1) {
        return state->names;
      }
      auto waylandNames = m_wayland.keyboardLayoutNames();
      return waylandNames.size() > state->names.size() ? waylandNames : state->names;
    }
  }
  return m_wayland.keyboardLayoutNames();
}

void CompositorPlatform::setKeyboardLayoutChangeCallback(ChangeCallback callback) {
  m_keyboardLayoutChangeCallback = std::move(callback);
  if (m_keyboardLayoutBackend != nullptr) {
    m_keyboardLayoutBackend->setChangeCallback(m_keyboardLayoutChangeCallback);
    m_keyboardLayoutBackend->connectSocket();
  } else {
    // No compositor IPC: the seat's xkb group is the only layout source, so it drives change events.
    m_wayland.setKeyboardLayoutChangeCallback(m_keyboardLayoutChangeCallback);
  }
}

void CompositorPlatform::addKeyboardLayoutPollFds(std::vector<pollfd>& fds) const {
  if (m_keyboardLayoutBackend != nullptr && m_keyboardLayoutBackend->pollFd() >= 0) {
    fds.push_back(
        {.fd = m_keyboardLayoutBackend->pollFd(), .events = m_keyboardLayoutBackend->pollEvents(), .revents = 0}
    );
  }
}

void CompositorPlatform::dispatchKeyboardLayoutPoll(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (m_keyboardLayoutBackend != nullptr && m_keyboardLayoutBackend->pollFd() >= 0 && startIdx < fds.size()) {
    m_keyboardLayoutBackend->dispatchPoll(fds[startIdx].revents);
  }
}

bool CompositorPlatform::requestSessionExit() const {
  const compositors::CompositorKind compositor = compositors::detect();
  logSessionExitContext(compositor);

  constexpr std::chrono::milliseconds kUwsmProbeTimeout{2000};
  if (process::commandExists("uwsm")
      && process::runSyncWithTimeout({"uwsm", "check", "is-active", "compositor-only"}, kUwsmProbeTimeout).exitCode
          == 0) {
    return process::runAsync({"uwsm", "stop"});
  }

  // noctalia's session menu is its own confirmation, so bypass andromeda's.
  if (compositor == compositors::CompositorKind::Andromeda
      && m_runtimeRegistry->andromeda().requestAction("session-quit:skip-confirmation")) {
    return true;
  }

  return requestLoginSessionExit();
}

bool CompositorPlatform::setOutputPower(bool on) const {
  if (m_outputPowerBackend == nullptr) {
    return false;
  }
  // A failed multi-output request may still have powered off some outputs.
  if (!on) {
    m_lastRequestedOutputPowerState = false;
  }
  if (!m_outputPowerBackend->setOutputPower(m_wayland, on)) {
    return false;
  }
  m_lastRequestedOutputPowerState = on;
  return true;
}

std::unordered_map<std::string, bool> CompositorPlatform::outputPowerStates() const {
  std::unordered_map<std::string, bool> states;
  for (const auto& backend : m_focusedOutputBackends) {
    states.merge(backend->outputPowerStates());
  }
  return states;
}

bool CompositorPlatform::allOutputsOff() const {
  const auto states = outputPowerStates();
  return !states.empty() && std::ranges::none_of(states, [](const auto& s) { return s.second; });
}

bool CompositorPlatform::drivesPhysicalDisplays() const {
  return compositors::isAndromeda() && compositors::andromeda::drivesPhysicalDisplays(andromedaRuntime());
}

bool CompositorPlatform::shouldSuppressLockTransition() const {
  if (m_outputPowerOffPending) {
    return true;
  }
  std::unordered_map<std::string, bool> states;
  for (const auto& backend : m_focusedOutputBackends) {
    states = backend->outputPowerStates();
  }
  bool hasOutput = false;
  bool allKnown = true;
  for (const auto& output : m_wayland.outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    hasOutput = true;
    const auto state = states.find(output.connectorName);
    if (state == states.end()) {
      allKnown = false;
    } else if (!state->second) {
      return true;
    }
  }
  if (hasOutput && allKnown) {
    return false;
  }
  return m_lastRequestedOutputPowerState == false;
}

void CompositorPlatform::setOutputPowerChangeCallback(const ChangeCallback& callback) {
  for (auto& backend : m_focusedOutputBackends) {
    backend->setOutputPowerChangeCallback(callback);
  }
}

bool CompositorPlatform::tracksOutputWorkAreas() const noexcept { return !m_focusedOutputBackends.empty(); }

std::optional<std::unordered_map<std::string, OutputWorkArea>> CompositorPlatform::outputWorkAreas() const {
  for (const auto& backend : m_focusedOutputBackends) {
    if (auto areas = backend->outputWorkAreas()) {
      return areas;
    }
  }
  return std::nullopt;
}

void CompositorPlatform::setOutputWorkAreaChangeCallback(const ChangeCallback& callback) {
  for (auto& backend : m_focusedOutputBackends) {
    backend->setOutputWorkAreaChangeCallback(callback);
  }
}

void CompositorPlatform::requestOutputWorkAreas(const ChangeCallback& done) {
  for (auto& backend : m_focusedOutputBackends) {
    backend->requestOutputWorkAreas(done);
  }
}

bool CompositorPlatform::tracksOverviewState() const noexcept {
  return m_workspaceMetadataBackend != nullptr && m_workspaceMetadataBackend->canTrackOverviewState();
}

bool CompositorPlatform::hasOverviewState() const noexcept {
  return m_workspaceMetadataBackend != nullptr && m_workspaceMetadataBackend->hasOverviewState();
}

bool CompositorPlatform::isOverviewOpen() const noexcept {
  if (m_workspaceMetadataBackend == nullptr || !m_workspaceMetadataBackend->hasOverviewState()) {
    return true;
  }
  return m_workspaceMetadataBackend->isOverviewOpen();
}

bool CompositorPlatform::overviewStepsChromeAside() const noexcept {
  return compositors::isAndromeda() && hasOverviewState() && isOverviewOpen();
}

std::optional<float> CompositorPlatform::overviewGestureProgress() const noexcept {
  if (!compositors::isAndromeda() || m_workspaceMetadataBackend == nullptr) {
    return std::nullopt;
  }
  return m_workspaceMetadataBackend->overviewGestureProgress();
}

std::optional<WorkspaceSlide> CompositorPlatform::workspaceSlide(wl_output* output) const {
  if (m_workspaceMetadataBackend == nullptr || output == nullptr) {
    return std::nullopt;
  }
  return m_workspaceMetadataBackend->workspaceSlide(connectorNameForOutput(output));
}

bool CompositorPlatform::toggleOverview() const {
  if (compositors::isAndromeda()) {
    return andromedaRuntime().requestAction("overview-toggle");
  }
  return false;
}

bool CompositorPlatform::toggleShowDesktop() const {
  return compositors::isAndromeda() && andromedaRuntime().requestAction("workspace-toggle-show-desktop");
}

bool CompositorPlatform::closeOverview() const {
  if (!tracksOverviewState() || !hasOverviewState() || !isOverviewOpen()) {
    return false;
  }
  if (compositors::isAndromeda()) {
    return andromedaRuntime().requestAction("overview-toggle");
  }
  return false;
}

void CompositorPlatform::bindExtWorkspace(ext_workspace_manager_v1* manager) {
  if (m_workspaces != nullptr) {
    m_workspaces->bindExtWorkspace(manager);
  }
}

void CompositorPlatform::onOutputAdded(wl_output* output) {
  if (m_workspaces != nullptr) {
    m_workspaces->onOutputAdded(output);
  }
  if (m_outputPowerBackend != nullptr
      && m_outputPowerBackend->isPerOutputTargeted()
      && m_lastRequestedOutputPowerState.has_value()) {
    (void)m_outputPowerBackend->setOutputPower(m_wayland, *m_lastRequestedOutputPowerState);
  }
}

void CompositorPlatform::onOutputRemoved(wl_output* output) {
  if (m_workspaces != nullptr) {
    m_workspaces->onOutputRemoved(output);
  }
  if (m_outputRemovedCallback) {
    m_outputRemovedCallback(output);
  }
}

wl_output* CompositorPlatform::resolveOutputName(const std::string& outputName) const {
  if (outputName.empty()) {
    return nullptr;
  }
  for (const auto& output : m_wayland.outputs()) {
    if (output.output == nullptr) {
      continue;
    }
    if (output.connectorName == outputName || output.description == outputName) {
      return output.output;
    }
  }
  return nullptr;
}

std::string CompositorPlatform::connectorNameForOutput(wl_output* output) const {
  if (output == nullptr) {
    return {};
  }
  for (const auto& candidate : m_wayland.outputs()) {
    if (candidate.output == output) {
      return candidate.connectorName;
    }
  }
  return {};
}

std::vector<CompositorPlatform::WorkspaceModelSnapshot> CompositorPlatform::workspaceModelSnapshot() const {
  auto sortedAssignments = [](std::vector<WorkspaceWindowAssignment> assignments) {
    std::ranges::sort(assignments, [](const auto& lhs, const auto& rhs) {
      if (lhs.windowId != rhs.windowId) {
        return lhs.windowId < rhs.windowId;
      }
      if (lhs.workspaceKey != rhs.workspaceKey) {
        return lhs.workspaceKey < rhs.workspaceKey;
      }
      return lhs.appId < rhs.appId;
    });
    return assignments;
  };

  auto makeSnapshot = [&](const WaylandOutput* output) {
    auto* wlOutput = output != nullptr ? output->output : nullptr;
    return WorkspaceModelSnapshot{
        .outputName = output != nullptr ? output->name : 0,
        .workspaces = workspaces(wlOutput),
        .assignments = sortedAssignments(workspaceWindowAssignments(wlOutput)),
    };
  };

  std::vector<WorkspaceModelSnapshot> snapshot;
  const auto& outputs = m_wayland.outputs();
  if (outputs.empty()) {
    snapshot.push_back(makeSnapshot(nullptr));
    return snapshot;
  }

  snapshot.reserve(outputs.size());
  for (const auto& output : outputs) {
    snapshot.push_back(makeSnapshot(&output));
  }
  return snapshot;
}

bool CompositorPlatform::sameWorkspaceModelSnapshot(
    const std::vector<WorkspaceModelSnapshot>& lhs, const std::vector<WorkspaceModelSnapshot>& rhs
) {
  auto sameWorkspace = [](const Workspace& a, const Workspace& b) {
    return a.id == b.id
        && a.name == b.name
        && a.coordinates == b.coordinates
        && a.active == b.active
        && a.urgent == b.urgent
        && a.occupied == b.occupied;
  };
  auto sameAssignment = [](const WorkspaceWindowAssignment& a, const WorkspaceWindowAssignment& b) {
    return a.windowId == b.windowId
        && a.workspaceKey == b.workspaceKey
        && a.appId == b.appId
        && a.title == b.title
        && a.x == b.x
        && a.y == b.y
        && a.width == b.width
        && a.height == b.height;
  };

  if (lhs.size() != rhs.size()) {
    return false;
  }
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    if (lhs[i].outputName != rhs[i].outputName
        || lhs[i].workspaces.size() != rhs[i].workspaces.size()
        || lhs[i].assignments.size() != rhs[i].assignments.size()) {
      return false;
    }
    for (std::size_t w = 0; w < lhs[i].workspaces.size(); ++w) {
      if (!sameWorkspace(lhs[i].workspaces[w], rhs[i].workspaces[w])) {
        return false;
      }
    }
    for (std::size_t a = 0; a < lhs[i].assignments.size(); ++a) {
      if (!sameAssignment(lhs[i].assignments[a], rhs[i].assignments[a])) {
        return false;
      }
    }
  }
  return true;
}

std::vector<CompositorPlatform::SnapGroupMember>
CompositorPlatform::snapGroupFor(const std::vector<ToplevelInfo>& windows) const {
  std::vector<SnapGroupMember> members;
  if (m_workspaceMetadataBackend == nullptr) {
    return members;
  }
  const auto rows = m_workspaceMetadataBackend->workspaceWindows();
  std::optional<std::uint32_t> group;
  for (const ToplevelInfo& window : windows) {
    const auto id = compositorWindowIdForToplevelInfo(window);
    const auto row = std::ranges::find_if(rows, [&](const auto& r) { return id && r.windowId == *id; });
    if (row != rows.end() && row->snapGroup.has_value()) {
      group = row->snapGroup;
      break;
    }
  }
  if (!group.has_value()) {
    return members;
  }
  for (const auto& row : rows) {
    if (row.snapGroup != group) {
      continue;
    }
    members.push_back({
        .window = {.title = row.title,
                   .appId = row.appId,
                   .identifier = row.windowId,
                   .handle = toplevelHandleForCompositorWindowId(row.windowId),
                   .extHandle = extHandleForCompositorWindowId(row.windowId),
                   .exactIdentity = true,
                   .minimizeState = row.minimizeState},
        .zone = row.snapZone,
    });
  }
  std::ranges::sort(members, [](const SnapGroupMember& a, const SnapGroupMember& b) {
    return std::pair(a.zone[0], a.zone[1]) < std::pair(b.zone[0], b.zone[1]);
  });
  return members;
}

std::optional<WorkspaceWindow> CompositorPlatform::menuWindow(std::string_view windowId) const {
  if (m_workspaceMetadataBackend != nullptr && !windowId.empty()) {
    for (const auto& row : m_workspaceMetadataBackend->workspaceWindows()) {
      if (row.windowId == windowId) {
        return row;
      }
    }
  }
  return std::nullopt;
}

std::vector<WindowProcess> CompositorPlatform::windowPids() const {
  std::vector<WindowProcess> result;
  if (m_workspaceMetadataBackend == nullptr) {
    return result;
  }
  for (const auto& window : m_workspaceMetadataBackend->workspaceWindows()) {
    if (window.pid > 0) {
      result.push_back({.pid = window.pid, .appId = window.appId, .notResponding = window.notResponding,
                        .windowId = window.windowId});
    }
  }
  return result;
}
