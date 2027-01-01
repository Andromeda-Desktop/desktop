#pragma once

#include "core/animation.h"
#include "scene/adapt_hold.h"
#include "scene/surface_blur.h"
#include "surface/dsk_surface.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  // dsk_surface_v1.set_glass_mask (v13): glass in the shape of a client mask (clock digits) over a surface. A hidden
  // scene buffer holds the mask; the Clock role's glass above the surface content takes its outline from it, light over
  // a dark backdrop and dark over a bright one.
  class GlassMask {
  public:
    // Matches the surface's committed mask, its front and its opacity (`state`: its dsk_surface_v1 state, may be null);
    // `tree` holds the surface tree, and the blur goes on top of it. A front added to a shown mask fades in and one
    // removed from it fades out: animating() then.
    void update(wlr_scene_tree* tree, wlr_surface* surface, const DskSurfaceManager::State* state);
    void hide();
    // A frozen copy of the shown glass on top of `tree`, owned by it (a snapshot).
    void copyInto(wlr_scene_tree* tree) const;
    // The fade of the surface (SurfaceBlur::setAlpha).
    void setAlpha(float alpha) {
      m_surfaceAlpha = alpha;
      applyAlpha();
    }

    // Picks the glass from a finished backdrop sample and tells the client of `surface`. The ms until it needs another
    // look, 0 for none; the owner requests a frame when animating() after it.
    int pollBackdrop(const DskSurfaceManager* dsk, wlr_surface* surface);
    // True when the glass changed.
    bool tick(double nowMsec);
    [[nodiscard]] bool animating() const { return m_tone.animating() || m_frontStrength.animating(); }

  private:
    static constexpr std::array<float, FX_BACKDROP_SAMPLES> allShown() {
      std::array<float, FX_BACKDROP_SAMPLES> all{};
      all.fill(1.0F);
      return all;
    }
    static std::array<float, FX_BACKDROP_SAMPLES> leftBy(wlr_buffer* front);
    void applyAlpha() { m_blur.setAlpha(m_surfaceAlpha * m_opacity); }
    void applyLook();
    void applyFront();
    void leaveFront(bool maskShown);
    void updateFront(wlr_scene_tree* tree, const DskSurfaceManager::State& state, bool maskShown);
    void dropFront();
    // Of the backdrop where the glass shows; nullopt where the front hides every sample.
    [[nodiscard]] std::optional<float> shownBackdrop(const fx_backdrop_luminance& sample) const;

    wlr_scene_buffer* m_mask = nullptr;
    uint32_t m_serial = 0;
    // What stands in front of the mask, a hidden scene buffer like it; null = nothing.
    wlr_scene_buffer* m_front = nullptr;
    uint32_t m_frontSerial = 0;
    // How much of the glass the front leaves at each sample of the backdrop's grid.
    std::array<float, FX_BACKDROP_SAMPLES> m_frontLeaves = allShown();
    AnimatedValue m_frontStrength{1.0};
    // Removed by the client and fading out; destroyed once gone.
    bool m_frontLeaving = false;
    float m_surfaceAlpha = 1.0F;
    float m_opacity = 1.0F; // dsk_surface_v1.set_glass_mask_opacity
    SurfaceBlur m_blur;
    GlassLook m_look;
    // The glass, and the backdrop it was last asked for: it changes only over one that stays.
    adapt::InkHold m_glass;
    std::optional<float> m_backdrop;
    // Where the mask lay at the last look.
    std::pair<int, int> m_place;
    // 1 light glass to 0 dark (GlassLook::ink).
    AnimatedValue m_tone{1.0};
  };

} // namespace andromeda
