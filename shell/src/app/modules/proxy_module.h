#pragma once

#include "app/service_host.h"
#include "dbus/andromeda/proxy_notices.h"
#include "dbus/andromeda/proxy_service.h"

#include <functional>
#include <memory>

class NotificationManager;
class SessionBus;
struct NetworkState;

// What the shell does with andromeda-proxy: the state its pages show, the relay's address for the apps it starts, and
// the notice when the proxy in use begins to fail.
class ProxyModule final : public ServiceModule {
public:
  struct Hooks {
    // The state changed, or the service came or left.
    std::function<void()> changed;
  };

  ProxyModule(SessionBus& bus, NotificationManager& notifications, Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "proxy"; }
  void start(const Config& config) override;
  void stop() override;

  [[nodiscard]] ProxyService* service() const noexcept { return m_service.get(); }
  void setNetwork(const NetworkState& state);

private:
  void onChanged();
  void tellFailing(const std::string& proxy, ProxyReason reason);

  SessionBus& m_bus;
  NotificationManager& m_notifications;
  Hooks m_hooks;
  ProxyNotices m_notices;
  std::unique_ptr<ProxyBusService> m_service;
};
