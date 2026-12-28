#pragma once

#include <map>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

class SessionBus;

// Watches the session through the Inhibit portal, so an app can tell a window closed by a logout from one closed by
// its user. The shell closes windows only once every monitor has answered its Query End.
class SessionMonitor {
public:
  explicit SessionMonitor(SessionBus& bus);
  ~SessionMonitor();

  SessionMonitor(const SessionMonitor&) = delete;
  SessionMonitor& operator=(const SessionMonitor&) = delete;

  // A logout, restart or shutdown is under way.
  [[nodiscard]] bool ending() const { return m_ending; }

private:
  void onState(const sdbus::ObjectPath& session, const std::map<std::string, sdbus::Variant>& state);

  std::unique_ptr<sdbus::IProxy> m_portal;
  bool m_ending = false;
};
