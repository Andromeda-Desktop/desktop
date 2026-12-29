#pragma once

#include <chrono>

namespace andromeda {

  // When a consent panel takes a yes. The client that asks picks the moment, so a key that the user was already pressing
  // for it (Enter in a game or a form) must not answer: a yes counts only after a quiet second on a lit screen.
  class ConsentGuard {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kQuiet{1000};

    void asked(Clock::time_point now) { m_quietSince = now; }

    // A yes that comes too soon starts the quiet time again.
    [[nodiscard]] bool takesYes(Clock::time_point now, bool seen) {
      if (seen && now - m_quietSince >= kQuiet) {
        return true;
      }
      m_quietSince = now;
      return false;
    }

  private:
    Clock::time_point m_quietSince;
  };

} // namespace andromeda
