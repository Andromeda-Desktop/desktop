#pragma once

#include "core/sys/sys.h"
#include "notes/index.h"
#include "notes/store.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// The shell's one view of the Notes folder: an index without the notes' text, and a watch, both on a worker of
// its own. Call it on the main thread; every answer comes back there.
class NotesService {
public:
  // After the first scan and after each change on disk, with the timed lines a note did not have before.
  using Changed = std::function<void(const std::vector<desk::notes::TimedLine>& appeared)>;
  using Job = std::function<void(desk::notes::Index&, desk::notes::Store&)>;

  explicit NotesService(std::filesystem::path folder);
  ~NotesService();
  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  void addChangeCallback(Changed callback);
  // Reading starts here; nothing before it.
  void start();
  void stop();
  [[nodiscard]] bool running() const { return m_thread.joinable(); }

  // `job` runs on the worker, after the changes seen before it; then `reply` on the main thread. Dropped when the
  // service is not running.
  void run(Job job, std::function<void()> reply = {});
  template <class Result>
  void
  ask(std::function<Result(desk::notes::Index&, desk::notes::Store&)> job, std::function<void(Result)> reply) {
    auto result = std::make_shared<std::optional<Result>>();
    run([result, job = std::move(job)](desk::notes::Index& index,
                                       desk::notes::Store& store) { result->emplace(job(index, store)); },
        [result, reply = std::move(reply)] { reply(std::move(**result)); });
  }

  void rows(std::function<void(std::vector<desk::notes::Row>)> reply);
  void keyPoints(std::filesystem::path note, std::function<void(std::vector<desk::notes::ListedLine>)> reply);

private:
  struct Task {
    Job job;
    std::function<void()> reply;
  };

  void work();
  void post(std::function<void()> fn);

  std::filesystem::path m_folder;
  std::vector<Changed> m_callbacks;
  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  sys::WakeFd m_wake;
  std::mutex m_mutex;
  std::deque<Task> m_tasks;
  // Replaced by stop(), so nothing posted before it arrives.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
