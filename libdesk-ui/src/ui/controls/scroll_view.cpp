#include "ui/controls/scroll_view.h"
#include "core/input/pointer_axis.h"

#include "render/animation/animation_manager.h"
#include "render/core/render_styles.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/rect_node.h"
#include "ui/controls/scrollbar.h"
#include "ui/palette.h"
#include "ui/scroll_into_view.h"
#include "motion/desk_motion.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include "core/input/input_codes.h"
#include <memory>
#include <utility>

namespace {

  constexpr float kDefaultWidth = 260.0F;

  float primaryPosition(const InputArea::PointerData& data, ScrollOrientation orientation) {
    return orientation == ScrollOrientation::Horizontal ? data.localX : data.localY;
  }

  std::uint32_t scrollAxis(ScrollOrientation orientation) {
    return orientation == ScrollOrientation::Horizontal ? PointerAxis::Horizontal
                                                        : PointerAxis::Vertical;
  }

  bool subtreeContains(const Node& root, const Node* target) {
    if (&root == target) {
      return true;
    }
    return std::ranges::any_of(root.children(), [target](const auto& child) {
      return subtreeContains(*child, target);
    });
  }

} // namespace

ScrollView::ScrollView() : m_scroll(*this, [this](bool moved) { scrollShown(moved); }) {
  m_paletteConn = paletteChanged().connect([this] { applyPalette(); });
  setClipChildren(true);

  auto background = std::make_unique<RectNode>();
  m_background = static_cast<RectNode*>(addChild(std::move(background)));
  m_background->setStyle(
      RoundedRectStyle{
          .fill = clearColor(),
          .border = clearColor(),
          .fillMode = FillMode::Solid,
          .radius = Style::scaledRadiusMd(),
          .softness = 1.0F,
          .borderWidth = 0,
      }
  );

  auto viewportArea = std::make_unique<InputArea>();
  viewportArea->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT || !scrollable()) {
      return;
    }
    if (data.pressed) {
      dragBegin(primaryPosition(data, m_orientation));
      return;
    }
    releaseDrag();
  });
  viewportArea->setOnLeave([this] {
    releaseDrag();
  });
  // A cancelled capture ends the drag like a release; otherwise a later leave would settle from this drag's start.
  viewportArea->setOnCancel([this] { releaseDrag(); });
  viewportArea->setOnMotion([this](const InputArea::PointerData& data) {
    if (m_viewportArea == nullptr || !m_viewportArea->pressed() || !scrollable()) {
      return;
    }
    dragMove(primaryPosition(data, m_orientation));
  });
  viewportArea->setOnAxisHandler([this](const InputArea::PointerData& data) {
    if (m_axisFilter && m_axisFilter(data)) {
      return true;
    }
    // A pager also turns on a mouse wheel of the other axis; a touchpad swipe must match the axis.
    const bool pages = m_scroll.pageStep() > 0.0F;
    const bool wheelPages = pages && data.axisSource != AxisSource::Finger;
    if (!scrollable() || (data.axis != scrollAxis(m_orientation) && !wheelPages)) {
      return false;
    }
    m_pointerScroll = true;

    const float delta = data.scrollDelta(m_scrollWheelStep);
    if (data.axisSource == AxisSource::Finger) {
      m_scroll.fingerMove(delta);
    } else if (!pages) {
      m_scroll.step(delta, data.axisLines);
    } else if (data.scrollStepStartsGesture() && delta != 0.0F) {
      // One page per wheel burst; the rest of the burst is ignored.
      m_scroll.turnPage(delta > 0.0F ? 1 : -1);
    }
    return true;
  });
  viewportArea->setOnAxisStop([this](std::uint32_t axis) {
    return axis == scrollAxis(m_orientation) && !m_dragging && m_scroll.fingerUp();
  });
  m_viewportArea = static_cast<InputArea*>(addChild(std::move(viewportArea)));
  // Keep scrolled content from painting over the border stroke.
  m_viewportArea->setClipChildren(true);

  auto content = std::make_unique<Flex>();
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Start);
  m_content = static_cast<Flex*>(m_viewportArea->addChild(std::move(content)));
  m_content->setPaintContained(true);

  auto scrollbar = std::make_unique<Scrollbar>();
  scrollbar->setOnScrollChanged([this](float offset) {
    m_pointerScroll = true;
    m_scroll.jump(offset);
  });
  m_scrollbar = static_cast<Scrollbar*>(addChild(std::move(scrollbar)));

  applyPalette();
}

void ScrollView::setOrientation(ScrollOrientation orientation) {
  if (m_orientation == orientation) {
    return;
  }
  m_orientation = orientation;
  m_scroll.place(0.0F);
  if (m_scrollbar != nullptr) {
    m_scrollbar->setOrientation(orientation);
  }
  markLayoutDirty();
  updateTouchScrollAxis();
}

void ScrollView::updateTouchScrollAxis() {
  m_viewportArea->setTouchScrollAxis(
      scrollable() ? (m_orientation == ScrollOrientation::Horizontal ? InputArea::TouchScrollAxis::Horizontal
                                                                     : InputArea::TouchScrollAxis::Vertical)
                   : InputArea::TouchScrollAxis::None
  );
}

void ScrollView::setScrollOffset(float offset) {
  m_pointerScroll = false;
  m_scroll.jump(offset);
}

void ScrollView::scrollBy(float delta, float notches) { m_scroll.step(delta, notches); }

void ScrollView::dragHover(DragHover& token, float sceneX, float sceneY) {
  float x = 0.0F;
  float y = 0.0F;
  if (animationManager() == nullptr || !scrollable() || !Node::mapFromScene(this, sceneX, sceneY, x, y)) {
    if (token && *token == this) token.reset();
    return;
  }
  if (!token) token = std::make_shared<const ScrollView*>(this);
  *token = this;
  m_pointerScroll = false;
  m_hoverToken = token;
  const float band = std::min(Tokens::spaceP32 * m_contentScale, height() * 0.5F);
  if (band <= 0.0F) return;
  const float near = std::max(0.0F, band - y);
  const float far = std::max(0.0F, y - (height() - band));
  m_hoverSpeed = 1600.0F * m_contentScale * (far - near) / band;
  if (m_hoverAnim || m_hoverSpeed == 0.0F) return;
  m_scroll.stop();
  constexpr float duration = 3600000.0F;
  m_hoverAnim = animationManager()->animateTimer(
      0.0F, duration, duration, Easing::Linear, [this, last = 0.0F](float elapsed) mutable {
        auto owner = m_hoverToken.lock();
        const float dt = static_cast<float>(desk::motion::frameStepMs(elapsed - last) / 1000.0);
        last = elapsed;
        if (!owner || *owner != this || m_hoverSpeed == 0.0F ||
            (m_hoverSpeed < 0.0F ? scrollOffset() <= 0.0F : scrollOffset() >= maxScrollOffset())) {
          animationManager()->cancel(std::exchange(m_hoverAnim, 0));
          return;
        }
        m_scroll.jump(scrollOffset() + m_hoverSpeed * dt);
      },
      [this] { m_hoverAnim = 0; }, this);
  markPaintDirty();
}

void ScrollView::dragBegin(float position) {
  m_scroll.fingerDown();
  m_pointerScroll = true;
  m_dragging = true;
  m_lastDragPosition = position;
}

void ScrollView::dragMove(float position) {
  if (!m_dragging) {
    return;
  }
  m_scroll.fingerMove(std::exchange(m_lastDragPosition, position) - position);
}

void ScrollView::setPaging(float step, float room, std::optional<float> fade) {
  m_scroll.setPageStep(step);
  const float fadeWidth = fade.value_or(room);
  if (m_pageRoom == room && m_pageFade == fadeWidth) {
    return;
  }
  m_pageRoom = room;
  m_pageFade = fadeWidth;
  for (Node* clip : {static_cast<Node*>(this), static_cast<Node*>(m_viewportArea)}) {
    clip->setClipOutset(room, room, room, room);
  }
  applyScrollOffset();
}

void ScrollView::scrollToPage(std::size_t page) {
  m_pointerScroll = false;
  m_scroll.goToPage(page);
}

void ScrollView::releaseDrag() {
  if (!m_dragging) {
    return;
  }
  m_dragging = false;
  (void)m_scroll.fingerUp();
}

void ScrollView::scrollShown(bool moved) {
  if (m_boundState != nullptr) {
    m_boundState->offset = scrollOffset();
  }
  applyScrollOffset();
  markPaintDirty();
  if (InputDispatcher* input = m_pointerScroll ? InputDispatcher::owning(this) : nullptr) {
    input->syncPointerHover();
  }
  if (moved && m_onScrollChanged) {
    m_onScrollChanged(scrollOffset());
  }
}

void ScrollView::setScrollbarVisible(bool visible) {
  if (m_showScrollbar == visible) {
    return;
  }
  m_showScrollbar = visible;
  markLayoutDirty();
}

void ScrollView::setReserveScrollbarGutter(bool reserve) {
  if (m_reserveScrollbarGutter == reserve) {
    return;
  }
  m_reserveScrollbarGutter = reserve;
  markLayoutDirty();
}

void ScrollView::setScrollbarInsetV(float inset) {
  if (m_scrollbar != nullptr) {
    m_scrollbar->setTrackInset(inset);
  }
  markLayoutDirty();
}

void ScrollView::setFill(const ColorSpec& fill) {
  m_backgroundFill = fill;
  applyPalette();
}

void ScrollView::setFill(const Color& fill) { setFill(fixedColorSpec(fill)); }

void ScrollView::clearFill() {
  m_backgroundFill = clearColorSpec();
  applyPalette();
}

void ScrollView::setBorder(const ColorSpec& border, float width) {
  // The border width feeds doLayout's clip box and content insets.
  if (m_backgroundBorderWidth != width) {
    markLayoutDirty();
  }
  m_backgroundBorder = border;
  m_backgroundBorderWidth = width;
  applyPalette();
}

void ScrollView::setBorder(const Color& border, float width) { setBorder(fixedColorSpec(border), width); }

void ScrollView::clearBorder() {
  if (m_backgroundBorderWidth != 0.0F) {
    markLayoutDirty();
  }
  m_backgroundBorder = clearColorSpec();
  m_backgroundBorderWidth = 0.0F;
  applyPalette();
}

void ScrollView::setRadius(float radius) {
  m_backgroundRadius = radius;
  applyPalette();
}

void ScrollView::setSoftness(float softness) {
  m_backgroundSoftness = softness;
  applyPalette();
}

void ScrollView::setCardStyle(float scale, float fillOpacity, bool showBorder) {
  setFill(colorSpecFromRole(ColorRole::Fill2, fillOpacity));
  if (showBorder) {
    setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);
  } else {
    clearBorder();
  }
  setRadius(Style::scaledRadiusXl(scale));
  setViewportPaddingH(Style::cardPadding * scale);
  setViewportPaddingV(Style::cardPadding * scale);
}

void ScrollView::bindState(ScrollViewState* state) {
  m_boundState = state;
  if (m_boundState != nullptr) {
    m_scroll.place(m_boundState->offset);
  }
  markLayoutDirty();
}

void ScrollView::setOnScrollChanged(std::function<void(float)> callback) { m_onScrollChanged = std::move(callback); }

void ScrollView::setOnPinch(std::function<void(const InputArea::PinchData&)> callback) {
  m_viewportArea->setOnPinch(std::move(callback));
}

void ScrollView::setStickToBottom(bool enabled) { m_stickToBottom = enabled; }

void ScrollView::setMarks(std::vector<float> marks) { m_scrollbar->setMarks(std::move(marks)); }

void ScrollView::requestScrollToOffset(float offset) {
  m_scroll.stop();
  m_pendingScrollOffset = offset;
  m_pendingScrollToBottom = false;
  markLayoutDirty();
}

void ScrollView::requestScrollToBottom() {
  m_scroll.stop();
  m_pendingScrollOffset.reset();
  m_pendingScrollToBottom = true;
  markLayoutDirty();
}

void ScrollView::requestScrollIntoView(const Node* target) {
  m_pendingScrollIntoView = target;
  markLayoutDirty();
}

void ScrollView::setContentScale(float scale) {
  const float clamped = std::max(0.1F, scale);
  if (m_contentScale == clamped) {
    return;
  }
  m_contentScale = clamped;
  if (m_scrollbar != nullptr) {
    m_scrollbar->setContentScale(clamped);
  }
  markLayoutDirty();
}

void ScrollView::setViewportPaddingH(float padding) {
  m_viewportPaddingH = padding;
  markLayoutDirty();
}

void ScrollView::setViewportPaddingV(float padding) {
  m_viewportPaddingV = padding;
  markLayoutDirty();
}

void ScrollView::setEdgeFade(float length) {
  m_edgeFade = std::max(0.0F, length);
  applyScrollOffset();
}

float ScrollView::scrollbarGutter() const noexcept {
  if (m_scrollbar != nullptr && m_scrollbar->autoHide()) {
    return 0.0F;
  }
  return (Style::scrollbarWidth + Style::scrollbarGap) * m_contentScale;
}

float ScrollView::viewportPaddingLeft() const noexcept {
  if (m_maxContentWidth <= 0.0F) {
    return m_viewportPaddingH;
  }
  const float spare = std::max(0.0F, width() - m_maxContentWidth - 2.0F * m_viewportPaddingH);
  if (m_contentAlign == ContentAlign::Centre) {
    return m_viewportPaddingH + spare * 0.5F;
  }
  return Style::rtl() ? m_viewportPaddingH + spare : m_viewportPaddingH;
}

float ScrollView::viewportPaddingRight() const noexcept {
  if (m_maxContentWidth <= 0.0F) {
    return m_viewportPaddingH;
  }
  const float spare = std::max(0.0F, width() - m_maxContentWidth - 2.0F * m_viewportPaddingH);
  return m_viewportPaddingH + spare - (viewportPaddingLeft() - m_viewportPaddingH);
}

float ScrollView::contentViewportWidth(bool reserveScrollbarGutter) const noexcept {
  const float gutter = m_orientation == ScrollOrientation::Vertical
          && (m_scrollbarShown || m_reserveScrollbarGutter || reserveScrollbarGutter)
      ? scrollbarGutter()
      : 0.0F;
  return std::max(0.0F, width() - viewportPaddingLeft() - viewportPaddingRight() - m_backgroundBorderWidth * 2.0F - gutter);
}

float ScrollView::contentViewportHeight() const noexcept {
  const float gutter = m_orientation == ScrollOrientation::Horizontal && m_scrollbarShown ? scrollbarGutter() : 0.0F;
  return std::max(0.0F, height() - (m_viewportPaddingV + m_backgroundBorderWidth) * 2.0F - gutter);
}

void ScrollView::applyPalette() {
  if (m_background != nullptr) {
    m_background->setStyle(
        RoundedRectStyle{
            .fill = resolveColorSpec(m_backgroundFill, this),
            .border = resolveColorSpec(m_backgroundBorder, this),
            .fillMode = FillMode::Solid,
            .radius = m_backgroundRadius,
            .softness = m_backgroundSoftness,
            .borderWidth = m_backgroundBorderWidth,
        }
    );
  }
}

void ScrollView::doLayout(Renderer& renderer) {
  if (m_background == nullptr || m_viewportArea == nullptr || m_content == nullptr || m_scrollbar == nullptr) {
    return;
  }

  const float w = width() > 0.0F ? width() : kDefaultWidth;
  const float clipInset = m_backgroundBorderWidth;
  const float clipW = std::max(0.0F, w - clipInset * 2.0F);
  const float insetLeft = viewportPaddingLeft() + m_backgroundBorderWidth;
  const float insetV = m_viewportPaddingV + m_backgroundBorderWidth;
  const float availableW = std::max(0.0F, w - insetLeft - viewportPaddingRight() - m_backgroundBorderWidth);

  // Stick-to-bottom compares against the extents of the previous pass.
  const bool wasAtBottom = scrollOffset() >= maxScrollOffset() - 1.0F;
  float limit = 0.0F;

  m_content->setPosition(0.0F, 0.0F);

  if (m_orientation == ScrollOrientation::Horizontal) {
    LayoutSize contentSize = m_content->measure(renderer, {});
    m_scrollbarShown = m_showScrollbar && contentSize.width > availableW + 0.5F;
    const float gutter = m_scrollbarShown ? scrollbarGutter() : 0.0F;
    const float contentWidth = std::max(availableW, contentSize.width);

    LayoutConstraints contentConstraints;
    contentConstraints.setExactWidth(contentWidth);
    // A sized view gives its content the full viewport height (columns of lists fill it); unsized, the content's own.
    const float sizedViewportH = height() > 0.0F ? std::max(0.0F, height() - insetV * 2.0F - gutter) : 0.0F;
    if (sizedViewportH > 0.0F) {
      contentConstraints.setExactHeight(sizedViewportH);
    }
    contentSize = m_content->measure(renderer, contentConstraints);
    m_content->arrange(
        renderer,
        LayoutRect{.x = viewportPaddingLeft(), .y = m_viewportPaddingV, .width = contentWidth,
                   .height = std::max(contentSize.height, sizedViewportH)}
    );

    const float naturalH = contentSize.height + insetV * 2.0F + gutter;
    const float h = height() > 0.0F ? height() : naturalH;
    const float viewportH = std::max(0.0F, h - insetV * 2.0F - gutter);
    m_viewportWidth = availableW;
    m_viewportHeight = viewportH;
    setSize(w, h);
    const float clipH = std::max(0.0F, h - clipInset * 2.0F);

    m_background->setPosition(0.0F, 0.0F);
    m_background->setFrameSize(w, h);
    m_viewportArea->setPosition(clipInset, clipInset);
    m_viewportArea->setFrameSize(clipW, clipH);

    limit = std::max(0.0F, contentWidth - availableW);
    if (!m_measuring) {
      m_scrollbar->setPosition(insetLeft, insetV + viewportH + Style::scrollbarGap * m_contentScale);
      m_scrollbar->setVisible(m_showScrollbar);
      m_scrollbar->update(availableW, contentWidth, scrollOffset());
    }
  } else {
    LayoutConstraints contentConstraints;
    contentConstraints.setExactWidth(availableW);
    LayoutSize contentSize = m_content->measure(renderer, contentConstraints);
    m_content->arrange(
        renderer,
        LayoutRect{.x = viewportPaddingLeft(), .y = m_viewportPaddingV, .width = availableW, .height = contentSize.height}
    );

    const float naturalH = contentSize.height + insetV * 2.0F;
    const float h = height() > 0.0F ? height() : naturalH;
    const float viewportH = std::max(0.0F, h - insetV * 2.0F);
    m_viewportHeight = viewportH;
    m_viewportWidth = availableW;
    setSize(w, h);
    const float clipH = std::max(0.0F, h - clipInset * 2.0F);

    m_background->setPosition(0.0F, 0.0F);
    m_background->setFrameSize(w, h);
    m_viewportArea->setPosition(clipInset, clipInset);
    m_viewportArea->setFrameSize(clipW, clipH);

    m_scrollbarShown = m_showScrollbar && m_content->height() > viewportH + 0.5F;
    const float gutter = m_scrollbarShown || m_reserveScrollbarGutter ? scrollbarGutter() : 0.0F;
    const float contentWidth = std::max(0.0F, availableW - gutter);
    if (std::abs(m_content->width() - contentWidth) >= 0.5F) {
      contentConstraints = {};
      contentConstraints.setExactWidth(contentWidth);
      contentSize = m_content->measure(renderer, contentConstraints);
      m_content->arrange(
          renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = contentWidth, .height = contentSize.height}
      );
    }

    const float contentHeight = m_content->height();
    limit = std::max(0.0F, contentHeight - viewportH);
    if (!m_measuring) {
      // An overlay bar takes no room and sits at the view's edge, outside a capped content column.
      const float edgeInset = m_scrollbar->autoHide() ? clipInset
          : Style::rtl()                ? insetLeft
                                        : viewportPaddingRight() + m_backgroundBorderWidth;
      const float scrollbarX = Style::rtl() ? edgeInset : w - edgeInset - m_scrollbar->reservedThickness();
      m_scrollbar->setPosition(scrollbarX, insetV);
      m_scrollbar->setVisible(m_showScrollbar);
      m_scrollbar->update(viewportH, contentHeight, scrollOffset());
    }
  }

  // A measure pass runs with another range: the scroll keeps its own.
  if (m_measuring) {
    return;
  }
  m_pixelScale = std::max(renderer.renderScale(), 1.0F);
  if (m_boundState != nullptr && m_boundState->offset != scrollOffset()) {
    m_scroll.place(m_boundState->offset);
  }
  m_scroll.setRange(0.0F, limit);
  m_scroll.setViewport(m_orientation == ScrollOrientation::Horizontal ? m_viewportWidth : m_viewportHeight);
  m_scroll.fit();
  updateTouchScrollAxis();
  // Pending jumps consume their flags even when the requested position is
  // already current, so they cannot fire again on an unrelated layout pass.
  const std::optional<float> requestedOffset = std::exchange(m_pendingScrollOffset, std::nullopt);
  const bool jumpToBottom = std::exchange(m_pendingScrollToBottom, false);
  std::optional<float> nextOffset;
  if (requestedOffset.has_value()) {
    nextOffset = std::clamp(*requestedOffset, 0.0F, limit);
  } else if (jumpToBottom || (m_stickToBottom && wasAtBottom)) {
    nextOffset = limit;
  }
  const bool jumps = nextOffset.has_value() && std::abs(*nextOffset - scrollOffset()) >= 0.001F;
  if (jumps) {
    m_scroll.place(*nextOffset);
  }
  if (m_boundState != nullptr) {
    m_boundState->offset = scrollOffset();
  }
  if (jumps && m_onScrollChanged) {
    m_onScrollChanged(scrollOffset());
  }

  applyScrollOffset();

  const Node* target = std::exchange(m_pendingScrollIntoView, nullptr);
  if (target != nullptr && m_orientation == ScrollOrientation::Vertical && subtreeContains(*m_content, target)) {
    scrollNodeIntoScrollView(*this, m_boundState, *target, 0.0F);
  }
}

LayoutSize ScrollView::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  // A measure pass lays out the content but must leave the scrollbar and scroll range of the last arrange alone.
  m_measuring = true;
  const LayoutSize measured = measureByLayout(renderer, constraints);
  m_measuring = false;
  applyScrollOffset();
  return measured;
}

void ScrollView::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void ScrollView::showRoom(float side, float below) {
  const bool rtl = Style::rtl();
  const float out = std::max(0.0F, side);
  for (Node* clip : {static_cast<Node*>(this), static_cast<Node*>(m_viewportArea)}) {
    clip->setClipOutset(rtl ? out : 0.0F, rtl ? 0.0F : out, below);
  }
  // The renderer may skip content whose own box is out of view: what comes in from the side is outside that box.
  m_content->setPaintContained(side <= 0.0F && below <= 0.0F);
  if (m_orientation == ScrollOrientation::Vertical) {
    m_scrollbar->setTranslation(rtl ? -side : side, 0.0F);
  }
}

void ScrollView::applyScrollOffset() {
  if (m_content != nullptr) {
    // Text and pictures snap to device pixels and plain shapes do not: whole-pixel steps keep them together.
    const float shown = std::round(scrollPosition() * m_pixelScale) / m_pixelScale;
    if (m_orientation == ScrollOrientation::Horizontal) {
      m_content->setPosition(viewportPaddingLeft() - shown, m_viewportPaddingV);
    } else {
      const float gutter = Style::rtl() && m_scrollbarShown ? scrollbarGutter() : 0.0F;
      m_content->setPosition(viewportPaddingLeft() + gutter, m_viewportPaddingV - shown);
    }
  }
  if (m_viewportArea != nullptr && m_orientation == ScrollOrientation::Vertical) {
    m_viewportArea->setEdgeFade(
        std::min(m_edgeFade, scrollOffset()), std::min(m_edgeFade, maxScrollOffset() - scrollOffset())
    );
  } else if (m_viewportArea != nullptr) {
    const float step = m_scroll.pageStep();
    const float page = step > 0.0F ? std::clamp(std::round(scrollPosition() / step) * step, 0.0F, maxScrollOffset()) : 0.0F;
    const float fade = step > 0.0F ? std::min(m_pageFade, std::abs(scrollPosition() - page)) : 0.0F;
    m_viewportArea->setEdgeFade(fade, fade, true);
  }
  if (m_scrollbar != nullptr && m_scrollbarShown) {
    const float viewportExtent = m_orientation == ScrollOrientation::Horizontal ? m_viewportWidth : m_viewportHeight;
    const float contentExtent = m_content != nullptr
        ? (m_orientation == ScrollOrientation::Horizontal ? m_content->width() : m_content->height())
        : 0.0F;
    m_scrollbar->update(viewportExtent, contentExtent, scrollOffset());
  }
}
