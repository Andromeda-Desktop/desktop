#include "stopwatch.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>

using std::chrono::milliseconds;

namespace {

  milliseconds readClock(clockid_t clock) {
    timespec now{};
    clock_gettime(clock, &now);
    return std::chrono::seconds{now.tv_sec}
    + std::chrono::duration_cast<milliseconds>(std::chrono::nanoseconds{now.tv_nsec});
  }

} // namespace

Stopwatch::Moment Stopwatch::now() {
  static const std::string computerStart = [] {
    std::string id;
    std::ifstream("/proc/sys/kernel/random/boot_id") >> id;
    return id;
  }();
  return {.computerStart = computerStart, .boot = readClock(CLOCK_BOOTTIME), .wall = readClock(CLOCK_REALTIME)};
}

milliseconds Stopwatch::at(const Moment& now) const {
  if (!m_since.has_value()) {
    return m_before;
  }
  const Length since =
      now.computerStart == m_since->computerStart ? now.boot - m_since->boot : now.wall - m_since->wall;
  return m_before + std::max(since, Length::zero());
}

milliseconds Stopwatch::lapAt(const Moment& now) const {
  // A wall clock that was set back over a restart can leave less than the laps have.
  return m_laps.empty() ? at(now) : std::max(at(now) - m_laps.back(), Length::zero());
}

milliseconds Stopwatch::lap(std::size_t index) const {
  return index == 0 ? m_laps[0] : m_laps[index] - m_laps[index - 1];
}

std::optional<std::pair<std::size_t, std::size_t>> Stopwatch::extremes() const {
  if (m_laps.size() < 3) {
    return std::nullopt;
  }
  std::size_t fastest = 0;
  std::size_t slowest = 0;
  for (std::size_t i = 1; i < m_laps.size(); ++i) {
    fastest = lap(i) < lap(fastest) ? i : fastest;
    slowest = lap(i) > lap(slowest) ? i : slowest;
  }
  return fastest != slowest ? std::optional{std::pair{fastest, slowest}} : std::nullopt;
}

void Stopwatch::start(const Moment& now) {
  if (!running()) {
    m_since = now;
  }
}

void Stopwatch::pause(const Moment& now) {
  m_before = at(now);
  m_since.reset();
}

void Stopwatch::endLap(const Moment& now) {
  if (running() && m_laps.size() < kMostLaps) {
    m_laps.push_back(m_laps.empty() ? at(now) : std::max(at(now), m_laps.back()));
  }
}

void Stopwatch::reset() { *this = {}; }

nlohmann::json Stopwatch::save() const {
  nlohmann::json saved{{"before", m_before.count()}, {"laps", nlohmann::json::array()}};
  for (const Length lap : m_laps) {
    saved["laps"].push_back(lap.count());
  }
  if (m_since.has_value()) {
    saved["since"] = {
        {"computer-start", m_since->computerStart}, {"boot", m_since->boot.count()}, {"wall", m_since->wall.count()}
    };
  }
  return saved;
}

Stopwatch Stopwatch::read(const nlohmann::json& saved) {
  try {
    Stopwatch read;
    read.m_before = std::max(Length{saved.at("before").get<std::int64_t>()}, Length::zero());
    for (const nlohmann::json& lap : saved.at("laps")) {
      const Length end{lap.get<std::int64_t>()};
      if (read.m_laps.size() == kMostLaps || end < (read.m_laps.empty() ? Length::zero() : read.m_laps.back())) {
        return {};
      }
      read.m_laps.push_back(end);
    }
    if (const auto since = saved.find("since"); since != saved.end()) {
      read.m_since = {
          .computerStart = since->at("computer-start").get<std::string>(),
          .boot = Length{since->at("boot").get<std::int64_t>()},
          .wall = Length{since->at("wall").get<std::int64_t>()}
      };
    }
    return read;
  } catch (const nlohmann::json::exception&) {
    return {};
  }
}

std::string Stopwatch::text(milliseconds length) {
  return std::format("{}.{}", seconds(length), std::max(length, Length::zero()).count() / 100 % 10);
}

std::string Stopwatch::seconds(milliseconds length) {
  const auto whole = std::chrono::floor<std::chrono::seconds>(std::max(length, Length::zero())).count();
  return whole < 3600 ? std::format("{}:{:02}", whole / 60, whole % 60)
                      : std::format("{}:{:02}:{:02}", whole / 3600, whole / 60 % 60, whole % 60);
}
