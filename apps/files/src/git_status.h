#pragma once

#include "core/timer_manager.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class DirectoryWatcher;

// What git says about the items of a folder, for the marks on its rows ([view] git_marks, off by default).
namespace git_status {
  enum class Mark : std::uint8_t { New, Changed, Conflict }; // a folder has the strongest mark of what is in it

  struct Status {
    std::string branch;               // "" when no branch is checked out
    std::map<std::string, Mark> marks; // by path relative to the folder, and by every folder on the way
    std::size_t added = 0;            // items git does not know, or that were added
    std::size_t changed = 0;          // deleted ones too, which have no row
    std::size_t conflicts = 0;
    bool untracked = false; // the folder itself is new to git
    std::filesystem::path gitDir;
  };

  // `git status --porcelain=v2 -z --branch`, whose paths start at the repository's top; `prefix` is the folder's own
  // path from there, "" or ending in "/".
  [[nodiscard]] Status parse(std::string_view output, std::string_view prefix);
  // Runs git: off the main thread. nullopt when the folder is in no repository or git is missing or fails. The
  // repository may come from anywhere, so none of the programs its own config names runs.
  [[nodiscard]] std::optional<Status> read(const std::filesystem::path& folder);
} // namespace git_status

// Keeps the status of one folder up to date: `changed` runs on the main thread with each new one, and with null when
// there is none.
class GitWatch {
public:
  GitWatch(DirectoryWatcher& watcher, std::function<void(const git_status::Status*)> changed);
  ~GitWatch();
  GitWatch(const GitWatch&) = delete;
  GitWatch& operator=(const GitWatch&) = delete;

  void show(const std::filesystem::path& folder); // empty = none
  void refresh();

private:
  void watch(const std::filesystem::path& gitDir);
  void unwatch();
  void soon();

  DirectoryWatcher& m_watcher;
  std::function<void(const git_status::Status*)> m_changed;
  std::filesystem::path m_folder;
  std::filesystem::path m_gitDir; // watched: a commit or a checkout changes files in it
  int m_folderWatch = -1;
  int m_gitWatch = -1;
  Timer m_timer;
  bool m_running = false;
  bool m_again = false; // something changed while git ran
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
