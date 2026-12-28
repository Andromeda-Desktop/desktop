#pragma once

#include "app/service_host.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

class ConfigService;
class NotificationDBusHost;
class NotificationManager;
class NotificationPortal;
class SessionBus;

// The doors of the notification manager on the session bus: the freedesktop daemon, the watch for another owner of its
// name, and the portal. Start claims the name; the portal opens earlier, with the other portals.
class NotificationsModule final : public ServiceModule {
public:
  struct Hooks {
    // The daemon that now serves the name, or null when there is none.
    std::function<void(NotificationDBusHost*)> daemon;
    std::function<bool(std::string_view page)> settingsPageExists;
  };

  NotificationsModule(
      ConfigService& config, NotificationManager& notifications, const std::unique_ptr<SessionBus>& sessionBus,
      Hooks hooks
  );
  ~NotificationsModule() override;

  [[nodiscard]] std::string_view name() const override { return "notifications"; }
  void start(const Config& config) override;

  // Throws sdbus::Error when the portal cannot be put on the bus.
  void openPortal(SessionBus& bus);
  // Claims, keeps or drops the name as the setting and the connection ask.
  void syncDaemon();
  // A lost or never made registration that the next reload tries again.
  [[nodiscard]] bool needsSync() const;

private:
  // Owner holds m_daemon; Unset means not yet tried, so the next sync claims the name.
  enum class Mode : std::uint8_t { Unset, Disabled, Owner, Failed };

  void watchBusName();
  void dropDaemon();

  ConfigService& m_config;
  NotificationManager& m_notifications;
  const std::unique_ptr<SessionBus>& m_sessionBus;
  Hooks m_hooks;
  std::unique_ptr<NotificationPortal> m_portal;
  Mode m_mode = Mode::Unset;
  std::unique_ptr<NotificationDBusHost> m_daemon;
  NameOwnerWatch m_nameWatch;
  // Last member: destroyed first, so deferred calls queued with it drop before any service goes.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
