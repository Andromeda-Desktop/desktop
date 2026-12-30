#include "scene/dsk_glass.h"

#include "design_tokens.h"
#include "protocols/glass_material.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace andromeda {

  DskGlass readDskGlass(const DskSurfaceManager::State& state, const SurfaceMotion& motion) {
    const auto unit = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
    const auto& liquid = motion.value(SurfaceMotion::Property::Liquid);
    const auto& tint = motion.value(SurfaceMotion::Property::Tint);
    // Blur [0] is v15; an older client's blur gets lighter with its refraction, liquid [0]. Lens [2] is v9; an older
    // client gets it at the refraction strength.
    const auto& blur = motion.value(state.version >= 15 ? SurfaceMotion::Property::Blur : SurfaceMotion::Property::Liquid);
    return {
        .liquid = unit(liquid[0]),
        .rim = unit(liquid[1]),
        .lens = state.version >= 9 ? unit(liquid[2]) : unit(liquid[0]),
        .dense = unit(liquid[3]),
        .clarity = unit(blur[0]),
        .tint = {static_cast<float>(tint[0]), static_cast<float>(tint[1]), static_cast<float>(tint[2]), unit(tint[3])},
    };
  }

  std::optional<RoleGlass> readRoleGlass(const SurfaceMotion& motion) {
    const auto role = [](double value) -> std::optional<glass::Role> {
      const auto index = std::lround(value) - 1;
      return index >= 0 && index < glass::kRoleCount ? std::optional(static_cast<glass::Role>(index)) : std::nullopt;
    };
    const auto& value = motion.value(SurfaceMotion::Property::Role);
    const auto from = role(value[0]);
    if (!from) {
      return std::nullopt;
    }
    const glass::Role to = role(value[1]).value_or(*from);
    return RoleGlass{
        .from = *from,
        .to = to,
        .progress = static_cast<float>(std::clamp(value[2], 0.0, 1.0)),
        .becomes = motion.target(SurfaceMotion::Property::Role)[2] >= 0.5 ? to : *from,
        .group = static_cast<std::uint32_t>(std::max(0.0, motion.value(SurfaceMotion::Property::Group)[0])),
    };
  }

  namespace {
    // A shape a client keeps parked, empty or invisible, is not open.
    bool shows(const SurfaceMotion& shape) {
      const auto visible = [](const SurfaceMotion::Value& clip, const SurfaceMotion::Value& opacity) {
        return clip[2] > 0.0 && clip[3] > 0.0 && opacity[0] > 0.0;
      };
      using Property = SurfaceMotion::Property;
      return visible(shape.target(Property::Clip), shape.target(Property::Opacity))
          || visible(shape.value(Property::Clip), shape.value(Property::Opacity));
    }

    wlr_box pixels(const SurfaceMotion::Value& clip) {
      return {
          static_cast<int>(std::floor(clip[0])), static_cast<int>(std::floor(clip[1])),
          static_cast<int>(std::ceil(clip[2])), static_cast<int>(std::ceil(clip[3]))
      };
    }

    void include(wlr_box& all, const wlr_box& box) {
      if (all.width <= 0 || all.height <= 0) {
        all = box;
        return;
      }
      const int right = std::max(all.x + all.width, box.x + box.width);
      const int bottom = std::max(all.y + all.height, box.y + box.height);
      all.x = std::min(all.x, box.x);
      all.y = std::min(all.y, box.y);
      all.width = right - all.x;
      all.height = bottom - all.y;
    }
  } // namespace

  RolePieces readRolePieces(
      DskSurfaceManager::State* state, const wlr_box& surfaceBox,
      std::optional<DskSurfaceManager::AnnouncedGlass>& announced
  ) {
    RolePieces read;
    if (state == nullptr) {
      return read;
    }
    if (state->announced) {
      announced = std::exchange(state->announced, std::nullopt);
    }
    if (announced) {
      read.goesOnOver = announced->over;
    }
    bool open = false;
    const auto own = readRoleGlass(state->motion);
    if (own) {
      read.pieces.push_back({.identity = 0, .glass = *own});
      if (opens(*own)) {
        open = true;
        const auto& clip = state->motion.target(SurfaceMotion::Property::Clip);
        read.opening = clip[2] > 0.0 && clip[3] > 0.0 ? pixels(clip) : surfaceBox;
      }
    }
    for (const DskSurfaceManager::ShapeMotion* shape : state->shapes) {
      const auto role = readRoleGlass(*shape);
      if (!role) {
        continue;
      }
      const auto& clip = shape->target(SurfaceMotion::Property::Clip);
      if (opens(*role)) {
        if (!shows(*shape)) {
          continue;
        }
        open = true;
        include(read.opening, pixels(clip));
      }
      const bool grown = role->becomes == glass::Role::Bar && std::min(clip[2], clip[3]) > glass::kBarSide;
      read.pieces.push_back({
          .identity = shape->identity,
          .glass = *role,
          .grown = grown,
          .shown = shows(*shape),
          .place = {static_cast<float>(clip[0]), static_cast<float>(clip[1]), static_cast<float>(clip[2]),
                    static_cast<float>(clip[3])},
      });
    }
    if (open) {
      announced.reset();
    } else if (announced && !own) {
      read.pieces.push_back(
          {.identity = 0, .glass = {.from = announced->role, .to = announced->role, .becomes = announced->role}}
      );
      read.opening = announced->box;
    }
    return read;
  }

  InkRules configInkRules() {
    const bool light = appearanceSettings().scheme == ColorScheme::Light;
    const glass::RoleSettings settings = configRoleSettings();
    return {.lightScheme = light, .open = glass::openInk(light, settings), .looks = !settings.reduceTransparency};
  }

  InkRules windowInkRules() {
    const bool light = appearanceSettings().scheme == ColorScheme::Light;
    return {.lightScheme = light, .open = light ? glass::Ink::Black : glass::Ink::White};
  }

  GlassLook roleLook(const RoleGlass& glass, const RoleInks& inks, std::uint64_t identity) {
    const glass::RoleSettings settings = configRoleSettings();
    const float smoke = inks.smoke();
    return {
        .recipe = glass::mix(
            glass::recipe(glass.from, settings, smoke), glass::recipe(glass.to, settings, smoke), glass.progress
        ),
        .ink = inks.shown(identity),
    };
  }

  std::optional<GlassLook> materialLook(const DskGlass& glass, bool popup, float shortSide) {
    const bool tinted = glass.tint[3] > 0.0F;
    if (!appearanceSettings().blur.enabled || glass.tint[3] >= 1.0F || !(tinted || glass.seeThrough())) {
      return std::nullopt;
    }
    // An island that grows into a sheet, at least twice kBarSide, crosses from one role to the other with its size.
    using glass::kBarSide;
    const glass::RoleSettings settings = configRoleSettings();
    const glass::Recipe recipe = popup
        ? glass::recipe(glass::Role::Menu, settings)
        : glass::mix(glass::recipe(glass::Role::Bar, settings), glass::recipe(glass::Role::Panel, settings),
                     (shortSide - kBarSide) / kBarSide);
    const float tone = 0.2126F * glass.tint[0] + 0.7152F * glass.tint[1] + 0.0722F * glass.tint[2];
    // A tint on its way between the schemes crosses the inks with it.
    return GlassLook{.recipe = recipe, .ink = std::clamp((tone - 0.35F) / 0.3F, 0.0F, 1.0F)};
  }

  void applyDskGlass(SurfaceBlur& blur, const DskGlass& glass, const std::optional<GlassLook>& look) {
    blur.setLiquid(glass.liquid);
    blur.setClarity(glass.clarity);
    blur.setRim(glass.rim);
    blur.setLens(glass.lens);
    blur.setGlass(look);
  }

  DskGlass drawDskShape(
      SurfaceBlur& blur, const DskSurfaceManager::State& state, const DskSurfaceManager::ShapeMotion& shape,
      wlr_scene_tree* parent, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox,
      SurfaceBlurOptions options, float alpha, const RoleInks* inks, ShapeMeasures measures
  ) {
    const auto role = inks != nullptr ? readRoleGlass(shape) : std::nullopt;
    const DskGlass glass = role ? DskGlass{} : readDskGlass(state, shape);
    const auto& clip = shape.value(SurfaceMotion::Property::Clip);
    const double rotation = shape.value(SurfaceMotion::Property::Rotation)[0];
    const wlr_fbox exact{clip[0], clip[1], clip[2], clip[3]};
    const bool motion = state.version >= 27;
    const double opacity = motion ? std::clamp(shape.value(SurfaceMotion::Property::Opacity)[0], 0.0, 1.0) : 1.0;
    const bool pixelAligned = std::ranges::all_of(clip, [](double v) { return v == std::round(v); });
    // A moving or fading shape follows its exact outline; at rest the pixel box keeps one px of corner slack under the client's.
    std::optional<GlassLook> look;
    if (role) {
      look = roleLook(*role, *inks, shape.identity);
    } else if (inks != nullptr) {
      look = materialLook(glass, true, static_cast<float>(std::min(exact.width, exact.height)));
    }
    // Role glass draws its own edge, so it always follows the outline.
    const bool precise = look || (motion && (opacity < 1.0 || !pixelAligned));
    // A rotated shape's box bounds it; the shader draws its outline.
    const auto x = static_cast<int>(std::floor(exact.x));
    const auto y = static_cast<int>(std::floor(exact.y));
    wlr_box box = rotation != 0.0 ? SurfaceBlur::rotatedBounds(exact, rotation)
        : precise ? wlr_box{x, y, static_cast<int>(std::ceil(exact.x + exact.width)) - x,
                           static_cast<int>(std::ceil(exact.y + exact.height)) - y}
                  : wlr_box{static_cast<int>(std::lround(clip[0])), static_cast<int>(std::lround(clip[1])),
                            static_cast<int>(std::lround(clip[2])), static_cast<int>(std::lround(clip[3]))};
    if (look) {
      box = {box.x - 1, box.y - 1, box.width + 2, box.height + 2};
    }
    const auto cardRadius = static_cast<float>(shape.value(SurfaceMotion::Property::Radius)[0]);
    blur.setExactShape(
        precise || rotation != 0.0 ? std::optional<wlr_fbox>{exact} : std::nullopt, cardRadius,
        static_cast<float>(rotation)
    );
    const int radius = precise || rotation != 0.0 ? 0 : static_cast<int>(std::ceil(cardRadius)) + 1;
    alpha *= static_cast<float>(opacity);
    blur.setAlpha(alpha);
    applyDskGlass(blur, glass, look);
    const bool density = glass.seeThrough() || (glass.tint[3] > 0.0F && glass.tint[3] < 1.0F);
    const bool ink = role && measures == ShapeMeasures::DensityAndInk && inks->followsBackdrop();
    blur.setBackdropSampling(measures != ShapeMeasures::Nothing && (density || ink));
    options.enabled = alpha > 0.0F;
    options.ignoreAlpha = 0.0F;
    blur.update(parent, surface, nodeBox, surfaceBox, corner_radii_all(radius), &box, options);
    return glass;
  }

  bool castsShadow(const SurfaceMotion& shape) {
    const auto& clip = shape.value(SurfaceMotion::Property::Clip);
    return clip[2] > 0.0 && clip[3] > 0.0 && shape.value(SurfaceMotion::Property::Elevation)[0] >= 0.005
        && shape.value(SurfaceMotion::Property::Rotation)[0] == 0.0;
  }

  void drawDskShapeShadow(
      SurfaceShadow& shadow, const SurfaceMotion& shape, wlr_scene_tree* parent, int x, int y, double scale, float opacity,
      float backdrop
  ) {
    const auto px = [scale](double v) { return static_cast<int>(std::lround(v * scale)); };
    const auto& clip = shape.value(SurfaceMotion::Property::Clip);
    const auto& corners = shape.value(SurfaceMotion::Property::Corners);
    double radius = shape.value(SurfaceMotion::Property::Radius)[0];
    std::optional<std::array<int, 4>> hole;
    if (std::ranges::any_of(corners, [](double corner) { return corner != 0.0; })) {
      // The blurred shadow has one radius, the roundest corner. A negative corner is a flare outside the clip.
      radius = std::max(0.0, std::ranges::max(corners));
      hole.emplace();
      std::ranges::transform(corners, hole->begin(), [&px](double corner) { return px(std::max(0.0, corner)); });
    }
    shadow.setHoleCorners(hole);
    shadow.setStyle(elevationStyle(std::min(shape.value(SurfaceMotion::Property::Elevation)[0], 2.0)));
    shadow.setBackdropLuminance(backdrop);
    shadow.setAlpha(opacity);
    shadow.update(parent, px(clip[2]), px(clip[3]), 0, px(radius), 0, x + px(clip[0]), y + px(clip[1]));
  }

  bool GlassDensity::sample(const DskGlass& glass, float darkest, float brightest) {
    const bool first = !m_backdrop.has_value();
    m_backdrop = Backdrop{.darkest = darkest, .brightest = brightest};
    if (first) {
      // The first sample lands 1-3 frames after map, inside the open fade: apply it at once.
      apply(glass);
      m_density.snap(m_target);
      return false;
    }
    return apply(glass);
  }

  bool GlassDensity::retint(const DskGlass& glass) { return m_backdrop.has_value() && apply(glass); }

  void GlassDensity::reset() {
    m_backdrop.reset();
    m_target = 0.0F;
    m_density.snap(0.0);
  }

  float GlassDensity::amount(float alpha, float dense) const {
    const auto density = static_cast<float>(std::clamp(m_density.current(), 0.0, 1.0));
    return alpha <= 0.0F ? 0.0F : glass::denser(alpha, density, dense);
  }

  bool GlassDensity::apply(const DskGlass& glass) {
    const auto& tint = glass.tint;
    const bool light = 0.2126F * tint[0] + 0.7152F * tint[1] + 0.0722F * tint[2] > 0.5F;
    const float threat = light ? m_backdrop->darkest : m_backdrop->brightest;
    const float target = glass.seeThrough() && tint[3] > 0.0F ? glass::adaptDensity(light, threat) : 0.0F;
    // A light/dark switch takes the new target at once; within a tone, jitter inside the deadband is ignored.
    if (light != m_light || std::abs(target - m_target) > glass::kAdaptDeadband || target == 0.0F || target == 1.0F) {
      m_light = light;
      m_target = target;
    }
    if (m_density.target() == m_target) {
      return false;
    }
    m_density.steerSpring(m_target, motionSpring(Tokens::springAdapt));
    return true;
  }

} // namespace andromeda
