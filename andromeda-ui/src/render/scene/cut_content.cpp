#include "render/scene/cut_content.h"

#include "render/core/damage_region.h"
#include "render/core/mat3.h"
#include "render/scene/accessible.h"
#include "render/scene/glyph_node.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "render/scene/text_node.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>

namespace {

  // Rounding, and the ink of a letter that leans over its box.
  constexpr float kSlack = 1.5F;
  constexpr float kFar = std::numeric_limits<float>::max();

  struct Limits {
    DamageRect surface;
    DamageRect parents{-kFar, -kFar, kFar, kFar};
  };

  DamageRect boundsOf(const DamageRect& box, const Mat3& world) {
    const Vec2 a = world.transformPoint(box.x0, box.y0);
    const Vec2 b = world.transformPoint(box.x1, box.y1);
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
  }

  float pastEdge(const DamageRect& box, const DamageRect& limit) {
    return std::max({limit.x0 - box.x0, limit.y0 - box.y0, box.x1 - limit.x1, box.y1 - limit.y1});
  }

  bool isControl(const Node& node) {
    const Accessible* accessible = node.accessible();
    if (accessible == nullptr) {
      return false;
    }
    switch (accessible->role) {
    case AccessibleRole::Button:
    case AccessibleRole::ToggleButton:
    case AccessibleRole::CheckBox:
    case AccessibleRole::RadioButton:
    case AccessibleRole::Slider:
    case AccessibleRole::SpinButton:
    case AccessibleRole::TextField:
    case AccessibleRole::PasswordField:
    case AccessibleRole::Tab:
    case AccessibleRole::TabList: // a switch: its rounded end lies outside its last tab
      return true;
    default:
      return false;
    }
  }

  struct Ink {
    const Node* node = nullptr;
    std::string what;
    DamageRect box;
    DamageRect shown;
  };

  // Up to three levels above both: the parts of one row.
  bool inOneRow(const Node& a, const Node& b) {
    const Node* above = a.parent();
    for (int i = 0; i < 3 && above != nullptr; ++i, above = above->parent()) {
      const Node* other = b.parent();
      for (int k = 0; k < 3 && other != nullptr; ++k, other = other->parent()) {
        if (above == other) {
          return true;
        }
      }
    }
    return false;
  }

  void check(const std::string& what, const DamageRect& box, const Limits& limits, std::vector<CutContent>& cut) {
    if (box.empty() || !box.overlaps(limits.surface) || !box.overlaps(limits.parents)) {
      return;
    }
    if (const float past = pastEdge(box, limits.surface); past > kSlack) {
      cut.push_back({CutContent::Edge::Surface, what, past, box.x0, box.y0});
    } else if (const float inside = pastEdge(box, limits.parents); inside > kSlack) {
      cut.push_back({CutContent::Edge::Parent, what, inside, box.x0, box.y0});
    }
  }

  void walk(const Node& node, const Mat3& above, Limits limits, std::vector<CutContent>& cut, std::vector<Ink>& inks) {
    if (!node.visible() || node.opacity() <= 0.0F) {
      return;
    }
    const Mat3 world = above * node.localTransform();
    const DamageRect box = boundsOf({0.0F, 0.0F, node.width(), node.height()}, world);
    if (const auto* text = dynamic_cast<const TextNode*>(&node); text != nullptr) {
      const bool scrollsItself = node.parent() != nullptr && node.parent()->clipChildren();
      if (!text->sensitive() && !text->text().empty() && !scrollsItself) {
        const std::string what = std::format("the text \"{}\"", text->text());
        const DamageRect ink = boundsOf(text->paintExtent(), world);
        check(what, ink, limits, cut);
        inks.push_back({&node, what, ink, limits.parents});
      }
    } else if (const auto* glyph = dynamic_cast<const GlyphNode*>(&node); glyph != nullptr) {
      check(std::format("the symbol U+{:04X}", static_cast<std::uint32_t>(glyph->codepoint())), box, limits, cut);
    } else if (isControl(node)) {
      // Its area may be larger than what its parent shows of it.
      const Limits window{.surface = limits.surface};
      check(std::format("the {} \"{}\"", accessibleRoleName(node.accessible()->role),
                        node.accessible()->role == AccessibleRole::TabList ? accessibleContent(node) : accessibleName(node)), box, window, cut);
    }

    if (node.clipChildren()) {
      limits.parents = {std::max(limits.parents.x0, box.x0), std::max(limits.parents.y0, box.y0),
                        std::min(limits.parents.x1, box.x1), std::min(limits.parents.y1, box.y1)};
      if (const auto* area = dynamic_cast<const InputArea*>(&node); area != nullptr && area->scrolls()) {
        const std::uint32_t ways = area->acceptedScrollDirections();
        const auto takes = [ways](InputArea::ScrollDirection way) { return (ways & InputArea::scrollDirectionMask(way)) != 0; };
        // A view that scrolls one way drags on that axis; its wheel may take every direction.
        const auto drags = area->touchScrollAxis();
        if (drags == InputArea::TouchScrollAxis::Vertical
            || (drags == InputArea::TouchScrollAxis::None && takes(InputArea::ScrollDirection::Down))) {
          limits.parents.y0 = limits.surface.y0 = -kFar;
          limits.parents.y1 = limits.surface.y1 = kFar;
        }
        if (drags == InputArea::TouchScrollAxis::Horizontal
            || (drags == InputArea::TouchScrollAxis::None && takes(InputArea::ScrollDirection::Right))) {
          limits.parents.x0 = limits.surface.x0 = -kFar;
          limits.parents.x1 = limits.surface.x1 = kFar;
        }
      }
    }
    for (const auto& child : node.children()) {
      walk(*child, world, limits, cut, inks);
    }
  }

} // namespace

std::vector<CutContent> cutContent(const Node& root, float width, float height) {
  std::vector<CutContent> cut;
  std::vector<Ink> inks;
  walk(root, Mat3::identity(), {.surface = {0.0F, 0.0F, width, height}}, cut, inks);
  for (std::size_t i = 0; i < inks.size(); ++i) {
    for (std::size_t k = i + 1; k < inks.size(); ++k) {
      const DamageRect& a = inks[i].box;
      const DamageRect& b = inks[k].box;
      const float over = std::min({a.x1 - b.x0, b.x1 - a.x0, a.y1 - b.y0, b.y1 - a.y0});
      if (over > 2.0F * kSlack && inks[i].what != inks[k].what && a.overlaps(inks[i].shown) && b.overlaps(inks[k].shown)
          && inOneRow(*inks[i].node, *inks[k].node)) {
        cut.push_back({CutContent::Edge::Neighbour, std::format("{} and {}", inks[i].what, inks[k].what), over, b.x0, b.y0});
      }
    }
  }
  return cut;
}
