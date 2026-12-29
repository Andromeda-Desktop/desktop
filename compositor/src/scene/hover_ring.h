#pragma once

#include "core/animation.h"

#include <cstdint>

struct wlr_output;
struct wlr_scene_buffer;

namespace andromeda {

  class AnimationLoop;
  class Output;
  class SceneLayers;
  class Screens;

  // The ring around the pointer that fills while hover to click counts.
  class HoverRing : public Animatable {
  public:
    HoverRing(AnimationLoop& loop, const SceneLayers& layers, const Screens& screens);
    ~HoverRing() override;
    HoverRing(const HoverRing&) = delete;
    HoverRing& operator=(const HoverRing&) = delete;

    // Centred on (x, y) in layout coordinates, for a count that started at `since` and runs `delay`. With `steps` it
    // is redrawn only by show(), else it fills with the frames.
    void show(double x, double y, uint64_t since, uint64_t delay, bool steps);
    void hide();

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override;

  private:
    void draw(double fill);

    AnimationLoop& m_loop;
    const SceneLayers& m_layers;
    const Screens& m_screens;
    wlr_scene_buffer* m_node = nullptr; // only while shown
    wlr_output* m_output = nullptr;     // under the pointer, compared and never followed
    uint64_t m_since = 0;
    uint64_t m_delay = 0;
    bool m_steps = false;
    double m_fill = 0;
    int m_size = 0;   // logical
    int m_pixels = 0; // of the drawn buffer, 0 when it is to be drawn again
  };

} // namespace andromeda
