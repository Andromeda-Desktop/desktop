#include "content_worker.h"

#include "extract.h"
#include "extractor.h"
#include "index_db.h"

#include "protocols/heap.h"

#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace andromeda::index {

  namespace {
    constexpr int kIoprioClassIdle = 3;
    constexpr int kIoprioClassShift = 13;
    constexpr int kIoprioWhoProcess = 1; // with id 0: the calling thread
    constexpr auto kIdleRecheck = std::chrono::minutes(10);
    constexpr auto kBatteryRecheck = std::chrono::minutes(1);

    // An unprivileged thread cannot leave SCHED_IDLE again, so each lane keeps its policy for life.
    void lowerPriority(bool live) {
      const sched_param param{};
      pthread_setschedparam(pthread_self(), live ? SCHED_BATCH : SCHED_IDLE, &param);
      if (!live) {
        syscall(SYS_ioprio_set, kIoprioWhoProcess, 0, kIoprioClassIdle << kIoprioClassShift);
      }
    }

    enum class Read { Done, Skipped, NoHelper, NotStored };

    Read readOne(IndexDb& db, std::optional<Extractor>& extractor, const ContentTask& task) {
      if (!needsHelper(documentKind(task.path))) {
        return db.storeContent(task.id, task.mtime, extractPlain(task.path)) ? Read::Done : Read::NotStored;
      }
      if (!extractor || !extractor->ok()) {
        extractor.emplace();
        if (!extractor->ok()) {
          return Read::NoHelper;
        }
      }
      // The helper reads one path per line.
      if (task.path.find('\n') != std::string::npos) {
        return db.storeContent(task.id, task.mtime, std::nullopt) ? Read::Skipped : Read::NotStored;
      }
      db.markExtracting(task.id, task.mtime);
      const auto text = extractor->extract(documentKind(task.path), task.path);
      // A crash or a hang: the file is recorded as unreadable and the next file gets a new helper.
      const bool stored = db.storeContent(task.id, task.mtime, text ? *text : std::nullopt);
      if (!text) {
        extractor.reset();
      }
      return stored ? Read::Done : Read::NotStored;
    }

    std::string firstLine(const std::filesystem::path& file) {
      std::ifstream in(file);
      std::string line;
      std::getline(in, line);
      return line;
    }
  } // namespace

  bool batteryLow(int percent, const std::filesystem::path& powerSupplies) {
    std::error_code ec;
    for (const auto& supply : std::filesystem::directory_iterator(powerSupplies, ec)) {
      if (firstLine(supply.path() / "type") != "Battery" || firstLine(supply.path() / "status") != "Discharging") {
        continue;
      }
      const std::string capacity = firstLine(supply.path() / "capacity");
      if (!capacity.empty() && std::atoi(capacity.c_str()) < percent) {
        return true;
      }
    }
    return false;
  }

  ContentWorker::ContentWorker(std::filesystem::path dbFile) : m_dbFile(std::move(dbFile)) {
    {
      IndexDb db(m_dbFile);
      if (db.ok()) {
        db.failInterrupted();
      }
    }
    m_bulk.woken = true;
    m_bulkThread = std::thread([this] { run(false); });
    m_liveThread = std::thread([this] { run(true); });
  }

  ContentWorker::~ContentWorker() {
    {
      const std::lock_guard lock(m_mutex);
      m_stop = true;
    }
    m_bulk.cv.notify_one();
    m_live.cv.notify_one();
    m_bulkThread.join();
    m_liveThread.join();
  }

  void ContentWorker::wake() { wakeLane(m_bulk); }

  void ContentWorker::wakeLive() { wakeLane(m_live); }

  void ContentWorker::wakeLane(Lane& lane) {
    {
      const std::lock_guard lock(m_mutex);
      lane.woken = true;
    }
    lane.cv.notify_one();
  }

  void ContentWorker::readFirst(const std::vector<std::int64_t>& ids) {
    {
      const std::lock_guard lock(m_mutex);
      m_first.insert(m_first.end(), ids.begin(), ids.end());
    }
    wakeLive();
  }

  std::vector<ContentTask> ContentWorker::nextTasks(IndexDb& db, bool live, const ContentTask* last) {
    if (!live) {
      {
        // Work that came since the pass began is newer than what is left of it.
        const std::lock_guard lock(m_mutex);
        last = std::exchange(m_bulk.woken, false) ? nullptr : last;
      }
      return db.contentTasks(kBulkBatch, 0, last);
    }
    std::vector<std::int64_t> first;
    {
      const std::lock_guard lock(m_mutex);
      first.swap(m_first);
    }
    std::vector<ContentTask> tasks;
    for (const std::int64_t id : first) {
      if (auto task = db.contentTask(id)) {
        tasks.push_back(std::move(*task));
      }
    }
    // Of the rest it takes one batch.
    if (last == nullptr) {
      const auto since = (std::chrono::system_clock::now() - kLiveWindow).time_since_epoch();
      tasks.append_range(db.contentTasks(kLiveBatch, std::chrono::duration_cast<std::chrono::nanoseconds>(since).count()));
    }
    return tasks;
  }

  bool ContentWorker::claim(std::int64_t id) {
    const std::lock_guard lock(m_mutex);
    const auto [it, free] = m_claimed.try_emplace(id, false);
    it->second = !free;
    return free;
  }

  void ContentWorker::release(std::int64_t id) {
    const std::lock_guard lock(m_mutex);
    if (m_claimed.extract(id).mapped()) {
      m_first.push_back(id);
      m_live.woken = true;
      m_live.cv.notify_one();
    }
  }

  bool ContentWorker::mayWork(Lane& lane) {
    while (batteryLow(kLowBattery)) {
      std::unique_lock lock(m_mutex);
      if (lane.cv.wait_for(lock, kBatteryRecheck, [this] { return m_stop; })) {
        return false;
      }
    }
    const std::lock_guard lock(m_mutex);
    return !m_stop;
  }

  void ContentWorker::run(bool live) {
    lowerPriority(live);
    IndexDb db(m_dbFile);
    if (!db.ok()) {
      m_damaged = m_damaged || db.damaged();
      return;
    }
    Lane& lane = live ? m_live : m_bulk;
    while (true) {
      {
        std::unique_lock lock(m_mutex);
        lane.cv.wait_for(lock, kIdleRecheck, [&] { return lane.woken || m_stop; });
        if (m_stop) {
          return;
        }
        lane.woken = false;
      }
      if (!live) {
        do {
          if (!mayWork(lane)) {
            return;
          }
        } while (db.completeContentTasks());
      }
      const auto start = std::chrono::steady_clock::now();
      std::size_t done = 0;
      std::optional<Extractor> extractor;
      bool goOn = true;
      for (auto tasks = nextTasks(db, live, nullptr); goOn && !tasks.empty(); tasks = nextTasks(db, live, &tasks.back())) {
        for (const ContentTask& task : tasks) {
          if (!mayWork(lane)) {
            return;
          }
          // The other lane may hold the file, or have read it since this list was made.
          if (!claim(task.id)) {
            continue;
          }
          const Read read = db.needsContent(task.id, task.mtime) ? readOne(db, extractor, task) : Read::Skipped;
          release(task.id);
          if (read == Read::NoHelper) {
            std::fprintf(stderr, "content: andromeda-index-extract did not start\n");
            goOn = false;
            break;
          }
          if (read == Read::NotStored) {
            goOn = false; // a full disk or a damaged index: no use in reading more now
            break;
          }
          done += read == Read::Done ? 1 : 0;
        }
      }
      extractor.reset();
      if (db.damaged()) {
        m_damaged = true;
        return;
      }
      db.releaseMemory();
      heap::releaseFree();
      if (done > 0) {
        std::fprintf(stderr, "content: %s: %zu files read in %lld ms\n", live ? "live" : "bulk", done,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                std::chrono::steady_clock::now() - start)
                                                .count()));
      }
      if (live) {
        wakeLane(m_bulk);
      }
    }
  }

} // namespace andromeda::index
