#include "dbus/network/agent_registration.h"

#include "core/log.h"
#include "dbus/system_bus.h"

#include <array>
#include <chrono>
#include <sdbus-c++/IProxy.h>
#include <string>
#include <utility>

namespace {

  using namespace std::chrono_literals;

  constexpr Logger kLog("network");

  constexpr std::array<std::chrono::milliseconds, 3> kRetryDelays{2s, 10s, 30s};

} // namespace

AgentRegistration::AgentRegistration(
    SystemBus& bus, sdbus::ServiceName service, sdbus::ObjectPath manager, Send send, std::function<void()> ownerChanged
)
    : m_bus(bus), m_service(std::move(service)), m_managerPath(std::move(manager)), m_send(std::move(send)) {
  m_owner = NameOwnerWatch::name(
      m_bus.connection(), m_service,
      [this, ownerChanged = std::move(ownerChanged)](
          const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner
      ) {
        m_registered = false;
        m_retries = 0;
        m_retry.stop();
        ownerChanged();
        // No call while it is gone, as a call would start it again.
        if (newOwner.empty()) {
          m_manager.reset();
        } else {
          registerNow();
        }
      }
  );
}

AgentRegistration::~AgentRegistration() = default;

void AgentRegistration::registerNow() {
  const auto failed = [this](const std::string& why) {
    kLog.warn("secret agent registration with {} failed: {}", std::string(m_service), why);
    if (m_retries < kRetryDelays.size()) {
      m_retry.start(kRetryDelays[m_retries++], [this] { registerNow(); });
    }
  };
  try {
    m_manager = sdbus::createProxy(m_bus.connection(), m_service, m_managerPath);
    m_send(*m_manager, [this, failed](std::optional<sdbus::Error> error) {
      m_registered = !error.has_value();
      if (error.has_value()) {
        failed(error->getMessage());
        return;
      }
      kLog.info("registered the secret agent with {}", std::string(m_service));
    });
  } catch (const sdbus::Error& e) {
    failed(e.what());
  }
}
