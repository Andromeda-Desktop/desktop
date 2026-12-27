#pragma once

#include "compositors/andromeda/andromeda_event_handler.h"
#include "compositors/workspace_backend.h"

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace compositors::andromeda {
  class AndromedaRuntime;
} // namespace compositors::andromeda

// Workspace metadata from the Andromeda IPC windows and workspaces events, joined
// to the ext protocol lists the platform already owns. Workspace order and names
// come from the ext-workspace list (apply refreshes the per-output cache); window
// rows and occupancy come from the IPC stream. Andromeda workspace ids are
// "<output>:<serial>", the same string in both surfaces.
class AndromedaWorkspaceBackend final : public compositors::WorkspaceMetadataBackend,
                                        public compositors::andromeda::AndromedaEventHandler {
public:
  explicit AndromedaWorkspaceBackend(compositors::andromeda::AndromedaRuntime& runtime);
  ~AndromedaWorkspaceBackend() override;

  AndromedaWorkspaceBackend(const AndromedaWorkspaceBackend&) = delete;
  AndromedaWorkspaceBackend& operator=(const AndromedaWorkspaceBackend&) = delete;

  void setChangeCallback(ChangeCallback callback) override;
  void setWindowChangeCallback(ChangeCallback callback) override;
  void setOverviewChangeCallback(ChangeCallback callback) override;
  [[nodiscard]] bool canTrackOverviewState() const noexcept override;
  [[nodiscard]] bool hasOverviewState() const noexcept override { return m_overviewKnown; }
  [[nodiscard]] bool isOverviewOpen() const noexcept override { return m_overviewOpen; }
  [[nodiscard]] std::optional<float> overviewGestureProgress() const noexcept override { return m_overviewGesture; }
  void setSlideChangeCallback(ChangeCallback callback) override;
  [[nodiscard]] std::optional<WorkspaceSlide> workspaceSlide(const std::string& outputName) const override;
  [[nodiscard]] int pollFd() const noexcept override;
  [[nodiscard]] short pollEvents() const noexcept override;
  [[nodiscard]] int pollTimeoutMs() const noexcept override;
  void dispatchPoll(short revents) override;
  void handleEvent(std::string_view event, const nlohmann::json& data) override;
  void handleStreamReset() override;
  void apply(std::vector<Workspace>& workspaces, const std::string& outputName = {}) const override;
  [[nodiscard]] std::vector<std::string> workspaceKeys(const std::string& outputName = {}) const override;
  [[nodiscard]] std::unordered_map<std::string, std::vector<std::string>>
  appIdsByWorkspace(const std::string& outputName = {}) const override;
  [[nodiscard]] std::vector<WorkspaceWindow> workspaceWindows(const std::string& outputName = {}) const override;
  [[nodiscard]] bool hasExactWindowIdentity() const noexcept override { return true; }
  [[nodiscard]] std::optional<std::string> focusedWindowId() const override;
  bool focusWindowById(const std::string& windowId, bool warpPointer = false) override;
  compositors::WindowActionResult requestExactFocus(const std::string& id) override;
  bool closeWindowById(const std::string& windowId) override;
  [[nodiscard]] std::optional<WindowMinimizeState> windowMinimizeState(std::string_view windowId) const override;
  [[nodiscard]] std::vector<WindowWorkspace> workspacesForWindow(std::string_view windowId) const override;
  bool moveWindowToWorkspace(const std::string& windowId, const WindowWorkspace& target) override;
  bool minimizeWindowById(const std::string& windowId) override;
  bool toggleFloatingById(const std::string& windowId) override;
  bool killWindowById(const std::string& windowId) override;
  void cleanup() override;

private:
  struct Window {
    std::string workspaceId;
    std::string appId;
    std::string title;
    bool active = false;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t pid = 0;
    bool notResponding = false;
    std::optional<WindowMinimizeState> minimizeState;
    std::optional<std::uint32_t> snapGroup;
    std::array<float, 4> snapZone{};
    std::optional<WindowAppMenu> appMenu;
    std::uint32_t x11WindowId = 0;
    bool floating = false;
    bool pinned = false;
    bool fullscreen = false;
    bool maximized = false;
    bool maximizedToEdges = false;

    bool operator==(const Window&) const = default;
  };

  // Workspaces as observed through the ext-workspace list, cached per output in
  // list order as (id, name). The ""-key entry holds the unqualified list from
  // the all-outputs apply path. Mutable: apply() is const on the interface but
  // refreshes this cache.
  using WorkspaceList = std::vector<std::pair<std::string, std::string>>;
  mutable std::vector<std::pair<std::string, WorkspaceList>> m_workspacesByOutput;
  std::unordered_set<std::string> m_occupiedWorkspaceIds;
  // IPC workspace snapshot in wire order: (workspace id, where a window can go).
  std::vector<std::pair<std::string, WindowWorkspace>> m_workspacePlaces;
  // IPC window snapshot in wire order: (window id, window).
  std::vector<std::pair<std::string, Window>> m_windows;
  std::optional<std::string> m_focusedWindowId;
  bool m_overviewKnown = false;
  bool m_overviewOpen = false;
  std::optional<float> m_overviewGesture;
  // Running slides by output name; an output leaves when its slide ends.
  std::unordered_map<std::string, WorkspaceSlide> m_slides;
  ChangeCallback m_slideChangeCallback;
  ChangeCallback m_changeCallback;
  ChangeCallback m_windowChangeCallback;
  ChangeCallback m_overviewChangeCallback;

  [[nodiscard]] const WorkspaceList* cachedWorkspaces(const std::string& outputName) const;
  [[nodiscard]] std::string workspaceKeyForId(const std::string& workspaceId) const;
  [[nodiscard]] static std::string workspaceKey(const std::string& id, const std::string& name);
  void notifyChanged() const;
  void notifyWindowsChanged() const;
  void notifyOverviewChanged() const;
};
