#pragma once

#include "core/animation.h"
#include "design_tokens.h"

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

struct wlr_scene_border;
struct wlr_scene_rect;
struct wlr_scene_shadow;
struct wlr_scene_tree;

namespace andromeda {

  class AnimationLoop;
  class GlassPanel;
  class Output;

  // How the hint draws. In insertHintColor(): Fill is the plain tint; Ring is a solid ring over a faint fill (the
  // overview's "drops here" slot); Glow is a solid bar with a soft halo (the overview's gap between workspaces); Edge
  // fades linearly from 35 % at the box's `strong` side to clear at the opposite side (an armed auto-scroll edge).
  // Pane is a snapped window's place as frosted glass (rulebook 9.12).
  enum class HintLook : uint8_t { Fill, Ring, Glow, Edge, Pane };

  // Where the hint lies among its siblings: over them all, or under them all, so what is dragged stays in front.
  enum class HintOrder : uint8_t { Top, Bottom };

  // Animated drop-target indicator: a rounded rect that fades in on appear, morphs between target boxes and fades out
  // on hide; a target found while it fades out takes it over from where it is. Alpha and geometry are written only
  // from tickAnimations (plus snap points), never ad hoc.
  class HintRect : public Animatable {
  public:
    HintRect(AnimationLoop& loop,wlr_scene_tree* parent, HintOrder order = HintOrder::Top);
    ~HintRect();
    HintRect(const HintRect&) = delete;
    HintRect& operator=(const HintRect&) = delete;

    using Point = std::pair<double, double>;
    // `box` in parent-tree coordinates. A zero-sized box hides the hint. `growsFrom`: a hint that was hidden grows from
    // this point as it appears.
    void show(
        Output* output, const wlr_box& box, int cornerRadius, HintLook look = HintLook::Fill,
        wlr_edges strong = WLR_EDGE_NONE, std::optional<Point> growsFrom = std::nullopt
    );
    void hide();
    // For an output that goes away or a surface that is torn down.
    void hideImmediate();
    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override { return m_output == output; }
    // Kept until a fade out ends.
    [[nodiscard]] Output* output() const { return m_output; }

  private:
    void ensureScene();
    void retargetGeometry(const wlr_box& box, const Tokens::Spring& token);
    void applyState();

    AnimationLoop& m_loop;
    wlr_scene_tree* m_parent = nullptr;
    HintOrder m_order = HintOrder::Top;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_rect* m_rect = nullptr;
    wlr_scene_border* m_ring = nullptr; // Ring look only, made on first use
    wlr_scene_shadow* m_glow = nullptr; // Glow look only, made on first use
    std::unique_ptr<GlassPanel> m_pane; // Pane look only, made on first use
    std::vector<wlr_scene_rect*> m_bands; // Edge look only: the gradient steps, made on first use
    wlr_edges m_strong = WLR_EDGE_NONE;
    Output* m_output = nullptr;
    HintLook m_look = HintLook::Fill;
    int m_radius = 0;
    int m_ringWidth = 0; // the size the ring geometry was built for
    int m_ringHeight = 0;
    AnimatedValue m_alpha;
    AnimatedValue m_x;
    AnimatedValue m_y;
    AnimatedValue m_w;
    AnimatedValue m_h;
    wlr_box m_targetBox{};
    bool m_visible = false;
  };

} // namespace andromeda
