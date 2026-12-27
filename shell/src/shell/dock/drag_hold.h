#pragma once

#include "core/timer_manager.h"

#include <chrono>
#include <functional>
#include <string>
#include <string_view>

namespace shell::dock {

  // How long a drag rests on an app before its window comes up, and before an app that is not open starts. Starting takes
  // longer, since it cannot be undone by moving on.
  inline constexpr auto kHoldRaise = std::chrono::milliseconds(500);
  inline constexpr auto kHoldStart = std::chrono::milliseconds(1000);

  // A drag that rests on one place opens it, once per stay. A resting pointer sends no motion, so a timer counts.
  class DragHold {
  public:
    // The drag is over `place` now, "" = over nothing that opens. Moving within a place does not start over.
    void over(std::string_view place, std::chrono::milliseconds wait, std::function<void()> open) {
      if (place == m_place) {
        return;
      }
      m_place = place;
      if (m_place.empty()) {
        m_timer.stop();
      } else {
        m_timer.start(wait, std::move(open));
      }
    }
    void end() { over({}, {}, {}); }

  private:
    std::string m_place;
    Timer m_timer;
  };

} // namespace shell::dock
