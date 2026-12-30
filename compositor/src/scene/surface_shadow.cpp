#include "scene/surface_shadow.h"

#include "design_tokens.h"
#include "settings/appearance_settings.h"

#include <algorithm>
#include <cmath>
extern "C" {
#include <andromedafx/render/effect.h>
}
// clang-format off
#include <cstring> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

namespace andromeda {

  ShadowStyle shadowStyle(const Tokens::Elevation& elevation) {
    const auto round = [](double v) { return static_cast<int>(std::lround(v)); };
    return ShadowStyle{
        .softness = round(elevation.keyBlur),
        .offsetX = 0,
        .offsetY = round(elevation.keyY),
        .opacity = {.light = static_cast<float>(elevation.keyLight), .dark = static_cast<float>(elevation.keyDark)},
        .contactSoftness = round(elevation.contactBlur),
        .contactOffsetY = round(elevation.contactY),
        .contactOpacity = {.light = static_cast<float>(elevation.contactLight),
                           .dark = static_cast<float>(elevation.contactDark)},
    };
  }

  ShadowStyle elevationStyle(double level) {
    const Tokens::Elevation& from = Tokens::elevationE2;
    const Tokens::Elevation& to = Tokens::elevationE3;
    const auto mix = [](double a, double b, double t) { return a + (b - a) * t; };
    const auto round = [](double v) { return static_cast<int>(std::lround(v)); };
    const double up = std::clamp(level - 1.0, 0.0, 1.0);
    const double base = std::min(level, 1.0);
    const auto opacity = [&](double a, double b) { return static_cast<float>(mix(a * base, b, up)); };
    return ShadowStyle{
        .softness = round(mix(from.keyBlur, to.keyBlur, up)),
        .offsetX = 0,
        .offsetY = round(mix(from.keyY * base, to.keyY, up)),
        .opacity = {.light = opacity(from.keyLight, to.keyLight), .dark = opacity(from.keyDark, to.keyDark)},
        .contactSoftness = round(mix(from.contactBlur, to.contactBlur, up)),
        .contactOffsetY = round(mix(from.contactY * base, to.contactY, up)),
        .contactOpacity = {.light = opacity(from.contactLight, to.contactLight),
                           .dark = opacity(from.contactDark, to.contactDark)},
    };
  }

  void SurfaceShadow::update(
      wlr_scene_tree* parent, int contentWidth, int contentHeight, int borderTotal, int cornerRadius, int topExtension,
      int originX, int originY
  ) {
    const auto& cfg = appearanceSettings().shadow;
    const ShadowStyle style = m_style.value_or(
        ShadowStyle{.softness = cfg.softness, .offsetX = cfg.offsetX, .offsetY = cfg.offsetY, .opacity = {}, .contactOpacity = {}}
    );
    std::array<float, 4> shadow = baseColor(style.opacity);

    // Decorated box origin (in parent coords): (-borderTotal, -borderTotal)
    // Decorated box size: (contentWidth + 2*borderTotal, contentHeight + 2*borderTotal)
    const int decWidth = contentWidth + 2 * borderTotal;
    const int decHeight = contentHeight + topExtension + 2 * borderTotal;

    const bool enabled = m_style.has_value() || m_enabled.value_or(cfg.enabled);
    const bool want = enabled && shadow[3] > 0.0F && contentWidth > 0 && contentHeight > 0;
    if (!want) {
      hide();
      return;
    }

    shadow[3] *= m_alpha;
    place(m_node, parent, style.softness, style.offsetX, style.offsetY, shadow, decWidth, decHeight, borderTotal,
          topExtension, originX, originY, cornerRadius);

    if (m_style.has_value() && (m_style->contactOpacity.light > 0.0F || m_style->contactOpacity.dark > 0.0F) &&
        m_style->contactSoftness > 0) {
      std::array<float, 4> contact = baseColor(m_style->contactOpacity);
      contact[3] *= m_alpha;
      place(m_contact, parent, m_style->contactSoftness, 0, m_style->contactOffsetY, contact, decWidth, decHeight,
            borderTotal, topExtension, originX, originY, cornerRadius);
    } else if (m_contact != nullptr) {
      wlr_scene_node_set_enabled(&m_contact->node, false);
    }
  }

  void SurfaceShadow::place(
      SceneNodeRef<wlr_scene_shadow>& node, wlr_scene_tree* parent, int sigma, int offsetX, int offsetY,
      const std::array<float, 4>& color, int decWidth, int decHeight, int borderTotal, int topExtension, int originX,
      int originY, int cornerRadius
  ) {
    // Lazy create: first time only.
    if (node == nullptr) {
      node = wlr_scene_shadow_create(parent, 0, 0, 0, static_cast<float>(sigma), color.data());
      if (node == nullptr) {
        return;
      }
      wlr_scene_node_lower_to_bottom(&node->node);
      // Above the shape's own glass: the shadow shows only outside the shape (its hole), and the glass must not
      // sample it, or the edge bend refracts it into a dark ring inside the rim.
      wlr_scene_node* sibling = nullptr;
      wl_list_for_each(sibling, &parent->children, link) {
        if (sibling->type == WLR_SCENE_NODE_BLUR) {
          wlr_scene_node_place_above(&node->node, sibling);
        }
      }
    }

    // Node geometry: shadow extends sigma px beyond the decorated box on each side.
    int nodeWidth = decWidth + 2 * sigma;
    int nodeHeight = decHeight + 2 * sigma;
    int nodeX = originX - borderTotal - sigma + offsetX;
    int nodeY = originY - borderTotal - sigma + offsetY - topExtension;

    // Hole punched over the window+borders so the shadow never shows through
    // transparent surfaces. Node-local coordinates.
    wlr_box hole{
        .x = sigma - offsetX,
        .y = sigma - offsetY,
        .width = decWidth,
        .height = decHeight,
    };

    wlr_scene_node_set_position(&node->node, nodeX, nodeY);
    if (node->width != nodeWidth || node->height != nodeHeight) {
      wlr_scene_shadow_set_size(node, nodeWidth, nodeHeight);
    }

    // Sync parameters when changed.
    if (node->blur_sigma != static_cast<float>(sigma)) {
      wlr_scene_shadow_set_blur_sigma(node, static_cast<float>(sigma));
    }
    if (std::memcmp(node->color, color.data(), sizeof(node->color)) != 0) {
      wlr_scene_shadow_set_color(node, color.data());
    }
    if (node->corner_radius != cornerRadius) {
      wlr_scene_shadow_set_corner_radius(node, cornerRadius);
    }

    const std::array<int, 4> c =
        m_holeCorners.value_or(std::array<int, 4>{cornerRadius, cornerRadius, cornerRadius, cornerRadius});
    const fx_corner_radii corners = corner_radii_new(c[0], c[1], c[2], c[3]);
    wlr_scene_shadow_set_clipped_region(node, clipped_region{.area = hole, .corners = corners});

    wlr_scene_node_set_enabled(&node->node, true);
  }

  void SurfaceShadow::setEnabled(std::optional<bool> enabled) { m_enabled = enabled; }

  void SurfaceShadow::setStyle(std::optional<ShadowStyle> style) { m_style = style; }

  void SurfaceShadow::hide() {
    if (m_node != nullptr) {
      wlr_scene_node_set_enabled(&m_node->node, false);
    }
    if (m_contact != nullptr) {
      wlr_scene_node_set_enabled(&m_contact->node, false);
    }
  }

  void SurfaceShadow::setAlpha(float alpha) {
    m_alpha = alpha;
    if (m_node != nullptr) {
      auto shadow = baseColor(m_style.has_value() ? m_style->opacity : ShadowOpacity{});
      shadow[3] *= m_alpha;
      wlr_scene_shadow_set_color(m_node, shadow.data());
    }
    if (m_contact != nullptr && m_style.has_value()) {
      auto shadow = baseColor(m_style->contactOpacity);
      shadow[3] *= m_alpha;
      wlr_scene_shadow_set_color(m_contact, shadow.data());
    }
  }

  void SurfaceShadow::setBackdropLuminance(float luminance) {
    // Under this the colour moves by no more than a step of 8 bits. A wallpaper that moves gives a new value for each
    // frame, and each would cost another frame for a shadow that looks the same.
    constexpr float kSeen = 0.01F;
    const float backdrop = std::clamp(luminance, 0.0F, 1.0F);
    if (m_backdrop && std::abs(backdrop - *m_backdrop) < kSeen) {
      return;
    }
    m_backdrop = backdrop;
    setAlpha(m_alpha);
  }

  std::array<float, 4> schemeShadowColor(ShadowOpacity opacity, std::optional<float> backdrop) {
    const bool light = appearanceSettings().scheme == ColorScheme::Light;
    const std::uint32_t rgba = light ? Tokens::schemeLight.shadow : Tokens::schemeDark.shadow;
    const auto channel = [rgba](int shift) { return static_cast<float>((rgba >> shift) & 0xFFU) / 255.0F; };
    const float scaled = backdrop ? std::lerp(opacity.dark, opacity.light, *backdrop) : (light ? opacity.light : opacity.dark);
    return {channel(24), channel(16), channel(8), channel(0) * scaled};
  }

  std::array<float, 4> SurfaceShadow::baseColor(ShadowOpacity opacity) const {
    if (!m_style.has_value()) {
      return colorSettings().shadow;
    }
    return schemeShadowColor(opacity, m_backdrop);
  }

  void SurfaceShadow::reset() {
    m_node = nullptr;
    m_contact = nullptr;
  }

  void SurfaceShadow::setAnimationSource(wlr_scene_node* source) {
    if (m_node != nullptr) {
      wlr_scene_shadow_set_animation_source(m_node, source, colorSettings().shadow.data());
    }
  }

  bool mirrorShadow(
      wlr_scene_shadow*& copy, wlr_scene_tree* parent, const wlr_scene_shadow& source, double sx, double sy, double zoom,
      float alpha
  ) {
    if (copy == nullptr) {
      copy = wlr_scene_shadow_create(parent, 0, 0, 0, 0.0F, source.color);
      if (copy == nullptr) {
        return false;
      }
    }
    const auto edgeX = [sx](int value) { return static_cast<int>(std::lround(value * sx)); };
    const auto edgeY = [sy](int value) { return static_cast<int>(std::lround(value * sy)); };
    // Signed: a negative radius is a concave flare (fx_corner_radii).
    const auto corner = [zoom](int16_t value) { return static_cast<int16_t>(std::lround(value * zoom)); };
    const int left = edgeX(source.node.x);
    const int top = edgeY(source.node.y);
    wlr_scene_node_set_position(&copy->node, left, top);
    wlr_scene_shadow_set_size(
        copy, std::max(0, edgeX(source.node.x + source.width) - left), std::max(0, edgeY(source.node.y + source.height) - top)
    );
    wlr_scene_shadow_set_blur_sigma(copy, static_cast<float>(source.blur_sigma * zoom));
    wlr_scene_shadow_set_corner_radius(copy, static_cast<int>(std::lround(source.corner_radius * zoom)));
    const float color[4] = {source.color[0], source.color[1], source.color[2], source.color[3] * alpha};
    wlr_scene_shadow_set_color(copy, color);
    const clipped_region& hole = source.clipped_region;
    wlr_scene_shadow_set_clipped_region(
        copy,
        clipped_region{
            .area =
                {
                    .x = edgeX(source.node.x + hole.area.x) - left,
                    .y = edgeY(source.node.y + hole.area.y) - top,
                    .width = edgeX(source.node.x + hole.area.x + hole.area.width) - edgeX(source.node.x + hole.area.x),
                    .height = edgeY(source.node.y + hole.area.y + hole.area.height) - edgeY(source.node.y + hole.area.y),
                },
            .corners = {
                .top_left = corner(hole.corners.top_left),
                .top_right = corner(hole.corners.top_right),
                .bottom_right = corner(hole.corners.bottom_right),
                .bottom_left = corner(hole.corners.bottom_left),
            },
        }
    );
    return true;
  }

  ShadowSnapshot SurfaceShadow::snapshot(wlr_scene_tree* parent, wlr_scene_node* source, bool inPool) const {
    if (m_node == nullptr || !m_node->node.enabled) {
      return {};
    }
    auto* tree = wlr_scene_tree_create(parent);
    if (tree == nullptr) {
      return {};
    }
    auto* node = wlr_scene_shadow_create(
        tree, m_node->width, m_node->height, m_node->corner_radius, m_node->blur_sigma, m_node->color
    );
    if (node == nullptr) {
      wlr_scene_node_destroy(&tree->node);
      return {};
    }
    wlr_scene_node_set_position(&tree->node, source->x, source->y);
    if (inPool) {
      wlr_scene_node_lower_to_bottom(&tree->node);
    } else {
      wlr_scene_node_place_below(&tree->node, source);
    }
    wlr_scene_node_set_position(&node->node, m_node->node.x, m_node->node.y);
    wlr_scene_shadow_set_clipped_region(node, m_node->clipped_region);
    wlr_scene_shadow_set_animation_source(node, source, colorSettings().shadow.data());
    ShadowSnapshot result{
        .tree = tree,
        .node = node,
    };
    std::copy_n(m_node->color, 4, result.color.begin());
    return result;
  }
} // namespace andromeda
