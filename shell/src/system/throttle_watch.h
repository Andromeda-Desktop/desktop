#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

// Whether the processor slows itself for heat, from Intel's counters for the package: `spells` rises when a spell of
// throttling starts, `totalMs` only when one ends.
class ThrottleWatch {
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::seconds kStands{8};
  // A start that came together with an end may still run, or be over.
  static constexpr std::chrono::seconds kUnsure{30};
  // No spell runs on a processor this cool; one too short to add time would otherwise never end.
  static constexpr double kCool = 90.0;

  // `celsius` is nullopt while nobody reads the temperature: a running spell is then not told.
  [[nodiscard]] bool
  sample(Clock::time_point now, std::uint64_t totalMs, std::uint64_t spells, std::optional<double> celsius) {
    if (m_at) {
      const bool ended = totalMs > m_totalMs;
      const auto passed = std::chrono::duration_cast<std::chrono::milliseconds>(now - *m_at).count();
      // A tenth of the time or more is felt. After a gap, the time says nothing about now.
      if (ended && now - *m_at < kStands && (totalMs - m_totalMs) * 10 >= static_cast<std::uint64_t>(passed)) {
        m_feltAt = now;
      }
      if (spells > m_spells) {
        m_openUntil = ended ? now + kUnsure : Clock::time_point::max();
      } else if (ended) {
        m_openUntil.reset();
      }
    }
    m_at = now;
    m_totalMs = totalMs;
    m_spells = spells;
    if (celsius && *celsius < kCool) {
      m_openUntil.reset();
    }
    const bool open = celsius && m_openUntil && now < *m_openUntil;
    if (open) {
      m_feltAt = now;
    }
    return m_feltAt && now - *m_feltAt < kStands;
  }

private:
  std::optional<Clock::time_point> m_at;
  std::optional<Clock::time_point> m_feltAt;
  std::optional<Clock::time_point> m_openUntil;
  std::uint64_t m_totalMs = 0;
  std::uint64_t m_spells = 0;
};
