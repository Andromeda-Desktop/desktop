#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class TimerManager {
public:
  using TimerId = std::uint64_t;

  static TimerManager& instance();

  TimerId
  start(TimerId existingId, std::chrono::milliseconds delay, std::function<void()> callback, bool repeating = false);
  bool cancel(TimerId id);
  [[nodiscard]] bool active(TimerId id) const noexcept;
  [[nodiscard]] int pollTimeoutMs() const;
  void tick();

  // Diagnostic-only counts, reset by the caller's existing idle-profile report.
  struct IdleProfileEntry {
    std::string callback;
    std::uint64_t calls = 0;
    double totalMs = 0.0;
    double maxMs = 0.0;
  };
  struct IdleProfile {
    std::uint64_t dispatches = 0;
    std::uint64_t emptyDispatches = 0;
    std::vector<IdleProfileEntry> callbacks;
  };
  void setIdleProfiling(bool enabled);
  [[nodiscard]] IdleProfile takeIdleProfile();

private:
  TimerManager() = default;
};

class Timer {
public:
  Timer() = default;
  ~Timer();

  Timer(const Timer&) = delete;
  Timer& operator=(const Timer&) = delete;

  Timer(Timer&& other) noexcept;
  Timer& operator=(Timer&& other) noexcept;

  void start(std::chrono::milliseconds delay, std::function<void()> callback);
  void startRepeating(std::chrono::milliseconds interval, std::function<void()> callback);
  void stop();
  [[nodiscard]] bool active() const noexcept { return TimerManager::instance().active(m_id); }

private:
  TimerManager::TimerId m_id = 0;
};
