#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <sys/types.h>
#include <thread>

namespace andromeda {

  // One look at a thread.
  struct LoopSample {
    std::uint64_t atNs = 0;
    char state = '?';               // /proc/<tid>/stat
    std::int64_t syscall = -1;      // the call it sleeps in; -1 = none: it runs, or waits for a page
    std::uint64_t userNs = 0;       // CPU time in its own code
    std::int64_t memoryWaitUs = -1; // memoryWaitUs()
  };

  // Time so far in which all work on the machine waited for memory (/proc/pressure/memory); -1 = the kernel keeps none.
  [[nodiscard]] std::int64_t memoryWaitUs();
  // Whether that time grew enough during `tookNs` to explain a thread that got nowhere.
  [[nodiscard]] bool outOfMemory(std::int64_t beforeUs, std::int64_t afterUs, std::uint64_t tookNs);

  // Tells a GPU submit that will not come back from one that waits for memory. Only the time in which the machine had
  // memory counts, so a shortage delays a restart by its own length. kLongestNs ends the wait in any case, as systemd's
  // limit does for the main loop.
  class SubmitWatch {
  public:
    static constexpr std::uint64_t kStuckNs = 30'000'000'000;
    static constexpr std::uint64_t kLongestNs = 120'000'000'000;

    // One look at the submit that runs since `sinceNs`, 0 = none; `memoryWaitUs` is memoryWaitUs() at `nowNs`. True
    // when it is stuck.
    [[nodiscard]] bool look(std::uint64_t sinceNs, std::uint64_t nowNs, std::int64_t memoryWaitUs);

  private:
    std::uint64_t m_sinceNs = 0;
    std::uint64_t m_lookedNs = 0;
    std::uint64_t m_busyNs = 0; // of this submit, with memory to go on
    std::int64_t m_memoryWaitUs = -1;
  };

  enum class LoopVerdict : std::uint8_t { Hung, Waiting };

  // What a silent loop did between two looks. One that sleeps or spins in its own code is hung. One that the kernel
  // holds (a page, a graphics driver call) or that runs in a machine out of memory goes on when the kernel is done. So
  // does one that /proc says nothing about, as far as this can tell.
  [[nodiscard]] LoopVerdict judgeLoop(const LoopSample& before, const LoopSample& after);

  // Restarts the session when the main loop hangs, and only then. A restart closes every window, so a machine short of
  // memory must not cause one: systemd's own limit (WatchdogSec=) is long and catches what this thread cannot, and the
  // thread asks for an early restart when it has seen a hang. It sleeps until the loop has been silent for kSilentNs.
  class HangWatch {
  public:
    static constexpr std::uint64_t kSilentNs = 4'000'000'000;
    static constexpr std::uint64_t kLookNs = 500'000'000;
    static constexpr int kHungLooks = 2;

    // Construct on the thread to watch.
    explicit HangWatch(std::string notifySocket);
    ~HangWatch();
    HangWatch(const HangWatch&) = delete;
    HangWatch& operator=(const HangWatch&) = delete;

    // The loop runs. Call it more often than every kSilentNs.
    void alive();

  private:
    void watch();
    void wakeAt(std::uint64_t deadlineNs) const;
    [[nodiscard]] LoopSample look() const;

    std::string m_notifySocket;
    std::string m_task;
    int m_timer = -1;
    std::atomic<std::uint64_t> m_aliveNs{0};
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
  };

} // namespace andromeda
