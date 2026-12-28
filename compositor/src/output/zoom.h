#pragma once

#include "core/animation.h"
#include "output/zoom_view.h"
#include "wlr.h"

#include <array>
#include <memory>
#include <optional>

namespace andromeda {

  class Output;
  class OutputFrame;
  struct ModelContext;

  struct BufferUnlock {
    void operator()(wlr_buffer* buffer) const { wlr_buffer_unlock(buffer); }
  };

  // What a magnified frame was drawn from.
  struct ZoomFrame {
    ZoomPlacement placement;
    bool lens = false; // the rest of the screen shows as it is
    // The frame before magnifying: captures and the theme fade read it.
    std::unique_ptr<wlr_buffer, BufferUnlock> plain;
  };

  // One output's magnifier: the factor and the view on their way to what was asked for, and the pass that draws them.
  // The factor moves on a log scale, so each step looks the same size at any factor, and a new step goes on from the
  // factor and speed on screen.
  class OutputZoom final : public Animatable {
  public:
    OutputZoom(const ModelContext& model, Output& output, OutputFrame& frame);
    ~OutputZoom() override;
    OutputZoom(const OutputZoom&) = delete;
    OutputZoom& operator=(const OutputZoom&) = delete;

    void set(double factor, ZoomStyle style, ZoomPointer pointer);
    // Layout coordinates.
    void movePointer(double lx, double ly, bool absolute);
    void warpPointer(double lx, double ly);
    void follow(const wlr_fbox& rect);
    [[nodiscard]] bool pointerDisplaced() const { return magnifies() && m_view.pointerDisplaced(); }

    [[nodiscard]] double target() const { return m_target; }
    [[nodiscard]] double shown() const;
    // True until the output rests unmagnified.
    [[nodiscard]] bool magnifies() const { return m_target > 1.0 || m_log.animating(); }
    [[nodiscard]] bool lens() const { return m_style == ZoomStyle::Lens; }
    // What the screen shows now, in output-local logical pixels.
    [[nodiscard]] ZoomPlacement placement() const;
    // Turns a point the user points at on the screen into the content shown there.
    void contentAt(double& lx, double& ly) const;

    // Replaces the frame in `state` with the magnified one; nothing when it stays as it is.
    [[nodiscard]] std::optional<ZoomFrame> draw(wlr_output_state& state);

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override { return output == &m_output; }

  private:
    // Changes the view and travels from what shows now to what it shows then.
    template <typename Change> void glide(const Change& change);
    void updateScreen();
    void show();
    void redraw();
    [[nodiscard]] bool render(wlr_buffer* target, wlr_buffer* plain, const ZoomPlacement& shown) const;

    const ModelContext& m_model;
    Output& m_output;
    OutputFrame& m_frame;
    ZoomView m_view;
    ZoomStyle m_style = ZoomStyle::Full;
    double m_target = 1.0;
    AnimatedValue m_log{0.0};
    // Source x and y, destination x and y: how far what shows still is from the view's placement.
    std::array<AnimatedValue, 4> m_offset;
    bool m_magnified = false;
    wlr_swapchain* m_swapchain = nullptr;
  };

} // namespace andromeda
