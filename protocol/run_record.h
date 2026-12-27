#pragma once

// How the last run of a process ended. Each run keeps a note in <XDG_STATE_HOME>/andromeda/running and removes it when
// it ends as meant. The next run of the same component finds a note that was left, and writes a report in the crash
// file format (protocol/crash_capture.h, read by `andromeda debug crashes`) with the last log lines of that run:
// "signal: power-off" when the PC restarted or lost power, "signal: killed" when the process was killed or gave up.
// A run that left a crash file of its own, or ended itself in a freeze it reported, gets no second report. All file
// work runs on one short-lived thread.

#include "crash_capture.h"
#include "xdg_dirs.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <pthread.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace andromeda::run_record {

  constexpr std::size_t kLogLines = 200;
  constexpr std::size_t kLogTailBytes = 256 * 1024;
  // Of one component, and in the whole crash directory (a report is at most about 60 KB).
  constexpr std::size_t kKeptReports = 20;
  constexpr std::size_t kKeptFiles = 100;

  // The log file as it was before this run opened it.
  struct LogEnd {
    std::string path;
    ino_t inode = 0;
    std::uint64_t size = 0;
  };

  // `name` as passed to initLogFile(); call it before that, so the end is the previous run's.
  inline LogEnd logEnd(std::string_view name) {
    LogEnd end;
    if (const std::string cache = xdg::cacheHome(); !cache.empty()) {
      end.path = cache + "/andromeda/" + std::string(name);
      struct stat st{};
      if (::stat(end.path.c_str(), &st) == 0) {
        end.inode = st.st_ino;
        end.size = static_cast<std::uint64_t>(st.st_size);
      }
    }
    return end;
  }

  namespace detail {

    namespace fs = std::filesystem;

    inline std::string readFile(const fs::path& path) {
      std::ifstream in(path, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    inline std::string bootId() {
      std::string id = readFile("/proc/sys/kernel/random/boot_id");
      std::erase_if(id, [](char c) { return c == '-' || c == '\n'; });
      return id;
    }

    // Field 22 of /proc/<pid>/stat, the start in ticks after boot: a pid alone may name a later process.
    inline std::string startTicks(const std::string& pid) {
      const std::string stat = readFile("/proc/" + pid + "/stat");
      std::size_t at = stat.rfind(')');
      for (int field = 3; at != std::string::npos && field <= 22; ++field) {
        at = stat.find(' ', at + 1);
      }
      return at == std::string::npos ? std::string() : stat.substr(at + 1, stat.find(' ', at + 1) - at - 1);
    }

    // The log file's own time format (protocol/log.cpp), so lines compare as text.
    inline std::string logTime(std::time_t time) {
      std::tm tm{};
      localtime_r(&time, &tm);
      char text[32];
      const std::size_t n = std::strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &tm);
      return std::string(text, n);
    }

    inline std::optional<std::time_t> parseLogTime(std::string_view line) {
      std::tm tm{};
      if (std::sscanf(
              std::string(line.substr(0, 19)).c_str(), "%4d-%2d-%2d %2d:%2d:%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
              &tm.tm_hour, &tm.tm_min, &tm.tm_sec
          )
          != 6) {
        return std::nullopt;
      }
      tm.tm_year -= 1900;
      tm.tm_mon -= 1;
      tm.tm_isdst = -1;
      return std::mktime(&tm);
    }

    inline std::string utc(std::time_t time, const char* format) {
      std::tm tm{};
      gmtime_r(&time, &tm);
      char text[32];
      const std::size_t n = std::strftime(text, sizeof text, format, &tm);
      return std::string(text, n);
    }

    inline void syncPath(const fs::path& path) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd >= 0) {
        (void)::fsync(fd);
        ::close(fd);
      }
    }

    // On disk when it returns, its name in the directory included.
    inline bool writeDurable(const fs::path& path, std::string_view text) {
      const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (fd < 0) {
        return false;
      }
      while (!text.empty()) {
        const ssize_t n = ::write(fd, text.data(), text.size());
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          break;
        }
        text.remove_prefix(static_cast<std::size_t>(n));
      }
      (void)::fsync(fd);
      ::close(fd);
      syncPath(path.parent_path());
      return text.empty();
    }

    inline std::map<std::string, std::string> parseNote(const std::string& text) {
      std::map<std::string, std::string> fields;
      for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        const std::string line = text.substr(start, end - start);
        if (const std::size_t colon = line.find(": "); colon != std::string::npos) {
          fields[line.substr(0, colon)] = line.substr(colon + 2);
        }
        start = end + 1;
      }
      return fields;
    }

    // The last bytes of the file, up to `size`.
    inline std::string tail(const std::string& path, std::uint64_t size) {
      std::ifstream in(path, std::ios::binary);
      const std::uint64_t from = size > kLogTailBytes ? size - kLogTailBytes : 0;
      std::string text(static_cast<std::size_t>(size - from), '\0');
      in.seekg(static_cast<std::streamoff>(from));
      in.read(text.data(), static_cast<std::streamsize>(text.size()));
      text.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));
      return text;
    }

    // The last lines written from `from` (log time) to where the log ended before this run.
    inline std::vector<std::string> lastLines(const LogEnd& end, std::string_view from) {
      struct stat st{};
      const std::string backup = end.path + ".1";
      std::string text;
      if (::stat(end.path.c_str(), &st) == 0 && st.st_ino == end.inode) {
        // A run shorter than the last rotation continues in the backup.
        if (end.size < kLogTailBytes && ::stat(backup.c_str(), &st) == 0) {
          text = tail(backup, static_cast<std::uint64_t>(st.st_size));
        }
        text += tail(end.path, end.size);
      } else if (::stat(backup.c_str(), &st) == 0 && st.st_ino == end.inode) {
        text = tail(backup, end.size);
      }
      std::vector<std::string> lines;
      for (std::size_t start = 0; start < text.size();) {
        const std::size_t stop = std::min(text.find('\n', start), text.size());
        const std::string_view line = std::string_view(text).substr(start, stop - start);
        start = stop + 1;
        // A line cut at the start of the tail, or a second line of one message, has no time of its own.
        const bool timed = line.size() > 19 && line[4] == '-' && line[10] == ' ' && line[13] == ':';
        if (timed ? line.substr(0, 19) >= from : !lines.empty()) {
          lines.emplace_back(line);
        }
      }
      if (lines.size() > kLogLines) {
        lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(kLogLines));
      }
      return lines;
    }

    // Crash directory files are "<component>-<UTC time>-<pid>[-freeze].txt"; "andromeda" must not match
    // "andromeda-shell".
    inline bool ofComponent(const std::string& name, const std::string& component) {
      return name.size() > component.size() + 1
          && name.starts_with(component + "-")
          && name.ends_with(".txt")
          && name[component.size() + 1] >= '0'
          && name[component.size() + 1] <= '9';
    }

    struct Work {
      std::string component;
      std::string version;
      fs::path crashes;
      fs::path note;
      LogEnd log;

      void run() const {
        std::error_code ec;
        fs::create_directories(note.parent_path(), ec);
        const std::string pid = std::to_string(::getpid());
        const std::time_t now = std::time(nullptr);
        writeDurable(
            note,
            std::format(
                "component: {}\nversion: {}\npid: {}\nstart_ticks: {}\nboot: {}\nstarted: {}\nlog_from: {}\n",
                component, version, pid, startTicks(pid), bootId(), now, logTime(now)
            )
        );
        // The crash handler does not wait for the disk, so that the restart is quick: this run does it.
        for (const auto& entry : fs::directory_iterator(crashes, ec)) {
          struct stat st{};
          if (::stat(entry.path().c_str(), &st) == 0 && now - st.st_mtime < 600) {
            syncPath(entry.path());
          }
        }
        syncPath(crashes);
        std::vector<fs::path> notes;
        for (const auto& entry : fs::directory_iterator(note.parent_path(), ec)) {
          if (entry.path() != note && ofComponent(entry.path().filename().string(), component)) {
            notes.push_back(entry.path());
          }
        }
        for (const auto& left : notes) {
          report(left);
        }
        prune();
      }

      void report(const fs::path& left) const {
        const auto fields = parseNote(readFile(left));
        const auto field = [&fields](const char* key) {
          const auto it = fields.find(key);
          return it != fields.end() ? it->second : std::string();
        };
        const bool sameBoot = field("boot") == bootId();
        if (sameBoot && !field("start_ticks").empty() && startTicks(field("pid")) == field("start_ticks")) {
          return; // Still running: another session of this user.
        }
        // One of two runs that start together takes it.
        const fs::path taken = left.string() + ".taken";
        std::error_code ec;
        fs::rename(left, taken, ec);
        if (ec) {
          return;
        }
        const std::time_t started = std::strtoll(field("started").c_str(), nullptr, 10);
        std::string freeze;
        bool crashed = false;
        for (const auto& entry : fs::directory_iterator(crashes, ec)) {
          const std::string name = entry.path().filename().string();
          struct stat st{};
          if (::stat(entry.path().c_str(), &st) != 0 || st.st_mtime < started) {
            continue;
          }
          if (ofComponent(name, component) && name.ends_with("-" + field("pid") + ".txt")) {
            crashed = true;
          } else if (name.ends_with("-" + field("pid") + "-freeze.txt")) {
            freeze = std::max(freeze, entry.path().string());
          }
        }
        // It ended itself in that freeze: the freeze report tells it all.
        crashed = crashed || readFile(freeze).contains(std::format("\n{}", crash::kFrozenEnd));
        if (!crashed && !field("pid").empty()) {
          const std::vector<std::string> lines = lastLines(log, field("log_from"));
          std::time_t end = started;
          for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            if (const auto time = parseLogTime(*it)) {
              end = *time;
              break;
            }
          }
          std::string text = std::format(
              "component: {}\nversion: {}\npid: {}\nsignal: {}\ntime: {}\nmessage: {}{}\nlog:\n", component,
              field("version"), field("pid"), sameBoot ? "killed" : "power-off", utc(end, "%Y-%m-%dT%H:%M:%SZ"),
              sameBoot ? "it was killed, or gave up with an error" : "the PC restarted or lost power while it ran",
              freeze.empty() ? "" : "; it had frozen before: " + freeze
          );
          for (const auto& line : lines) {
            text += line + "\n";
          }
          const fs::path path =
              crashes / std::format("{}-{}-{}.txt", component, utc(end, "%Y%m%dT%H%M%SZ"), field("pid"));
          if (writeDurable(path, text)) {
            const std::string line =
                std::format("{}: the last run did not end cleanly, report: {}\n", component, path.string());
            (void)!::write(STDERR_FILENO, line.data(), line.size());
          }
        }
        fs::remove(taken, ec);
      }

      void prune() const {
        prune([this](const std::string& name) { return ofComponent(name, component); }, kKeptReports);
        prune([](const std::string& name) { return name.ends_with(".txt"); }, kKeptFiles);
      }

      // The newest `keep` of the files that match stay.
      void prune(const auto& matches, std::size_t keep) const {
        std::error_code ec;
        std::vector<std::pair<fs::file_time_type, fs::path>> files;
        for (const auto& entry : fs::directory_iterator(crashes, ec)) {
          if (matches(entry.path().filename().string())) {
            files.emplace_back(entry.last_write_time(ec), entry.path());
          }
        }
        std::ranges::sort(files);
        for (std::size_t i = 0; i + keep < files.size(); ++i) {
          fs::remove(files[i].second, ec);
        }
      }
    };

  } // namespace detail

  class RunRecord {
  public:
    // `log`: logEnd() of this process's log, taken before it was opened.
    RunRecord(std::string component, std::string version, LogEnd log) {
      const std::string crashes = crash::crashDirectory();
      if (crashes.empty()) {
        return;
      }
      detail::Work work{
          .component = std::move(component),
          .version = std::move(version),
          .crashes = crashes,
          .note = {},
          .log = std::move(log)
      };
      work.note = std::filesystem::path(crashes).parent_path()
          / "running"
          / std::format("{}-{}.txt", work.component, ::getpid());
      m_note = work.note;
      sigset_t all;
      sigset_t previous;
      sigfillset(&all);
      pthread_sigmask(SIG_BLOCK, &all, &previous);
      m_thread = std::thread([work = std::move(work)] {
        pthread_setname_np(pthread_self(), "andro-runrecord");
        crash::installThreadStack();
        work.run();
      });
      pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    }

    ~RunRecord() {
      if (m_thread.joinable()) {
        m_thread.join();
      }
    }

    RunRecord(const RunRecord&) = delete;
    RunRecord& operator=(const RunRecord&) = delete;

    // The process ends as meant (log out, a restart): the next run has nothing to report.
    void endedCleanly() {
      if (m_thread.joinable()) {
        m_thread.join();
      }
      std::error_code ec;
      std::filesystem::remove(m_note, ec);
    }

  private:
    std::filesystem::path m_note;
    std::thread m_thread;
  };

} // namespace andromeda::run_record
