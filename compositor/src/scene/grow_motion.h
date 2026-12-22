#pragma once

#include "core/animation.h"

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // Rulebook P10: a menu or popover Grows from its anchor and Returns toward it. Opening and closing turn into each
  // other from the size, opacity and speed on screen. Reduced motion keeps only the fade (7.8).
  class GrowMotion {
  public:
    void open(bool animate = true);
    void close(bool animate = true);
    // For a surface that only fades, as a tooltip does (7.3).
    void setFadeOnly(bool fadeOnly) { m_fadeOnly = fadeOnly; }
    // True when something moved; the owner then draws again, or hides once shown() is false.
    bool tick(double nowMsec);
    [[nodiscard]] bool animating() const { return m_scale.animating() || m_opacity.animating(); }
    // Open, or still fading out.
    [[nodiscard]] bool shown() const { return m_opacity.target() > 0.0 || m_opacity.animating(); }
    [[nodiscard]] double scale() const { return m_scale.current(); }
    [[nodiscard]] float opacity() const;
    // The point in layout coordinates that stays in place while the surface scales.
    void setAnchor(double x, double y) {
      m_anchorX = x;
      m_anchorY = y;
    }
    // Where a box of the surface at rest is drawn now.
    [[nodiscard]] wlr_box apply(const wlr_box& rest) const;

  private:
    AnimatedValue m_scale{1.0};
    AnimatedValue m_opacity{0.0};
    double m_anchorX = 0.0;
    double m_anchorY = 0.0;
    bool m_fadeOnly = false;
  };

} // namespace andromeda
