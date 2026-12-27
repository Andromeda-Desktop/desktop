#pragma once

#include "input/chromium_scroll.h"

#include <atomic>
#include <map>
#include <memory>
#include <sys/types.h>
#include <tuple>
#include <unordered_map>

struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  class MainLoopWorker;

  // What a touchpad's scrolling is multiplied by for each app, so that a finger moves every app as far
  // (input/chromium_scroll.h). A program file is read once a session, a process once in its life, both on a worker
  // thread: until the answer is there the app scrolls as it always did.
  class FingerScroll {
  public:
    explicit FingerScroll(wl_event_loop* loop);
    ~FingerScroll();
    FingerScroll(const FingerScroll&) = delete;
    FingerScroll& operator=(const FingerScroll&) = delete;

    // A touchpad was connected: new windows are asked about when they open, not at their first scroll.
    void expectTouchpad() { m_touchpad = true; }
    void windowOpened(pid_t pid);

    // Asks at the first call for a process.
    [[nodiscard]] double scale(pid_t pid, bool x11);

  private:
    struct Process {
      FingerScroll* owner = nullptr;
      pid_t pid = -1;
      int pidfd = -1;
      wl_event_source* exit = nullptr;
      FingerScrollScale scale{};
      std::uint64_t question = 0; // an answer about an earlier process with this pid is dropped
    };
    using FileKey = std::tuple<dev_t, ino_t, off_t, long, long>; // device, inode, size, mtime

    FingerScrollScale ask(pid_t pid);
    void forget(pid_t pid);
    static int onExit(int fd, std::uint32_t mask, void* data);
    [[nodiscard]] FingerScrollScale read(pid_t pid); // on the worker thread

    wl_event_loop* m_loop;
    bool m_touchpad = false;
    std::uint64_t m_questions = 0;
    std::unordered_map<pid_t, std::unique_ptr<Process>> m_processes;
    std::map<FileKey, std::optional<ChromiumBuild>> m_builds; // only the worker thread touches it
    std::atomic<bool> m_stopping = false;
    std::unique_ptr<MainLoopWorker> m_worker; // last: joined before what it uses goes away
  };

} // namespace andromeda
