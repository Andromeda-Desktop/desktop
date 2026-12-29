#pragma once

#include "chrome/opening_look.h"
#include "protocols/glass_role.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"

#include <array>
#include <functional>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda {
  class Output;

  // Role glass the compositor draws for its own chrome: a shadow and the glass. The scene owns its nodes. Its ink is the
  // colour scheme's, or, for a panel that opens over the desktop (open), the one it chooses as it opens.
  class GlassPanel {
  public:
    GlassPanel(wlr_scene_tree* parent, glass::Role role);
    ~GlassPanel();
    GlassPanel(const GlassPanel&) = delete;
    GlassPanel& operator=(const GlassPanel&) = delete;

    // The panel opens at `box` on `output`: its ink and smoke come from what is there (glass::openInk, glass::smoke),
    // until the next call. `inkChosen` runs when the look finds that: place the panel and its content again.
    void open(Output* output, const wlr_box& box, std::function<void()> inkChosen);
    // The ink of what lies on the panel.
    [[nodiscard]] glass::Ink ink() const;
    // Takes finished looks of the panels that open on `output`.
    static void pollOpening(Output* output);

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
    // What the panel opened over: darkness until the look answers; unset for a panel that takes the scheme's ink.
    std::optional<float> m_over;
    OpeningLook m_look;
    // Compared, never read: the output can go first.
    const Output* m_output = nullptr;
    std::function<void()> m_inkChosen;
    std::array<float, 4> m_scrim{};
    bool m_useScrim = false;
    bool m_bottomOnly = false;
  };
} // namespace andromeda
