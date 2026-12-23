#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

// How much the files in a folder hold, for the list view's Size column. The folders on screen are counted one at a time
// off the main thread; folders on network drives are never counted.
class FolderSizes {
public:
  explicit FolderSizes(std::function<void()> changed); // on the main thread, when a size is new
  ~FolderSizes();
  FolderSizes(const FolderSizes&) = delete;
  FolderSizes& operator=(const FolderSizes&) = delete;

  // The size as text, or "" while it is not known: then the count starts, once.
  [[nodiscard]] std::string text(const std::filesystem::path& folder, std::int64_t mtimeNs);
  // A view went to another folder: what still waits is no longer on screen, and sizes older than a moment count again.
  void restart();

  // The bytes of every regular file below `folder` on its file system, a file with several links once. nullopt: `stop`
  // was set, the time ran out, or the folder is on a network drive or a made-up file system.
  [[nodiscard]] static std::optional<std::uint64_t> count(const std::filesystem::path& folder, const std::atomic<bool>& stop,
                                                          std::chrono::milliseconds atMost);

private:
  struct Known {
    std::int64_t mtimeNs = 0;
    std::optional<std::uint64_t> bytes;
    bool waiting = true;
    std::chrono::steady_clock::time_point at;
  };
  struct Queue {
    std::mutex mutex;
    std::deque<std::filesystem::path> folders;
    bool running = false;
    std::shared_ptr<std::atomic<bool>> stop = std::make_shared<std::atomic<bool>>(false);
  };

  void done(const std::filesystem::path& folder, std::optional<std::uint64_t> bytes);

  std::function<void()> m_changed;
  std::map<std::filesystem::path, Known> m_known;
  std::shared_ptr<Queue> m_queue = std::make_shared<Queue>();
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
