#pragma once

#include "shell/lockscreen/lock_screen.h"
#include "shell/session/session_action_runner.h"

#include <functional>
#include <utility>

// `screen` must outlive whatever holds the result.
[[nodiscard]] inline SessionLock sessionLockOf(LockScreen& screen) {
  return {
      .lock = [&screen] { return screen.lock(); },
      .lockDown = [&screen] { return screen.lockDown(); },
      .runAfterLocked = [&screen](std::function<void()> then) { screen.runAfterSessionLocked(std::move(then)); },
      .prepareForSleep = [&screen] { screen.prepareForSleep(); },
  };
}
