#include "input/pointer_shake.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  bool PointerShake::move(uint32_t timeMsec, double x, double y) {
    const Point point{.timeMsec = timeMsec, .x = x, .y = y};
    // The newest point follows the pointer until the step it belongs to is over.
    if (m_points.size() >= 2 && timeMsec - m_points[m_points.size() - 2].timeMsec < kStepMsec) {
      m_points.back() = point;
      return m_shaking;
    }
    // Unsigned, so the 49-day wrap of the event clock is a step like any other, and a clock that went back forgets all.
    std::erase_if(m_points, [timeMsec](const Point& old) { return timeMsec - old.timeMsec > kWindowMsec; });
    m_points.push_back(point);

    double distance = 0.0;
    double left = x;
    double right = x;
    double top = y;
    double bottom = y;
    for (std::size_t i = 0; i + 1 < m_points.size(); ++i) {
      const Point& from = m_points[i];
      const Point& to = m_points[i + 1];
      distance += std::hypot(to.x - from.x, to.y - from.y);
      left = std::min(left, from.x);
      right = std::max(right, from.x);
      top = std::min(top, from.y);
      bottom = std::max(bottom, from.y);
    }
    const double extent = std::hypot(right - left, bottom - top);
    m_turns = extent < kMinExtent ? 0.0 : distance / extent;
    m_shaking = m_turns >= (m_shaking ? kKeepTurns : kStartTurns);
    return m_shaking;
  }

  void PointerShake::reset() {
    m_points.clear();
    m_turns = 0.0;
    m_shaking = false;
  }

} // namespace andromeda
