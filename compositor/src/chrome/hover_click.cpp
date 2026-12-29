#include "chrome/hover_click.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>

namespace andromeda {

  namespace {
    constexpr uint64_t kSteps = 4;

    constexpr uint8_t bit(HoverHold hold) { return static_cast<uint8_t>(1U << static_cast<uint8_t>(hold)); }

    void click(HoverClick::Buttons& out, uint32_t code) {
      out.push_back({.code = code, .down = true});
      out.push_back({.code = code, .down = false});
    }

    // When step `index` (0 to kSteps) of the stepped ring starts.
    uint64_t stepStart(uint64_t index, uint64_t delay) {
      const uint64_t start = hoverRingStart(delay);
      return start + (delay - start) * index / kSteps;
    }

    uint64_t stepAt(uint64_t elapsed, uint64_t delay) {
      uint64_t index = 0;
      while (index + 1 < kSteps && elapsed >= stepStart(index + 1, delay)) {
        ++index;
      }
      return index;
    }
  } // namespace

  uint64_t hoverRingStart(uint64_t delay) { return (delay * 3 + 9) / 10; }

  double hoverRingFill(uint64_t elapsed, uint64_t delay, bool steps) {
    if (steps) {
      return static_cast<double>(stepAt(elapsed, delay) + 1) / kSteps;
    }
    const uint64_t start = hoverRingStart(delay);
    if (elapsed <= start || delay <= start) {
      return 0.0;
    }
    return std::min(static_cast<double>(elapsed - start) / static_cast<double>(delay - start), 1.0);
  }

  uint64_t hoverRingNextStep(uint64_t elapsed, uint64_t delay) { return stepStart(stepAt(elapsed, delay) + 1, delay); }

  HoverClick::Buttons HoverClick::configure(bool enabled, int delayMs) {
    Buttons out;
    m_delay = static_cast<uint64_t>(delayMs);
    if (!enabled) {
      disarm(out);
      m_choice = HoverChoice::Left;
      m_sticky = false;
      m_paused = false;
    } else if (!m_enabled) {
      disarm(out);
    }
    m_enabled = enabled;
    return out;
  }

  void HoverClick::moved(double x, double y, uint64_t time) {
    m_x = x;
    m_y = y;
    if (!m_enabled || (m_holds & ~bit(HoverHold::MouseKey)) != 0 || (m_paused && !m_locked && !m_onPanel)) {
      // Moves do not arm here, so no old count waits for the hold or the pause to end.
      Buttons none;
      disarm(none);
      return;
    }
    if (std::hypot(x - m_anchorX, y - m_anchorY) <= kRestRadius) {
      return;
    }
    anchor();
    m_since = time;
    switch (m_state) {
    case State::Waiting:
      m_state = State::Resting;
      break;
    case State::Dragging:
      m_state = State::DragResting;
      break;
    case State::Resting:
    case State::DragResting:
      break;
    }
  }

  void HoverClick::warped(double x, double y) {
    m_x = x;
    m_y = y;
    anchor();
    switch (m_state) {
    case State::Resting:
      m_state = State::Waiting;
      break;
    case State::DragResting:
      m_state = State::Dragging;
      break;
    case State::Waiting:
    case State::Dragging:
      break;
    }
  }

  HoverClick::Buttons HoverClick::hold(HoverHold hold, bool on, uint64_t time) {
    Buttons out;
    const bool was = (m_holds & bit(hold)) != 0;
    if (on == was) {
      return out;
    }
    m_holds = static_cast<uint8_t>(on ? m_holds | bit(hold) : m_holds & ~bit(hold));
    if (!on) {
      if (m_holds == 0) {
        m_since = time;
      }
      return out;
    }
    switch (hold) {
    case HoverHold::Button:
    case HoverHold::Touch:
    case HoverHold::PointerLock:
    case HoverHold::Capture:
    case HoverHold::LargeText:
      disarm(out);
      break;
    case HoverHold::MouseKey:
      break;
    }
    return out;
  }

  HoverClick::Buttons HoverClick::expired(uint64_t time, bool onPanel) {
    Buttons out;
    m_onPanel = onPanel;
    const std::optional<Count> running = count();
    if (!running || time < running->since + running->delay) {
      return out;
    }
    switch (m_state) {
    case State::Resting: {
      // The panel and the lock screen take a left click, which does not use up the chosen one.
      const bool plain = m_onPanel || m_locked;
      switch (plain ? HoverChoice::Left : m_choice) {
      case HoverChoice::Left:
        click(out, BTN_LEFT);
        break;
      case HoverChoice::Right:
        click(out, BTN_RIGHT);
        break;
      case HoverChoice::Double:
        click(out, BTN_LEFT);
        click(out, BTN_LEFT);
        break;
      case HoverChoice::Drag:
        out.push_back({.code = BTN_LEFT, .down = true});
        m_state = State::Dragging;
        anchor();
        return out;
      }
      if (!plain) {
        spendChoice();
      }
      break;
    }
    case State::DragResting:
      out.push_back({.code = BTN_LEFT, .down = false});
      spendChoice();
      break;
    case State::Waiting:
    case State::Dragging:
      return out;
    }
    m_state = State::Waiting;
    anchor();
    return out;
  }

  HoverClick::Buttons HoverClick::choose(HoverChoice choice) {
    Buttons out;
    release(out);
    m_sticky = choice == m_choice && choice != HoverChoice::Left;
    m_choice = choice;
    m_paused = false;
    return out;
  }

  HoverClick::Buttons HoverClick::togglePause() {
    Buttons out;
    release(out);
    m_paused = !m_paused;
    return out;
  }

  HoverClick::Buttons HoverClick::setLocked(bool locked) {
    Buttons out;
    disarm(out);
    m_locked = locked;
    if (locked) {
      m_choice = HoverChoice::Left;
      m_sticky = false;
    }
    return out;
  }

  void HoverClick::panelGone() {
    // The same end of a count as a warp: the pointer now rests on what was under the panel.
    warped(m_x, m_y);
    m_onPanel = false;
  }

  HoverClick::Buttons HoverClick::shellGone() {
    Buttons out;
    disarm(out);
    m_onPanel = false;
    m_choice = HoverChoice::Left;
    m_sticky = false;
    m_paused = false;
    return out;
  }

  HoverClick::Buttons HoverClick::reset() {
    Buttons out;
    disarm(out);
    m_holds = 0;
    return out;
  }

  std::optional<HoverClick::Count> HoverClick::count() const {
    if (!m_enabled || m_holds != 0 || (m_paused && !m_locked && !m_onPanel)) {
      return std::nullopt;
    }
    switch (m_state) {
    case State::Resting:
    case State::DragResting:
      return Count{.since = m_since, .delay = m_delay};
    case State::Waiting:
    case State::Dragging:
      break;
    }
    return std::nullopt;
  }

  void HoverClick::anchor() {
    m_anchorX = m_x;
    m_anchorY = m_y;
  }

  void HoverClick::release(Buttons& out) {
    if (m_state == State::Dragging || m_state == State::DragResting) {
      out.push_back({.code = BTN_LEFT, .down = false});
      m_state = State::Waiting;
      anchor();
    }
  }

  void HoverClick::disarm(Buttons& out) {
    release(out);
    m_state = State::Waiting;
    anchor();
  }

  void HoverClick::spendChoice() {
    if (!m_sticky) {
      m_choice = HoverChoice::Left;
    }
  }

} // namespace andromeda
