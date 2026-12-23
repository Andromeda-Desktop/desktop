#pragma once

#include "protocols/glass_role.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"

#include <array>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda {
  // Role glass the compositor draws for its own chrome: a shadow and the glass, with the ink of the colour scheme. The
  // scene owns its nodes.
  class GlassPanel {
  public:
    // `role`: one that follows the scheme (glass::followsScheme).
    GlassPanel(wlr_scene_tree* parent, glass::Role role);
    GlassPanel(const GlassPanel&) = delete;
    GlassPanel& operator=(const GlassPanel&) = delete;

    // Places the panel at `box` (layout coordinates) with corner `radius`, in the current scheme and glass settings;
    // `opacity` (0..1) fades every layer together for open and close motion.
    void place(const wlr_box& box, int radius, float opacity = 1.0F);
    void setEnabled(bool enabled);
    // A flat scrim of `color` (premultiplied) over a plain blur, with no shadow and no glass: for dimming an area.
    void setScrim(const std::array<float, 4>& color);
    // Samples only the bottom layer's cached blur (blur.optimized), not a live blur of everything below.
    void setBottomLayerOnly(bool bottomOnly);

  private:
    wlr_scene_tree* m_tree = nullptr;
    SurfaceShadow m_shadow;
    SurfaceBlur m_blur;
    wlr_scene_rect* m_scrimRect = nullptr;
    glass::Role m_role;
    std::array<float, 4> m_scrim{};
    bool m_useScrim = false;
    bool m_bottomOnly = false;
  };
} // namespace andromeda
