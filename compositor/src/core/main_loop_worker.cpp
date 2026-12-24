#include "core/main_loop_worker.h"
#include "protocols/crash_capture.h"
#include "protocols/event_fd.h"

#include <pthread.h>
#include <unistd.h>
#include <wayland-server-core.h>

#include <utility>

namespace andromeda {

  MainLoopWorker::MainLoopWorker(wl_event_loop* loop, const char* name) : m_name(name) {
    m_eventFd = event_fd::open();
    if (m_eventFd >= 0 && loop != nullptr) {
      m_source = wl_event_loop_add_fd(loop, m_eventFd, WL_EVENT_READABLE, onReady, this);
    }
    m_thread = std::jthread([this](const std::stop_token& stop) { run(stop); });
  }

  void MainLoopWorker::stop() {
    m_thread.request_stop();
    m_wake.notify_all();
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  MainLoopWorker::~MainLoopWorker() {
    stop();
    if (m_source != nullptr) {
      wl_event_source_remove(m_source);
    }
    if (m_eventFd >= 0) {
      ::close(m_eventFd);
    }
  }

  void MainLoopWorker::postJob(Job job) {
    if (m_source == nullptr) {
      return;
    }
    {
      const std::scoped_lock lock(m_mutex);
      m_jobs.push_back(std::move(job));
    }
    m_wake.notify_one();
  }

  void MainLoopWorker::postToLoop(std::function<void()> fn) {
    if (m_source == nullptr) {
      return;
    }
    const std::scoped_lock lock(m_mutex);
    m_results.push_back(std::move(fn));
    event_fd::signal(m_eventFd);
  }

  void MainLoopWorker::run(const std::stop_token& stop) {
    pthread_setname_np(pthread_self(), m_name);
    andromeda::crash::installThreadStack();
    std::unique_lock lock(m_mutex);
    while (m_wake.wait(lock, stop, [this] { return !m_jobs.empty(); })) {
      Job job = std::move(m_jobs.front());
      m_jobs.pop_front();
      lock.unlock();
      std::function<void()> result = job();
      lock.lock();
      m_results.push_back(std::move(result));
      event_fd::signal(m_eventFd);
    }
  }

  int MainLoopWorker::onReady(int fd, std::uint32_t /*mask*/, void* data) {
    auto* self = static_cast<MainLoopWorker*>(data);
    event_fd::drain(fd);
    std::deque<std::function<void()>> results;
    {
      const std::scoped_lock lock(self->m_mutex);
      results.swap(self->m_results);
    }
    for (auto& result : results) {
      result();
    }
    return 0;
  }

} // namespace andromeda
