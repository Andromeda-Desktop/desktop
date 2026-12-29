#pragma once

// What plays once on the lock screen as it comes up: the greeting, the Andromeda logo, or where that is
// off its eye alone.
struct LockIntro {
  bool greeting = false;
  bool logo = false;
  bool eye = false;
  [[nodiscard]] bool any() const noexcept { return greeting || logo || eye; }
};
