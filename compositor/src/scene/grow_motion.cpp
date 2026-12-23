#include "scene/grow_motion.h"

#include "config/config.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  void GrowMotion::open(bool animate) {
    const bool reduced = m_fadeOnly || config().appearance.reduceMotion;
    if (!animate || !config().animation.enabled) {
      m_scale.snap(1.0);
      m_opacity.snap(1.0);
      return;
    }
    if (!shown()) {
      m_opacity.snap(0.0);
      m_scale.snap(reduced ? 1.0 : Tokens::motionFaceScale);
    }
    if (reduced) {
      m_scale.snap(1.0);
    } else if (m_scale.target() != 1.0) {
      m_scale.steerSpring(1.0, motionSpring(Tokens::springOpen));
    }
    if (m_opacity.target() != 1.0) {
      m_opacity.steerSpring(1.0, motionSpring(Tokens::springFade));
    }
  }

  void GrowMotion::close(bool animate) {
    if (!animate || !config().animation.enabled) {
      m_scale.snap(1.0);
      m_opacity.snap(0.0);
      return;
    }
    if (m_opacity.target() == 0.0) {
      return;
    }
    if (m_fadeOnly || config().appearance.reduceMotion) {
      m_scale.snap(m_scale.current());
    } else {
      m_scale.steerSpring(Tokens::motionReturnScale, motionSpring(Tokens::springClose));
    }
    m_opacity.steerSpring(0.0, motionSpring(Tokens::springFadeOut));
  }

  bool GrowMotion::tick(double nowMsec) {
    // Rulebook 7.1 rule 9: a scale ends within a pixel of the largest menu, an opacity within an 8-bit level.
    constexpr double kLargestPx = 1000.0;
    const bool scaled = m_scale.tick(nowMsec);
    if (scaled) {
      static_cast<void>(m_scale.finishSpringTail(kLargestPx));
    }
    const bool faded = m_opacity.tick(nowMsec);
    if (faded) {
      static_cast<void>(m_opacity.finishSpringTail(255.0));
    }
    if (!shown()) {
      m_scale.snap(1.0);
    }
    return scaled || faded;
  }

  float GrowMotion::opacity() const { return static_cast<float>(std::clamp(m_opacity.current(), 0.0, 1.0)); }

  wlr_box GrowMotion::apply(const wlr_box& rest) const {
    const double k = scale();
    const auto at = [k](double value, double anchor) { return static_cast<int>(std::lround(anchor + (value - anchor) * k)); };
    // Edges, not sizes, are rounded, so parts that touch at rest still touch.
    const int left = at(rest.x, m_anchorX);
    const int top = at(rest.y, m_anchorY);
    return {
        left, top, std::max(1, at(rest.x + rest.width, m_anchorX) - left),
        std::max(1, at(rest.y + rest.height, m_anchorY) - top)
    };
  }

} // namespace andromeda
