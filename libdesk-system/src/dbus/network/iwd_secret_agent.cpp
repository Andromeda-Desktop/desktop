#include "dbus/network/iwd_secret_agent.h"

#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/network/agent_registration.h"
#include "dbus/system_bus.h"
#include "util/secure_wipe.h"

#include <optional>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IObject.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/MethodResult.h>
#include <sdbus-c++/Types.h>
#include <sdbus-c++/VTableItems.h>
#include <string>
#include <utility>

namespace {

  constexpr Logger kLog("iwd");

  // No well-known name on the system bus — iwd tracks the agent by the sender's
  // unique name from RegisterAgent, and claiming a name would need a dbus policy.
  const sdbus::ObjectPath kAgentObjectPath{"/net/connman/iwd/Agent"};
  constexpr auto kAgentInterface = "net.connman.iwd.Agent";

  const sdbus::ServiceName kIwdBusName{"net.connman.iwd"};
  const sdbus::ObjectPath kAgentManagerObjectPath{"/net/connman/iwd"};
  constexpr auto kAgentManagerInterface = "net.connman.iwd.AgentManager";

} // namespace

struct IwdSecretAgent::Impl {
  SystemBus& bus;
  std::unique_ptr<sdbus::IObject> object;
  RequestCallback requestCallback;
  std::optional<sdbus::Result<std::string>> pendingResult;
  std::optional<AgentRegistration> registration;

  explicit Impl(SystemBus& b) : bus(b) {}

  void onRequestPassphrase(sdbus::Result<std::string>&& result, const sdbus::ObjectPath& networkPath) {
    if (pendingResult.has_value()) {
      kLog.debug("RequestPassphrase while another is pending -> Cancel");
      result.returnError(
          sdbus::Error{sdbus::Error::Name{"net.connman.iwd.Agent.Error.Canceled"}, "another request is already pending"}
      );
      return;
    }

    // Extract SSID from the network path if possible (format: /net/connman/iwd/station0/OrderedNetwork/X/Network/Y)
    SecretRequest request;
    request.ssid = std::string(networkPath);
    kLog.info("RequestPassphrase path={}", Private{request.ssid});

    pendingResult = std::move(result);

    if (requestCallback) {
      requestCallback(request);
    } else {
      // No UI available; fail fast so iwd doesn't sit waiting.
      cancelPending("no UI handler");
    }
  }

  void cancelPending(const std::string& reason) {
    if (!pendingResult.has_value()) {
      return;
    }
    constexpr auto kErrorName = "net.connman.iwd.Agent.Error.Canceled";
    pendingResult->returnError(sdbus::Error{sdbus::Error::Name{kErrorName}, reason});
    pendingResult.reset();
  }

  void submitPending(std::string_view psk) {
    if (!pendingResult.has_value()) {
      return;
    }
    std::string reply(psk);
    pendingResult->returnResults(reply);
    util::secureWipe(reply);
    pendingResult.reset();
  }
};

IwdSecretAgent::IwdSecretAgent(SystemBus& bus) : m_impl(std::make_unique<Impl>(bus)) {
  m_impl->object = sdbus::createObject(bus.connection(), kAgentObjectPath);

  m_impl->object
      ->addVTable(
          sdbus::registerMethod("RequestPassphrase")
              .withInputParamNames("network")
              .withOutputParamNames("passphrase")
              .implementedAs([this](sdbus::Result<std::string>&& result, const sdbus::ObjectPath& networkPath) {
                requireNameOwner(m_impl->bus.connection(), kIwdBusName);
                m_impl->onRequestPassphrase(std::move(result), networkPath);
              }),
          sdbus::registerMethod("Cancel").withInputParamNames("reason").implementedAs(
              [this](const std::string& reason) {
                requireNameOwner(m_impl->bus.connection(), kIwdBusName);
                m_impl->cancelPending(reason);
              }
          )
      )
      .forInterface(kAgentInterface);

  m_impl->registration.emplace(
      bus, kIwdBusName, kAgentManagerObjectPath,
      [](sdbus::IProxy& manager, AgentRegistration::Done done) {
        manager.callMethodAsync("RegisterAgent")
            .onInterface(kAgentManagerInterface)
            .withArguments(sdbus::ObjectPath{kAgentObjectPath})
            .uponReplyInvoke(std::move(done));
      },
      [this] { m_impl->cancelPending("iwd owner changed"); }
  );
}

IwdSecretAgent::~IwdSecretAgent() {
  if (m_impl == nullptr) {
    return;
  }
  const bool registered = m_impl->registration.has_value() && m_impl->registration->registered();
  m_impl->registration.reset();
  m_impl->cancelPending("agent shutting down");
  if (!registered) {
    return;
  }
  try {
    auto agentManager = sdbus::createProxy(m_impl->bus.connection(), kIwdBusName, kAgentManagerObjectPath);
    agentManager->callMethod("UnregisterAgent")
        .onInterface(kAgentManagerInterface)
        .withArguments(sdbus::ObjectPath{kAgentObjectPath});
  } catch (const sdbus::Error& e) {
    kLog.debug("iwd secret agent unregister failed: {}", e.what());
  }
}

void IwdSecretAgent::setRequestCallback(RequestCallback callback) {
  if (m_impl != nullptr) {
    m_impl->requestCallback = std::move(callback);
  }
}

void IwdSecretAgent::submitSecret(std::string_view psk) {
  if (m_impl != nullptr) {
    m_impl->submitPending(psk);
  }
}

void IwdSecretAgent::cancelSecret() {
  if (m_impl != nullptr) {
    m_impl->cancelPending("user canceled");
  }
}

bool IwdSecretAgent::hasPendingRequest() const noexcept {
  return m_impl != nullptr && m_impl->pendingResult.has_value();
}
