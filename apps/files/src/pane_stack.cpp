#include "pane_stack.h"

#include "app/pane_slide.h"
#include "render/animation/motion_service.h"
#include "render/scene/input_area.h"
#include "ui/controls/box.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace {
  constexpr std::uint32_t kDoubleClickMs = 400;

  void takesInput(Node& pane, bool on) {
    pane.setHitTestVisible(on);
    pane.setExcludeSubtreeFromTabOrder(!on);
  }
} // namespace

FilePanes::FilePanes() {
  setDirection(FlexDirection::Horizontal);
  setFlexGrow(1.0F);
  setClipChildren(true);
}

void FilePanes::setPane(std::size_t slot, std::unique_ptr<Node> pane) {
  auto clip = std::make_unique<Node>();
  clip->setClipChildren(true);
  Node* content = clip->addChild(std::move(pane));
  m_panes[slot] = {.clip = addChild(std::move(clip)), .content = content, .shown = {}};
}

void FilePanes::setRule(std::unique_ptr<Box> rule, float width) {
  m_rule = static_cast<Box*>(addChild(std::move(rule)));
  m_ruleWidth = width;
}

void FilePanes::setShare(float share, float least) {
  share = std::clamp(share, 0.0F, 1.0F);
  if (share != m_share || least != m_least) {
    m_share = share;
    m_least = least;
    markLayoutDirty();
  }
}

void FilePanes::setGrip(float width, std::function<void(float share)> moved, std::function<void()> settled) {
  struct Drag {
    std::optional<float> offset; // from the rule to the pointer
    std::uint32_t pressed = 0;   // when, for the double click
  };
  auto drag = std::make_shared<Drag>();
  auto grip = ui::inputArea({.out = &m_grip, .cursorShape = CursorShape::ColResize, .focusable = false, .width = width,
                             .zIndex = 2, .participatesInLayout = false});
  const auto at = [this](const InputArea::PointerData& d) {
    float x = 0.0F;
    float y = 0.0F;
    (void)Node::mapFromScene(this, d.sceneX, d.sceneY, x, y);
    return Style::rtl() ? this->width() - x : x;
  };
  grip->setOnPress([this, drag, at, moved, settled = std::move(settled)](const InputArea::PointerData& d) {
    if (d.button != BTN_LEFT) {
      return;
    }
    if (!d.pressed) {
      if (std::exchange(drag->offset, std::nullopt).has_value()) {
        settled();
      }
      return;
    }
    if (drag->pressed != 0 && d.time - drag->pressed < kDoubleClickMs) {
      moved(0.5F);
    }
    drag->pressed = d.time;
    drag->offset = at(d) - leadWidth(this->width());
  });
  grip->setOnMotion([this, drag, at, moved = std::move(moved)](const InputArea::PointerData& d) {
    if (const float room = this->width() - m_ruleWidth; drag->offset.has_value() && room > 0.0F) {
      moved((at(d) - *drag->offset) / room);
    }
  });
  addChild(std::move(grip));
}

void FilePanes::dock(std::optional<std::size_t> leaving) {
  m_leaving = leaving;
  for (std::size_t slot = 0; slot < m_panes.size(); ++slot) {
    if (Node* clip = m_panes[slot].clip; clip != nullptr) {
      takesInput(*clip, slot != leaving);
      clip->setZIndex(slot == leaving ? 1 : 0); // a pane that fades out covers the one that stays
    }
  }
  markLayoutDirty();
}

std::vector<std::unique_ptr<Node>> FilePanes::take(std::size_t slot) {
  std::vector<std::unique_ptr<Node>> out;
  if (m_panes[slot].clip == nullptr || m_panes[1].clip == nullptr) {
    return out;
  }
  out.push_back(removeChild(m_panes[slot].clip));
  out.push_back(removeChild(std::exchange(m_rule, nullptr)));
  if (m_grip != nullptr) {
    out.push_back(removeChild(std::exchange(m_grip, nullptr)));
  }
  m_panes[0] = m_panes[1 - slot];
  m_panes[1] = {};
  dock(std::nullopt);
  return out;
}

LayoutSize FilePanes::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{});
}

float FilePanes::leadWidth(float viewWidth) const noexcept {
  const float room = std::max(0.0F, viewWidth - m_ruleWidth);
  const float least = std::min(m_least, room / 2.0F);
  return std::round(std::clamp(room * m_share, least, room - least));
}

void FilePanes::doLayout(Renderer& renderer) {
  const float w = width();
  const float h = height();
  const float lead = leadWidth(w);
  for (std::size_t slot = 0; slot < m_panes.size(); ++slot) {
    const Pane& pane = m_panes[slot];
    if (pane.clip == nullptr) {
      continue;
    }
    const bool alone = m_panes[1].clip == nullptr || m_leaving == 1 - slot;
    const float x = alone || slot == 0 ? 0.0F : lead + m_ruleWidth;
    const float paneWidth = alone ? w : slot == 0 ? lead : std::max(0.0F, w - x);
    pane.clip->setPosition(Style::rtl() ? w - x - paneWidth : x, 0.0F);
    pane.clip->setSize(paneWidth, h);
    pane.content->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = paneWidth, .height = h});
  }
  if (m_rule != nullptr) {
    m_rule->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = m_ruleWidth, .height = h});
  }
}

void FilePanes::show(float viewWidth, float height, float away) {
  const bool rtl = Style::rtl();
  const bool fades = MotionService::instance().reduced();
  // x: from the view's leading edge.
  const auto place = [&](Node& node, float x, float opacity) {
    node.setTranslation((rtl ? viewWidth - x - node.width() : x) - node.x(), 0.0F);
    node.setOpacity(opacity);
  };
  const auto placePane = [&](std::size_t slot, float x, float paneWidth, float split, float opacity) {
    Pane& pane = m_panes[slot];
    pane.clip->setFrameSize(std::max(0.0F, paneWidth), height);
    place(*pane.clip, x, opacity);
    pane.content->setTranslation(rtl ? pane.clip->width() - pane.content->width() : 0.0F, 0.0F);
    pane.shown = {.width = pane.clip->width(), .split = split};
  };
  if (m_panes[0].clip == nullptr) {
    return;
  }
  if (m_grip != nullptr) {
    m_grip->setVisible(away == 0.0F);
    m_grip->setFrameSize(m_grip->width(), height);
    place(*m_grip, leadWidth(viewWidth) + (m_ruleWidth - m_grip->width()) / 2.0F, 1.0F);
  }
  if (m_panes[1].clip == nullptr) {
    placePane(0, 0.0F, viewWidth, 0.0F, 1.0F);
    return;
  }
  m_rule->setFrameSize(m_ruleWidth, height);
  const float lead = leadWidth(viewWidth);
  const float trailX = lead + m_ruleWidth;
  const float leadShare = 1.0F - std::max(0.0F, -away); // of each pane in the view
  const float trailShare = 1.0F - std::max(0.0F, away);
  if (fades) {
    placePane(0, 0.0F, m_leaving == 1 ? viewWidth : lead, trailShare, leadShare);
    placePane(1, m_leaving == 0 ? 0.0F : trailX, m_leaving == 0 ? viewWidth : viewWidth - trailX, leadShare, trailShare);
    place(*m_rule, lead, std::min(leadShare, trailShare));
    return;
  }
  const float ruleX = away >= 0.0F ? lead + ((viewWidth - lead) * away) : lead + (trailX * away);
  // The pane that travels keeps its width; the other one fills what is left.
  placePane(0, away < 0.0F ? ruleX - lead : 0.0F, away < 0.0F ? lead : ruleX, trailShare, 1.0F);
  placePane(1, ruleX + m_ruleWidth, away > 0.0F ? viewWidth - trailX : viewWidth - ruleX - m_ruleWidth, leadShare, 1.0F);
  place(*m_rule, ruleX, 1.0F);
}

PaneStack::PaneStack(std::unique_ptr<Flex> view, FilePanes* panes, Flex* foot, Bars bars)
    : m_bars(std::move(bars)), m_panes(panes), m_foot(foot) {
  setClipChildren(true);
  setFlexGrow(1.0F);
  view->setClipChildren(true);
  m_view = static_cast<Flex*>(addChild(std::move(view)));
}

void PaneStack::setDetails(std::unique_ptr<Flex> pane, float width, bool over) {
  pane->setClipChildren(true);
  pane->setZIndex(over ? 1 : 0);
  takesInput(*pane, m_detailsDocked);
  m_details = static_cast<Flex*>(addChild(std::move(pane)));
  m_detailsWidth = width;
  m_detailsOver = over;
  markLayoutDirty();
}

void PaneStack::setTerminal(std::unique_ptr<Node> pane, float height) {
  takesInput(*pane, m_terminalDocked);
  m_terminal = addChild(std::move(pane));
  m_terminalHeight = height;
  markLayoutDirty();
}

void PaneStack::setTerminalHeight(float height) {
  if (height != m_terminalHeight) {
    m_terminalHeight = height;
    markLayoutDirty();
  }
}

Node* PaneStack::details() const noexcept { return m_details; }

std::unique_ptr<Node> PaneStack::takeDetails() {
  Node* pane = std::exchange(m_details, nullptr);
  return pane != nullptr ? removeChild(pane) : nullptr;
}

std::unique_ptr<Node> PaneStack::takeTerminal() {
  Node* pane = std::exchange(m_terminal, nullptr);
  return pane != nullptr ? removeChild(pane) : nullptr;
}

void PaneStack::dockDetails(bool docked) {
  if (m_details != nullptr) {
    takesInput(*m_details, docked);
  }
  if (std::exchange(m_detailsDocked, docked) != docked) {
    markLayoutDirty();
  }
}

void PaneStack::dockTerminal(bool docked) {
  if (m_terminal != nullptr) {
    takesInput(*m_terminal, docked);
  }
  if (std::exchange(m_terminalDocked, docked) != docked) {
    markLayoutDirty();
  }
}

LayoutSize PaneStack::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{});
}

void PaneStack::doLayout(Renderer& renderer) {
  const bool rtl = Style::rtl();
  const float side = m_details != nullptr && m_detailsDocked && !m_detailsOver ? m_detailsWidth : 0.0F;
  const float under = m_terminal != nullptr && m_terminalDocked ? m_terminalHeight : 0.0F;
  m_shownWidth = width();
  m_viewWidth = std::max(0.0F, width() - side);
  m_viewHeight = std::max(0.0F, height() - under);
  m_view->arrange(renderer, {.x = rtl ? side : 0.0F, .y = 0.0F, .width = m_viewWidth, .height = m_viewHeight});
  m_panesHeight = m_panes->height();
  for (const Bar& bar : m_bars()) {
    // The view clips the rule: it spans every width a slide shows.
    bar.rule->arrange(renderer, {.x = rtl ? -side : 0.0F, .y = bar.rule->y(), .width = width() + side,
                                 .height = bar.rule->height()});
  }
  if (m_details != nullptr) {
    m_details->arrange(renderer, {.x = rtl ? 0.0F : width() - m_detailsWidth, .y = 0.0F, .width = m_detailsWidth,
                                  .height = height()});
  }
  if (m_terminal != nullptr) {
    m_terminal->arrange(renderer, {.x = 0.0F, .y = height() - m_terminalHeight, .width = width(), .height = m_terminalHeight});
  }
}

void PaneStack::show(float detailsShare, float terminalShare, float filesAway) {
  const bool rtl = Style::rtl();
  const bool fades = MotionService::instance().reduced();
  const float detailsAt = !fades ? detailsShare : m_detailsDocked ? 1.0F : 0.0F;
  const float terminalAt = !fades ? terminalShare : m_terminalDocked ? 1.0F : 0.0F;
  const float side = m_details != nullptr && !m_detailsOver ? m_detailsWidth * detailsAt : 0.0F;
  const float under = m_terminal != nullptr ? m_terminalHeight * terminalAt : 0.0F;
  const float room = m_shownWidth - width();
  const float shownWidth = std::max(0.0F, m_shownWidth - side);
  const float shownHeight = std::max(0.0F, height() - under);
  const float drop = shownHeight - m_viewHeight;
  const float panesHeight = std::max(0.0F, m_panesHeight + drop);
  setClipOutset(0.0F, room, 0.0F);
  m_view->showFrameSize(shownWidth, shownHeight);
  m_panes->showFrameSize(shownWidth, panesHeight);
  m_foot->setTranslation(0.0F, drop);
  for (const Bar& bar : m_bars()) {
    showPaneWidth({.pane = m_view, .header = bar.row, .trail = bar.trail, .holder = m_panes}, m_viewWidth, shownWidth,
                  PaneContent::Placed);
    bar.rule->setFrameSize(width() + m_detailsWidth + std::max(0.0F, room), bar.rule->height());
  }
  m_panes->show(shownWidth, panesHeight, filesAway);
  m_view->setTranslation(rtl ? m_viewWidth - shownWidth + room : 0.0F, 0.0F);
  if (m_details != nullptr) {
    const float away = fades ? 0.0F : m_detailsWidth * (1.0F - detailsShare);
    m_details->setTranslation(rtl ? -away : room + away, 0.0F);
    m_details->setOpacity(fades ? detailsShare : 1.0F);
    m_details->showFrameSize(m_detailsWidth, shownHeight);
  }
  if (m_terminal != nullptr) {
    m_terminal->setTranslation(0.0F, fades ? 0.0F : m_terminalHeight * (1.0F - terminalShare));
    m_terminal->setOpacity(fades ? terminalShare : 1.0F);
    m_terminal->setFrameSize(m_shownWidth, m_terminalHeight);
  }
}
