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
  const auto off = std::make_shared<bool>(false);
  try {
    auto nm = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, kNmPath));
    nm->callMethodAsync("ActivateConnection")
        .onInterface(kNmInterface)
        .withArguments(sdbus::ObjectPath{profilePath}, sdbus::ObjectPath{"/"}, sdbus::ObjectPath{"/"})
        .uponReplyInvoke([this, nm, alive = std::weak_ptr<int>(m_alive), profilePath, off](
                             std::optional<sdbus::Error> err, const sdbus::ObjectPath& activePath
                         ) {
          if (alive.expired()) {
            return;
          }
          if (err.has_value() && *off) {
            kLog.info("vpn activation refused after it was turned off path={}", profilePath);
          } else if (err.has_value()) {
            kLog.warn("vpn activation refused path={}: {}", profilePath, std::string(err->getName()));
            m_hooks.failed(profilePath, refusedKind(*err));
          } else {
            kLog.info("activating vpn path={} active={}", profilePath, std::string(activePath));
            begin(activePath, Attempt{.profilePath = profilePath});
            if (*off) {
              m_hooks.unwanted(profilePath);
            }
          }
          answered();
          m_hooks.answered();
        });
    ++m_unanswered;
    m_waiting.emplace(profilePath, off);
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn activation not sent path={}: {}", profilePath, e.what());
    return false;
  }
}

void NmVpnActivation::turnOff(const std::string& profilePath) {
  for (auto [it, end] = m_waiting.equal_range(profilePath); it != end; ++it) {
    *it->second = true;
  }
}

void NmVpnActivation::tryUnsaved(const nm_profile::Settings& settings, TrialHooks hooks) {
  using Options = std::map<std::string, sdbus::Variant>;
  try {
    auto nm = std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, kNmPath));
    nm->callMethodAsync("AddAndActivateConnection2")
        .onInterface(kNmInterface)
        .withArguments(
            settings, sdbus::ObjectPath{"/"}, sdbus::ObjectPath{"/"},
            Options{{"persist", sdbus::Variant{std::string("memory")}}}
        )
        .uponReplyInvoke([this, nm, alive = std::weak_ptr<int>(m_alive), hooks](
                             std::optional<sdbus::Error> err, const sdbus::ObjectPath& profilePath,
                             const sdbus::ObjectPath& activePath, const Options& /*result*/
                         ) {
          if (alive.expired()) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("vpn trial refused: {}", std::string(err->getName()));
            answered();
            hooks.ended(refusedKind(*err));
            return;
          }
          kLog.info("trying vpn path={} active={}", std::string(profilePath), std::string(activePath));
          hooks.added(profilePath);
          begin(activePath, Attempt{.profilePath = profilePath, .ended = hooks.ended});
          answered();
        });
    ++m_unanswered;
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn trial not sent: {}", e.what());
    hooks.ended(VpnFailureKind::Other);
  }
}

void NmVpnActivation::follow(const std::string& activePath, const std::string& profilePath) {
  if (m_up.try_emplace(activePath, Up{.profilePath = profilePath}).second) {
    m_hooks.cameUp(profilePath);
  }
}

void NmVpnActivation::answered() {
  if (--m_unanswered == 0) {
    m_early.clear();
    m_waiting.clear();
  }
}

void NmVpnActivation::begin(const std::string& activePath, Attempt attempt) {
  const auto early = m_early.find(activePath);
  m_attempts.insert_or_assign(activePath, std::move(attempt));
  if (early != m_early.end()) {
    const Early change = early->second;
    onStateChanged(activePath, change.state, change.reason);
  }
}

void NmVpnActivation::onStateChanged(const std::string& activePath, std::uint32_t state, std::uint32_t reason) {
  if (const auto up = m_up.find(activePath); up != m_up.end() && state >= kDeactivating) {
    if (reason > kReasonNone) {
      up->second.reason = reason;
    }
    if (state == kDeactivated) {
      const Up ended = std::move(up->second);
      m_up.erase(up);
      kLog.info("vpn ended path={} reason={}", ended.profilePath, ended.reason);
      m_hooks.ended(ended.profilePath, vpnFailureKind(ended.reason));
    }
    return;
  }
  const auto it = m_attempts.find(activePath);
  if (it == m_attempts.end()) {
    if ((state == kActivated || state == kDeactivated) && m_unanswered > 0) {
      m_early.insert_or_assign(activePath, Early{.state = state, .reason = reason});
    }
    return;
  }
  if (state == kActivated) {
    const Attempt attempt = std::move(it->second);
    m_attempts.erase(it);
    if (attempt.ended) {
      attempt.ended(std::nullopt);
    } else {
      follow(activePath, attempt.profilePath);
    }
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
    fail(attempt);
  }
}

void NmVpnActivation::fail(const Attempt& attempt) {
  const auto kind = vpnFailureKind(attempt.reason);
  if (kind.has_value()) {
    kLog.warn("vpn did not connect path={} reason={}", attempt.profilePath, attempt.reason);
  }
  if (attempt.ended) {
    attempt.ended(kind.value_or(VpnFailureKind::Other));
  } else if (kind.has_value()) {
    m_hooks.failed(attempt.profilePath, *kind);
  } else {
    m_hooks.abandoned(attempt.profilePath);
    m_hooks.ended(attempt.profilePath, std::nullopt);
  }
}
