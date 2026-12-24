#include "compositors/andromeda/andromeda_workspace_backend.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "core/log.h"

#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>

namespace {

  constexpr Logger kLog("andromeda_workspace_backend");

  [[nodiscard]] std::string jsonString(const nlohmann::json& json, std::string_view key) {
    const auto it = json.find(key);
    if (it == json.end() || !it->is_string()) {
      return {};
    }
    return it->get<std::string>();
  }

  [[nodiscard]] std::optional<WindowMinimizeState> parseMinimizeState(const nlohmann::json& entry) {
    const auto minimized = entry.find("minimized");
    const auto minimizable = entry.find("minimizable");
    if (minimized == entry.end()
        || !minimized->is_boolean()
        || minimizable == entry.end()
        || !minimizable->is_boolean()) {
      kLog.warn("windows snapshot requires boolean minimized and minimizable fields");
      return std::nullopt;
    }
    return WindowMinimizeState{
        .minimized = minimized->get<bool>(),
        .minimizable = minimizable->get<bool>(),
    };
  }

} // namespace

AndromedaWorkspaceBackend::AndromedaWorkspaceBackend(compositors::andromeda::AndromedaRuntime& runtime)
    : compositors::andromeda::AndromedaEventHandler(
          runtime, {"windows", "overview", "workspaces", "outputs", "workspace_slide"}
      ) {}

AndromedaWorkspaceBackend::~AndromedaWorkspaceBackend() { cleanup(); }

void AndromedaWorkspaceBackend::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void AndromedaWorkspaceBackend::setWindowChangeCallback(ChangeCallback callback) {
  m_windowChangeCallback = std::move(callback);
}

void AndromedaWorkspaceBackend::setOverviewChangeCallback(ChangeCallback callback) {
  m_overviewChangeCallback = std::move(callback);
}

bool AndromedaWorkspaceBackend::canTrackOverviewState() const noexcept { return m_runtime.available(); }

void AndromedaWorkspaceBackend::setSlideChangeCallback(ChangeCallback callback) {
  m_slideChangeCallback = std::move(callback);
}

std::optional<WorkspaceSlide> AndromedaWorkspaceBackend::workspaceSlide(const std::string& outputName) const {
  const auto it = m_slides.find(outputName);
  return it != m_slides.end() ? std::optional(it->second) : std::nullopt;
}

int AndromedaWorkspaceBackend::pollFd() const noexcept { return m_runtime.pollFd(); }

short AndromedaWorkspaceBackend::pollEvents() const noexcept { return m_runtime.pollEvents(); }

int AndromedaWorkspaceBackend::pollTimeoutMs() const noexcept { return m_runtime.pollTimeoutMs(); }

void AndromedaWorkspaceBackend::dispatchPoll(short revents) { m_runtime.dispatchPoll(revents); }

std::string AndromedaWorkspaceBackend::workspaceKey(const std::string& id, const std::string& name) {
  return name.empty() ? id : name;
}

const AndromedaWorkspaceBackend::WorkspaceList*
AndromedaWorkspaceBackend::cachedWorkspaces(const std::string& outputName) const {
  for (const auto& [cachedOutput, workspaces] : m_workspacesByOutput) {
    if (cachedOutput == outputName) {
      return &workspaces;
    }
  }
  return nullptr;
}

std::string AndromedaWorkspaceBackend::workspaceKeyForId(const std::string& workspaceId) const {
  for (const auto& [cachedOutput, workspaces] : m_workspacesByOutput) {
    (void)cachedOutput;
    for (const auto& [id, name] : workspaces) {
      if (id == workspaceId) {
        return workspaceKey(id, name);
      }
    }
  }
  return workspaceId;
}

void AndromedaWorkspaceBackend::apply(std::vector<Workspace>& workspaces, const std::string& outputName) const {
  for (auto& workspace : workspaces) {
    workspace.occupied = m_occupiedWorkspaceIds.contains(workspace.id);
  }

  WorkspaceList refreshed;
  refreshed.reserve(workspaces.size());
  for (const auto& workspace : workspaces) {
    refreshed.emplace_back(workspace.id, workspace.name);
  }

  for (auto& [cachedOutput, cached] : m_workspacesByOutput) {
    if (cachedOutput != outputName) {
      continue;
    }
    cached = std::move(refreshed);
    return;
  }
  m_workspacesByOutput.emplace_back(outputName, std::move(refreshed));
}

std::vector<std::string> AndromedaWorkspaceBackend::workspaceKeys(const std::string& outputName) const {
  std::vector<std::string> result;
  if (!outputName.empty()) {
    if (const auto* workspaces = cachedWorkspaces(outputName)) {
      result.reserve(workspaces->size());
      for (const auto& [id, name] : *workspaces) {
        result.push_back(workspaceKey(id, name));
      }
    }
    return result;
  }

  // Concatenation over all cached outputs in insertion order. Both this and
  // workspaces(output) derive from the same ext list, so the per-output keys
  // stay positionally aligned with the workspaces the taskbar renders.
  for (const auto& [cachedOutput, workspaces] : m_workspacesByOutput) {
    (void)cachedOutput;
    for (const auto& [id, name] : workspaces) {
      result.push_back(workspaceKey(id, name));
    }
  }
  return result;
}

std::unordered_map<std::string, std::vector<std::string>>
AndromedaWorkspaceBackend::appIdsByWorkspace(const std::string& outputName) const {
  std::unordered_map<std::string, std::vector<std::string>> result;
  std::unordered_map<std::string, std::unordered_set<std::string>> seen;
  for (const auto& window : workspaceWindows(outputName)) {
    if (window.appId.empty()) {
      continue;
    }
    auto& workspaceSeen = seen[window.workspaceKey];
    if (workspaceSeen.insert(window.appId).second) {
      result[window.workspaceKey].push_back(window.appId);
    }
  }
  return result;
}

std::vector<WorkspaceWindow> AndromedaWorkspaceBackend::workspaceWindows(const std::string& outputName) const {
  std::vector<WorkspaceWindow> result;
  result.reserve(m_windows.size());
  const std::string prefix = outputName.empty() ? std::string{} : outputName + ":";
  for (const auto& [windowId, window] : m_windows) {
    if (window.workspaceId.empty()) {
      // Scratchpad windows carry no workspace and are intentionally hidden in
      // Andromeda's UX.
      continue;
    }
    if (!prefix.empty() && !window.workspaceId.starts_with(prefix)) {
      continue;
    }
    result.push_back(
        WorkspaceWindow{
            .windowId = windowId,
            .workspaceKey = workspaceKeyForId(window.workspaceId),
            .appId = window.appId,
            .title = window.title,
            .x = window.x,
            .y = window.y,
            .width = window.width,
            .height = window.height,
            .outputName = {},
            .minimizeState = window.minimizeState,
            .pid = window.pid,
            .notResponding = window.notResponding,
            .snapGroup = window.snapGroup,
            .snapZone = window.snapZone,
            .appMenu = window.appMenu,
            .x11WindowId = window.x11WindowId,
            .floating = window.floating,
            .pinned = window.pinned,
            .fullscreen = window.fullscreen,
            .maximized = window.maximized,
            .maximizedToEdges = window.maximizedToEdges,
        }
    );
  }
  return result;
}

bool AndromedaWorkspaceBackend::focusWindowById(const std::string& windowId, bool warpPointer) {
  return m_runtime.requestAction(std::string(warpPointer ? "window-focus-warp:" : "window-focus:") + windowId);
}

compositors::WindowActionResult AndromedaWorkspaceBackend::requestExactFocus(const std::string& id) {
  const auto reply = m_runtime.commandResult("msg", "window-focus:" + id);
  return reply.has_value() ? compositors::WindowActionResult::Submitted
                           : compositors::classifyFocusError(id, reply.error());
}

std::optional<std::string> AndromedaWorkspaceBackend::focusedWindowId() const { return m_focusedWindowId; }

bool AndromedaWorkspaceBackend::closeWindowById(const std::string& windowId) {
  return m_runtime.requestAction("window-close:" + windowId);
}

std::optional<WindowMinimizeState> AndromedaWorkspaceBackend::windowMinimizeState(std::string_view windowId) const {
  if (!m_runtime.available()) {
    return std::nullopt;
  }
  const auto it = std::ranges::find_if(m_windows, [&](const auto& window) { return window.first == windowId; });
  return it != m_windows.end() ? it->second.minimizeState : std::nullopt;
}

bool AndromedaWorkspaceBackend::minimizeWindowById(const std::string& windowId) {
  const auto state = windowMinimizeState(windowId);
  if (!state.has_value() || !state->minimizable || state->minimized) {
    return false;
  }
  return m_runtime.requestAction("window-minimize:" + windowId);
}

bool AndromedaWorkspaceBackend::toggleFloatingById(const std::string& windowId) {
  return m_runtime.requestAction("window-toggle-floating:" + windowId);
}

bool AndromedaWorkspaceBackend::killWindowById(const std::string& windowId) {
  return m_runtime.requestAction("window-kill:" + windowId);
}

std::vector<WindowWorkspace> AndromedaWorkspaceBackend::workspacesForWindow(std::string_view windowId) const {
  const auto window = std::ranges::find(m_windows, windowId, &std::pair<std::string, Window>::first);
  if (window == m_windows.end()) {
    return {};
  }
  std::vector<WindowWorkspace> out;
  std::string output;
  for (const auto& [id, place] : m_workspacePlaces) {
    out.push_back(place);
    out.back().current = id == window->second.workspaceId;
    if (out.back().current) {
      output = place.output;
    }
  }
  std::ranges::stable_partition(out, [&output](const WindowWorkspace& place) { return place.output == output; });
  return out;
}

bool AndromedaWorkspaceBackend::moveWindowToWorkspace(const std::string& windowId, const WindowWorkspace& target) {
  return m_runtime.requestAction(
      std::format("window-move-to-workspace-silent:{}/{}/{}", target.position, target.output, windowId)
  );
}

void AndromedaWorkspaceBackend::cleanup() { m_runtime.cleanup(); }

void AndromedaWorkspaceBackend::handleStreamReset() {
  const bool overviewWasOpen = m_overviewKnown && m_overviewOpen;
  m_windows.clear();
  m_workspacesByOutput.clear();
  m_occupiedWorkspaceIds.clear();
  m_workspacePlaces.clear();
  m_focusedWindowId.reset();
  m_overviewKnown = false;
  m_overviewOpen = false;
  m_overviewGesture.reset();
  const bool slid = !m_slides.empty();
  m_slides.clear();
  notifyChanged();
  notifyWindowsChanged();
  if (overviewWasOpen) {
    notifyOverviewChanged();
  }
  if (slid && m_slideChangeCallback) {
    m_slideChangeCallback();
  }
}

void AndromedaWorkspaceBackend::handleEvent(std::string_view event, const nlohmann::json& data) {
  if (event == "workspaces") {
    if (!data.is_array()) {
      kLog.warn("workspaces snapshot must be an array");
      return;
    }
    std::unordered_set<std::string> occupied;
    std::vector<std::pair<std::string, WindowWorkspace>> places;
    for (const auto& entry : data) {
      const std::string id = jsonString(entry, "id");
      const auto occupiedIt = entry.find("occupied");
      if (id.empty() || occupiedIt == entry.end() || !occupiedIt->is_boolean()) {
        kLog.warn("workspaces snapshot requires an ID and boolean occupied field");
        return;
      }
      if (occupiedIt->get<bool>()) {
        occupied.insert(id);
      }
      if (const auto position = entry.value("index", std::size_t{0}); position > 0) {
        places.emplace_back(id, WindowWorkspace{
                                    .output = jsonString(entry, "output"),
                                    .name = entry.value("named", false) ? jsonString(entry, "name") : std::string{},
                                    .position = position,
                                });
      }
    }
    m_workspacePlaces = std::move(places);
    if (occupied != m_occupiedWorkspaceIds) {
      m_occupiedWorkspaceIds = std::move(occupied);
      notifyChanged();
    }
    return;
  }

  if (event == "windows") {
    if (!data.is_array()) {
      kLog.warn("windows snapshot must be an array");
      bool changed = false;
      for (auto& [windowId, window] : m_windows) {
        (void)windowId;
        changed |= window.minimizeState.has_value();
        window.minimizeState.reset();
      }
      if (changed) {
        notifyWindowsChanged();
      }
      return;
    }

    std::vector<std::pair<std::string, Window>> next;
    next.reserve(data.size());
    std::optional<std::string> focused;
    for (const auto& entry : data) {
      if (!entry.is_object()) {
        continue;
      }
      const std::string id = jsonString(entry, "id");
      if (id.empty()) {
        continue;
      }
      Window window;
      window.workspaceId = jsonString(entry, "workspace");
      window.appId = jsonString(entry, "app_id");
      window.title = jsonString(entry, "title");
      window.active = entry.value("active", false);
      window.x = entry.value("x", 0);
      window.y = entry.value("y", 0);
      window.width = entry.value("w", 0);
      window.height = entry.value("h", 0);
      window.pid = entry.value("pid", 0);
      window.notResponding = entry.value("not_responding", false);
      window.minimizeState = parseMinimizeState(entry);
      window.floating = entry.value("floating", false);
      window.pinned = entry.value("pinned", false);
      window.fullscreen = entry.value("fullscreen", false);
      window.maximized = entry.value("maximized", false);
      window.maximizedToEdges = entry.value("maximized_to_edges", false);
      if (const auto menu = entry.find("app_menu"); menu != entry.end() && menu->is_object()) {
        const std::string kind = jsonString(*menu, "kind");
        window.appMenu = WindowAppMenu{
            .kind = kind == "gtk"   ? WindowAppMenu::Kind::Gtk
                : kind == "dsk" ? WindowAppMenu::Kind::Dsk
                                : WindowAppMenu::Kind::DbusMenu,
            .windowId = kind == "dsk" ? jsonString(entry, "id") : std::string{},
            .serial = menu->value("serial", std::uint64_t{0}),
            .service = jsonString(*menu, "service"),
            .path = jsonString(*menu, "path"),
            .applicationPath = jsonString(*menu, "application_path"),
            .windowPath = jsonString(*menu, "window_path"),
        };
      }
      if (const auto xid = entry.find("x11_window_id"); xid != entry.end() && xid->is_number_unsigned()) {
        window.x11WindowId = xid->get<std::uint32_t>();
      }
      if (const auto group = entry.find("snap_group"); group != entry.end() && group->is_number_unsigned()) {
        window.snapGroup = group->get<std::uint32_t>();
        if (const auto zone = entry.find("snap_zone_rect"); zone != entry.end() && zone->is_array() && zone->size() == 4) {
          for (std::size_t i = 0; i < 4; ++i) {
            window.snapZone[i] = (*zone)[i].is_number() ? (*zone)[i].get<float>() : 0.0F;
          }
        }
      }
      if (window.active && !focused.has_value()) {
        focused = id;
      }
      next.emplace_back(id, std::move(window));
    }

    if (next == m_windows) {
      m_focusedWindowId = std::move(focused);
      return;
    }
    // Titles alone (a terminal spinner ticks one twice a second) are kept without a refresh: the focused title reaches
    // the bar through the toplevel title path.
    const auto withoutTitles = [](std::vector<std::pair<std::string, Window>> windows) {
      for (auto& [id, window] : windows) {
        window.title.clear();
      }
      return windows;
    };
    if (next.size() == m_windows.size() && withoutTitles(next) == withoutTitles(m_windows)) {
      m_focusedWindowId = std::move(focused);
      m_windows = std::move(next);
      return;
    }
    const bool workspaceChanged =
        focused != m_focusedWindowId || !std::ranges::equal(next, m_windows, [](const auto& a, const auto& b) {
          return a.first == b.first && a.second.workspaceId == b.second.workspaceId && a.second.appId == b.second.appId;
        });
    m_focusedWindowId = std::move(focused);
    m_windows = std::move(next);
    if (workspaceChanged) {
      notifyChanged();
    }
    notifyWindowsChanged();
    return;
  }

  if (event == "outputs") {
    // A slide on an output that left never sends its idle line to this stream.
    const auto present = [&data](const std::string& name) {
      return data.is_array() && std::ranges::any_of(data, [&name](const nlohmann::json& entry) {
               return entry.is_object() && jsonString(entry, "name") == name;
             });
    };
    if (std::erase_if(m_slides, [&present](const auto& slide) { return !present(slide.first); }) > 0
        && m_slideChangeCallback) {
      m_slideChangeCallback();
    }
    return;
  }

  if (event == "overview") {
    const bool open = data.value("open", false);
    std::optional<float> gesture;
    if (const auto it = data.find("gesture_progress"); it != data.end() && it->is_number()) {
      gesture = it->get<float>();
    }
    const bool changed = !m_overviewKnown || m_overviewOpen != open || m_overviewGesture != gesture;
    m_overviewKnown = true;
    m_overviewOpen = open;
    m_overviewGesture = gesture;
    if (changed) {
      notifyOverviewChanged();
    }
    return;
  }

  if (event == "workspace_slide") {
    const std::string output = jsonString(data, "output");
    const std::string phase = jsonString(data, "phase");
    if (output.empty()) {
      return;
    }
    if (phase == "tracking" || phase == "settling") {
      m_slides[output] = WorkspaceSlide{
          .phase = phase == "tracking" ? WorkspaceSlide::Phase::Tracking : WorkspaceSlide::Phase::Settling,
          .from = jsonString(data, "from"),
          .to = jsonString(data, "to"),
          .progress = data.value("progress", 0.0),
          .timeMs = data.value("time_ms", 0.0),
      };
    } else if (m_slides.erase(output) == 0) {
      return;
    }
    if (m_slideChangeCallback) {
      m_slideChangeCallback();
    }
    return;
  }

  // "keyboard_layout" belongs to the keyboard backend.
}

void AndromedaWorkspaceBackend::notifyChanged() const {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void AndromedaWorkspaceBackend::notifyWindowsChanged() const {
  if (m_windowChangeCallback) {
    m_windowChangeCallback();
  }
}

void AndromedaWorkspaceBackend::notifyOverviewChanged() const {
  if (m_overviewChangeCallback) {
    m_overviewChangeCallback();
  }
}
