#include "dbus/network/nm_vpn_activation.h"

#include "core/log.h"
#include "dbus/system_bus.h"

#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <utility>

namespace {

  constexpr Logger kLog("network");

  const sdbus::ServiceName kNmBusName{"org.freedesktop.NetworkManager"};
  const sdbus::ObjectPath kNmPath{"/org/freedesktop/NetworkManager"};
  constexpr auto kNmInterface = "org.freedesktop.NetworkManager";
  constexpr auto kStateChangedRule = "type='signal',sender='org.freedesktop.NetworkManager',"
                                     "interface='org.freedesktop.NetworkManager.Connection.Active',member='"
                                     "StateChanged'";

  // NMActiveConnectionState
  constexpr std::uint32_t kActivated = 2;
  constexpr std::uint32_t kDeactivating = 3;
  constexpr std::uint32_t kDeactivated = 4;
  // NMActiveConnectionStateReason: 0 unknown and 1 none say nothing.
  constexpr std::uint32_t kReasonNone = 1;

  // A request NetworkManager refused outright.
  VpnFailureKind refusedKind(const sdbus::Error& error) {
    const std::string_view name{error.getName()};
    if (name == "org.freedesktop.NetworkManager.PermissionDenied"
        || name == "org.freedesktop.DBus.Error.AccessDenied") {
      return VpnFailureKind::NotAllowed;
    }
    // "The VPN service '…' was not installed."
    if (name == "org.freedesktop.NetworkManager.ConnectionNotAvailable") {
      return VpnFailureKind::ProgramMissing;
    }
    // "Could not find source connection": a VPN needs a connection to run over.
    if (name == "org.freedesktop.NetworkManager.UnknownConnection"
        || name == "org.freedesktop.NetworkManager.ConnectionNotActive") {
      return VpnFailureKind::NoNetwork;
    }
    return VpnFailureKind::Other;
  }

} // namespace

NmVpnActivation::NmVpnActivation(SystemBus& bus, Hooks hooks)
    : m_bus(bus), m_hooks(std::move(hooks)), m_alive(std::make_shared<int>(0)) {
  m_stateChanged = m_bus.connection().addMatch(
      kStateChangedRule,
      [this](sdbus::Message message) {
        std::uint32_t state = 0;
        std::uint32_t reason = 0;
        try {
          message >> state >> reason;
        } catch (const sdbus::Error& e) {
          kLog.debug("vpn state signal unreadable: {}", e.getMessage());
          return;
        }
        onStateChanged(message.getPath() != nullptr ? message.getPath() : "", state, reason);
      },
      sdbus::return_slot
  );
}

NmVpnActivation::~NmVpnActivation() = default;

bool NmVpnActivation::activate(const std::string& profilePath) {
  try {
    auto nm = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, kNmPath));
    nm->callMethodAsync("ActivateConnection")
        .onInterface(kNmInterface)
        .withArguments(sdbus::ObjectPath{profilePath}, sdbus::ObjectPath{"/"}, sdbus::ObjectPath{"/"})
        .uponReplyInvoke([this, nm, alive = std::weak_ptr<int>(m_alive),
                          profilePath](std::optional<sdbus::Error> err, const sdbus::ObjectPath& activePath) {
          if (alive.expired()) {
            return;
          }
          --m_unanswered;
          if (err.has_value()) {
            kLog.warn("vpn activation refused path={}: {}", profilePath, std::string(err->getName()));
            m_hooks.failed(profilePath, refusedKind(*err));
          } else {
            kLog.info("activating vpn path={} active={}", profilePath, std::string(activePath));
            begin(activePath, profilePath);
          }
          if (m_unanswered == 0) {
            m_endedEarly.clear();
          }
          m_hooks.answered();
        });
    ++m_unanswered;
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn activation not sent path={}: {}", profilePath, e.what());
    return false;
  }
}

void NmVpnActivation::begin(const std::string& activePath, const std::string& profilePath) {
  if (const auto ended = m_endedEarly.find(activePath); ended != m_endedEarly.end()) {
    fail(profilePath, ended->second);
    return;
  }
  m_attempts.insert_or_assign(activePath, Attempt{.profilePath = profilePath});
}

void NmVpnActivation::onStateChanged(const std::string& activePath, std::uint32_t state, std::uint32_t reason) {
  const auto it = m_attempts.find(activePath);
  if (it == m_attempts.end()) {
    if (state == kDeactivated && m_unanswered > 0) {
      m_endedEarly.insert_or_assign(activePath, reason);
    }
    return;
  }
  if (state == kActivated) {
    m_attempts.erase(it);
    return;
  }
  if (state < kDeactivating) {
    return;
  }
  if (reason > kReasonNone) {
    it->second.reason = reason;
  }
  if (state == kDeactivated) {
    const Attempt attempt = std::move(it->second);
    m_attempts.erase(it);
    fail(attempt.profilePath, attempt.reason);
  }
}

void NmVpnActivation::fail(const std::string& profilePath, std::uint32_t reason) {
  if (const auto kind = vpnFailureKind(reason)) {
    kLog.warn("vpn did not connect path={} reason={}", profilePath, reason);
    m_hooks.failed(profilePath, *kind);
  }
}
