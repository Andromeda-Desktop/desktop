#pragma once

#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/Error.h>
#include <sdbus-c++/Types.h>

class SystemBus;

namespace sdbus {
  class IProxy;
}

// Keeps a secret agent registered with the service that asks it: again with each new owner of the service's bus name,
// and a few more times after a failure, as when the service is not ready yet.
class AgentRegistration {
public:
  using Done = std::function<void(std::optional<sdbus::Error>)>;
  // Sends the register call on a proxy of the service's agent manager and passes its result on.
  using Send = std::function<void(sdbus::IProxy& manager, Done done)>;

  // ownerChanged runs before the agent is registered with the new owner: nothing the old one asked is answered.
  AgentRegistration(
      SystemBus& bus, sdbus::ServiceName service, sdbus::ObjectPath manager, Send send, std::function<void()> ownerChanged
  );
  ~AgentRegistration();

  AgentRegistration(const AgentRegistration&) = delete;
  AgentRegistration& operator=(const AgentRegistration&) = delete;

  [[nodiscard]] bool registered() const noexcept { return m_registered; }

private:
  void registerNow();

  SystemBus& m_bus;
  sdbus::ServiceName m_service;
  sdbus::ObjectPath m_managerPath;
  Send m_send;
  // Owns the pending register call: destroying it cancels the reply.
  std::unique_ptr<sdbus::IProxy> m_manager;
  bool m_registered = false;
  std::size_t m_retries = 0;
  Timer m_retry;
  NameOwnerWatch m_owner;
};
