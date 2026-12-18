#pragma once

#include <cstdint>

namespace andromeda {

  // Placement and focus are separate. A lock changes this focus context,
  // not an app's existing window or reserved startup placement.
  struct ActivationContext {
    uint64_t lockEpoch = 0;
    bool unlocked = false;

    [[nodiscard]] constexpr bool current(ActivationContext now) const noexcept {
      return unlocked && now.unlocked && lockEpoch == now.lockEpoch;
    }
  };

} // namespace andromeda
