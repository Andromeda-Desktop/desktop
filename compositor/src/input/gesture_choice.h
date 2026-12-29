#pragma once

#include "settings/gesture_settings.h"

#include <cmath>
#include <cstdint>

namespace andromeda {

  // What a swipe or pinch does once "auto" is settled. `horizontal` is the way the fingers go, `workspacesHorizontal`
  // the way the output's workspaces run.
  [[nodiscard]] inline GestureUse
  swipeUse(const GesturesSettings& gestures, uint32_t fingers, bool horizontal, bool workspacesHorizontal) {
    const GestureSettings& gesture = fingers == 4 ? (horizontal ? gestures.fourHorizontal : gestures.fourVertical)
                                                  : (horizontal ? gestures.threeHorizontal : gestures.threeVertical);
    if (gesture.use != GestureUse::Auto) {
      return gesture.use;
    }
    if (fingers == 4) {
      return horizontal ? GestureUse::None : GestureUse::Overview;
    }
    return horizontal == workspacesHorizontal ? GestureUse::Workspaces : GestureUse::Windows;
  }

  [[nodiscard]] inline GestureUse pinchUse(const GesturesSettings& gestures) {
    return gestures.fourPinch.use == GestureUse::Auto ? GestureUse::Overview : gestures.fourPinch.use;
  }

  // Finger travel turned into runs of a gesture's actions: one run once the travel is clearly meant, then, for an
  // action that repeats, one more per further step either way.
  class ActionTravel {
  public:
    static constexpr double kFirstPx = 60.0;
    static constexpr double kStepPx = 40.0;

    void reset(bool repeats) { *this = {}, m_repeats = repeats; }

    // Runs `delta` more travel adds: positive for the action of the positive way (right, down, outward).
    [[nodiscard]] int push(double delta) {
      m_travel += delta;
      int runs = 0;
      if (!m_ran) {
        if (std::abs(m_travel) < kFirstPx) {
          return 0;
        }
        m_ran = true;
        runs = m_travel > 0 ? 1 : -1;
        m_travel -= runs * kFirstPx;
      }
      if (!m_repeats) {
        return runs;
      }
      const double steps = std::trunc(m_travel / kStepPx);
      m_travel -= steps * kStepPx;
      return runs + static_cast<int>(steps);
    }

  private:
    double m_travel = 0;
    bool m_repeats = false;
    bool m_ran = false;
  };

} // namespace andromeda
