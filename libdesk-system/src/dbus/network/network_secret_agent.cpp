#include "dbus/network/network_secret_agent.h"

#include "core/log.h"
#include "core/timer_manager.h"
#include "dbus/caller.h"
#include "dbus/name_owner_watch.h"
#include "dbus/system_bus.h"
#include "util/secure_wipe.h"

#include <cstdint>
#include <map>
#include <optional>
#include <sdbus-c++/IConnection.h>
#include <sdbus-c++/IObject.h>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/MethodResult.h>
#include <sdbus-c++/Types.h>
#include <sdbus-c++/VTableItems.h>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("network");

  using SecretsDict = nm_profile::Settings;

  // No well-known name on the system bus — NM tracks the agent by the sender's
  // unique name from Register, and claiming a name would need a dbus policy.
  const sdbus::ObjectPath kAgentObjectPath{"/org/freedesktop/NetworkManager/SecretAgent"};
  constexpr auto kAgentInterface = "org.freedesktop.NetworkManager.SecretAgent";
  constexpr auto kAgentIdentifier = "org.andromeda.SecretAgent";

  const sdbus::ServiceName kNmBusName{"org.freedesktop.NetworkManager"};
  const sdbus::ObjectPath kAgentManagerObjectPath{"/org/freedesktop/NetworkManager/AgentManager"};
  constexpr auto kAgentManagerInterface = "org.freedesktop.NetworkManager.AgentManager";

  constexpr std::uint32_t kNmSecretAgentGetSecretsFlagAllowInteraction = 0x1;

  constexpr std::uint32_t kNmSecretAgentCapabilityVpnHints = 0x1;

  constexpr auto kNoSecretsError = "org.freedesktop.NetworkManager.SecretManager.NoSecrets";
  constexpr auto kUserCanceledError = "org.freedesktop.NetworkManager.SecretManager.UserCanceled";

  constexpr auto kWirelessSecuritySettingName = "802-11-wireless-security";
  constexpr auto kEnterpriseSettingName = "802-1x";

} // namespace

struct NetworkSecretAgent::Impl {
  SystemBus& bus;
  std::unique_ptr<sdbus::IObject> object;
  NameOwnerWatch nmOwner;
  // Owns the pending Register call: destroying it cancels the reply.
  std::unique_ptr<sdbus::IProxy> agentManager;
  bool registered = false;
  RequestCallback requestCallback;
  // The one GetSecrets the UI asks about; it ends by an answer, a cancel or the deadline, so NM never waits for good.
  struct Prompt {
    sdbus::Result<SecretsDict> result;
    std::string connectionPath;
    std::string settingName;
    SecretRequest request;
  };
  std::optional<Prompt> pending;
  std::uint64_t lastRequest = 0;
  Timer pendingDeadline;

  explicit Impl(SystemBus& b) : bus(b) {}

  void registerAgent() {
    registered = false;
    try {
      agentManager = sdbus::createProxy(bus.connection(), kNmBusName, kAgentManagerObjectPath);
      // Only with VPN_HINTS on every agent does NetworkManager let a VPN's program ask while it connects: for a code,
      // or again after a wrong password. Without it such a VPN just fails.
      agentManager->callMethodAsync("RegisterWithCapabilities")
          .onInterface(kAgentManagerInterface)
          .withArguments(std::string(kAgentIdentifier), kNmSecretAgentCapabilityVpnHints)
          .uponReplyInvoke([this](std::optional<sdbus::Error> error) {
            registered = !error.has_value();
            if (error.has_value()) {
              kLog.warn("secret agent registration failed: {}", error->getMessage());
              return;
            }
            kLog.info("registered NetworkManager secret agent as {}", kAgentIdentifier);
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("secret agent registration failed: {}", e.what());
    }
  }

  static void refuse(sdbus::Result<SecretsDict>& result, const char* error, std::string reason) {
    kLog.debug("GetSecrets refused: {}", reason);
    result.returnError(sdbus::Error{sdbus::Error::Name{error}, std::move(reason)});
  }

  void onGetSecrets(
      sdbus::Result<SecretsDict>&& result, const SecretsDict& connection, const std::string& connectionPath,
      std::string settingName, const std::vector<std::string>& hints, std::uint32_t flags
  ) {
    if ((flags & kNmSecretAgentGetSecretsFlagAllowInteraction) == 0U) {
      refuse(result, kNoSecretsError, "no interactive prompt permitted");
      return;
    }
    if (settingName == kWirelessSecuritySettingName || settingName == kEnterpriseSettingName) {
      // The Wi-Fi pages ask before they join; failing fast shows their own "wrong password" row.
      refuse(result, kUserCanceledError, "no prompt for Wi-Fi");
      return;
    }
    if (settingName != nm_vpn_secrets::kVpnSetting && settingName != nm_vpn_secrets::kWireguardSetting) {
      refuse(result, kNoSecretsError, "unsupported setting");
      return;
    }
    if (pending.has_value()) {
      refuse(result, kNoSecretsError, "another secret request is already pending");
      return;
    }
    if (!requestCallback) {
      // No UI available; fail fast so NM doesn't sit waiting.
      refuse(result, kUserCanceledError, "no UI handler");
      return;
    }

    SecretRequest request{
        .id = ++lastRequest,
        .name = nm_profile::stringOf(connection, "connection", "id").value_or(std::string{}),
        .ask = nm_vpn_secrets::askFor(connection, settingName, hints),
    };
    // The name stays out of the log: it names the user's employer or provider.
    kLog.info("asking for {} secret(s) of {} path={}", request.ask.fields.size(), settingName, connectionPath);
    pending = Prompt{
        .result = std::move(result),
        .connectionPath = connectionPath,
        .settingName = std::move(settingName),
        .request = std::move(request),
    };
    pendingDeadline.start(std::chrono::minutes(5), [this] { cancelPending("no answer in 5 minutes"); });
    requestCallback(&pending->request);
  }

  void cancelPending(const std::string& reason) {
    std::optional<Prompt> prompt = takePending();
    if (!prompt.has_value()) {
      return;
    }
    prompt->result.returnError(sdbus::Error{sdbus::Error::Name{kUserCanceledError}, reason});
    ended();
  }

  void submitPending(std::vector<std::string>& values) {
    std::optional<Prompt> prompt = takePending();
    if (prompt.has_value()) {
      prompt->result.returnResults(nm_vpn_secrets::reply(prompt->settingName, prompt->request.ask.fields, values));
    }
    for (std::string& value : values) {
      util::secureWipe(value);
    }
    if (prompt.has_value()) {
      ended();
    }
  }

  void ended() {
    if (requestCallback) {
      requestCallback(nullptr);
    }
  }

  std::optional<Prompt> takePending() {
    pendingDeadline.stop();
    return std::exchange(pending, std::nullopt);
  }
};

NetworkSecretAgent::NetworkSecretAgent(SystemBus& bus) : m_impl(std::make_unique<Impl>(bus)) {
  m_impl->object = sdbus::createObject(bus.connection(), kAgentObjectPath);

  m_impl->object
      ->addVTable(
          sdbus::registerMethod("GetSecrets")
              .withInputParamNames("connection", "connection_path", "setting_name", "hints", "flags")
              .withOutputParamNames("secrets")
              .implementedAs([this](
                                 sdbus::Result<SecretsDict>&& result, const SecretsDict& connection,
                                 sdbus::ObjectPath connectionPath, std::string settingName,
                                 const std::vector<std::string>& hints, std::uint32_t flags
                             ) {
                requireNameOwner(m_impl->bus.connection(), kNmBusName);
                m_impl->onGetSecrets(
                    std::move(result), connection, std::string(std::move(connectionPath)), std::move(settingName),
                    hints, flags
                );
              }),
          sdbus::registerMethod("CancelGetSecrets")
              .withInputParamNames("connection_path", "setting_name")
              .implementedAs([this](const sdbus::ObjectPath& connectionPath, const std::string& settingName) {
                requireNameOwner(m_impl->bus.connection(), kNmBusName);
                if (m_impl->pending.has_value()
                    && m_impl->pending->connectionPath == std::string(connectionPath)
                    && m_impl->pending->settingName == settingName) {
                  m_impl->cancelPending("NM canceled");
                }
              }),
          sdbus::registerMethod("SaveSecrets")
              .withInputParamNames("connection", "connection_path")
              .implementedAs([this](const SecretsDict& /*connection*/, const sdbus::ObjectPath& /*connectionPath*/) {
                requireNameOwner(m_impl->bus.connection(), kNmBusName);
              }),
          sdbus::registerMethod("DeleteSecrets")
              .withInputParamNames("connection", "connection_path")
              .implementedAs([this](const SecretsDict& /*connection*/, const sdbus::ObjectPath& /*connectionPath*/) {
                requireNameOwner(m_impl->bus.connection(), kNmBusName);
              })
      )
      .forInterface(kAgentInterface);

  m_impl->nmOwner = NameOwnerWatch::name(
      bus.connection(), kNmBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        m_impl->registered = false;
        m_impl->cancelPending("NetworkManager owner changed");
        if (!newOwner.empty()) {
          m_impl->registerAgent();
        }
      }
  );
}

NetworkSecretAgent::~NetworkSecretAgent() {
  if (m_impl == nullptr) {
    return;
  }
  m_impl->nmOwner = {};
  m_impl->requestCallback = nullptr;
  m_impl->cancelPending("agent shutting down");
  if (!m_impl->registered) {
    return;
  }
  try {
    auto agentManager = sdbus::createProxy(m_impl->bus.connection(), kNmBusName, kAgentManagerObjectPath);
    agentManager->callMethod("Unregister").onInterface(kAgentManagerInterface);
  } catch (const sdbus::Error& e) {
    kLog.debug("secret agent unregister failed: {}", e.what());
  }
}

void NetworkSecretAgent::setRequestCallback(RequestCallback callback) {
  if (m_impl != nullptr) {
    m_impl->requestCallback = std::move(callback);
  }
}

void NetworkSecretAgent::submit(std::vector<std::string> values) {
  if (m_impl != nullptr) {
    m_impl->submitPending(values);
  }
}

void NetworkSecretAgent::cancel() {
  if (m_impl != nullptr) {
    m_impl->cancelPending("user canceled");
  }
}

const NetworkSecretAgent::SecretRequest* NetworkSecretAgent::pendingRequest() const noexcept {
  return m_impl != nullptr && m_impl->pending.has_value() ? &m_impl->pending->request : nullptr;
}
