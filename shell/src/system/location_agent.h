#pragma once

#include "dbus/name_owner_watch.h"
#include "system/app_permissions.h"

#include <memory>
#include <string>

class SessionBus;

namespace sdbus {
  class IConnection;
  class IObject;
  class IProxy;
} // namespace sdbus

// GeoClue's agent for this session: GeoClue refuses every program of a user who has none. It asks the agent about
// Flatpak apps only, and the portal has asked the user about those: the answer is in the permission store.
class LocationAgent {
public:
  // Our name in GeoClue's list of agents (system/data/geoclue-50-andromeda.conf).
  static constexpr const char* kDesktopId = "andromeda-shell";

  // `session` may be null: no stored answers, so no Flatpak app is let through.
  LocationAgent(sdbus::IConnection& system, SessionBus* session);
  ~LocationAgent();

private:
  void registerAgent();

  sdbus::IConnection& m_system;
  std::unique_ptr<AppPermissions> m_permissions;
  std::unique_ptr<sdbus::IObject> m_object;
  std::unique_ptr<sdbus::IProxy> m_manager;
  NameOwnerWatch m_owner; // last: its callback uses the rest
};
