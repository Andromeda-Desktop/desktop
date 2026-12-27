#pragma once

// What a main loop that gives no answer is doing, seen from another thread of its process, and whether that is a hang:
// the compositor's hang watch (compositor/src/server/hang_watch.h) and the shell's (shell/src/app/frozen_end.h) judge a
// loop the same way.

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

namespace andromeda {

  // One look at a thread.
  struct LoopSample {
    std::uint64_t atNs = 0;
    char state = '?';               // /proc/<tid>/stat
    std::int64_t syscall = -1;      // the call it sleeps in; -1 = none: it runs, or waits for a page
    std::uint64_t userNs = 0;       // CPU time in its own code
    std::int64_t memoryWaitUs = -1; // memoryWaitUs()
  };

  enum class LoopVerdict : std::uint8_t { Hung, Waiting };

  namespace loop_state_detail {

    // A machine is out of memory when all work on it waited for memory for 1/20 of the time.
    constexpr std::uint64_t kMemoryShare = 20;

    inline std::string readSmallFile(const std::string& path) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return {};
      }
      char text[1024];
      const ssize_t n = ::read(fd, text, sizeof(text));
      ::close(fd);
      return {text, n > 0 ? static_cast<std::size_t>(n) : 0};
    }

    inline std::int64_t parseInt(std::string_view text, std::int64_t fallback) {
      std::int64_t value = fallback;
      std::from_chars(text.data(), text.data() + text.size(), value);
      return value;
    }

  } // namespace loop_state_detail

  // Time so far in which all work on the machine waited for memory (/proc/pressure/memory); -1 = the kernel keeps none.
  [[nodiscard]] inline std::int64_t memoryWaitUs() {
    const std::string pressure = loop_state_detail::readSmallFile("/proc/pressure/memory");
    const std::size_t line = pressure.find("full ");
    const std::size_t total = line != std::string::npos ? pressure.find("total=", line) : std::string::npos;
    return total != std::string::npos ? loop_state_detail::parseInt(std::string_view(pressure).substr(total + 6), -1)
                                      : -1;
  }

  // Whether that time grew enough during `tookNs` to explain a thread that got nowhere.
  [[nodiscard]] inline bool outOfMemory(std::int64_t beforeUs, std::int64_t afterUs, std::uint64_t tookNs) {
    return beforeUs >= 0
        && afterUs > beforeUs
        && static_cast<std::uint64_t>(afterUs - beforeUs) * 1000 * loop_state_detail::kMemoryShare >= tookNs;
  }

  // What a silent loop did between two looks. One that sleeps or spins in its own code is hung. One that the kernel
  // holds (a page, a graphics driver call), that a debugger stopped or that runs in a machine out of memory goes on
  // when the kernel is done. So does one that /proc says nothing about, as far as this can tell.
  [[nodiscard]] inline LoopVerdict judgeLoop(const LoopSample& before, const LoopSample& after) {
    const std::uint64_t took = after.atNs - before.atNs;
    if (outOfMemory(before.memoryWaitUs, after.memoryWaitUs, took)) {
      return LoopVerdict::Waiting;
    }
    // /proc gave no answer: only systemd's own limit can end this silence.
    if (before.state == '?' || after.state == '?' || (after.state == 'S' && after.syscall < 0)) {
      return LoopVerdict::Waiting;
    }
    if (after.state == 'D' || after.state == 't' || after.state == 'T' || after.syscall == SYS_ioctl) {
      return LoopVerdict::Waiting;
    }
    if (after.state == 'R') {
      return (after.userNs - before.userNs) * 2 >= took ? LoopVerdict::Hung : LoopVerdict::Waiting;
    }
    return LoopVerdict::Hung;
  }

  // A look at the thread whose directory in /proc is `task` ("/proc/self/task/<tid>/").
  [[nodiscard]] inline LoopSample lookAtLoop(const std::string& task) {
    using loop_state_detail::parseInt;
    using loop_state_detail::readSmallFile;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    LoopSample sample{
        .atNs = static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<std::uint64_t>(now.tv_nsec)
    };
    const std::string stat = readSmallFile(task + "stat");
    if (const std::size_t name = stat.rfind(')'); name != std::string::npos && name + 2 < stat.size()) {
      sample.state = stat[name + 2];
      // Field 14, utime, in clock ticks; the state is field 3.
      std::size_t pos = name + 2;
      for (int field = 3; field < 14 && pos != std::string::npos; ++field) {
        pos = stat.find(' ', pos + 1);
      }
      if (pos != std::string::npos) {
        const std::int64_t ticks = parseInt(std::string_view(stat).substr(pos + 1), 0);
        sample.userNs =
            static_cast<std::uint64_t>(ticks) * 1'000'000'000 / static_cast<std::uint64_t>(sysconf(_SC_CLK_TCK));
      }
    }
    sample.syscall = parseInt(readSmallFile(task + "syscall"), -1);
    sample.memoryWaitUs = memoryWaitUs();
    return sample;
  }

  // True only for the process systemd started directly. Descendants inherit SYSTEMD_EXEC_PID, so comparing it with the
  // current pid prevents nested or manually launched processes from acting for a host Andromeda session.
  [[nodiscard]] inline bool isDirectSystemdService(pid_t currentPid, const char* systemdExecPid) {
    if (currentPid <= 0 || systemdExecPid == nullptr || systemdExecPid[0] == '\0') {
      return false;
    }
    pid_t parsed = 0;
    const std::string_view value(systemdExecPid);
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    return error == std::errc{} && end == value.data() + value.size() && parsed == currentPid;
  }

} // namespace andromeda
