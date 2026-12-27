#include "server/hang_watch.h"

#include "core/log.h"
#include "core/process.h"

#include <cerrno>
#include <csignal>
#include <ctime>
#include <format>
#include <pthread.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("hang");

    std::uint64_t monotonicNs() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<std::uint64_t>(now.tv_nsec);
    }

  } // namespace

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
        before = lookAtLoop(m_task);
      } else {
        const LoopSample after = lookAtLoop(m_task);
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
