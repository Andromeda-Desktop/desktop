#pragma once

#include "core/animation.h"
#include "util/listener.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct wl_event_source;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_xcursor_image;

namespace andromeda {

  class MainLoopWorker;
  struct PolicyContext;

  // The arrow drawn large at the pointer, so a shaken pointer is found at a glance. It stands in for the cursor image:
  // it grows out of the arrow at its own size and returns into it, its tip on the pointer throughout. A hardware cursor
  // can neither be that large nor change size every frame, so the scene draws it, above everything else.
  class LargePointer final : public Animatable {
  public:
    // `gone` runs when the picture has returned to its own size and left; the cursor image shows again from there.
    LargePointer(const PolicyContext& context, std::function<void()> gone);
    ~LargePointer() override;
    LargePointer(const LargePointer&) = delete;
    LargePointer& operator=(const LargePointer&) = delete;

    // Reads the arrow of `theme` at the large size, off the main thread. The first time only, and again after the
    // theme, the size or the outputs' scale changed.
    void prepare(const std::string& theme, int size);
    // Grows from `arrow`, the arrow as the cursor of `size` shows it at `scale`. The one read at the large size
    // replaces it as soon as it is there.
    void show(const wlr_xcursor_image& arrow, int size, double scale);
    // The shake goes on: stays large, or grows again on its way back. Without a call it returns after a moment.
    void stay();
    // Leaves at once and tells nobody: whoever calls it decides what the cursor shows next.
    void drop();
    void moveTo(double x, double y);
    [[nodiscard]] bool shown() const { return m_node != nullptr; }
    // The drawn width over the arrow's own; 1 while it is away.
    [[nodiscard]] double magnification() const;

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override { return m_growth.animating(); }
    [[nodiscard]] bool animatesOn(const Output* output) const override {
      return output != nullptr && m_growth.animating();
    }

  private:
    // An arrow the scene can draw: its buffer, and the size and tip in the buffer's pixels.
    struct Picture;

    void fitLargeWidth();
    void growTo(double target);
    void place();
    void leave();
    static int onHoldTimer(void* data);

    const PolicyContext& m_context;
    std::function<void()> m_gone;
    wlr_scene_buffer* m_node = nullptr;
    Listener m_nodeDestroy;
    std::unique_ptr<Picture> m_arrow; // the arrow at its own size, while shown
    std::unique_ptr<Picture> m_large; // kept for the next shake
    // What m_large was read for, and what is being read.
    struct Source {
      std::string theme;
      int size = 0;
      double scale = 1.0; // the outputs' highest
      bool operator==(const Source&) const = default;
    };
    Source m_largeSource;
    Source m_reading;
    const Picture* m_drawn = nullptr; // the one the node shows; compared only
    int m_size = 0;            // the cursor size m_arrow belongs to
    double m_width = 0.0;      // the arrow at rest, layout pixels
    double m_largeWidth = 0.0; // and at the end of its growth
    double m_x = 0.0;
    double m_y = 0.0;
    AnimatedValue m_growth{0.0}; // 0 at the cursor's own size, 1 large
    wl_event_source* m_holdTimer = nullptr;
    bool m_holdArmed = false;
    uint32_t m_shakenMsec = 0; // the last stay()
    std::unique_ptr<MainLoopWorker> m_worker; // last: joined before what its results write goes away
  };

} // namespace andromeda
