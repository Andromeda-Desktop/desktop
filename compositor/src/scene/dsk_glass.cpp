#include "scene/dsk_glass.h"

#include "protocols/glass_material.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  DskGlass readDskGlass(const DskSurfaceManager::State& state, const SurfaceMotion& motion) {
    const auto unit = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
    const auto& liquid = motion.value(SurfaceMotion::Property::Liquid);
    const auto& tint = motion.value(SurfaceMotion::Property::Tint);
    const bool refracting = liquid[0] > 0.0;
    const auto& blur = motion.value(state.version >= 15 ? SurfaceMotion::Property::Blur : SurfaceMotion::Property::Liquid);
    return {
        .liquid = unit(liquid[0]),
        .rim = unit(liquid[1]),
        .lens = 0.0F,
        .clarity = unit(blur[0]),
        .tint = {static_cast<float>(tint[0]), static_cast<float>(tint[1]), static_cast<float>(tint[2]),
                 refracting ? 0.0F : unit(tint[3])},
        .softRim = !refracting && motion.value(SurfaceMotion::Property::SoftRim)[0] >= 0.5,
        .feather = static_cast<float>(std::max(motion.value(SurfaceMotion::Property::Feather)[0], 0.0)),
    };
  }

  DskGlass drawDskShape(
      SurfaceBlur& blur, const DskSurfaceManager::State& state, const SurfaceMotion& shape, wlr_scene_tree* parent,
      wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& surfaceBox, SurfaceBlurOptions options, float alpha
  ) {
    const DskGlass glass = readDskGlass(state, shape);
    const auto& clip = shape.value(SurfaceMotion::Property::Clip);
    const double rotation = shape.value(SurfaceMotion::Property::Rotation)[0];
    const wlr_fbox exact{clip[0], clip[1], clip[2], clip[3]};
    const bool motion = state.version >= 27;
    const double opacity = motion ? std::clamp(shape.value(SurfaceMotion::Property::Opacity)[0], 0.0, 1.0) : 1.0;
    const bool pixelAligned = std::ranges::all_of(clip, [](double v) { return v == std::round(v); });
    // A moving or fading shape follows its exact outline; at rest the pixel box keeps one px of corner slack under the client's.
    const bool precise = motion && (opacity < 1.0 || !pixelAligned);
    // A rotated shape's box bounds it; the shader draws its outline.
    const auto x = static_cast<int>(std::floor(exact.x));
    const auto y = static_cast<int>(std::floor(exact.y));
    const wlr_box box = rotation != 0.0 ? SurfaceBlur::rotatedBounds(exact, rotation)
        : precise ? wlr_box{x, y, static_cast<int>(std::ceil(exact.x + exact.width)) - x,
                           static_cast<int>(std::ceil(exact.y + exact.height)) - y}
                  : wlr_box{static_cast<int>(std::lround(clip[0])), static_cast<int>(std::lround(clip[1])),
                            static_cast<int>(std::lround(clip[2])), static_cast<int>(std::lround(clip[3]))};
    const auto cardRadius = static_cast<float>(shape.value(SurfaceMotion::Property::Radius)[0]);
    blur.setExactShape(
        precise || rotation != 0.0 ? std::optional<wlr_fbox>{exact} : std::nullopt, cardRadius,
        static_cast<float>(rotation)
    );
    const int radius = precise || rotation != 0.0 ? 0 : static_cast<int>(std::ceil(cardRadius)) + 1;
    alpha *= static_cast<float>(opacity);
    blur.setAlpha(alpha);
    blur.setLiquid(glass.liquid);
    blur.setClarity(glass.clarity);
    blur.setRim(glass.rim);
    blur.setSoftRim(glass.softRim);
    blur.setFeather(glass.feather);
    blur.setLens(glass.lens);
    blur.setBackdropSampling(glass.seeThrough() || (glass.tint[3] > 0.0F && glass.tint[3] < 1.0F));
    options.enabled = alpha > 0.0F;
    options.ignoreAlpha = 0.0F;
    blur.update(parent, surface, nodeBox, surfaceBox, corner_radii_all(radius), &box, options);
    return glass;
  }

  bool BackdropShadow::sample(float target) {
    if (!m_measured) {
      // The first sample lands 1-3 frames after map, inside the open fade: apply it at once.
      m_measured = true;
      m_target = target;
      m_shadow.snap(target);
      return false;
    }
    // Jitter inside the deadband is ignored, so the shadow does not pulse over video.
    if (std::abs(target - m_target) > glass::kAdaptDeadband || target == 0.0F || target == 1.0F) {
      m_target = target;
    }
    if (m_shadow.target() == m_target) {
      return false;
    }
    m_shadow.retarget(m_target, glass::kAdaptFadeMs);
    return true;
  }

  void BackdropShadow::reset() {
    m_measured = false;
    m_target = 0.0F;
    m_shadow.snap(0.0);
  }

} // namespace andromeda
