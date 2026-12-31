#include "core/blocking_pool.h"

#include "core/sys/sys.h"

#include <algorithm>
#include <utility>

BlockingPool& BlockingPool::instance() {
  // Never destroyed: a job may still run while static destructors run at exit.
  static auto* pool = new BlockingPool;
  return *pool;
}

BlockingPool::BlockingPool() : m_lookup(&sys::remoteMount), m_slots(kMaxThreads, "blocking") {}

void BlockingPool::run(std::function<void()> work) {
  const std::lock_guard lock(m_mutex);
  enqueue({.work = std::move(work), .mounts = {}});
}

void BlockingPool::run(std::span<const std::filesystem::path> paths, std::function<void()> work) {
  const MountLookup lookup = m_lookup;
  Job job{.work = std::move(work), .mounts = {}};
  for (const std::filesystem::path& path : paths) {
    std::string mount = lookup(path.native());
    if (!mount.empty() && !std::ranges::contains(job.mounts, mount)) {
      job.mounts.push_back(std::move(mount));
    }
  }
  const std::lock_guard lock(m_mutex);
  admit(std::move(job));
}

void BlockingPool::enqueue(Job job, std::size_t alreadyFree) {
  m_queue.push_back(std::move(job));
  if (m_queue.size() <= m_idle + alreadyFree) {
    if (m_queue.size() > alreadyFree) {
      m_wake.notify_one();
    }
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
    if (!job.mounts.empty()) {
      release(job);
    }
  }
}

void BlockingPool::admit(Job job, std::size_t alreadyFree) {
  for (const std::string& mount : job.mounts) {
    const auto it = m_mounts.find(mount);
    if (it != m_mounts.end() && it->second.held == kMaxThreadsPerMount) {
      it->second.waiting.push_back(std::move(job));
      return;
    }
  }
  for (const std::string& mount : job.mounts) {
    ++m_mounts[mount].held;
  }
  enqueue(std::move(job), alreadyFree);
}

// Release every held mount before admitting waiters; a waiter can move only to another full mount.
void BlockingPool::release(const Job& job) {
  for (const std::string& mount : job.mounts) {
    --m_mounts.find(mount)->second.held;
  }
  for (const std::string& mount : job.mounts) {
    const auto it = m_mounts.find(mount);
    Mount& limited = it->second;
    while (limited.held < kMaxThreadsPerMount && !limited.waiting.empty()) {
      Job next = std::move(limited.waiting.front());
      limited.waiting.pop_front();
      admit(std::move(next), 1); // This worker can run another job.
    }
    if (limited.held == 0 && limited.waiting.empty()) {
      m_mounts.erase(it);
    }
  }
}
