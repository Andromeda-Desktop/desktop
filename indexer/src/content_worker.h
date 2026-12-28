#pragma once

#include "index_db.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace andromeda::index {

  // Reads the text of new and changed files into the content index. Two threads, each with its own database
  // connection: the live lane reads the files of readFirst() and up to kLiveBatch files changed in the last kLiveWindow
  // at SCHED_BATCH, so a busy CPU cannot starve a fresh file; the bulk lane reads the rest, newest first, at SCHED_IDLE
  // with idle I/O priority. Both pause while a battery runs below kLowBattery percent and discharges.
  class ContentWorker {
  public:
    static constexpr int kLowBattery = 20;
    static constexpr int kLiveBatch = 32;
    static constexpr int kBulkBatch = 256;
    static constexpr auto kLiveWindow = std::chrono::minutes(10);

    explicit ContentWorker(std::filesystem::path dbFile);
    ~ContentWorker();
    ContentWorker(const ContentWorker&) = delete;
    ContentWorker& operator=(const ContentWorker&) = delete;

    // Files changed: look for work again. Live: the live lane first, then the bulk lane.
    void wake();
    void wakeLive();
    // Reads these files before all others.
    void readFirst(const std::vector<std::int64_t>& ids);
    // A lane found the index damaged and ended.
    [[nodiscard]] bool damaged() const { return m_damaged; }

  private:
    struct Lane {
      std::condition_variable cv;
      bool woken = false;
    };

    void run(bool live);
    bool mayWork(Lane& lane); // waits while the battery is low; false once the worker stops
    void wakeLane(Lane& lane);
    // The files to read now, most urgent first; after `last` when the lane goes on with its pass.
    std::vector<ContentTask> nextTasks(IndexDb& db, bool live, const ContentTask* last);
    bool claim(std::int64_t id);
    void release(std::int64_t id);

    std::filesystem::path m_dbFile;
    std::mutex m_mutex;
    Lane m_bulk;
    Lane m_live;
    std::vector<std::int64_t> m_first; // readFirst(), for the live lane
    std::unordered_map<std::int64_t, bool> m_claimed; // the files being read; true: the other lane wanted it meanwhile
    bool m_stop = false;
    std::atomic<bool> m_damaged = false;
    std::thread m_bulkThread;
    std::thread m_liveThread;
  };

  // True while a battery discharges below percent.
  [[nodiscard]] bool batteryLow(int percent, const std::filesystem::path& powerSupplies = "/sys/class/power_supply");

} // namespace andromeda::index
