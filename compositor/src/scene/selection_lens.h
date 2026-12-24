#pragma once

#include "core/animation.h"
#include "scene/surface_shadow.h"

#include <array>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda {

  // The lens behind the current item of the compositor's own menus and pickers (rulebook 6): a plate with E1 that
  // travels between items, its leading edge on `snap` and the other on `trail` (7.6 P1). The scene owns its nodes.
  class SelectionLens {
  public:
    explicit SelectionLens(wlr_scene_tree* parent);

    // `travel` false puts the lens there at once; reduced motion always does (7.8).
    void moveTo(const wlr_box& item, bool travel);
    // Ends a running travel at its item.
    void settle();
    bool tick(double nowMsec);
    [[nodiscard]] bool animating() const;
    // Where the lens is now, in the coordinates given to moveTo.
    [[nodiscard]] wlr_box box() const;
    // `light`: the plate of the light scheme, for a lens on glass with black ink.
    void draw(const wlr_box& box, int radius, float opacity, bool light);
    void hide();

  private:
    wlr_scene_tree* m_shadowTree = nullptr;
    SurfaceShadow m_shadow;
    wlr_scene_rect* m_plate = nullptr;
    std::array<AnimatedValue, 4> m_edges; // left, top, right, bottom
  };

} // namespace andromeda
