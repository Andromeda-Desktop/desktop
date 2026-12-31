#include "app/modules/proxy_module.h"

#include "core/log.h"
#include "core/process/process.h"
#include "dbus/network/network_types.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"

#include <utility>

namespace {
  constexpr Logger kLog("proxy");
} // namespace

ProxyModule::ProxyModule(SessionBus& bus, NotificationManager& notifications, Hooks hooks)
    : m_bus(bus), m_notifications(notifications), m_hooks(std::move(hooks)),
      m_notices([this](const std::string& proxy, ProxyReason reason) { tellFailing(proxy, reason); }) {}

void ProxyModule::start(const Config& /*config*/) {
  try {
    m_service = std::make_unique<ProxyBusService>(m_bus);
  } catch (const std::exception& e) {
    kLog.warn("proxy service: {}", e.what());
    return;
  }
  m_service->setChangeCallback([this] { onChanged(); });
}

void ProxyModule::stop() {
  m_service.reset();
  process::setRelayProxy({});
}

void ProxyModule::setNetwork(const NetworkState& state) {
  m_notices.setLink({.online = state.connected, .id = state.interfaceName + "\n" + state.ssid});
}

void ProxyModule::onChanged() {
  // Without an answer the last address stands: the relay keeps its port for the session.
  if (const auto& list = m_service->list(); list.has_value()) {
    process::setRelayProxy(list->foreignProxy.empty() ? list->address : std::string{});
    m_notices.setProxies(list->proxies);
  }
  if (m_hooks.changed) {
    m_hooks.changed();
  }
}

void ProxyModule::tellFailing(const std::string& proxy, ProxyReason reason) {
  const NoticeTarget settings = NoticeTarget::SettingsPage{"network"};
  const bool silent = reason == ProxyReason::NoAnswer || reason == ProxyReason::None;
  m_notifications.addInternal(
      {.appName = i18n::tr("notifications.internal.network"),
       .summary = silent ? i18n::tr("settings.proxy.notice-title", "name", proxy)
                         : i18n::tr("settings.proxy.notice-broken-title", "name", proxy),
       .body = silent ? std::string{} : proxyReasonWords(reason),
       .target = settings,
       .buttons = {{"open", i18n::tr("settings.proxy.open-settings"), settings}},
       .urgency = Urgency::Critical}
  );
}
