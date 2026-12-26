#include "timer_data.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <algorithm>
#include <ctime>
#include <exception>
#include <format>
#include <map>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <stdexcept>
#include <utility>

using std::chrono::milliseconds;

namespace {

  constexpr Logger kLog("time");
  const sdbus::ServiceName kService{"org.andromeda.Shell1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Shell1"};
  constexpr auto kInterface = "org.andromeda.Shell1";
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";
  constexpr auto kTimers = "LockTimers";

} // namespace

milliseconds TimeTimer::leftAt(milliseconds boot) const {
  switch (state) {
  case State::Running:
    return std::max(endBoot - boot, milliseconds::zero());
  case State::Paused:
    return left;
  case State::Done:
    break;
  }
  return milliseconds::zero();
}

float TimeTimer::share(milliseconds boot) const {
  return total.count() > 0
      ? std::clamp(static_cast<float>(leftAt(boot).count()) / static_cast<float>(total.count()), 0.0F, 1.0F)
      : 0.0F;
}

std::string TimeTimer::text(milliseconds left) {
  const auto seconds = std::chrono::ceil<std::chrono::seconds>(std::max(left, milliseconds::zero())).count();
  return seconds < 3600 ? std::format("{}:{:02}", seconds / 60, seconds % 60)
                        : std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
}

TimerData::TimerData(SessionBus& bus, std::function<void()> changed)
    : m_changed(std::move(changed)), m_proxy(sdbus::createProxy(bus.connection(), kService, kPath)) {
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kProperties)
      .call([this](
                const std::string& interface, const std::map<std::string, sdbus::Variant>& set,
                const std::vector<std::string>& gone
            ) {
        if (interface == kInterface && (set.contains(kTimers) || std::ranges::contains(gone, kTimers))) {
          load();
        }
      });
  m_owner = NameOwnerWatch::name(
      bus.connection(), kService,
      [this](const std::string& /*name*/, const std::string& /*old*/, const std::string& owner) {
        if (!owner.empty()) {
          load();
        } else {
          ++m_loads;
          m_stock = Stock::Failed;
          m_timers.clear();
          m_changed();
        }
      }
  );
}

TimerData::~TimerData() = default;

milliseconds TimerData::boot() {
  timespec now{};
  clock_gettime(CLOCK_BOOTTIME, &now);
  return std::chrono::seconds{now.tv_sec} + std::chrono::duration_cast<milliseconds>(std::chrono::nanoseconds{now.tv_nsec});
}

bool TimerData::running() const {
  return std::ranges::contains(m_timers, TimeTimer::State::Running, &TimeTimer::state);
}

void TimerData::load() {
  m_proxy->callMethodAsync("Get")
      .onInterface(kProperties)
      .withArguments(std::string(kInterface), std::string(kTimers))
      .uponReplyInvoke([this, load = ++m_loads, alive = std::weak_ptr<int>(m_alive)](
                           std::optional<sdbus::Error> error, const sdbus::Variant& value
                       ) {
        if (alive.expired() || load != m_loads) {
          return;
        }
        using Struct = sdbus::Struct<
            std::uint32_t, std::string, std::uint8_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t>;
        try {
          if (error.has_value()) {
            throw std::runtime_error(error->getMessage());
          }
          std::vector<Wire> wire;
          for (const Struct& timer : value.get<std::vector<Struct>>()) {
            wire.emplace_back(static_cast<const Wire&>(timer));
          }
          m_timers = read(wire);
          m_stock = Stock::Ready;
          kLog.debug("{} timers", m_timers.size());
        } catch (const std::exception& e) {
          kLog.warn("timers: {}", e.what());
          m_stock = Stock::Failed;
          m_timers.clear();
        }
        m_changed();
      });
}

std::vector<TimeTimer> TimerData::read(const std::vector<Wire>& wire) {
  std::vector<TimeTimer> timers;
  for (const auto& [id, name, state, total, left, endBoot, endWall] : wire) {
    if (state > static_cast<std::uint8_t>(TimeTimer::State::Done) || total <= 0) {
      continue;
    }
    timers.push_back(
        {.id = id,
         .name = name,
         .state = static_cast<TimeTimer::State>(state),
         .total = milliseconds(total),
         .left = milliseconds(left),
         .endBoot = milliseconds(endBoot),
         .ends = endWall / 1000}
    );
  }
  return timers;
}

void TimerData::start(std::chrono::minutes length) {
  m_proxy->callMethodAsync("StartTimer")
      .onInterface(kInterface)
      .withArguments(static_cast<std::int64_t>(milliseconds(length).count()), std::string())
      .uponReplyInvoke([](std::optional<sdbus::Error> error, std::uint32_t /*id*/) {
        if (error.has_value()) {
          kLog.warn("start a timer: {}", error->getMessage());
        }
      });
}

void TimerData::pause(std::uint32_t id) { call("PauseTimer", id); }
void TimerData::resume(std::uint32_t id) { call("ResumeTimer", id); }
void TimerData::addMinute(std::uint32_t id) { call("AddTimerMinute", id); }
void TimerData::stop(std::uint32_t id) { call("StopTimer", id); }

void TimerData::call(const char* method, std::uint32_t id) {
  m_proxy->callMethodAsync(method).onInterface(kInterface).withArguments(id).uponReplyInvoke(
      [method](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("{}: {}", method, error->getMessage());
        }
      }
  );
}
