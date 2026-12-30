#include "core/blocking_pool.h"

#include "core/sys/sys.h"

#include <utility>

BlockingPool& BlockingPool::instance() {
  // Never destroyed: a job may still run while static destructors run at exit.
  static auto* pool = new BlockingPool;
  return *pool;
}

BlockingPool::BlockingPool() : m_lookup(&sys::remoteMount), m_slots(kMaxThreads, "blocking") {}

void BlockingPool::run(std::function<void()> work) {
  const std::lock_guard lock(m_mutex);
  enqueue({.work = std::move(work), .mount = {}});
}

void BlockingPool::run(std::span<const std::filesystem::path> paths, std::function<void()> work) {
  const MountLookup lookup = m_lookup;
  std::string mount;
  for (const std::filesystem::path& path : paths) {
    mount = lookup(path.native());
    if (!mount.empty()) {
      break;
    }
  }
  const std::lock_guard lock(m_mutex);
  if (!mount.empty()) {
    Mount& limited = m_mounts[mount];
    if (limited.held == kMaxThreadsPerMount) {
      limited.waiting.push_back(std::move(work));
      return;
    }
    ++limited.held;
  }
  enqueue({.work = std::move(work), .mount = std::move(mount)});
}

void BlockingPool::enqueue(Job job) {
  m_queue.push_back(std::move(job));
  if (m_queue.size() <= m_idle) {
    m_wake.notify_one();
  } else if (m_threads < kMaxThreads) {
    ++m_threads;
    m_slots.spawn([this](std::size_t slot) { loop(slot); });
  }
}

std::size_t BlockingPool::threadCount() {
  const std::lock_guard lock(m_mutex);
  return m_threads;
}

void BlockingPool::loop(std::size_t slot) {
  std::unique_lock lock(m_mutex);
  while (true) {
    if (m_queue.empty()) {
      ++m_idle;
      const bool woke =
          m_wake.wait_for(lock, IdleWorkerSlots::kIdleExit, [this] { return !m_queue.empty(); });
      --m_idle;
      if (!woke) {
        --m_threads;
        m_slots.exited(slot);
        return;
      }
    }
    auto job = std::move(m_queue.front());
    m_queue.pop_front();
    lock.unlock();
    job.work();
    lock.lock();
    if (!job.mount.empty()) {
      release(job.mount);
    }
  }
}

// The waiting job takes over the finished one's place; this thread is free to run it.
void BlockingPool::release(const std::string& mount) {
  const auto it = m_mounts.find(mount);
  Mount& limited = it->second;
  if (!limited.waiting.empty()) {
    m_queue.push_back({.work = std::move(limited.waiting.front()), .mount = mount});
    limited.waiting.pop_front();
  } else if (--limited.held == 0) {
    m_mounts.erase(it);
  }
}
