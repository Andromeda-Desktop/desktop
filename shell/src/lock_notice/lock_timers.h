#pragma once

#include "countdown/countdown.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// An alarm that rings.
struct LockAlarm {
  std::uint32_t id = 0;
  std::string name;
  std::chrono::milliseconds time{}; // it was set for, since the epoch
  std::int32_t snooze = 0;          // minutes; 0 = no snooze
  bool operator==(const LockAlarm&) const = default;
};

// A call in an app of this computer that rings.
struct LockCall {
  std::uint32_t id = 0;
  std::string caller;
  std::string app;
  bool declines = true; // the app gave it a button for that
  bool operator==(const LockCall&) const = default;
};

// The user's timers, alarms and calls as the lock screen sees them: the shell reads its own, `noctalia lock` reads
// Shell1. A timer and an alarm are answered without a password: what rings must not wait for one. A call is answered or
// declined once it is unlocked.
struct LockTimers {
  // The one that matters first leads (countdown::List::sorted()).
  std::function<std::vector<countdown::Item>()> list;
  std::function<void(std::uint32_t id)> stop;
  std::function<void(std::uint32_t id)> addMinute;
  // Those that ring now, the newest first.
  std::function<std::vector<LockAlarm>()> alarms;
  std::function<void(std::uint32_t id)> stopAlarm;
  std::function<void(std::uint32_t id)> snoozeAlarm;
  // The newest first.
  std::function<std::vector<LockCall>()> calls;
  std::function<void(std::uint32_t id)> answerCall;
  std::function<void(std::uint32_t id)> declineCall;
};
