#pragma once

// What plays once on the lock screen as it comes up: the greeting, the Andromeda logo, or both.
struct LockIntro {
  bool greeting = false;
  bool logo = false;
  [[nodiscard]] bool any() const noexcept { return greeting || logo; }
};
