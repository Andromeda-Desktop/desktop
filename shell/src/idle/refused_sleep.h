#pragma once

#include "config/config_types.h"

#include <optional>
#include <utility>

// The sleep of an idle rule that was refused because a program blocks sleep (a backup, an update). An idle rule fires
// once until someone comes back, so the sleep is kept here and runs when the last blocker is gone.
class RefusedSleep {
public:
  void refused(IdleActionRequest action) { m_action = std::move(action); }
  // Someone is at the computer: the idle rule counts anew.
  void drop() { m_action.reset(); }
  // `blocked`: a program blocks sleep now. The sleep to run, once for each time the blocks end.
  [[nodiscard]] std::optional<IdleActionRequest> onBlocked(bool blocked) {
    const bool ended = m_blocked && !blocked;
    m_blocked = blocked;
    return ended ? std::exchange(m_action, std::nullopt) : std::nullopt;
  }

private:
  bool m_blocked = false;
  std::optional<IdleActionRequest> m_action;
};
