#include "server/hang_watch.h"

#include "core/log.h"
#include "core/process.h"

#include <cerrno>
#include <charconv>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <format>
#include <pthread.h>
#include <string_view>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("hang");

    // A machine is out of memory when all work on it waited for memory for 1/20 of the time.
    constexpr std::uint64_t kMemoryShare = 20;

    std::uint64_t monotonicNs() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<std::uint64_t>(now.tv_nsec);
    }

    std::string readSmallFile(const std::string& path) {
      const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return {};
      }
      char text[1024];
      const ssize_t n = read(fd, text, sizeof(text));
      close(fd);
      return {text, n > 0 ? static_cast<std::size_t>(n) : 0};
    }

    std::int64_t parseInt(std::string_view text, std::int64_t fallback) {
      std::int64_t value = fallback;
      std::from_chars(text.data(), text.data() + text.size(), value);
      return value;
    }

  } // namespace

  std::int64_t memoryWaitUs() {
    const std::string pressure = readSmallFile("/proc/pressure/memory");
    const std::size_t line = pressure.find("full ");
    const std::size_t total = line != std::string::npos ? pressure.find("total=", line) : std::string::npos;
    return total != std::string::npos ? parseInt(std::string_view(pressure).substr(total + 6), -1) : -1;
  }

  bool outOfMemory(std::int64_t beforeUs, std::int64_t afterUs, std::uint64_t tookNs) {
    return beforeUs >= 0
        && afterUs > beforeUs
        && static_cast<std::uint64_t>(afterUs - beforeUs) * 1000 * kMemoryShare >= tookNs;
  }

  bool SubmitWatch::look(std::uint64_t sinceNs, std::uint64_t nowNs, std::int64_t memoryWaitUs) {
    const bool same = sinceNs != 0 && sinceNs == m_sinceNs;
    if (!same) {
      // Nobody counted the memory waits before the first look.
      m_busyNs = 0;
    } else if (const std::uint64_t took = nowNs - m_lookedNs; !outOfMemory(m_memoryWaitUs, memoryWaitUs, took)) {
      m_busyNs += took;
    }
    m_sinceNs = sinceNs;
    m_lookedNs = nowNs;
    m_memoryWaitUs = memoryWaitUs;
    return same && (m_busyNs >= kStuckNs || nowNs - sinceNs >= kLongestNs);
  }

  LoopVerdict judgeLoop(const LoopSample& before, const LoopSample& after) {
    const std::uint64_t took = after.atNs - before.atNs;
    if (outOfMemory(before.memoryWaitUs, after.memoryWaitUs, took)) {
      return LoopVerdict::Waiting;
    }
    // /proc gave no answer: only systemd's own limit can end this silence.
    if (before.state == '?' || after.state == '?' || (after.state == 'S' && after.syscall < 0)) {
      return LoopVerdict::Waiting;
    }
    if (after.state == 'D' || after.syscall == SYS_ioctl) {
      return LoopVerdict::Waiting;
    }
    if (after.state == 'R') {
      return (after.userNs - before.userNs) * 2 >= took ? LoopVerdict::Hung : LoopVerdict::Waiting;
    }
    return LoopVerdict::Hung;
  }

  HangWatch::HangWatch(std::string notifySocket)
      : m_notifySocket(std::move(notifySocket)), m_task(std::format("/proc/self/task/{}/", gettid())),
        m_timer(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC)) {
    if (m_timer < 0) {
      return;
    }
    sigset_t all;
    sigset_t previous;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &previous);
    m_thread = std::thread([this] { watch(); });
    pthread_sigmask(SIG_SETMASK, &previous, nullptr);
  }

  HangWatch::~HangWatch() {
    if (m_thread.joinable()) {
      m_stop.store(true);
      wakeAt(1);
      m_thread.join();
    }
    if (m_timer >= 0) {
      close(m_timer);
    }
  }

  void HangWatch::alive() {
    const std::uint64_t now = monotonicNs();
    m_aliveNs.store(now);
    wakeAt(now + kSilentNs);
  }

  void HangWatch::wakeAt(std::uint64_t deadlineNs) const {
    if (m_timer < 0) {
      return;
    }
    itimerspec spec{};
    spec.it_value.tv_sec = static_cast<time_t>(deadlineNs / 1'000'000'000);
    spec.it_value.tv_nsec = static_cast<long>(deadlineNs % 1'000'000'000);
    timerfd_settime(m_timer, TFD_TIMER_ABSTIME, &spec, nullptr);
  }

  LoopSample HangWatch::look() const {
    LoopSample sample{.atNs = monotonicNs()};
    const std::string stat = readSmallFile(m_task + "stat");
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
    sample.syscall = parseInt(readSmallFile(m_task + "syscall"), -1);
    sample.memoryWaitUs = memoryWaitUs();
    return sample;
  }

  void HangWatch::watch() {
    pthread_setname_np(pthread_self(), "andromeda-hang");
    std::uint64_t silentSince = 0;
    LoopSample before;
    int hungLooks = 0;
    bool waitLogged = false;
    for (;;) {
      std::uint64_t expirations = 0;
      if (read(m_timer, &expirations, sizeof(expirations)) < 0 && errno != EINTR) {
        return;
      }
      if (m_stop.load()) {
        return;
      }
      const std::uint64_t alive = m_aliveNs.load();
      // The next look of an earlier silence can replace the deadline alive() set: put it back.
      if (monotonicNs() < alive + kSilentNs) {
        wakeAt(alive + kSilentNs);
        continue;
      }
      if (alive != silentSince) {
        silentSince = alive;
        hungLooks = 0;
        waitLogged = false;
        before = look();
      } else {
        const LoopSample after = look();
        if (judgeLoop(before, after) == LoopVerdict::Waiting) {
          hungLooks = 0;
          if (!std::exchange(waitLogged, true)) {
            kLog.warn(
                "main loop silent for {} ms and waiting for the kernel (state {}, syscall {}); the session stays",
                (after.atNs - alive) / 1'000'000, after.state, after.syscall
            );
          }
        } else if (++hungLooks == kHungLooks) {
          // The loop came back during this look.
          if (m_aliveNs.load() != alive) {
            wakeAt(m_aliveNs.load() + kSilentNs);
            continue;
          }
          kLog.error(
              "main loop hung for {} ms (state {}, syscall {}); systemd restarts the session",
              (after.atNs - alive) / 1'000'000, after.state, after.syscall
          );
          (void)notifyService(m_notifySocket, "WATCHDOG=trigger");
          return;
        }
        before = after;
      }
      wakeAt(before.atNs + kLookNs);
    }
  }

} // namespace andromeda
