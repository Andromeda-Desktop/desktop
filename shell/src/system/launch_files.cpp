#include "system/launch_files.h"

#include "config/atomic_file.h"
#include "core/blocking_pool.h"
#include "core/timer_manager.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace launch_files {

  namespace {
    constexpr std::chrono::milliseconds kRest{120};
    constexpr std::chrono::seconds kNoteDelay{10}; // the app has started and mapped its libraries
    constexpr std::chrono::seconds kReadAgain{30}; // the files read a moment ago are still in memory
    constexpr std::size_t kReaders = 4;
    constexpr off_t kChunk = 128 * 1024; // a longer WILLNEED is cut to the device's read-ahead size
    constexpr std::size_t kMaxFiles = 2000;

    struct State {
      Timer rest;
      std::string expected;
      std::string read;
      std::chrono::steady_clock::time_point readAt;
      std::vector<std::unique_ptr<Timer>> notes;
    };

    State& state() {
      static State& shared = *new State; // outlives the timer manager at exit
      return shared;
    }

    std::string slurp(const std::filesystem::path& path) {
      std::ifstream file(path);
      return {std::istreambuf_iterator<char>(file), {}};
    }

    std::filesystem::path listPath(std::string_view appId) {
      if (appId.empty() || appId.starts_with('.') || appId.contains('/')) {
        return {};
      }
      const std::string cache = xdg::cacheHome();
      return cache.empty() ? std::filesystem::path{}
                           : std::filesystem::path(cache) / "andromeda/launch-files" / std::string(appId);
    }

    struct Reading {
      std::vector<std::string> files;
      std::atomic<std::size_t> next{0};
    };

    void readFiles(Reading& reading) {
      const std::vector<std::string>& files = reading.files;
      for (std::size_t i = reading.next++; i < files.size(); i = reading.next++) {
        const int fd = ::open(files[i].c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        if (fd < 0) {
          continue;
        }
        if (struct stat info{}; ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
          for (off_t at = 0; at < info.st_size; at += kChunk) {
            (void)::posix_fadvise(fd, at, kChunk, POSIX_FADV_WILLNEED);
          }
        }
        ::close(fd);
      }
    }

    void read(const std::string& appId) {
      const auto now = std::chrono::steady_clock::now();
      const std::filesystem::path path = listPath(appId);
      if (path.empty() || (state().read == appId && now - state().readAt < kReadAgain)) {
        return;
      }
      state().read = appId;
      state().readAt = now;
      // Not the SharedWorker: WILLNEED waits for a full disk queue, and the launch itself goes through that worker.
      BlockingPool::instance().run([path] {
        const auto reading = std::make_shared<Reading>();
        std::istringstream lines(slurp(path));
        for (std::string line; reading->files.size() < kMaxFiles && std::getline(lines, line);) {
          reading->files.push_back(std::move(line));
        }
        for (std::size_t i = 1; i < std::min(kReaders, reading->files.size()); ++i) {
          BlockingPool::instance().run([reading] { readFiles(*reading); });
        }
        readFiles(*reading);
      });
    }

    void note(const std::string& appId) {
      const std::filesystem::path path = listPath(appId);
      const std::string own = slurp("/proc/self/cgroup");
      const std::string manager = "/user@" + std::to_string(::getuid()) + ".service/";
      const std::size_t start = own.find("::/");
      const std::size_t end = own.find(manager);
      if (path.empty() || start == std::string::npos || end == std::string::npos || end < start + 2) {
        return;
      }
      const std::filesystem::path slice =
          "/sys/fs/cgroup" + own.substr(start + 2, end - start - 2) + manager + "app.slice";
      const char* home = std::getenv("HOME");
      std::set<std::string> files;
      std::error_code error;
      for (const auto& unit : std::filesystem::directory_iterator(slice, error)) {
        if (!isServiceOf(unit.path().filename().string(), appId)) {
          continue;
        }
        std::ifstream pids(unit.path() / "cgroup.procs");
        for (std::string pid; std::getline(pids, pid);) {
          std::ranges::move(startFiles(slurp("/proc/" + pid + "/maps"), home != nullptr ? home : ""),
                            std::inserter(files, files.end()));
        }
      }
      if (files.empty()) {
        return; // it handed over to a running process and ended
      }
      std::string text;
      for (const std::string& file : files) {
        text += file + '\n';
      }
      if (text != slurp(path)) {
        std::filesystem::create_directories(path.parent_path(), error);
        (void)writeTextFileAtomic(path, text, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
      }
    }
  } // namespace

  void expect(const std::string& appId) {
    State& shared = state();
    if (appId == shared.expected) {
      return;
    }
    shared.expected = appId;
    if (appId.empty()) {
      shared.rest.stop();
      return;
    }
    shared.rest.start(kRest, [appId] {
      state().expected.clear();
      read(appId);
    });
  }

  void launched(const std::string& appId) {
    State& shared = state();
    shared.rest.stop();
    shared.expected.clear();
    read(appId);
    std::erase_if(shared.notes, [](const auto& timer) { return !timer->active(); });
    shared.notes.push_back(std::make_unique<Timer>());
    shared.notes.back()->start(kNoteDelay, [appId] { BlockingPool::instance().run([appId] { note(appId); }); });
  }

  std::vector<std::string> startFiles(std::string_view mapsText, std::string_view home) {
    std::set<std::string> files;
    while (!mapsText.empty()) {
      const std::string_view line = mapsText.substr(0, mapsText.find('\n'));
      mapsText.remove_prefix(std::min(mapsText.size(), line.size() + 1));
      // address perms offset dev inode path; only the path can hold a space or a slash.
      const std::size_t path = line.find('/');
      const std::size_t perms = line.find(' ');
      if (path == std::string_view::npos || perms + 4 >= path) {
        continue;
      }
      const std::string_view file = line.substr(path);
      const bool runs = line[perms + 3] == 'x';
      const bool own = !home.empty() && file.starts_with(home) && file.substr(home.size()).starts_with('/');
      const bool passing = file.ends_with(" (deleted)")
          || std::ranges::any_of(std::initializer_list<std::string_view>{"/dev/", "/proc/", "/run/", "/sys/", "/tmp/",
                                                                         "/memfd:", "/SYSV", "/var/"},
                                 [file](std::string_view root) { return file.starts_with(root); });
      if (!passing && (runs || !own)) {
        files.emplace(file);
      }
    }
    return {files.begin(), files.end()};
  }

  bool isServiceOf(std::string_view name, std::string_view appId) {
    if (!name.starts_with("app-") || !name.ends_with(".service")) {
      return false;
    }
    name.remove_prefix(4);
    std::string id;
    while (!name.empty() && name.front() != '@') {
      std::uint8_t byte = 0;
      if (name.starts_with("\\x") && name.size() >= 4
          && std::from_chars(name.data() + 2, name.data() + 4, byte, 16).ptr == name.data() + 4) {
        id += static_cast<char>(byte);
        name.remove_prefix(4);
      } else {
        id += name.front();
        name.remove_prefix(1);
      }
    }
    return !name.empty() && !appId.empty() && id == appId;
  }

} // namespace launch_files
