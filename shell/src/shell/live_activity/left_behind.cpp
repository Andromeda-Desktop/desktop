#include "shell/live_activity/left_behind.h"

#include "core/blocking_pool.h"
#include "dbus/mpris/mpris_service.h"
#include "system/recent_files.h"
#include "notification/notification.h"
#include "notification/notification_manager.h"
#include "notification/verification_code.h"
#include "shell/live_activity/center_pick.h"
#include "shelf/listing.h"

#include <algorithm>
#include <glib.h>
#include <system_error>
#include <utility>

namespace {

  constexpr std::string_view kRecentName = "recently-used.xbel";
  constexpr auto kSettle = std::chrono::milliseconds(400);

} // namespace

LeftBehind::LeftBehind(std::function<void()> changed) : m_changed(std::move(changed)) {}

LeftBehind::~LeftBehind() {
  if (m_notifications != nullptr) {
    m_notifications->removeEventCallback(m_notificationToken);
    m_notifications->setCodeCopiedCallback({});
  }
  if (m_dirs != nullptr) {
    m_dirs->unwatch(m_recentWatch);
    m_dirs->unwatch(m_downloadsWatch);
  }
}

void LeftBehind::start(DirectoryWatcher& dirs, NotificationManager& notifications) {
  m_dirs = &dirs;
  m_notifications = &notifications;
  m_notificationToken = notifications.addEventCallback([this](const Notification& notification, NotificationEvent event) {
    if (event == NotificationEvent::Added || (event == NotificationEvent::Updated && notification.announced)) {
      arrived(notification);
    }
  });
  // Copied from its banner or the notification center, or taken back by the app that sent it: the code is of no more use.
  // One the user only swept away may still have to be typed.
  notifications.setCodeCopiedCallback([this](std::uint32_t id) { codeGone(id); });
  notifications.addCloseObserver([this, alive = std::weak_ptr(m_alive)](std::uint32_t id, CloseReason reason, const std::string&) {
    if (!alive.expired() && reason == CloseReason::ClosedByCall) {
      codeGone(id);
    }
  });
  // The list is replaced as a whole at every save, so its folder is watched, not the file.
  m_recentWatch = dirs.watch(
      g_get_user_data_dir(),
      [this](DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
        if (name == kRecentName || newName == kRecentName || event == DirectoryWatcher::Event::Overflow) {
          m_settle.start(kSettle, [this] { readRecent(); });
        }
      },
      DirectoryWatcher::Follow::Path
  );
  const std::filesystem::path downloads = shelf::folder(shelf::Tab::Downloads, {});
  m_downloadsWatch = dirs.watch(
      downloads,
      [this, downloads](DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
        if (const auto done = m_downloads.on(event, name, newName); done.has_value()) {
          downloaded(downloads / *done);
        }
      },
      DirectoryWatcher::Follow::Path
  );
  readRecent();
}

void LeftBehind::arrived(const Notification& notification) {
  const auto found = notificationVerificationCode(notification);
  if (!found.has_value() || (m_code.has_value() && m_code->notification == notification.id && m_code->code == found->code)) {
    return;
  }
  m_code = Code{.notification = notification.id, .code = found->code, .from = notification.appName, .at = Clock::now()};
  m_codeEnd.start(center_pick::kCodeLife, [this] { codeUsed(); });
  m_changed();
}

void LeftBehind::setSong(const std::optional<MprisPlayerInfo>& player) {
  const std::string key = player.has_value() && !player->title.empty() ? player->busName + player->title : std::string();
  const bool same = !key.empty() && key == m_songKey;
  m_songKey = key;
  // A song first seen paused never played here: nothing the user left just now.
  if (!same || player->playbackStatus == PlaybackStatus::Playing) {
    m_songPaused.reset();
  } else if (!m_songPaused.has_value() && player->playbackStatus == PlaybackStatus::Paused) {
    m_songPaused = Clock::now();
  }
}

void LeftBehind::codeGone(std::uint32_t notification) {
  if (m_code.has_value() && m_code->notification == notification) {
    codeUsed();
  }
}

void LeftBehind::codeUsed() {
  m_codeEnd.stop();
  if (std::exchange(m_code, std::nullopt).has_value()) {
    m_changed();
  }
}

void LeftBehind::downloaded(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || std::filesystem::file_size(path, ec) == 0 || ec) {
    return; // the empty file a browser holds the name with
  }
  m_download = File{.path = path, .at = Clock::now()};
  m_downloadEnd.start(center_pick::kDownloadLife, [this] { downloadUsed(); });
  m_changed();
}

void LeftBehind::downloadUsed() {
  m_downloadEnd.stop();
  if (std::exchange(m_download, std::nullopt).has_value()) {
    m_changed();
  }
}

void LeftBehind::readRecent() {
  BlockingPool::instance().run<std::optional<File>>(
      recent_files::knownPaths(), m_alive,
      []() -> std::optional<File> {
        const auto recent = recent_files::entries();
        std::error_code ec;
        const auto last = std::ranges::find_if(*recent, [&ec](const auto& entry) {
          return shelf::validPath(entry.second) && std::filesystem::is_regular_file(entry.second, ec);
        });
        if (last == recent->end()) {
          return std::nullopt;
        }
        return File{.path = last->second, .at = Clock::from_time_t(static_cast<std::time_t>(last->first))};
      },
      [this](std::optional<File> file) {
        const bool same = file.has_value() == m_file.has_value() && (!file.has_value() || file->path == m_file->path);
        m_file = std::move(file);
        if (!same) {
          m_changed();
        }
      }
  );
}
