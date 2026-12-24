#pragma once

#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "shell/live_activity/finished_downloads.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class NotificationManager;
struct MprisPlayerInfo;
struct Notification;

// What the user left a moment ago, for the pill before the center clock (center_pick.h ranks it): the login code that
// came in, the download that finished, the song they paused, the file they used last. All of it stays on this computer
// and in memory.
class LeftBehind {
public:
  using Clock = std::chrono::system_clock;
  struct Code {
    std::uint32_t notification = 0;
    std::string code;
    std::string from; // the app's name
    Clock::time_point at;
  };
  struct File {
    std::filesystem::path path;
    Clock::time_point at;
  };

  // `changed` runs on the main thread.
  explicit LeftBehind(std::function<void()> changed);
  ~LeftBehind();

  void start(DirectoryWatcher& dirs, NotificationManager& notifications);

  [[nodiscard]] const std::optional<Code>& code() const noexcept { return m_code; }
  [[nodiscard]] const std::optional<File>& download() const noexcept { return m_download; }
  [[nodiscard]] const std::optional<File>& file() const noexcept { return m_file; }
  // When the song that played here was paused; unset while it plays and for one that never played here.
  [[nodiscard]] const std::optional<Clock::time_point>& songPaused() const noexcept { return m_songPaused; }

  // The active player at every change of it; does not call `changed`.
  void setSong(const std::optional<MprisPlayerInfo>& player);

  // The user took it: the pill makes room.
  void codeUsed();
  void downloadUsed();

private:
  void arrived(const Notification& notification);
  void downloaded(const std::filesystem::path& path);
  void readRecent();
  void codeGone(std::uint32_t notification);

  std::function<void()> m_changed;
  DirectoryWatcher* m_dirs = nullptr;
  NotificationManager* m_notifications = nullptr;
  int m_notificationToken = 0;
  DirectoryWatcher::WatchId m_recentWatch = -1;
  DirectoryWatcher::WatchId m_downloadsWatch = -1;
  std::optional<Code> m_code;
  std::optional<File> m_download;
  std::optional<File> m_file;
  std::string m_songKey; // the player and track the pause time belongs to
  std::optional<Clock::time_point> m_songPaused;
  FinishedDownloads m_downloads;
  Timer m_codeEnd;
  Timer m_downloadEnd;
  Timer m_settle; // one read of the recent files for a burst of changes
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
