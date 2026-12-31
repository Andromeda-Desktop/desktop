#pragma once

#include "core/deferred_call.h"
#include "core/idle_worker_slots.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The process's one pool for blocking work we start (file and subprocess I/O, PAM, network waits): at most
// kMaxThreads threads, started with queued work, exiting after IdleWorkerSlots::kIdleExit idle. Work must not touch
// its owner; it returns data, and the completion runs on the main loop only while the owner's alive token lives.
// A job on a path the user chose names it: the jobs of one network or FUSE mount hold at most kMaxThreadsPerMount
// threads and the rest of that mount waits, so a hung one stops nothing else.
class BlockingPool {
public:
  static constexpr std::size_t kMaxThreads = 16;
  static constexpr std::size_t kMaxThreadsPerMount = 4;

  // The mount whose limit a path's jobs share; empty for none.
  using MountLookup = std::string (*)(std::string_view path);

  static BlockingPool& instance();

  BlockingPool(const BlockingPool&) = delete;
  BlockingPool& operator=(const BlockingPool&) = delete;

  void run(std::function<void()> work);
  // A job on several paths counts against every distinct limited mount; it waits without holding any.
  void run(std::span<const std::filesystem::path> paths, std::function<void()> work);
  void run(const std::filesystem::path& path, std::function<void()> work) { run(std::span(&path, 1), std::move(work)); }

  template <typename Result>
  void run(std::weak_ptr<const void> alive, std::function<Result()> work, std::function<void(Result)> done) {
    run(completing(std::move(alive), std::move(work), std::move(done)));
  }

  template <typename Result>
  void run(std::span<const std::filesystem::path> paths, std::weak_ptr<const void> alive, std::function<Result()> work,
           std::function<void(Result)> done) {
    run(paths, completing(std::move(alive), std::move(work), std::move(done)));
  }

  template <typename Result>
  void run(const std::filesystem::path& path, std::weak_ptr<const void> alive, std::function<Result()> work,
           std::function<void(Result)> done) {
    run(path, completing(std::move(alive), std::move(work), std::move(done)));
  }

  // Threads alive now; for the thread budget check.
  [[nodiscard]] std::size_t threadCount();

  // For tests, in place of the mount table.
  void setMountLookup(MountLookup lookup) { m_lookup = lookup; }

private:
  struct Job {
    std::function<void()> work;
    std::vector<std::string> mounts;
  };
  struct Mount {
    std::size_t held = 0; // queued or running
    std::deque<Job> waiting; // each job waits on one currently full mount, without holding any
  };

  template <typename Result>
  static std::function<void()> completing(std::weak_ptr<const void> alive, std::function<Result()> work,
                                          std::function<void(Result)> done) {
    return [alive = std::move(alive), work = std::move(work), done = std::move(done)]() mutable {
      auto result = std::make_shared<Result>(work());
      DeferredCall::callLaterIfAlive(alive, [done = std::move(done), result] { done(std::move(*result)); });
    };
  }

  BlockingPool();
  void loop(std::size_t slot);
  void enqueue(Job job, std::size_t alreadyFree = 0);
  void admit(Job job, std::size_t alreadyFree = 0);
  void release(const Job& job);

  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::deque<Job> m_queue;
  std::map<std::string, Mount> m_mounts;
  std::atomic<MountLookup> m_lookup;
  std::size_t m_threads = 0;
  std::size_t m_idle = 0;
  IdleWorkerSlots m_slots;
};
