#include "folder_watch.h"

#include "core/log.h"

#include <algorithm>
#include <utility>

namespace {
  constexpr Logger kLog("player");
  constexpr std::chrono::milliseconds kRescanQuiet{1000};  // without a change in the folders before they are read
  constexpr std::chrono::milliseconds kRescanLatest{8000}; // while files keep coming
} // namespace

FolderWatch::FolderWatch(DirectoryWatcher& watcher, std::function<void()> scan, std::function<bool()> scanning)
    : m_watcher(watcher), m_scan(std::move(scan)), m_scanning(std::move(scanning)) {}

void FolderWatch::start(const std::filesystem::path& root) {
  m_watcher.watch(root, [this](DirectoryWatcher::Event one, const std::string&, const std::string&) { event(one); },
                  DirectoryWatcher::Follow::Path);
}

void FolderWatch::follow([[maybe_unused]] const std::vector<std::filesystem::path>& folders) {
#if !defined(__APPLE__) // kqueue holds a file open for each folder, and an app there may open 256: the root alone is watched
  std::erase_if(m_watches, [&](const auto& watch) {
    const bool gone = !std::ranges::contains(folders, watch.first);
    if (gone) {
      m_watcher.unwatch(watch.second);
    }
    return gone;
  });
  for (const auto& folder : folders) {
    if (m_watches.contains(folder)) {
      continue;
    }
    const auto id = m_watcher.watch(folder, [this, folder](DirectoryWatcher::Event one, const std::string&, const std::string&) {
      if (one == DirectoryWatcher::Event::Gone) {
        m_watches.erase(folder); // one with the same name may come back
      }
      event(one);
    });
    if (id < 0) {
      kLog.warn("{} media folders are not watched", folders.size() - m_watches.size());
      break;
    }
    m_watches.emplace(folder, id);
    // What went into a new folder before its watch.
    event(DirectoryWatcher::Event::Overflow);
  }
#endif
}

void FolderWatch::event(DirectoryWatcher::Event event) {
  const bool waiting = m_rescan.active();
  // The end of a write follows; until then it only puts a scan off, so that a file is not read half copied.
  if (event == DirectoryWatcher::Event::Changed && !waiting) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (!waiting) {
    m_rescanBy = now + kRescanLatest;
  }
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(m_rescanBy - now);
  m_rescan.start(std::clamp(left, std::chrono::milliseconds(0), kRescanQuiet), [this] {
    if (m_scanning()) {
      this->event(DirectoryWatcher::Event::Overflow);
    } else {
      m_scan();
    }
  });
}
