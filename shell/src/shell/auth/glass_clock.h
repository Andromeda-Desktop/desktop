#pragma once

#include "protocols/glass_role.h"
#include "render/core/glass_shape.h"

#include <functional>
#include <string>
#include <vector>

class Renderer;

// Draws the coverage a clock is judged on, on any thread.
using ClockFacesJob = std::function<std::vector<GlassCoverage>()>;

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
  // Names the clock's look and place, whatever time it shows.
  [[nodiscard]] virtual std::string clockPlace() const = 0;
  // clockGlassMask with each digit place showing 0, then 1 to 9, in the same box; none for a time written in words.
  [[nodiscard]] virtual ClockFacesJob clockGlassFaces(Renderer& renderer) const = 0;
  // The user's own words, which are theirs to hide: the faces are then the one coverage.
  [[nodiscard]] virtual bool clockIsWords() const noexcept { return false; }
  // The compositor draws the digits as glass, so their ink hides: the glass would blur it into its own colours.
  virtual void setClockGlassDrawn(bool drawn) = 0;
  // The ink the compositor names for text beside the glass (DskSurfaceClient::setOnGlassMaskInk): the date takes it.
  virtual void setClockGlassInk(glass::Ink ink, bool animate) = 0;
};
