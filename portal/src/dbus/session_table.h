#pragma once

#include "dbus/name_owner_watch.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sdbus {
  class IConnection;
} // namespace sdbus

namespace xdpu {

  class Session;

  // Every portal session by handle. ScreenCast and RemoteDesktop share it: a RemoteDesktop session may also select
  // ScreenCast sources.
  class SessionTable {
  public:
    using ClosedListener = std::function<void(Session&)>;

    explicit SessionTable(sdbus::IConnection& connection);
    ~SessionTable();

    SessionTable(const SessionTable&) = delete;
    SessionTable& operator=(const SessionTable&) = delete;

    // Closes a session already at `path` from the same owner; nullptr when another owner holds `path` open. The session
    // ends with its owner's bus connection: nobody else may close it.
    std::shared_ptr<Session> create(const std::string& path, const std::string& appId, const std::string& owner);
    // nullptr when no open session has this handle.
    [[nodiscard]] std::shared_ptr<Session> find(const std::string& path) const;
    // nullptr unless `owner` created the open session at `path`.
    [[nodiscard]] std::shared_ptr<Session> find(const std::string& path, const std::string& owner) const;
    [[nodiscard]] const std::map<std::string, std::shared_ptr<Session>>& sessions() const;
    // Runs right after a session closes, before the table drops it.
    void addClosedListener(ClosedListener listener);

  private:
    void watchOwner(const std::string& owner);

    sdbus::IConnection& m_connection;
    std::map<std::string, std::shared_ptr<Session>> m_sessions;
    std::vector<ClosedListener> m_closedListeners;
    std::map<std::string, NameOwnerWatch> m_owners;
    std::shared_ptr<const void> m_alive = std::make_shared<char>(); // expires with the table
  };

} // namespace xdpu
