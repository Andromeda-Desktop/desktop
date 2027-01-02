#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

// The processor time one plugin script may use over time, beside the budget of each call: it refills at 1/kShareDivisor
// of a core up to kBurst, so loading and short work are free. Spent, it stretches the script's update interval until the
// updates fit the refill, and gives the wanted interval back once half of it is there again. Only work the script
// causes itself is charged: what the user does is never counted or held back. The clock is the caller's.
class PluginCpuAllowance {
public:
  using Clock = std::chrono::steady_clock;
  using Nanos = std::chrono::nanoseconds;

  static constexpr int kShareDivisor = 100;
  static constexpr Nanos kBurst = std::chrono::milliseconds(600);
  // Spent without a break for this long, it is no burst: the user hears of it.
  static constexpr Nanos kTellAfter = std::chrono::seconds(60);
  static constexpr std::chrono::milliseconds kMaxInterval = std::chrono::minutes(1);

  // `update`: an update of the script, whose cost sets how far its interval stretches.
  void charge(Nanos cost, bool update, Clock::time_point now) {
    refill(now);
    // A debt past one burst would hold a script back long after it got cheap.
    m_left = std::max(m_left - cost, -kBurst);
    if (update) {
      m_updateCost = m_updateCost == Nanos::zero() ? cost : (m_updateCost * 3 + cost) / 4;
    }
    if (m_left < Nanos::zero() && !m_spentSince.has_value()) {
      m_spentSince = now;
    } else if (m_left >= kBurst / 2) {
      m_spentSince.reset();
    }
  }

  // Whether work that can be left out, such as a frame, waits for the refill.
  [[nodiscard]] bool spent(Clock::time_point now) {
    refill(now);
    return m_left < Nanos::zero();
  }

  [[nodiscard]] std::chrono::milliseconds interval(std::chrono::milliseconds wanted) const {
    if (!m_spentSince.has_value()) {
      return wanted;
    }
    // Deep in debt although its updates are stretched: what it spends comes from elsewhere, a stream it reads.
    const auto fits = m_left <= -kBurst / 2
        ? kMaxInterval
        : std::chrono::ceil<std::chrono::milliseconds>(m_updateCost * kShareDivisor);
    return std::max(wanted, std::min(fits, kMaxInterval));
  }

  // True once per script load.
  [[nodiscard]] bool takeNotice(Clock::time_point now) {
    if (m_told || !m_spentSince.has_value() || now - *m_spentSince < kTellAfter) {
      return false;
    }
    m_told = true;
    return true;
  }

private:
  void refill(Clock::time_point now) {
    if (m_last.has_value()) {
      m_left = std::min(kBurst, m_left + Nanos(now - *m_last) / kShareDivisor);
    }
    m_last = now;
  }

  Nanos m_left = kBurst;
  Nanos m_updateCost = Nanos::zero();
  std::optional<Clock::time_point> m_last;
  std::optional<Clock::time_point> m_spentSince;
  bool m_told = false;
};
