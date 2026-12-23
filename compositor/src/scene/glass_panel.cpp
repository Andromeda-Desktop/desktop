#include "scene/glass_panel.h"

#include "config/config.h"
#include "design_tokens.h"
#include "wlr.h"

namespace andromeda {

  GlassPanel::GlassPanel(wlr_scene_tree* parent, glass::Role role) : m_tree(wlr_scene_tree_create(parent)), m_role(role) {
    if (m_tree != nullptr) {
      m_scrimRect = wlr_scene_rect_create(m_tree, 1, 1, std::array<float, 4>{}.data());
    }
  }

  void GlassPanel::setEnabled(bool enabled) {
    if (m_tree != nullptr) {
      wlr_scene_node_set_enabled(&m_tree->node, enabled);
    }
  }

  void GlassPanel::setScrim(const std::array<float, 4>& color) {
    m_scrim = color;
    m_useScrim = true;
  }

  void GlassPanel::setBottomLayerOnly(bool bottomOnly) {
    m_bottomOnly = bottomOnly;
  }

  void GlassPanel::place(const wlr_box& box, int radius, float opacity) {
    if (m_tree == nullptr || m_scrimRect == nullptr) {
      return;
    }
    const SurfaceBlurOptions options{.enabled = true, .optimized = m_bottomOnly, .always = true};
    m_blur.setAlpha(opacity);
    wlr_scene_node_set_enabled(&m_scrimRect->node, m_useScrim);
    if (m_useScrim) {
      m_shadow.hide();
      m_blur.update(m_tree, nullptr, box, box, corner_radii_all(radius), nullptr, options);
      // Premultiplied, so a fade scales all four channels.
      std::array<float, 4> color = m_scrim;
      for (float& channel : color) {
        channel *= opacity;
      }
      wlr_scene_node_set_position(&m_scrimRect->node, box.x, box.y);
      wlr_scene_rect_set_size(m_scrimRect, box.width, box.height);
      wlr_scene_rect_set_corner_radius(m_scrimRect, radius);
      wlr_scene_rect_set_color(m_scrimRect, color.data());
      return;
    }

    m_shadow.setStyle(shadowStyle(glass::shadowLevel(m_role) == 2 ? Tokens::elevationE3 : Tokens::elevationE2));
    m_shadow.setAlpha(opacity);
    m_shadow.update(m_tree, box.width, box.height, 0, radius, 0, box.x, box.y);

    m_blur.setGlass(GlassLook{
        .recipe = glass::recipe(m_role, configRoleSettings()),
        .ink = config().appearance.scheme == ColorScheme::Light ? 1.0F : 0.0F,
    });
    m_blur.setExactShape(
        wlr_fbox{
            static_cast<double>(box.x), static_cast<double>(box.y), static_cast<double>(box.width),
            static_cast<double>(box.height)
        },
        static_cast<float>(radius)
    );
    // The glass draws its dark edge line one px outside the shape.
    const wlr_box edge{box.x - 1, box.y - 1, box.width + 2, box.height + 2};
    m_blur.update(m_tree, nullptr, edge, edge, corner_radii_all(0), nullptr, options);
  }
} // namespace andromeda
