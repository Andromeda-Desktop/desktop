#include "git_status.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/directory_watcher.h"
#include "core/log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <glib.h>
#include <set>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("git");
  constexpr std::chrono::milliseconds kSettle{400}; // a build or a checkout changes many files at once

  std::optional<std::string> run(const fs::path& folder, const std::vector<std::string>& args, bool failureIsEmpty = false) {
    std::vector<const char*> argv{"git", "-C", folder.c_str()};
    for (const std::string& arg : args) {
      argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);
    gchar** env = g_get_environ();
    for (const char* name : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT"}) {
      env = g_environ_unsetenv(env, name);
    }
    // No lock on the index, so a git command of the user never waits; no prompt; and a repository that lacks objects
    // may not fetch them.
    for (const auto& [name, value] : {std::pair{"GIT_OPTIONAL_LOCKS", "0"}, std::pair{"GIT_TERMINAL_PROMPT", "0"},
                                      std::pair{"GIT_NO_LAZY_FETCH", "1"}, std::pair{"GIT_ALLOW_PROTOCOL", "none"},
                                      std::pair{"LC_ALL", "C.UTF-8"}}) {
      env = g_environ_setenv(env, name, value, TRUE);
    }
    gint status = 0;
    gint fd = -1; // read here: the output holds NULs, which g_spawn_sync would end it at
    GPid pid = 0;
    GError* error = nullptr;
    const gboolean started = g_spawn_async_with_pipes(
        nullptr, const_cast<gchar**>(argv.data()), env,
        static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
        &pid, nullptr, &fd, nullptr, &error);
    g_strfreev(env);
    if (started == FALSE) {
      kLog.debug("git did not start: {}", error != nullptr ? error->message : "?");
      g_clear_error(&error);
      return std::nullopt;
    }
    std::string text;
    char buffer[16384];
    for (ssize_t n = 0; (n = ::read(fd, buffer, sizeof buffer)) > 0 || (n < 0 && errno == EINTR);) {
      text.append(buffer, n > 0 ? static_cast<std::size_t>(n) : 0);
    }
    ::close(fd);
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    g_spawn_close_pid(pid);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
      return text;
    }
    return failureIsEmpty ? std::optional<std::string>(std::string()) : std::nullopt;
  }

  std::vector<std::string_view> split(std::string_view text, char at) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
      const std::size_t end = std::min(text.find(at), text.size());
      out.push_back(text.substr(0, end));
      text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
  }

  // The path after `fields` fields that end with a space.
  std::string_view after(std::string_view record, int fields) {
    for (; fields > 0; --fields) {
      const std::size_t space = record.find(' ');
      if (space == std::string_view::npos) {
        return {};
      }
      record.remove_prefix(space + 1);
    }
    return record;
  }

  bool inRepository(const fs::path& folder) {
    std::error_code ec;
    for (fs::path dir = folder; !dir.empty(); dir = dir.parent_path()) {
      if (fs::exists(fs::symlink_status(dir / ".git", ec))) {
        return true;
      }
      if (dir == dir.root_path()) {
        break;
      }
    }
    return false;
  }
} // namespace

namespace git_status {
  Status parse(std::string_view output, std::string_view prefix) {
    Status out;
    const auto add = [&](std::string_view path, Mark mark) {
      if (!path.starts_with(prefix)) {
        // An entry above the folder: git names a new folder once, and this one is in it.
        out.untracked = out.untracked || (mark == Mark::New && prefix.starts_with(path));
        return;
      }
      path.remove_prefix(prefix.size());
      if (path.ends_with('/')) {
        path.remove_suffix(1);
      }
      if (path.empty()) {
        out.untracked = out.untracked || mark == Mark::New;
        return;
      }
      (mark == Mark::New ? out.added : mark == Mark::Changed ? out.changed : out.conflicts) += 1;
      for (std::size_t end = path.find('/');; end = path.find('/', end + 1)) {
        const bool whole = end == std::string_view::npos;
        // A folder git knows holds something new: the folder itself has changed.
        const Mark shown = !whole && mark == Mark::New ? Mark::Changed : mark;
        auto [it, fresh] = out.marks.try_emplace(std::string(path.substr(0, whole ? path.size() : end)), shown);
        it->second = std::max(it->second, shown);
        if (whole) {
          break;
        }
      }
    };
    bool skip = false;
    for (const std::string_view record : split(output, '\0')) {
      if (std::exchange(skip, false) || record.empty()) {
        continue; // the old path of a rename
      }
      switch (record.front()) {
      case '#':
        if (constexpr std::string_view kHead = "# branch.head "; record.starts_with(kHead) && record.substr(kHead.size()) != "(detached)") {
          out.branch = record.substr(kHead.size());
        }
        break;
      case '1': // 1 XY sub mH mI mW hH hI path; X = A: added
        add(after(record, 8), record.size() > 2 && record[2] == 'A' ? Mark::New : Mark::Changed);
        break;
      case '2': // 2 XY sub mH mI mW hH hI score path, then the old path as a record of its own
        add(after(record, 9), Mark::Changed);
        skip = true;
        break;
      case 'u': add(after(record, 10), Mark::Conflict); break;
      case '?': add(after(record, 1), Mark::New); break;
      default: break;
      }
    }
    return out;
  }

  std::optional<Status> read(const fs::path& folder) {
    if (!inRepository(folder)) {
      return std::nullopt;
    }
    const auto place = run(folder, {"rev-parse", "--show-prefix", "--absolute-git-dir"});
    if (!place.has_value()) {
      return std::nullopt;
    }
    const std::size_t line = place->find('\n');
    if (line == std::string::npos) {
      return std::nullopt;
    }
    const std::string prefix = place->substr(0, line);
    std::string gitDir = place->substr(line + 1);
    if (gitDir.ends_with('\n')) {
      gitDir.pop_back();
    }
    // git status runs the content filters and the file monitor that the repository's own config names. A folder from an
    // archive or a stick can bring such a config, and a look at it must not run a program: those are switched off here.
    std::vector<std::string> args{"-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null"};
    const auto config = run(folder, {"config", "--show-scope", "--includes", "--name-only", "-z", "--get-regexp", "^filter\\."}, true);
    if (!config.has_value()) {
      return std::nullopt;
    }
    std::set<std::string> filters;
    const auto fields = split(*config, '\0');
    for (std::size_t i = 0; i + 1 < fields.size(); i += 2) {
      if (fields[i] == "local" || fields[i] == "worktree") {
        const std::string_view key = fields[i + 1];
        const std::size_t dot = key.rfind('.');
        if (key.contains('=') || key.contains('\n') || dot == std::string_view::npos) {
          kLog.debug("no status for {}: a filter with an unusual name", folder.string());
          return std::nullopt; // -c cannot name it
        }
        filters.emplace(key.substr(0, dot));
      }
    }
    for (const std::string& filter : filters) {
      for (const char* what : {".clean=", ".smudge=", ".process=", ".required=false"}) {
        args.insert(args.end(), {"-c", filter + what});
      }
    }
    args.insert(args.end(), {"status", "--porcelain=v2", "-z", "--branch", "--untracked-files=normal", "--ignore-submodules=all", "--", "."});
    const auto output = run(folder, args);
    if (!output.has_value()) {
      return std::nullopt;
    }
    Status out = parse(*output, prefix);
    out.gitDir = gitDir;
    return out;
  }
} // namespace git_status

GitWatch::GitWatch(DirectoryWatcher& watcher, std::function<void(const git_status::Status*)> changed)
    : m_watcher(watcher), m_changed(std::move(changed)) {}

GitWatch::~GitWatch() { unwatch(); }

void GitWatch::unwatch() {
  for (int* id : {&m_folderWatch, &m_gitWatch}) {
    if (*id >= 0) {
      m_watcher.unwatch(std::exchange(*id, -1));
    }
  }
  m_gitDir.clear();
}

void GitWatch::show(const fs::path& folder) {
  if (folder == m_folder) {
    return;
  }
  unwatch();
  m_folder = folder;
  m_timer.stop();
  m_changed(nullptr);
  if (!m_folder.empty()) {
    refresh();
  }
}

void GitWatch::soon() {
  m_timer.start(kSettle, [this] { refresh(); });
}

void GitWatch::watch(const fs::path& gitDir) {
  if (m_folderWatch < 0) {
    m_folderWatch = m_watcher.watch(m_folder, [this](DirectoryWatcher::Event, const std::string&, const std::string&) { soon(); });
  }
  if (gitDir != m_gitDir) {
    if (m_gitWatch >= 0) {
      m_watcher.unwatch(std::exchange(m_gitWatch, -1));
    }
    m_gitDir = gitDir;
    m_gitWatch = m_watcher.watch(m_gitDir, [this](DirectoryWatcher::Event, const std::string& name, const std::string& newName) {
      if (name == "index" || name == "HEAD" || newName == "index" || newName == "HEAD") {
        soon();
      }
    });
  }
}

void GitWatch::refresh() {
  if (m_folder.empty()) {
    return;
  }
  if (m_running) {
    m_again = true;
    return;
  }
  m_running = true;
  BlockingPool::instance().run(m_folder, [this, folder = m_folder, alive = std::weak_ptr<bool>(m_alive)] {
    DeferredCall::callLater([this, folder, alive, status = git_status::read(folder)] {
      if (alive.expired()) {
        return;
      }
      m_running = false;
      const bool again = std::exchange(m_again, false);
      if (folder != m_folder) {
        refresh();
        return;
      }
      if (status.has_value()) {
        kLog.debug("status {}: branch {} new {} changed {} conflicts {}{}",
                   folder.string(), Private{status->branch}, status->added,
                   status->changed, status->conflicts,
                   status->untracked ? " untracked" : "");
        watch(status->gitDir);
      }
      m_changed(status.has_value() ? &*status : nullptr);
      if (again) {
        soon();
      }
    });
  });
}
