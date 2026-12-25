#pragma once

#include "dbus/name_owner_watch.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

class SessionBus;
namespace sdbus {
  class IProxy;
}

struct TimeTimer {
  enum class State : std::uint8_t { Running, Paused, Done };
  using Length = std::chrono::milliseconds;

  std::uint32_t id = 0;
  std::string name; // empty: the user gave none
  State state = State::Running;
  Length total{};
  Length left{};         // Paused: what is left
  Length endBoot{};      // Running: when it ends, on the clock that counts through sleep
  std::int64_t ends = 0; // Running and Done: when it ends or ended, seconds since the epoch

  [[nodiscard]] Length leftAt(Length boot) const;
  // How much of it is left, 0..1.
  [[nodiscard]] float share(Length boot) const;
  // What is left: "6:12", from an hour on "1:04:09". Whole seconds, rounded up, so 0:00 shows only once it ended.
  [[nodiscard]] static std::string text(Length left);
};

// The shell's timers over org.andromeda.Shell1. The shell counts and rings, also while this app is closed.
class TimerData {
public:
  enum class Stock : std::uint8_t { Loading, Ready, Failed };

  TimerData(SessionBus& bus, std::function<void()> changed);
  ~TimerData();

  [[nodiscard]] Stock stock() const noexcept { return m_stock; }
  // Those that ended first, then by their end, then the paused ones.
  [[nodiscard]] const std::vector<TimeTimer>& timers() const noexcept { return m_timers; }
  [[nodiscard]] bool running() const;

  void start(std::chrono::minutes length);
  void pause(std::uint32_t id);
  void resume(std::uint32_t id);
  void addMinute(std::uint32_t id);
  void stop(std::uint32_t id);

  // The clock that endBoot is on.
  [[nodiscard]] static TimeTimer::Length boot();
  // One of LockTimers: id, name, state, total, left, and the end on both clocks, in ms.
  using Wire = std::tuple<std::uint32_t, std::string, std::uint8_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t>;
  // A state that this build does not know leaves the timer out.
  [[nodiscard]] static std::vector<TimeTimer> read(const std::vector<Wire>& wire);

private:
  void load();
  void call(const char* method, std::uint32_t id);

  std::function<void()> m_changed;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  Stock m_stock = Stock::Loading;
  std::vector<TimeTimer> m_timers;
  std::uint64_t m_loads = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
