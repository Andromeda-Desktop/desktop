#include "scene/selection_lens.h"

#include "config/config.h"
#include "scene/color.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  SelectionLens::SelectionLens(wlr_scene_tree* parent) : m_shadowTree(wlr_scene_tree_create(parent)) {
    m_shadow.setStyle(shadowStyle(Tokens::elevationE1));
    m_plate = wlr_scene_rect_create(parent, 1, 1, std::array<float, 4>{}.data());
    if (m_plate != nullptr) {
      m_plate->accepts_input = false;
    }
    hide();
  }

  void SelectionLens::moveTo(const wlr_box& item, bool travel) {
    const std::array<double, 4> target{
        static_cast<double>(item.x), static_cast<double>(item.y), static_cast<double>(item.x + item.width),
        static_cast<double>(item.y + item.height)
    };
    const bool moves = travel && config().animation.enabled && !config().appearance.reduceMotion;
    const SpringConfig lead = motionSpring(Tokens::springSnap);
    const SpringConfig trail = motionSpring(Tokens::springTrail);
    for (size_t axis = 0; axis < 2; ++axis) {
      AnimatedValue& low = m_edges[axis];
      AnimatedValue& high = m_edges[axis + 2];
      if (!moves) {
        low.snap(target[axis]);
        high.snap(target[axis + 2]);
        continue;
      }
      if (low.target() == target[axis] && high.target() == target[axis + 2]) {
        continue;
      }
      const bool forward = target[axis] > low.current();
      low.steerSpring(target[axis], forward ? trail : lead);
      high.steerSpring(target[axis + 2], forward ? lead : trail);
    }
  }

  void SelectionLens::settle() {
    for (AnimatedValue& edge : m_edges) {
      edge.snap(edge.target());
    }
  }

  bool SelectionLens::tick(double nowMsec) {
    bool moved = false;
    for (AnimatedValue& edge : m_edges) {
      if (edge.tick(nowMsec)) {
        moved = true;
        static_cast<void>(edge.finishSpringTail(1.0));
      }
    }
    return moved;
  }

  bool SelectionLens::animating() const {
    return std::ranges::any_of(m_edges, [](const AnimatedValue& edge) { return edge.animating(); });
  }

  wlr_box SelectionLens::box() const {
    const auto at = [this](size_t edge) { return static_cast<int>(std::lround(m_edges[edge].current())); };
    return {at(0), at(1), std::max(1, at(2) - at(0)), std::max(1, at(3) - at(1))};
  }

  void SelectionLens::draw(const wlr_box& box, int radius, float opacity) {
    if (m_plate == nullptr || m_shadowTree == nullptr) {
      return;
    }
    if (opacity <= 0.0F) {
      hide();
      return;
    }
    const bool light = config().appearance.scheme == ColorScheme::Light;
    std::array<float, 4> color{};
    premultiplied(color.data(), tokenColor(light ? Tokens::schemeLight.lens : Tokens::schemeDark.lens), opacity);
    wlr_scene_node_set_enabled(&m_plate->node, true);
    wlr_scene_node_set_position(&m_plate->node, box.x, box.y);
    wlr_scene_rect_set_size(m_plate, box.width, box.height);
    wlr_scene_rect_set_corner_radius(m_plate, radius);
    wlr_scene_rect_set_color(m_plate, color.data());
    m_shadow.setAlpha(opacity);
    m_shadow.update(m_shadowTree, box.width, box.height, 0, radius, 0, box.x, box.y);
  }

  void SelectionLens::hide() {
    if (m_plate != nullptr) {
      wlr_scene_node_set_enabled(&m_plate->node, false);
    }
    m_shadow.hide();
  }

} // namespace andromeda
