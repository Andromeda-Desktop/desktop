#pragma once

#include "core/animation.h"
#include "scene/surface_blur.h"
#include "server/dsk_surface.h"

#include <array>
#include <optional>

namespace andromeda {

  // The glass a client declares over dsk_surface_v1: Liquid [refraction, rim, lens, dense], Blur and Tint.
  struct DskGlass {
    float liquid = 0.0F;
    float rim = 0.0F;
    float lens = 0.0F;
    // 0 blurs at full size, 1 not at all.
    float clarity = 0.0F;
    // glass::Material::dense: how far the tint thickens over a bright backdrop.
    float dense = 0.0F;
    // Straight rgba; the compositor draws it over the blur, thickened by the backdrop density.
    std::array<float, 4> tint{};
    // dsk_surface_v1.property.soft_rim: one wide edge reflection, no hairline and no rim shade.
    bool softRim = false;
    // dsk_surface_v1.property.feather: surface px over which the blur fades from 0 at the clip edge to full inside.
    float feather = 0.0F;

    [[nodiscard]] bool seeThrough() const { return liquid > 0.0F || rim > 0.0F; }
    bool operator==(const DskGlass&) const = default;
  };

  // The glass `motion` (the surface's or one shape's) declares, for a client at `state`'s protocol version.
  [[nodiscard]] DskGlass readDskGlass(const DskSurfaceManager::State& state, const SurfaceMotion& motion);

  // Draws one dsk_shape_v1 of `state` with `blur` as a child of `parent`, whose coordinates are the shape's clip
  // coordinates; nodeBox bounds it and surfaceBox is the surface's own box (SurfaceBlur::update). `alpha` scales the
  // shape's own opacity (the fade of the window it belongs to). The glass it read.
  DskGlass drawDskShape(
      SurfaceBlur& blur, const DskSurfaceManager::State& state, const SurfaceMotion& shape, wlr_scene_tree* parent,
      wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox, SurfaceBlurOptions options, float alpha
  );

  // The shadow strength of a glass surface (glass::shadowStrength of its backdrop), gliding over glass::kAdaptFadeMs.
  class BackdropShadow {
  public:
    // A new measured strength (glass::shadowStrength of the backdrop). True when it starts a glide: the owner
    // schedules a frame.
    bool sample(float strength);
    // Back to no sample, as before the first map.
    void reset();
    bool tick(double nowMsec) { return m_shadow.tick(nowMsec); }
    [[nodiscard]] bool animating() const { return m_shadow.animating(); }
    [[nodiscard]] float target() const { return m_target; }
    [[nodiscard]] float current() const { return static_cast<float>(m_shadow.current()); }
    // A backdrop sample has arrived since the last reset.
    [[nodiscard]] bool measured() const { return m_measured; }

  private:
    AnimatedValue m_shadow{0.0};
    float m_target = 0.0F;
    bool m_measured = false;
  };

} // namespace andromeda
