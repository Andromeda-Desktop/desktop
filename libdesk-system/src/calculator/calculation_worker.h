#pragma once

#include "calculator/calc_engine.h"

#include <array>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace desk_calc {
  class Worker {
  public:
    using Complete = std::function<void(Result)>;
    using SourcesReady = std::function<void(RateSources)>;

    explicit Worker(std::vector<std::filesystem::path> modulePaths);
    ~Worker();
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;

    // Call on the session main loop; callbacks return on that loop. The worker is not started until the first request.
    void submit(Consumer consumer, Request request, Complete complete);
    void cancel(Consumer consumer);
    void resetDefinitions();
    void queryRateSources(SourcesReady ready);
    void reloadRates(std::function<void(bool)> ready);

  private:
    using Clock = std::chrono::steady_clock;
    struct Job {
      Consumer consumer;
      Request request;
      Complete complete;
      Clock::time_point deadline;
      std::uint64_t epoch;
    };
    struct Epochs {
      std::array<std::uint64_t, 2> current{};
    };

    void start();
    void run();
    static void finish(Job job, Result result, std::weak_ptr<Epochs> epochs);

    std::vector<std::filesystem::path> m_paths;
    std::shared_ptr<Epochs> m_epochs = std::make_shared<Epochs>();
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::array<std::optional<Job>, 2> m_pending;
    SourcesReady m_ratesReady;
    bool m_reset = false;
    std::function<void(bool)> m_reload;
    bool m_stopping = false;
    std::thread m_thread;
  };
} // namespace desk_calc
