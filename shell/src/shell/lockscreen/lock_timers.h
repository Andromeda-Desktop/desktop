#pragma once

#include "countdown/countdown.h"

#include <cstdint>
#include <functional>
#include <vector>

// The user's timers as the lock screen sees them: the shell reads its own, `noctalia lock` reads Shell1.
struct LockTimers {
  // The one that matters first leads (countdown::List::sorted()).
  std::function<std::vector<countdown::Item>()> list;
  // Neither asks for a password: a ringing timer must not wait for one.
  std::function<void(std::uint32_t id)> stop;
  std::function<void(std::uint32_t id)> addMinute;
};
