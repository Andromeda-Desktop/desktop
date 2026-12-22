#include "pane_stack.h"

#include "app/pane_slide.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

PaneStack::PaneStack(std::unique_ptr<Flex> view, Flex* panes, Flex* foot, Bars bars)
    : m_bars(std::move(bars)), m_panes(panes), m_foot(foot) {
  setClipChildren(true);
  setFlexGrow(1.0F);
  view->setClipChildren(true);
  panes->setClipChildren(true);
  m_view = static_cast<Flex*>(addChild(std::move(view)));
}

void PaneStack::setDetails(std::unique_ptr<Flex> pane, float width, bool over) {
  pane->setClipChildren(true);
  pane->setZIndex(over ? 1 : 0);
  pane->setHitTestVisible(m_detailsDocked);
  m_details = static_cast<Flex*>(addChild(std::move(pane)));
  m_detailsWidth = width;
  m_detailsOver = over;
  markLayoutDirty();
}

void PaneStack::setTerminal(std::unique_ptr<Node> pane, float height) {
  pane->setHitTestVisible(m_terminalDocked);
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
    m_details->setHitTestVisible(docked);
  }
  if (std::exchange(m_detailsDocked, docked) != docked) {
    markLayoutDirty();
  }
}

void PaneStack::dockTerminal(bool docked) {
  if (m_terminal != nullptr) {
    m_terminal->setHitTestVisible(docked);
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

void PaneStack::show(float detailsShare, float terminalShare) {
  const bool rtl = Style::rtl();
  const float side = m_details != nullptr && !m_detailsOver ? m_detailsWidth * detailsShare : 0.0F;
  const float under = m_terminal != nullptr ? m_terminalHeight * terminalShare : 0.0F;
  const float shownWidth = std::max(0.0F, width() - side);
  const float shownHeight = std::max(0.0F, height() - under);
  const float drop = shownHeight - m_viewHeight;
  m_view->showFrameSize(m_view->width(), shownHeight);
  m_panes->showFrameSize(m_panes->width(), std::max(0.0F, m_panesHeight + drop));
  m_foot->setTranslation(0.0F, drop);
  for (const Bar& bar : m_bars()) {
    showPaneWidth({.pane = m_view, .header = bar.row, .trail = bar.trail, .holder = m_panes}, m_viewWidth, shownWidth, 0.0F,
                  PaneContent::Leading);
  }
  m_view->setTranslation(rtl ? m_viewWidth - shownWidth : 0.0F, 0.0F);
  if (m_details != nullptr) {
    m_details->setTranslation((rtl ? -m_detailsWidth : m_detailsWidth) * (1.0F - detailsShare), 0.0F);
    m_details->showFrameSize(m_detailsWidth, shownHeight);
  }
  if (m_terminal != nullptr) {
    m_terminal->setTranslation(0.0F, m_terminalHeight * (1.0F - terminalShare));
  }
}
