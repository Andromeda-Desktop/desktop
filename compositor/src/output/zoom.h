#pragma once

#include "core/animation.h"
#include "wlr.h"

namespace andromeda {

  class Server;

  // The magnifier's factor on its way to the one asked for. It moves on a log scale, so each step looks the same size
  // at any factor, and a new step goes on from the factor and speed on screen.
  class ZoomMotion final : public Animatable {
  public:
    ZoomMotion(Server& server, Output& output);
    ~ZoomMotion() override;
    ZoomMotion(const ZoomMotion&) = delete;
    ZoomMotion& operator=(const ZoomMotion&) = delete;

    void to(double factor);
    [[nodiscard]] double target() const { return m_target; }
    [[nodiscard]] double shown() const;
    // True until the output rests unmagnified.
    [[nodiscard]] bool magnifies() const { return m_target > 1.0 || m_log.animating(); }

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override { return m_log.animating(); }
    [[nodiscard]] bool animatesOn(const Output* output) const override { return output == &m_output; }

  private:
    Server& m_server;
    Output& m_output;
    double m_target = 1.0;
    AnimatedValue m_log{0.0};
  };

  // The screen magnifier's view: the part of the output, in output-local layout coordinates, that fills the output
  // at `factor`. It is centered on the pointer and pushed inward at the edges so it never leaves the output.
  [[nodiscard]] wlr_fbox zoomBox(double pointerX, double pointerY, double width, double height, double factor);

  // Scales `box` (output-local layout coordinates, `scale` buffer pixels per unit) of `frame` up to fill a buffer from
  // `swapchain`, which then replaces the frame in `state`. `display` corrects the result for the display, or is null.
  // Returns false, leaving `state` as it was, if it cannot.
  bool renderZoom(
      wlr_renderer* renderer, wlr_swapchain* swapchain, wlr_output_state& state, const wlr_fbox& box, float scale,
      wlr_color_transform* display
  );

} // namespace andromeda
