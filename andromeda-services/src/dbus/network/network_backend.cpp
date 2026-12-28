#include "dbus/network/network_backend.h"

#include "core/log.h"
#include "dbus/service_notice.h"
#include "i18n/i18n.h"

#include <utility>

namespace {
  constexpr Logger kLog("network");
} // namespace

NetworkBackend::NetworkBackend(std::unique_ptr<INetworkService> networkManager, StandaloneFactory standalone)
    : m_networkManager(std::move(networkManager)), m_makeStandalone(std::move(standalone)) {
  m_networkManager->setChangeCallback([this](const NetworkState& state, NetworkChangeOrigin origin) {
    if (m_active != Active::Standalone) {
      forward(state, origin);
    }
  });
}

NetworkBackend::~NetworkBackend() = default;

void NetworkBackend::setChangeCallback(ChangeCallback callback) { m_callback = std::move(callback); }

INetworkService& NetworkBackend::current() const noexcept {
  return m_active == Active::Standalone ? *m_standalone : *m_networkManager;
}

void NetworkBackend::setNetworkManagerOwned(bool owned) {
  if (owned) {
    if (m_active == Active::NetworkManager) {
      return;
    }
    if (m_active == Active::Standalone) {
      kLog.info("NetworkManager appeared; it replaces the standalone network service");
    }
    cancelWirelessRequest();
    m_standalone.reset();
    m_active = Active::NetworkManager;
    kLog.info("network service active (NetworkManager)");
    emitCurrent();
    return;
  }
  if (m_active == Active::Standalone || m_active == Active::None) {
    return;
  }
  useStandalone();
}

void NetworkBackend::standaloneAppeared() {
  if (m_active == Active::None) {
    useStandalone();
  }
}

void NetworkBackend::useStandalone() {
  cancelWirelessRequest();
  m_standalone = m_makeStandalone();
  if (m_standalone == nullptr) {
    m_active = Active::None;
    kLog.info("no network service on the bus; waiting for one");
    emitCurrent();
    return;
  }
  m_active = Active::Standalone;
  m_standalone->setChangeCallback([this](const NetworkState& state, NetworkChangeOrigin origin) {
    if (m_active == Active::Standalone) {
      forward(state, origin);
    }
  });
  emitCurrent();
}

void NetworkBackend::cancelWirelessRequest() {
  m_wireless.reset();
  if (auto done = std::exchange(m_wirelessCompletion, {})) {
    done(false);
  }
}

void NetworkBackend::setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete) {
  cancelWirelessRequest();
  m_wirelessCompletion = std::move(onComplete);
  const auto ticket = m_wireless.request(enabled);
  current().setWirelessEnabled(enabled, [this, standalone = m_active == Active::Standalone, ticket](bool success) {
    if (!m_wireless.current(ticket)) {
      return;
    }
    auto done = std::exchange(m_wirelessCompletion, {});
    if (success) {
      m_wireless.accepted(ticket, current().state().wirelessEnabled);
    } else {
      m_wireless.end(ticket);
      if (standalone) {
        service_notice::actionFailed(i18n::tr("notifications.internal.network"),
                                     i18n::tr("notifications.internal.network-wireless-failed"),
                                     NoticeTarget::SettingsPage{"wifi"});
      }
      emitCurrent();
    }
    if (done) {
      done(success);
    }
  });
  if (m_wireless.open()) {
    emitCurrent();
  }
}

void NetworkBackend::giveUpWirelessRequest() {
  auto done = std::exchange(m_wirelessCompletion, {});
  emitCurrent();
  if (done) {
    done(false);
  }
}

void NetworkBackend::forward(const NetworkState& state, NetworkChangeOrigin origin) {
  m_wireless.observe(state.wirelessEnabled);
  if (m_callback) {
    m_callback(state, origin);
  }
}

void NetworkBackend::emitCurrent() {
  if (m_callback) {
    m_callback(current().state(), NetworkChangeOrigin::External);
  }
}
