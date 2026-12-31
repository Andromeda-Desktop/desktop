#include "shell/lockscreen/lock_editor_slots.h"

#include "design_tokens.h"
#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

  constexpr Color kClear = rgba(0.0F, 0.0F, 0.0F, 0.0F);

  RectNode* addRect(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }

  void place(RectNode* node, const LockEditorSlots::Rect& r, bool hover, bool empty, float s) {
    node->setPosition(r.x, r.y);
    node->setSize(r.w, r.h);
    node->setStyle(RoundedRectStyle{
        .fill = hover ? lock_ink::fill2() : kClear,
        .border = empty || hover ? lock_ink::slotEdge() : kClear,
        .radius = Style::scaledRadius(Tokens::radiusR16, s),
        .borderWidth = 1.5F * s,
        .borderDash = 6.0F * s,
        .borderGap = 4.0F * s,
    });
  }

} // namespace

void LockEditorSlots::build(Node& root) {
  m_group = root.addChild(std::make_unique<Node>());
  m_group->setZIndex(9);
  for (Place& p : m_places) {
    p.outline = addRect(*m_group);
    auto plus = std::make_unique<Label>();
    plus->setText("+");
    p.plus = static_cast<Label*>(m_group->addChild(std::move(plus)));
  }
  m_bottom = addRect(*m_group);
}

void LockEditorSlots::layout(
    Renderer& renderer, const State& state, const std::vector<Rect>& placeRects, Rect bottomRect, float scale
) {
  m_state = state;
  const float s = std::max(0.1F, scale);
  for (int i = 0; i < kPlaces; ++i) {
    Place& p = m_places[static_cast<std::size_t>(i)];
    const bool shown = state.active && i < state.places && i < static_cast<int>(placeRects.size());
    const bool empty = i >= state.placed;
    p.outline->setVisible(shown);
    p.plus->setVisible(shown && empty);
    p.rect = shown ? placeRects[static_cast<std::size_t>(i)] : Rect{};
    if (!shown) {
      continue;
    }
    place(p.outline, p.rect, state.hover == Hit{Target::Place, i}, empty, s);
    p.plus->setFontSize(Tokens::typeTitle3.size * s);
    p.plus->setColor(lock_ink::ink2());
    p.plus->measure(renderer);
    p.plus->setPosition(
        std::round(p.rect.x + (p.rect.w - p.plus->width()) * 0.5F),
        std::round(p.rect.y + (p.rect.h - p.plus->height()) * 0.5F)
    );
  }
  const bool bottom = state.active && state.bottom && bottomRect.w > 0.0F;
  m_bottom->setVisible(bottom);
  m_bottomRect = bottom ? bottomRect : Rect{};
  if (bottom) {
    place(m_bottom, m_bottomRect, state.hover == Hit{Target::BottomSlot, -1}, true, s);
  }
}

LockEditorSlots::Hit LockEditorSlots::hitTest(float x, float y) const {
  if (!m_state.active) {
    return {};
  }
  for (int i = 0; i < kPlaces; ++i) {
    if (m_places[static_cast<std::size_t>(i)].rect.contains(x, y)) {
      return {Target::Place, i};
    }
  }
  return m_bottomRect.contains(x, y) ? Hit{Target::BottomSlot, -1} : Hit{};
}
