#pragma once

// Main-loop stall watch shared by the compositor and the shell. A thread blocks on a one-shot timerfd that the main
// loop arms when work starts and disarms when it ends, so it wakes only for a slow pass: no idle cost. It samples the
// main thread's kernel state every 200 ms. With developer diagnostics on, a pass that runs 250 ms or more also writes
// <XDG_STATE_HOME>/andromeda/stalls/<component>-<UTC>-<pid>.txt: the samples, the main thread's user stack, the kernel
// stacks of every GPU/DRM task (System1 Diagnostics.KernelStacks) when the wait is in a GPU path, and the last log
// lines. All capture and file work runs on the watch thread, never on the stalled one.
// In every build a pass that runs 3 s or more is a freeze: its report goes to the crash directory while the pass still
// runs, and to the disk at once, because a freeze often ends with the power button and never with the pass.
// endFrozen() goes one step further: a process that is found hung ends, so that its service starts it again.

#include "crash_capture.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <semaphore.h>
#include <string>
#include <cstdio>
#include <string_view>
#include <sys/timerfd.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace andromeda::stall {

  inline std::uint64_t monotonicNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<std::uint64_t>(now.tv_nsec);
  }

  namespace detail {

    constexpr int kMaxFrames = 64;
    inline void* gFrames[kMaxFrames];
    inline std::atomic<int> gFrameCount{0};
    inline sem_t gStackDone;
    // The tid whose stack the open capture wants, or 0; a handler claims it once, so a signal late from a timed-out capture writes nothing.
    inline std::atomic<pid_t> gArmedTid{0};
    // Every Watch shares the stack signal, its handler and gFrames: one installs them, one captures at a time.
    inline std::once_flag gHandlerOnce;
    inline std::mutex gCaptureLock;
    // The thread whose freeze is reported and has not ended, 0 when none.
    inline std::atomic<pid_t> gFrozenTid{0};

    inline int stackSignal() { return SIGRTMIN + 5; }

    inline void onStackSignal(int /*sig*/) {
      const int savedErrno = errno;
      pid_t armed = ::gettid();
      if (!gArmedTid.compare_exchange_strong(armed, 0)) {
        errno = savedErrno;
        return;
      }
      gFrameCount.store(::backtrace(gFrames, kMaxFrames), std::memory_order_release);
      ::sem_post(&gStackDone);
      errno = savedErrno;
    }

    inline std::string readSmallFile(const std::string& path) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return {};
      }
      char buf[512];
      const ssize_t n = ::read(fd, buf, sizeof(buf));
      ::close(fd);
      std::string text(buf, n > 0 ? static_cast<std::size_t>(n) : 0);
      while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) {
        text.pop_back();
      }
      return text;
    }

    inline bool isGpuWait(std::string_view wchan) {
      for (const std::string_view key : {"drm", "xe_", "i915", "ttm", "dma_fence", "dma_resv", "ww_mutex"}) {
        if (wchan.find(key) != std::string_view::npos) {
          return true;
        }
      }
      return false;
    }

    inline std::string kernelStacks() {
      sd_bus* bus = nullptr;
      if (sd_bus_open_system(&bus) < 0) {
        return "unavailable: no system bus\n";
      }
      sd_bus_set_method_call_timeout(bus, 2'000'000);
      sd_bus_error error = SD_BUS_ERROR_NULL;
      sd_bus_message* reply = nullptr;
      std::string out;
      if (sd_bus_call_method(bus, "org.andromeda.System1", "/org/andromeda/System1/Diagnostics",
                             "org.andromeda.System1.Diagnostics", "KernelStacks", &error, &reply, "u",
                             static_cast<std::uint32_t>(::getpid()))
          < 0) {
        out = std::format("unavailable: {}\n", error.message != nullptr ? error.message : "call failed");
      } else if (const char* text = nullptr; sd_bus_message_read(reply, "s", &text) >= 0 && text != nullptr) {
        out = text;
      }
      sd_bus_error_free(&error);
      sd_bus_message_unref(reply);
      sd_bus_flush_close_unref(bus);
      return out;
    }

    inline std::string recentLog() {
      using namespace crash::detail;
      std::string out;
      const std::uint64_t next = gNext.load(std::memory_order_acquire);
      for (std::uint64_t index = next > crash::kRingLines ? next - crash::kRingLines : 0; index < next; ++index) {
        const Slot& slot = gRing[index % crash::kRingLines];
        if (slot.seq.load(std::memory_order_acquire) != index + 1) {
          continue;
        }
        const std::string line(slot.text, slot.length < crash::kLineBytes ? slot.length : crash::kLineBytes);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.seq.load(std::memory_order_relaxed) == index + 1) {
          out += line;
          out += '\n';
        }
      }
      return out;
    }

  } // namespace detail

  // <state>/andromeda/stalls next to the crash directory; empty when none is writable.
  inline std::string stallDirectory() {
    const std::string crashes = crash::crashDirectory();
    if (crashes.empty()) {
      return {};
    }
    const std::string dir = std::filesystem::path(crashes).parent_path() / "stalls";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return ec ? std::string() : dir;
  }

  // When arm() sets the timer.
  enum class Timing {
    Sampled, // Each time, for the 200 ms samples: a system call at both ends of a pass.
    Lazy,    // Only when no timer runs, for the freeze limit alone: the watch thread wakes at most once per limit while
             // passes run, and never while the loop sleeps.
    Pinged,  // arm() alone, as a sign of life that moves the freeze limit on; a healthy loop never wakes the thread.
  };

  class Watch {
  public:
    static constexpr std::uint64_t kFreezeNs = 3'000'000'000;
    static constexpr int kFreezesPerHour = 6;
    static constexpr std::uint64_t kPeriodNs = 200'000'000;
    static constexpr int kMaxSamples = 10;
    static constexpr std::uint64_t kReportNs = 250'000'000;
    static constexpr int kReportsPerHour = 6;
    static constexpr std::size_t kKeptReports = 50;

    // Construct on the thread to watch.
    explicit Watch(std::string component, Timing timing = Timing::Sampled, std::uint64_t freezeNs = kFreezeNs)
        : m_component(std::move(component)), m_tid(::gettid()), m_task(std::format("/proc/self/task/{}/", m_tid)),
          m_timer(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC)), m_freezeNs(freezeNs), m_timing(timing) {
      if (m_timer < 0) {
        return;
      }
      installStackHandler();
      sigset_t all;
      sigset_t previous;
      sigfillset(&all);
      pthread_sigmask(SIG_BLOCK, &all, &previous);
      m_thread = std::thread([this] { loop(); });
      pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    }

    ~Watch() {
      if (m_thread.joinable()) {
        m_stop.store(true);
        // An absolute deadline in the past fires at once.
        setTimer(1);
        m_thread.join();
      }
      if (m_timer >= 0) {
        close(m_timer);
      }
    }

    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;

    // Developer diagnostics: reports with stacks. Any thread.
    void setDeveloper(bool on) {
      m_developer.store(on);
    }

    // Ends the process with `exitCode` in a freeze that will not end by itself. `hung` is asked on the watch thread about
    // once a second, first when the report is on disk, with the start of the pass; true ends the process at once: with
    // its main thread stuck, no destructor may run. Before the first arm().
    void endFrozen(int exitCode, std::function<bool(std::uint64_t startNs)> hung) {
      m_endCode = exitCode;
      m_hung = std::move(hung);
    }

    void setTiming(Timing timing) { m_timing.store(timing); }

    [[nodiscard]] bool developer() const { return m_developer.load(std::memory_order_relaxed); }

    void arm(std::uint64_t startNs) {
      m_startNs.store(startNs);
      switch (m_timing.load(std::memory_order_relaxed)) {
      case Timing::Sampled:
        setTimer(startNs + kPeriodNs);
        break;
      case Timing::Lazy:
        if (!m_timerRuns.exchange(true)) {
          setTimer(startNs + m_freezeNs);
        }
        break;
      case Timing::Pinged:
        setTimer(startNs + m_freezeNs);
        break;
      }
    }

    void disarm() {
      const std::uint64_t start = m_startNs.exchange(0);
      const std::uint64_t end = monotonicNs();
      m_endNs.store(end);
      m_endedStartNs.store(start);
      if (start != 0 && m_freezeStartNs.load() == start) {
        m_freezeEndNs.store(end);
      }
      // Wake the watch thread to finish a report only after a pass it captured.
      if (start != 0 && (m_reportStartNs.load() == start || m_freezeStartNs.load() != 0)) {
        setTimer(1);
      } else if (m_timing.load(std::memory_order_relaxed) != Timing::Lazy) {
        setTimer(0);
      }
    }

    // The samples taken during the pass that started at `startNs`.
    std::string take(std::uint64_t startNs) {
      const std::lock_guard lock(m_mutex);
      std::string samples = m_samplesStartNs == startNs ? m_samples : std::string();
      return samples;
    }

  private:
    // The signal that takes the stalled thread's stack. Before the first capture, on a thread that may allocate.
    static void installStackHandler() {
      std::call_once(detail::gHandlerOnce, [] {
        sem_init(&detail::gStackDone, 0, 0);
        // backtrace() loads libgcc_s on its first call, which allocates: never let that first call be the handler's.
        void* warm[2];
        (void)::backtrace(warm, 2);
        struct sigaction action{};
        action.sa_handler = &detail::onStackSignal;
        action.sa_flags = SA_RESTART;
        sigemptyset(&action.sa_mask);
        sigaction(detail::stackSignal(), &action, nullptr);
      });
    }

    struct Pending {
      std::string userStack;
      std::string kernelStacks;
    };

    void setTimer(std::uint64_t deadlineNs) {
      if (m_timer < 0) {
        return;
      }
      m_deadlineNs.store(deadlineNs);
      itimerspec spec{};
      spec.it_value.tv_sec = static_cast<time_t>(deadlineNs / 1'000'000'000);
      spec.it_value.tv_nsec = static_cast<long>(deadlineNs % 1'000'000'000);
      timerfd_settime(m_timer, TFD_TIMER_ABSTIME, &spec, nullptr);
    }

    void loop() {
      pthread_setname_np(pthread_self(), "andromeda-stall");
      for (;;) {
        std::uint64_t expirations = 0;
        if (read(m_timer, &expirations, sizeof(expirations)) < 0 && errno != EINTR) {
          return;
        }
        if (m_stop.load()) {
          return;
        }
        std::uint64_t start = m_startNs.load();
        if (start == 0) {
          finishReport();
          finishFreeze();
          m_timerRuns.store(false);
          // A pass that began before the store above relied on the timer that has just run out.
          start = m_startNs.load();
          if (start == 0 || m_timing.load() != Timing::Lazy || m_timerRuns.exchange(true)) {
            continue;
          }
          setTimer(start + m_freezeNs);
          continue;
        }
        const std::uint64_t now = monotonicNs();
        if (m_freezeStartNs.load() != start) {
          finishFreeze();
        }
        if (m_timing.load() != Timing::Sampled || (m_samplesStartNs == start && m_sampleCount >= kMaxSamples)) {
          watchFreeze(start, now);
          continue;
        }
        // A late re-arm for an earlier pass can replace this pass's deadline: put it back.
        if (now < start + kPeriodNs) {
          setTimer(start + kPeriodNs);
          continue;
        }
        const std::string wchan = detail::readSmallFile(m_task + "wchan");
        const std::string sample = this->sample((now - start) / 1'000'000, wchan);
        int count = 0;
        {
          const std::lock_guard lock(m_mutex);
          if (m_samplesStartNs != start) {
            m_samplesStartNs = start;
            m_sampleCount = 0;
            m_samples.clear();
          }
          m_samples += m_samples.empty() ? sample : ";" + sample;
          count = ++m_sampleCount;
        }
        if (count == 1 && developer()) {
          capture(start, wchan);
        }
        if (m_startNs.load() == start) {
          setTimer(start + (count < kMaxSamples ? kPeriodNs * static_cast<std::uint64_t>(count + 1) : m_freezeNs));
        }
      }
    }

    // A pass past its samples: reports it once it is m_freezeNs old.
    void watchFreeze(std::uint64_t start, std::uint64_t now) {
      if (m_freezeStartNs.load() == start) {
        endIfHung(start);
        return;
      }
      // This thread woke late too, so the whole process was stopped (a sleep, a frozen session, a debugger) or starved:
      // the pass gets a full limit from here.
      if (const std::uint64_t deadline = m_deadlineNs.load(); deadline > 1 && now > deadline + kLateNs) {
        m_notBeforeNs = now + m_freezeNs;
      }
      const std::uint64_t due = std::max(start + m_freezeNs, m_notBeforeNs);
      if (now < due) {
        setTimer(due);
        return;
      }
      m_freezeStartNs.store(start);
      // Two watches of one thread (the compositor's frames and its loop) report one freeze once.
      if (detail::gFrozenTid.load() != m_tid && allowFreeze(now)) {
        detail::gFrozenTid.store(m_tid);
        writeFreeze(start, now);
        // finishFreeze() frees the thread only for a report that was written.
        if (m_freezePath.empty()) {
          detail::gFrozenTid.store(0);
        }
      }
      endIfHung(start);
      // The pass may have ended before disarm() could see the freeze.
      if (m_startNs.load() != start) {
        setTimer(1);
      }
    }

    void endIfHung(std::uint64_t start) {
      if (!m_hung) {
        return;
      }
      const bool hung = m_hung(start);
      if (m_startNs.load() != start) {
        return;
      }
      if (!hung) {
        setTimer(monotonicNs() + kLookNs);
        return;
      }
      const std::string end =
          std::format("{}{} ms, for a new start\n", crash::kFrozenEnd, (monotonicNs() - start) / 1'000'000);
      const int fd =
          m_freezePath.empty() ? -1 : ::open(m_freezePath.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
      if (fd >= 0) {
        writeAll(fd, end);
        ::close(fd);
      }
      writeAll(STDERR_FILENO, std::format("{}: {}", m_component, end));
      ::_exit(m_endCode);
    }

    bool allowFreeze(std::uint64_t nowNs) {
      constexpr std::uint64_t kHourNs = 3600ULL * 1'000'000'000;
      if (nowNs - m_freezeHourNs >= kHourNs) {
        m_freezeHourNs = nowNs;
        m_freezesThisHour = 0;
      }
      return m_freezesThisHour++ < kFreezesPerHour;
    }

    // In the crash file format, so `andromeda debug crashes` lists it.
    void writeFreeze(std::uint64_t start, std::uint64_t now) {
      const std::string dir = m_component.empty() ? std::string() : crash::crashDirectory();
      if (dir.empty()) {
        return;
      }
      const std::string wchan = detail::readSmallFile(m_task + "wchan");
      const std::string at = sample((now - start) / 1'000'000, wchan);
      const std::string stack = takeStack();
      const std::time_t wall = std::time(nullptr);
      std::tm utc{};
      gmtime_r(&wall, &utc);
      char name[32];
      char time[32];
      std::strftime(name, sizeof(name), "%Y%m%dT%H%M%SZ", &utc);
      std::strftime(time, sizeof(time), "%Y-%m-%dT%H:%M:%SZ", &utc);
      const std::string path = std::format("{}/{}-{}-{}-freeze.txt", dir, m_component, name, ::getpid());
      const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (fd < 0) {
        return;
      }
      m_freezePath = path;
      writeAll(fd, std::format("component: {}\nversion: {}\npid: {}\nsignal: freeze\ntime: {}\nmessage: no answer for "
                               "{} ms: {}\nbacktrace:\n{}log:\n{}",
                               m_component, crash::detail::gVersion, ::getpid(), time, (now - start) / 1'000'000, at,
                               stack, detail::recentLog()));
      (void)::fsync(fd);
      const std::string line = std::format("{}: frozen, report: {}\n", m_component, path);
      (void)!::write(STDERR_FILENO, line.data(), line.size());
      crash::record('E', "stall", std::format("frozen for {} ms: {}", (now - start) / 1'000'000, at));
      // On disk already: the system service may be what hangs.
      if (wchan.empty() || at.contains("state=D") || detail::isGpuWait(wchan)) {
        writeAll(fd, "kernel_stacks:\n" + detail::kernelStacks());
        (void)::fsync(fd);
      }
      ::close(fd);
      if (const int dirFd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC); dirFd >= 0) {
        (void)::fsync(dirFd);
        ::close(dirFd);
      }
    }

    void finishFreeze() {
      const std::uint64_t start = m_freezeStartNs.exchange(0);
      const std::string path = std::exchange(m_freezePath, {});
      if (start == 0 || path.empty()) {
        return;
      }
      pid_t frozen = m_tid;
      detail::gFrozenTid.compare_exchange_strong(frozen, 0);
      // Unset when the loop pinged again: a ping tells no end.
      const std::uint64_t end = std::max(m_freezeEndNs.exchange(0), start);
      const std::string ended = end > start ? std::format("it went on after {} ms\n", (end - start) / 1'000'000)
                                            : std::string("it went on\n");
      if (const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC); fd >= 0) {
        writeAll(fd, ended);
        ::close(fd);
      }
      crash::record('W', "stall", ended);
    }

    static void writeAll(int fd, std::string_view text) {
      while (!text.empty()) {
        const ssize_t n = ::write(fd, text.data(), text.size());
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return;
        }
        text.remove_prefix(static_cast<std::size_t>(n));
      }
    }

    void capture(std::uint64_t start, const std::string& wchan) {
      m_pending = std::make_unique<Pending>();
      m_pending->userStack = takeStack();
      if (detail::isGpuWait(wchan)) {
        m_pending->kernelStacks = detail::kernelStacks();
      }
      m_reportStartNs.store(start);
      // The pass may have ended during the capture, before disarm() could see the report start.
      if (m_startNs.load() != start) {
        finishReport();
      }
    }

    // The watched thread's stack, one "#n address module+offset name" line per frame, then the build IDs of its modules.
    std::string takeStack() const {
      const std::lock_guard captureLock(detail::gCaptureLock);
      while (sem_trywait(&detail::gStackDone) == 0) {
      }
      detail::gFrameCount.store(0);
      detail::gArmedTid.store(m_tid);
      if (::tgkill(::getpid(), m_tid, detail::stackSignal()) == 0) {
        timespec deadline{};
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 100'000'000;
        deadline.tv_sec += deadline.tv_nsec / 1'000'000'000;
        deadline.tv_nsec %= 1'000'000'000;
        bool taken = sem_timedwait(&detail::gStackDone, &deadline) == 0;
        pid_t armed = m_tid;
        if (!taken && !detail::gArmedTid.compare_exchange_strong(armed, 0)) {
          // The handler claimed the capture and runs only backtrace(): its post is near.
          while (sem_wait(&detail::gStackDone) != 0) {
          }
          taken = true;
        }
        return taken ? symbolize() : "unavailable: the thread did not take the signal within 100 ms\n";
      }
      detail::gArmedTid.store(0);
      return "unavailable: the thread cannot be signalled\n";
    }

    static std::string symbolize() {
      const int count = detail::gFrameCount.load(std::memory_order_acquire);
      crash::detail::resolveModules(detail::gFrames, count);
      char** names = ::backtrace_symbols(detail::gFrames, count);
      std::string out;
      // Frame 0 and 1 are this handler and the kernel's signal frame.
      for (int i = 2; i < count; ++i) {
        // backtrace_symbols gives "module(name+0x1f) [addr]"; keep the name, if any.
        std::string_view name = names != nullptr ? std::string_view(names[i]) : std::string_view();
        const std::size_t open = name.find('(');
        name = open == std::string_view::npos ? std::string_view() : name.substr(open + 1);
        name = name.substr(0, name.find_first_of("+)"));
        out += std::format(
            "#{} {:#x} {}+{:#x}{}{}\n", i - 2, reinterpret_cast<std::uintptr_t>(detail::gFrames[i]),
            crash::detail::gModules[i][0] != '\0' ? crash::detail::gModules[i] : "?", crash::detail::gOffsets[i],
            name.empty() ? "" : " ", name
        );
      }
      free(names);
      struct Text {
        std::string& to;
        void str(const char* text) { to += text; }
        void put(const char* text, std::size_t length) { to.append(text, length); }
      } text{out};
      text.str("modules:\n");
      crash::detail::putBuildIds(text, count);
      return out;
    }

    void finishReport() {
      const std::uint64_t start = m_reportStartNs.exchange(0);
      std::unique_ptr<Pending> pending = std::move(m_pending);
      if (start == 0 || pending == nullptr) {
        return;
      }
      if (m_endedStartNs.load() != start) {
        return;
      }
      const std::uint64_t end = m_endNs.load();
      if (end < start + kReportNs || !allowReport(end)) {
        return;
      }
      const std::string dir = stallDirectory();
      if (dir.empty()) {
        return;
      }
      const std::time_t wall = std::time(nullptr);
      std::tm utc{};
      gmtime_r(&wall, &utc);
      char stamp[32];
      std::strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &utc);
      const std::string path = std::format("{}/{}-{}-{}.txt", dir, m_component, stamp, ::getpid());
      const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (fd < 0) {
        return;
      }
      const std::string report = std::format(
          "component: {}\npid: {}\nduration_ms: {}\nsamples: {}\nuser_stack: (addr2line -Cfie <module> <offset>)\n{}kernel_stacks:\n{}log:\n{}",
          m_component, ::getpid(), (end - start) / 1'000'000, take(start), pending->userStack,
          pending->kernelStacks.empty() ? std::string("not a GPU wait\n") : pending->kernelStacks, detail::recentLog()
      );
      for (std::size_t done = 0; done < report.size();) {
        const ssize_t n = ::write(fd, report.data() + done, report.size() - done);
        if (n <= 0) {
          break;
        }
        done += static_cast<std::size_t>(n);
      }
      ::close(fd);
      const std::string line = std::format("{}: stall {} ms, report: {}\n", m_component, (end - start) / 1'000'000, path);
      (void)!::write(STDERR_FILENO, line.data(), line.size());
      prune(dir);
    }

    bool allowReport(std::uint64_t nowNs) {
      constexpr std::uint64_t kHourNs = 3600ULL * 1'000'000'000;
      if (nowNs - m_hourStartNs >= kHourNs) {
        m_hourStartNs = nowNs;
        m_reportsThisHour = 0;
      }
      return m_reportsThisHour++ < kReportsPerHour;
    }

    static void prune(const std::string& dir) {
      std::error_code ec;
      std::vector<std::filesystem::path> files;
      for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        files.push_back(entry.path());
      }
      if (files.size() <= kKeptReports) {
        return;
      }
      std::ranges::sort(files, [](const auto& a, const auto& b) {
        std::error_code e;
        return std::filesystem::last_write_time(a, e) < std::filesystem::last_write_time(b, e);
      });
      for (std::size_t i = 0; i + kKeptReports < files.size(); ++i) {
        std::filesystem::remove(files[i], ec);
      }
    }

    std::string sample(std::uint64_t atMs, const std::string& wchan) const {
      const std::string stat = detail::readSmallFile(m_task + "stat");
      const std::size_t paren = stat.rfind(')');
      const char state = paren != std::string::npos && paren + 2 < stat.size() ? stat[paren + 2] : '?';
      const std::string syscall = detail::readSmallFile(m_task + "syscall");
      std::string out = std::format(
          "{}ms:state={},wchan={},syscall={}", atMs, state, wchan.empty() ? "?" : wchan,
          syscall.substr(0, syscall.find(' '))
      );
      // /proc syscall text: "nr arg1 ..." with hex args; for an fd syscall, name the file it blocks on.
      int nr = -1;
      unsigned long long fd = 0;
      if (std::sscanf(syscall.c_str(), "%d %llx", &nr, &fd) == 2 &&
          (nr == 0 || nr == 1 || nr == 17 || nr == 18 || nr == 19 || nr == 20 || nr == 74 || nr == 75 || nr == 77 ||
           nr == 285)) {
        char target[256];
        const ssize_t n = ::readlink(std::format("/proc/self/fd/{}", fd).c_str(), target, sizeof target - 1);
        if (n > 0) {
          out += std::format(",fd={}", std::string_view(target, static_cast<std::size_t>(n)));
        }
      }
      return out;
    }

    const std::string m_component;
    const pid_t m_tid;
    const std::string m_task;
    const int m_timer;
    // A timer wake this much after its deadline means this thread could not run either.
    static constexpr std::uint64_t kLateNs = 500'000'000;
    // Between two looks at a frozen pass.
    static constexpr std::uint64_t kLookNs = 1'000'000'000;
    const std::uint64_t m_freezeNs;
    std::function<bool(std::uint64_t)> m_hung;
    int m_endCode = 1;
    std::atomic<Timing> m_timing;
    std::atomic<bool> m_timerRuns{false};
    std::atomic<std::uint64_t> m_deadlineNs{0};
    // The start of the pass reported as a freeze, 0 when none; the rest of the freeze state is the watch thread's.
    std::atomic<std::uint64_t> m_freezeStartNs{0};
    std::atomic<std::uint64_t> m_freezeEndNs{0};
    std::uint64_t m_notBeforeNs = 0;
    std::uint64_t m_freezeHourNs = 0;
    int m_freezesThisHour = 0;
    std::string m_freezePath;
    std::atomic<bool> m_developer{false};
    std::atomic<std::uint64_t> m_startNs{0};
    // The start of the pass a report is pending for, 0 when none; m_pending is touched only by the watch thread.
    std::atomic<std::uint64_t> m_reportStartNs{0};
    // The end of the last pass and its start, written together by disarm().
    std::atomic<std::uint64_t> m_endNs{0};
    std::atomic<std::uint64_t> m_endedStartNs{0};
    std::unique_ptr<Pending> m_pending;
    std::uint64_t m_hourStartNs = 0;
    int m_reportsThisHour = 0;
    std::atomic<bool> m_stop{false};
    std::mutex m_mutex;
    std::uint64_t m_samplesStartNs = 0;
    int m_sampleCount = 0;
    std::string m_samples;
    std::thread m_thread;
  };

} // namespace andromeda::stall
