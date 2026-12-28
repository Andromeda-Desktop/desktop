#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <source_location>
#include <string_view>
#include <vector>

// The timers one source file started.
struct TimerUse {
  std::string_view file;
  std::size_t active = 0;
  std::uint64_t fired = 0;
};

class TimerManager {
public:
  using TimerId = std::uint64_t;

  static TimerManager& instance();

  // `where` is the owner in uses().
  TimerId start(
      TimerId existingId, std::chrono::milliseconds delay, std::function<void()> callback, bool repeating = false,
      std::source_location where = std::source_location::current()
  );
  [[nodiscard]] std::vector<TimerUse> uses() const;
  bool cancel(TimerId id);
  [[nodiscard]] bool active(TimerId id) const noexcept;
  [[nodiscard]] int pollTimeoutMs() const;
  void tick();
  // Runs what is due at `now`: a test moves time itself, as with AnimationManager::tickAt.
  void tickAt(std::chrono::steady_clock::time_point now);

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

  void start(
      std::chrono::milliseconds delay, std::function<void()> callback,
      std::source_location where = std::source_location::current()
  );
  void startRepeating(
      std::chrono::milliseconds interval, std::function<void()> callback,
      std::source_location where = std::source_location::current()
  );
  void stop();
  [[nodiscard]] bool active() const noexcept { return TimerManager::instance().active(m_id); }

private:
  TimerManager::TimerId m_id = 0;
};
