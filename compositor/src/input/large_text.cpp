#include "input/large_text.h"

#include <algorithm>

namespace andromeda {

  LargeText::Change LargeText::key(uintptr_t source, uint32_t code, Key key, bool pressed, uint64_t time) {
    if (pressed) {
      m_keys.insert_or_assign({source, code}, key);
    } else {
      m_keys.erase({source, code});
    }
    return settle(!pressed, time);
  }

  LargeText::Change LargeText::button(uintptr_t source, uint32_t code, bool pressed, uint64_t time) {
    if (pressed) {
      m_buttons.emplace(source, code);
    } else {
      m_buttons.erase({source, code});
    }
    return settle(!pressed, time);
  }

  LargeText::Change LargeText::otherInput() {
    if (m_keys.empty() && m_buttons.empty()) {
      return {};
    }
    m_hold = Hold::Spoiled;
    return end();
  }

  void LargeText::moved(int x, int y, uint64_t time) {
    if (x == m_x && y == m_y) {
      return;
    }
    m_x = x;
    m_y = y;
    m_movedAt = time;
  }

  std::optional<uint64_t> LargeText::wake() const {
    std::optional<uint64_t> wake = due();
    if (awaiting()) {
      wake = wake ? std::min(*wake, m_deadline) : m_deadline;
    }
    return wake;
  }

  LargeText::Change LargeText::expired(uint64_t time, Place place) {
    if (awaiting() && time >= m_deadline) {
      m_view = fallback(place);
    }
    const std::optional<uint64_t> at = due();
    if (!at || time < *at) {
      return {};
    }
    m_asked = {m_x, m_y};
    // No answer to an earlier question counts from here on.
    if (++m_serial == 0) {
      ++m_serial;
    }
    switch (place) {
    case Place::Window:
      m_view = magnified() ? View::LensAsked : View::Asked;
      m_deadline = time + kAnswerMs;
      m_open = true;
      return {.end = false, .ask = m_serial};
    case Place::TextOnly:
      // Nothing waits for the answer: without one nothing else shows either.
      m_view = View::Nothing;
      m_open = true;
      return {.end = false, .ask = m_serial};
    case Place::Picture:
      m_view = View::Lens;
      return {.end = std::exchange(m_open, false), .ask = 0};
    case Place::Blocked:
      m_view = View::Nothing;
      return {.end = std::exchange(m_open, false), .ask = 0};
    }
    return {};
  }

  LargeText::View LargeText::fallback(Place place) {
    switch (place) {
    case Place::Window:
    case Place::Picture:
      return View::Lens;
    case Place::TextOnly:
    case Place::Blocked:
      break;
    }
    return View::Nothing;
  }

  void LargeText::answer(uint32_t serial, bool shown, Place place) {
    if (serial != m_serial) {
      return;
    }
    switch (m_view) {
    case View::Asked:
    case View::LensAsked:
      m_view = shown ? View::Card : fallback(place);
      break;
    case View::Lens:
      // Late, but the shell shows the text: not twice.
      if (shown) {
        m_view = View::Card;
      }
      break;
    case View::Nothing:
    case View::Card:
      break;
    }
  }

  LargeText::Change LargeText::buttonsLost(uint64_t time) {
    if (m_buttons.empty()) {
      return {};
    }
    m_buttons.clear();
    return settle(true, time);
  }

  LargeText::Change LargeText::reset() {
    m_keys.clear();
    m_buttons.clear();
    m_hold = Hold::Idle;
    return end();
  }

  LargeText::Change LargeText::settle(bool released, uint64_t time) {
    bool super = false;
    bool control = false;
    bool other = !m_buttons.empty();
    for (const auto& [id, key] : m_keys) {
      switch (key) {
      case Key::Super:
        super = true;
        break;
      case Key::Control:
        control = true;
        break;
      case Key::Other:
        other = true;
        break;
      }
    }
    const Hold before = m_hold;
    if (m_keys.empty() && m_buttons.empty()) {
      m_hold = Hold::Idle;
    } else if (other || before == Hold::Spoiled) {
      m_hold = Hold::Spoiled;
    } else {
      m_hold = super && control ? Hold::Armed : Hold::Idle;
    }
    if (m_hold == Hold::Armed && (before != Hold::Armed || released)) {
      m_since = time;
    }
    // Every release ends what shows, also one that leaves both held.
    return released || m_hold != Hold::Armed ? end() : Change{};
  }

  LargeText::Change LargeText::end() {
    m_view = View::Nothing;
    m_asked.reset();
    return {.end = std::exchange(m_open, false), .ask = 0};
  }

  std::optional<uint64_t> LargeText::due() const {
    if (m_hold != Hold::Armed || m_asked == std::pair{m_x, m_y}) {
      return std::nullopt;
    }
    return std::max(m_since + kHoldMs, m_movedAt + kRestMs);
  }

} // namespace andromeda
