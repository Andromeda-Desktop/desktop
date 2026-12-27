#include "notification/saved_file_notices.h"

#include "i18n/i18n.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"

#include <utility>

SavedFileNotices::SavedFileNotices(NotificationManager& notifications, SessionBus* bus)
    : m_notifications(notifications), m_fileManager(bus) {
  m_notifications.addInternalActionCallback(
      [this, alive = std::weak_ptr(m_alive)](
          std::uint32_t id, const std::string& action, const std::string& token, const std::string& /*sender*/
      ) {
        if (alive.expired()) {
          return;
        }
        const auto it = m_files.find(id);
        if (it == m_files.end()) {
          return;
        }
        if (action == "default") {
          (void)net::openFile(it->second.string(), token);
        } else if (action == "reveal") {
          m_fileManager.showItem(it->second, token);
        }
      }
  );
  m_notifications.addCloseObserver([this, alive = std::weak_ptr(m_alive)](
                                       std::uint32_t id, CloseReason /*reason*/, const std::string& /*sender*/
                                   ) {
    if (!alive.expired()) {
      m_files.erase(id);
    }
  });
}

void SavedFileNotices::tell(std::string summary, std::string body, std::filesystem::path file) {
  const std::uint32_t id = m_notifications.addOrReplace(
      NotificationRequest{
          .appName = kShellNotificationAppName,
          .summary = std::move(summary),
          .body = std::move(body),
          .origin = NotificationOrigin::Internal,
          .actions = {
              "default", i18n::tr("notifications.actions.open"), "reveal",
              i18n::tr("notifications.actions.show-in-folder")
          },
      }
  );
  if (id != 0) {
    m_files.insert_or_assign(id, std::move(file));
  }
}
