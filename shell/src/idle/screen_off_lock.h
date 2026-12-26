#pragma once

#include <chrono>
#include <cstdint>

// lockscreen.lock_after_screen_off: the session locks once every screen has been off for kDelay, whatever turned them
// off (idle, a key, IPC). Pure: the caller feeds events and runs one timer, on exactly while waiting().
class ScreenOffLock {
public:
  // A key press right after the screen goes dark brings the desktop back without a password.
  static constexpr std::chrono::seconds kDelay{5};

  void setScreenOn(bool on) {
    if (on) {
      m_phase = Phase::ScreenOn;
    } else if (m_phase == Phase::ScreenOn) {
      m_phase = Phase::Waiting;
    }
  }

  // An unlock from elsewhere (phone, loginctl) behind a dark screen: the next one to wake it still needs the password.
  void onUnlocked() {
    if (m_phase == Phase::Requested) {
      m_phase = Phase::Waiting;
    }
  }

  // kDelay ran out: lock now.
  void onDelayElapsed() {
    if (m_phase == Phase::Waiting) {
      m_phase = Phase::Requested;
    }
  }

  [[nodiscard]] bool waiting() const noexcept { return m_phase == Phase::Waiting; }
  [[nodiscard]] bool screenOn() const noexcept { return m_phase == Phase::ScreenOn; }

private:
  enum class Phase : std::uint8_t { ScreenOn, Waiting, Requested };
  Phase m_phase = Phase::ScreenOn;
};
