#pragma once

#include <algorithm>
#include <chrono>

// The lock screen's own limit on wrong passwords, for a computer where pam_faillock cannot count them: it says nothing
// when it refuses, so a wrong password past its limit without its notice means that nothing else holds.
class PasswordPause {
public:
  static constexpr std::chrono::seconds kFirst{30};
  static constexpr std::chrono::seconds kLongest{600}; // pam_faillock's default `unlock_time`

  // `past` counts the wrong passwords beyond the limit, from 1. Each one doubles the wait.
  void rejected(std::chrono::milliseconds now, int past) {
    std::chrono::seconds wait = kFirst;
    for (int i = 1; i < past && wait < kLongest; ++i) {
      wait *= 2;
    }
    m_until = now + std::min(wait, kLongest);
  }
  void clear() { m_until = {}; }
  // Rounded up; zero when a password may be tried.
  [[nodiscard]] std::chrono::seconds left(std::chrono::milliseconds now) const {
    return now >= m_until ? std::chrono::seconds{0} : std::chrono::ceil<std::chrono::seconds>(m_until - now);
  }

private:
  std::chrono::milliseconds m_until{0};
};
