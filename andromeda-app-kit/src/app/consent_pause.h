#pragma once

#include <algorithm>
#include <chrono>

// When a window that asks for another app takes a yes. That app picks the moment the window opens, so a key or a click
// that was meant for what was there before must not answer: a yes counts only after a quiet moment with the focus.
class ConsentPause {
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds kQuiet{700};

  // A yes that comes too soon starts the quiet time again. `focusedAt` is AppWindow::focusedAt().
  [[nodiscard]] bool takesYes(Clock::time_point focusedAt, Clock::time_point now = Clock::now()) {
    if (focusedAt != Clock::time_point{} && now - std::max(focusedAt, m_from) >= kQuiet) {
      return true;
    }
    m_from = now;
    return false;
  }
  // The window asks something new.
  void restart(Clock::time_point now = Clock::now()) { m_from = now; }

private:
  Clock::time_point m_from;
};
