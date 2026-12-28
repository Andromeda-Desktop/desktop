#include "app/modules/notifications_module.h"

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/notification/notification_portal.h"
#include "dbus/notification/notification_service.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "notification/notification_settings.h"

#include <exception>
#include <string>
#include <utility>

namespace {
  constexpr Logger kLog("app");
} // namespace

NotificationsModule::NotificationsModule(
    ConfigService& config, NotificationManager& notifications, const std::unique_ptr<SessionBus>& sessionBus,
    Hooks hooks
)
    : m_config(config), m_notifications(notifications), m_sessionBus(sessionBus), m_hooks(std::move(hooks)) {}

NotificationsModule::~NotificationsModule() = default;

void NotificationsModule::start(const Config& /*config*/) {
  watchBusName();
  syncDaemon();
}

void NotificationsModule::openPortal(SessionBus& bus) {
  m_portal = std::make_unique<NotificationPortal>(bus, m_notifications);
}

bool NotificationsModule::needsSync() const {
  return m_mode == Mode::Unset || (m_mode == Mode::Owner && !m_daemon->isHealthy());
}

void NotificationsModule::dropDaemon() {
  m_hooks.daemon(nullptr);
  m_daemon.reset();
}

void NotificationsModule::syncDaemon() {
  if (m_sessionBus == nullptr) {
    dropDaemon();
    m_mode = Mode::Unset;
    return;
  }

  if (!notificationSettings(m_config.config()).enableDaemon) {
    if (m_mode == Mode::Owner) {
      kLog.info("notification daemon disabled by config");
    }
    dropDaemon();
    m_mode = Mode::Disabled;
    return;
  }

  if (m_mode == Mode::Owner) {
    if (m_daemon->isHealthy()) {
      return;
    }
    kLog.info("notification daemon connection lost; re-registering");
    dropDaemon();
  }

  if (m_mode == Mode::Failed) {
    return;
  }

  try {
    m_daemon = std::make_unique<NotificationService>(*m_sessionBus, m_notifications, m_hooks.settingsPageExists);
    m_hooks.daemon(m_daemon.get());
    m_mode = Mode::Owner;
    kLog.info("listening on org.freedesktop.Notifications");
  } catch (const std::exception& ownerError) {
    kLog.warn("notifications disabled: {}", ownerError.what());
    m_daemon.reset();
    m_hooks.daemon(nullptr);
    m_mode = Mode::Failed;
    m_notifications.addInternal(
        {.appName = kShellNotificationAppName,
         .summary = i18n::tr("notifications.internal.dbus-disabled"),
         .body = ownerError.what(),
         .target = NoticeTarget::SettingsPage{"problems"},
         .urgency = Urgency::Low}
    );
  }
}

void NotificationsModule::watchBusName() {
  if (m_nameWatch || m_sessionBus == nullptr) {
    return;
  }

  m_nameWatch = NameOwnerWatch::changes(
      m_sessionBus->connection(), notification_dbus::kFreedesktopNotificationsBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& /*newOwner*/) {
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (m_mode == Mode::Failed) {
            m_mode = Mode::Unset;
          }
          syncDaemon();
        });
      }
  );
}
