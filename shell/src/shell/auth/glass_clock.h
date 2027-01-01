#pragma once

#include "protocols/glass_role.h"
#include "render/core/glass_shape.h"

class Renderer;

// A drawn clock whose digits the compositor can show as glass (ClockGlassSync).
class GlassClock {
public:
  virtual ~GlassClock() = default;

  [[nodiscard]] virtual float clockGlassOpacity() const noexcept = 0;
  // From 0, clear glass, to 1, frosted.
  [[nodiscard]] virtual float clockGlassFrost() const noexcept { return 0.0F; }
  // The visible digits; empty where no glass is wanted.
  [[nodiscard]] virtual GlassCoverage clockGlassMask(Renderer& renderer) const = 0;
  // The distance map of clockGlassMask().
  [[nodiscard]] virtual GlassShape clockGlassShape(const GlassCoverage& mask) const { return glassShape(mask); }
  // The compositor draws the digits as glass, so their ink hides: the glass would blur it into its own colours.
  virtual void setClockGlassDrawn(bool drawn) = 0;
  // The ink the compositor names for text beside the glass (DskSurfaceClient::setOnGlassMaskInk): the date takes it.
  virtual void setClockGlassInk(glass::Ink ink, bool animate) = 0;
};
