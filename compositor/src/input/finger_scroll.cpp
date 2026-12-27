#include "input/finger_scroll.h"

#include "core/log.h"
#include "util/main_loop_worker.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  namespace {

    constexpr Logger kLog("input");

  } // namespace

  FingerScroll::FingerScroll(wl_event_loop* loop) : m_loop(loop) {}

  FingerScroll::~FingerScroll() {
    m_stopping = true;
    while (!m_processes.empty()) {
      forget(m_processes.begin()->first);
    }
  }

  void FingerScroll::windowOpened(pid_t pid) {
    if (m_touchpad && pid > 0) {
      ask(pid);
    }
  }

  double FingerScroll::scale(pid_t pid, bool x11) {
    if (pid <= 0) {
      return 1.0;
    }
    const FingerScrollScale scale = ask(pid);
    return x11 ? scale.x11 : scale.wayland;
  }

  FingerScrollScale FingerScroll::ask(pid_t pid) {
    if (const auto known = m_processes.find(pid); known != m_processes.end()) {
      return known->second->scale;
    }
    const int pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (pidfd < 0) {
      return {};
    }
    auto entry = std::make_unique<Process>();
    entry->owner = this;
    entry->pid = pid;
    entry->pidfd = pidfd;
    entry->question = ++m_questions;
    entry->exit = wl_event_loop_add_fd(m_loop, entry->pidfd, WL_EVENT_READABLE, onExit, entry.get());
    if (m_worker == nullptr) {
      m_worker = std::make_unique<MainLoopWorker>(m_loop, "andro-scroll");
    }
    m_worker->post<FingerScrollScale>(
        [this, pid] { return read(pid); },
        [this, pid, question = entry->question](FingerScrollScale scale) {
          const auto found = m_processes.find(pid);
          if (found != m_processes.end() && found->second->question == question) {
            found->second->scale = scale;
          }
        }
    );
    m_processes.emplace(pid, std::move(entry));
    return {};
  }

  void FingerScroll::forget(pid_t pid) {
    const auto found = m_processes.find(pid);
    if (found == m_processes.end()) {
      return;
    }
    if (found->second->exit != nullptr) {
      wl_event_source_remove(found->second->exit);
    }
    if (found->second->pidfd >= 0) {
      close(found->second->pidfd);
    }
    m_processes.erase(found);
  }

  int FingerScroll::onExit(int /*fd*/, std::uint32_t /*mask*/, void* data) {
    const auto* process = static_cast<Process*>(data);
    process->owner->forget(process->pid);
    return 0;
  }

  FingerScrollScale FingerScroll::read(pid_t pid) {
    const ChromiumProgram program = m_stopping ? ChromiumProgram{} : chromiumProgram(pid);
    if (program.path.empty()) {
      return {};
    }
    const int fd = open(program.path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
      return {};
    }
    struct stat info{};
    std::optional<ChromiumBuild> build;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
      const FileKey key{info.st_dev, info.st_ino, info.st_size, info.st_mtim.tv_sec, info.st_mtim.tv_nsec};
      if (const auto known = m_builds.find(key); known != m_builds.end()) {
        build = known->second;
      } else {
        build = readChromiumBuild([this, fd](std::uint64_t offset, std::span<char> into) {
          std::size_t done = 0;
          while (done < into.size() && !m_stopping) {
            const ssize_t got = pread(fd, into.data() + done, into.size() - done, static_cast<off_t>(offset + done));
            if (got < 0 && errno == EINTR) {
              continue;
            }
            if (got <= 0) {
              break;
            }
            done += static_cast<std::size_t>(got);
          }
          return done;
        });
        if (!m_stopping) {
          m_builds.emplace(key, build);
        }
      }
    }
    close(fd);
    if (!build) {
      return {};
    }
    const std::optional<ChromiumFeatureChoice> choice = chromiumFeatureChoice(pid);
    FingerScrollScale scale = chromiumFingerScrollScale(*build, choice);
    if (program.cef) {
      // An app that shows CEF's pages in X11 windows of its own passes the scrolling on in its own way.
      scale.x11 = 1.0;
    }
    kLog.info(
        "touchpad scrolling of process {} (Chromium {}) is multiplied by {:.3f} on Wayland, {:.3f} on X11", pid,
        build->major, scale.wayland, scale.x11
    );
    return scale;
  }

} // namespace andromeda
