#pragma once

#include "core/sys/sys.h"
#include "notes/capture.h"
#include "notes/index.h"
#include "notes/store.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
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
  using Captured = std::expected<std::filesystem::path, desk::notes::Failure>;

  explicit NotesService(std::filesystem::path folder);
  ~NotesService();
  NotesService(const NotesService&) = delete;
  NotesService& operator=(const NotesService&) = delete;

  // Returns what removeChangeCallback takes.
  std::uint64_t addChangeCallback(Changed callback);
  void removeChangeCallback(std::uint64_t id);
  // Reading starts with the first start(), nothing before it, and ends with the stop() of the last user.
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
  // Where quick capture can write on `day`, once the first read of the notes is done.
  void captureTargets(std::chrono::year_month_day day, std::function<void(desk::notes::CaptureTargets)> reply);
  // Writes a capture and answers with the note written; the worker runs until it has.
  void capture(desk::notes::Capture what, std::function<void(Captured)> reply);

private:
  struct Task {
    Job job;
    std::function<void()> reply;
  };

  void work();
  void post(std::function<void()> fn);
  void halt();

  std::filesystem::path m_folder;
  int m_users = 0;
  // By the order they came; one may go while they are called.
  std::map<std::uint64_t, Changed> m_callbacks;
  std::uint64_t m_nextCallback = 0;
  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  sys::WakeFd m_wake;
  std::mutex m_mutex;
  std::deque<Task> m_tasks;
  // Replaced by stop(), so nothing posted before it arrives.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
