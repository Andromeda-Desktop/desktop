#pragma once

#include "core/timer_manager.h"
#include "shell/auth/glass_clock.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

// A clock whose glass is shaped on a worker, since that takes longer than a frame for large digits. While a shape is
// being made the clock keeps the glass it has; a clock that shows none is shaped at once. It is moving_glass while its
// look or its place keeps changing.
class ClockShaper final : public GlassClock {
public:
  ClockShaper() = default;
  ClockShaper(const ClockShaper&) = delete;
  ClockShaper& operator=(const ClockShaper&) = delete;

  // It outlives its use here. `alone`: nothing else shares its glass, which has one size of pixel.
  void setClock(GlassClock& clock, bool alone);
  // Runs when a new shape is there, or is due: clockGlassMask() gives it from then on.
  void setOnReady(std::function<void()> ready) { m_ready = std::move(ready); }

  [[nodiscard]] float clockGlassOpacity() const noexcept override { return m_clock->clockGlassOpacity(); }
  [[nodiscard]] float clockGlassFrost() const noexcept override { return m_clock->clockGlassFrost(); }
  [[nodiscard]] GlassCoverage clockGlassMask(Renderer& renderer) const override;
  // Of the last clockGlassMask().
  [[nodiscard]] GlassShape clockGlassShape(const GlassCoverage& mask) const override;
  void setClockGlassDrawn(bool drawn) override { m_clock->setClockGlassDrawn(drawn); }
  void setClockGlassInk(glass::Ink ink, bool animate) override { m_clock->setClockGlassInk(ink, animate); }

private:
  struct Shaped {
    // As the clock gave it, and as it is shown.
    GlassCoverage source;
    GlassCoverage mask;
    GlassShape shape;
    [[nodiscard]] bool coarse() const noexcept { return mask.pixelWidth != source.pixelWidth; }
  };
  [[nodiscard]] static Shaped shaped(GlassCoverage source, bool moving);
  void start(GlassCoverage source, bool moving) const;

  GlassClock* m_clock = nullptr;
  bool m_alone = true;
  std::function<void()> m_ready;
  // Glass of the last clockGlassMask() that was not empty.
  mutable Shaped m_shaped;
  mutable bool m_shows = false;
  mutable bool m_working = false;
  // Counts what was shaped at once: a job begun before that is out of date.
  mutable std::uint64_t m_turn = 0;
  // Runs while the look keeps changing.
  mutable Timer m_rest;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
