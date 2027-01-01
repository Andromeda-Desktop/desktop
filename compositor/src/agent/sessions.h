#pragma once

#include "agent/session_state.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace andromeda {
  struct PolicyContext;
  class SystemdUnits;
}

namespace andromeda::agent {

  struct SessionInfo {
    std::uint32_t id = 0;
    SessionState state = SessionState::Starting;
    int pid = -1;
    std::string display; // the Wayland socket name of its apps
  };

  // The agent sessions of the user's compositor: each is a headless `andromeda --agent-session <id>` in a systemd scope
  // of its own, together with the apps the agent starts there.
  class Sessions {
  public:
    static constexpr std::size_t kMost = 4;
    // The running session, or why there is none.
    using Started = std::function<void(std::expected<SessionInfo, std::string>)>;

    // `units` may be null; it and `socketName` outlive this.
    Sessions(const PolicyContext& context, SystemdUnits* units, const std::string& socketName);
    ~Sessions();
    Sessions(const Sessions&) = delete;
    Sessions& operator=(const Sessions&) = delete;

    // `started` runs once, now or when the session is ready or gone.
    void start(int width, int height, Started started);
    // False when there is no such session, or it is ending already.
    bool end(std::uint32_t id);
    // The user lets a frozen session go on. False when there is no such session, or it is not frozen.
    bool resume(std::uint32_t id);
    // The stop key. False when there is nothing to stop.
    bool stopKey();
    [[nodiscard]] std::vector<SessionInfo> list() const;

  private:
    struct Session;

    static int onOutput(int fd, std::uint32_t mask, void* data);
    static int onExit(int fd, std::uint32_t mask, void* data);
    static int onDeadline(void* data);

    bool apply(Session& session, SessionEvent event);
    void applyAll(SessionEvent event);
    void remove(Session& session);
    void sweep();
    [[nodiscard]] std::string scopeName() const;

    const PolicyContext& m_context;
    SystemdUnits* m_units = nullptr;
    const std::string& m_socketName;
    std::vector<std::unique_ptr<Session>> m_sessions;
    std::uint32_t m_lastId = 0;
  };

} // namespace andromeda::agent
