#pragma once

#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <vector>

// Files that come, go or change under a folder while the Player runs: a while after the last event the folder is
// scanned again.
class FolderWatch {
public:
  // `scanning`: a scan runs, so the next one waits for its end.
  FolderWatch(DirectoryWatcher& watcher, std::function<void()> scan, std::function<bool()> scanning);

  void start(const std::filesystem::path& root);
  // The folders under the root, as the last scan found them.
  void follow(const std::vector<std::filesystem::path>& folders);
  // As if a file had changed.
  void changed() { event(DirectoryWatcher::Event::Overflow); }

private:
  void event(DirectoryWatcher::Event event);

  DirectoryWatcher& m_watcher;
  std::function<void()> m_scan;
  std::function<bool()> m_scanning;
  std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_watches;
  Timer m_rescan;
  std::chrono::steady_clock::time_point m_rescanBy; // while m_rescan runs: it is not put off beyond this
};
