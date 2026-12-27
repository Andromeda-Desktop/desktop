#pragma once

namespace floating_sidebar {

[[nodiscard]] constexpr float reservedWidth(bool floating, float width, float shown) {
  return floating ? 0.0F : width * shown;
}

// At zero progress the card ends exactly at the stationary viewport's left edge.
[[nodiscard]] constexpr float slideOffset(float width, float progress) { return -width * (1.0F - progress); }

[[nodiscard]] constexpr bool overSlidingPanel(float viewportX, float width, float progress) {
  return viewportX >= 0.0F && viewportX < width + slideOffset(width, progress);
}

enum class Hover { Hold, Reveal, Hide };
// Geometry and focus are passed separately: an edge hover can reveal but must never steal a pressed gesture.
[[nodiscard]] constexpr Hover decide(bool shown, bool pinned, bool blocked, bool overPanel, bool atEdge,
                                     bool suppressed = false) {
  if (pinned || blocked || (shown && (overPanel || atEdge))) {
    return Hover::Hold;
  }
  if (shown) {
    return Hover::Hide;
  }
  return !suppressed && (atEdge || overPanel) ? Hover::Reveal : Hover::Hold;
}

enum class TimerAction { Cancel, Wait, Restart, Commit };
[[nodiscard]] constexpr TimerAction timerAction(Hover desired, Hover pending, bool timerActive, bool timerFired) {
  if (desired == Hover::Hold) {
    return TimerAction::Cancel;
  }
  if (desired == pending) {
    if (timerFired) {
      return TimerAction::Commit;
    }
    if (timerActive) {
      return TimerAction::Wait;
    }
  }
  return TimerAction::Restart;
}

} // namespace floating_sidebar
