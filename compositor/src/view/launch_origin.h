#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  class Workspace;

  // The workspace a launch started on. Launch tokens keep it alive while a window is pending; the workspace clears the
  // pointer before it goes away, so token expiry and output removal never leave a dangling placement target.
  struct WorkspaceLaunchAnchor {
    Workspace* workspace = nullptr;
  };

  // Where a window's launch started, held from the launch token until the first map, a cancel or the timeout.
  class LaunchOrigin {
  public:
    struct Start {
      std::string_view token;
      std::shared_ptr<WorkspaceLaunchAnchor> anchor;
      std::string workspaceId;
      std::string_view scratchpad;
      uint32_t timeoutMsec = 0;
    };

    LaunchOrigin() = default;
    ~LaunchOrigin();
    LaunchOrigin(const LaunchOrigin&) = delete;
    LaunchOrigin& operator=(const LaunchOrigin&) = delete;

    // False when a launch or its token is still held, or the timer cannot start.
    bool begin(Start start, wl_event_loop* loop, int (*onTimeout)(void*), void* data);
    // Ends the launch but keeps its token, and returns the workspace it had reserved.
    Workspace* clear();

    [[nodiscard]] bool pending() const { return m_anchor != nullptr; }
    // Null once the workspace is gone, and without a launch.
    [[nodiscard]] Workspace* workspace() const { return m_anchor != nullptr ? m_anchor->workspace : nullptr; }
    [[nodiscard]] bool workspaceLost() const { return pending() && workspace() == nullptr; }
    [[nodiscard]] const std::string& workspaceId() const { return m_workspaceId; }
    [[nodiscard]] const std::string& scratchpad() const { return m_scratchpad; }

    [[nodiscard]] bool holdsToken(std::string_view token) const { return m_token && *m_token == token; }
    void dropToken() { m_token.reset(); }
    // The launch goes to `target`'s layout and its token is used, so only the first map is left to watch.
    [[nodiscard]] bool awaitsOnlyMapOn(const Workspace* target) const {
      return target != nullptr && workspace() == target && !m_token && m_scratchpad.empty();
    }

  private:
    std::shared_ptr<WorkspaceLaunchAnchor> m_anchor;
    std::string m_workspaceId;
    std::string m_scratchpad;
    std::optional<std::string> m_token;
    wl_event_source* m_timer = nullptr;
  };

} // namespace andromeda
