#pragma once

#include "core/animation.h"
#include "scene/role_inks.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"
#include "surface/dsk_surface.h"

#include <array>
#include <optional>
#include <vector>

namespace andromeda {

  // The glass a client declares over dsk_surface_v1: Liquid [refraction, rim, lens, dense], Blur and Tint.
  struct DskGlass {
    float liquid = 0.0F;
    float rim = 0.0F;
    float lens = 0.0F;
    // glass::Material::dense: how far the density raises the tint.
    float dense = 0.0F;
    // 0 blurs at full size, 1 not at all.
    float clarity = 0.0F;
    // Straight rgba; the compositor draws it over the blur, raised by the density.
    std::array<float, 4> tint{};

    [[nodiscard]] bool seeThrough() const { return liquid > 0.0F || rim > 0.0F; }
    bool operator==(const DskGlass&) const = default;
  };

  // The glass `motion` (the surface's or one shape's) declares, for a client at `state`'s protocol version.
  [[nodiscard]] DskGlass readDskGlass(const DskSurfaceManager::State& state, const SurfaceMotion& motion);

  // The role glass `motion` declares (v32); nullopt when the client describes its glass by material.
  [[nodiscard]] std::optional<RoleGlass> readRoleGlass(const SurfaceMotion& motion);

  // The role glass of one surface, for RoleInks::sync.
  struct RolePieces {
    std::vector<RoleInks::Piece> pieces;
    // Where the glass that opens lies once it is open, surface-local; empty without any.
    wlr_box opening{};
    std::optional<float> goesOnOver{}; // RoleInks::openedOver of the surface whose glass this one goes on showing
  };
  // `surfaceBox`: where glass that the surface itself declares lies. `announced` is the caller's: it takes what the
  // client announced, and stands in until the client declares glass that opens. `state` may be null.
  [[nodiscard]] RolePieces readRolePieces(
      DskSurfaceManager::State* state, const wlr_box& surfaceBox,
      std::optional<DskSurfaceManager::AnnouncedGlass>& announced
  );

  // The ink rules of the colour scheme and the user's glass settings.
  [[nodiscard]] InkRules configInkRules();
  // The same for glass inside a window: it lies on the window's own content, so its ink is the scheme's.
  [[nodiscard]] InkRules windowInkRules();

  // How the piece `identity` of `inks` looks now, with the user's settings.
  [[nodiscard]] GlassLook roleLook(const RoleGlass& glass, const RoleInks& inks, std::uint64_t identity);

  // The nearest role for a client before v32, its ink from the tint's tone; nullopt for no glass or a solid fill.
  [[nodiscard]] std::optional<GlassLook> materialLook(const DskGlass& glass, bool popup, float shortSide);

  // Sets the client's material on `blur`, drawn as `look` when there is one.
  void applyDskGlass(SurfaceBlur& blur, const DskGlass& glass, const std::optional<GlassLook>& look);

  // What drawDskShape samples the backdrop for. A sampling that goes off drops the sample in flight.
  enum class ShapeMeasures { Nothing, Density, DensityAndInk };

  // Draws one dsk_shape_v1 of `state` with `blur` as a child of `parent`, whose coordinates are the shape's clip
  // coordinates; nodeBox bounds it and surfaceBox is the surface's own box (SurfaceBlur::update). `alpha` scales the
  // shape's own opacity (the fade of the window it belongs to). `inks`: of the popup or the window's
  // role shape, which draw as role glass; null for a window shape that names no role. The glass it read.
  DskGlass drawDskShape(
      SurfaceBlur& blur, const DskSurfaceManager::State& state, const DskSurfaceManager::ShapeMotion& shape,
      wlr_scene_tree* parent, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox,
      SurfaceBlurOptions options, float alpha, const RoleInks* inks, ShapeMeasures measures
  );

  // The backdrop brightness a shadow assumes until something measures it.
  inline constexpr float kUnmeasuredBackdrop = 0.5F;

  // Whether `shape` has an elevation the compositor draws a shadow for.
  [[nodiscard]] bool castsShadow(const SurfaceMotion& shape);

  // Draws the shadow of `shape` (castsShadow) in `parent`. The shape's clip starts at x, y there and is scaled by `scale`.
  void drawDskShapeShadow(
      SurfaceShadow& shadow, const SurfaceMotion& shape, wlr_scene_tree* parent, int x, int y, double scale, float opacity,
      float backdrop
  );

  // How far a glass surface raises its tint over its backdrop (glass::adaptDensity), gliding on `adapt`.
  // Light glass (dark ink) answers its darkest backdrop spot, dark glass its brightest.
  class GlassDensity {
  public:
    // A new backdrop sample. True when the density starts a glide: the owner schedules a frame.
    bool sample(const DskGlass& glass, float darkest, float brightest);
    // The tint changed: its tone can move the target. True when a glide starts.
    bool retint(const DskGlass& glass);
    // Back to no sample, as before the first map.
    void reset();
    bool tick(double nowMsec) {
      const bool moved = m_density.tick(nowMsec);
      if (moved) {
        static_cast<void>(m_density.finishSpringTail(255.0));
      }
      return moved;
    }
    [[nodiscard]] bool animating() const { return m_density.animating(); }
    [[nodiscard]] float target() const { return m_target; }
    // A backdrop sample has arrived since the last reset.
    [[nodiscard]] bool measured() const { return m_backdrop.has_value(); }
    // The tint alpha drawn over the blur for a tint of alpha `alpha`.
    [[nodiscard]] float amount(float alpha, float dense) const;

  private:
    struct Backdrop {
      float darkest = 0.5F;
      float brightest = 0.5F;
    };
    bool apply(const DskGlass& glass);

    std::optional<Backdrop> m_backdrop;
    AnimatedValue m_density{0.0};
    float m_target = 0.0F;
    bool m_light = false;
  };

} // namespace andromeda
