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
  constexpr float kMinFlingVelocity = 0.12F;
  constexpr float kFlingDeceleration = 0.003F;
  constexpr float kPageFlickVelocity = 0.3F; // px/ms
  constexpr float kPageProjectionMs = 120.0F;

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

ScrollView::ScrollView() {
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
    const bool wheelPages = m_pageStep > 0.0F && data.axisSource != AxisSource::Finger;
    if (!scrollable() || (data.axis != scrollAxis(m_orientation) && !wheelPages)) {
      return false;
    }
    m_pointerScroll = true;

    if (m_pageStep > 0.0F) {
      // One page per gesture burst; the rest of the burst is ignored.
      if (data.scrollStepStartsGesture() && data.scrollDelta(m_scrollWheelStep) != 0.0F) {
        const float base = m_scrollAnimId != 0 ? m_targetScrollOffset : m_scrollOffset;
        const auto from = static_cast<long>(std::lround(base / m_pageStep));
        const long to = std::clamp(from + (data.scrollDelta(m_scrollWheelStep) > 0.0F ? 1L : -1L), 0L,
                                   static_cast<long>(pageCount()) - 1);
        springToPage(static_cast<std::size_t>(to), 0.0F);
      }
      return true;
    }
    const float delta = data.scrollDelta(m_scrollWheelStep);
    if (data.axisSource == AxisSource::Finger) {
      jumpTo(m_scrollOffset + delta);
    } else {
      scrollBy(delta);
    }
    return true;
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
    jumpTo(offset);
  });
  m_scrollbar = static_cast<Scrollbar*>(addChild(std::move(scrollbar)));

  applyPalette();
}

void ScrollView::setOrientation(ScrollOrientation orientation) {
  if (m_orientation == orientation) {
    return;
  }
  stopScrollAnimation();
  m_orientation = orientation;
  m_scrollOffset = 0.0F;
  m_targetScrollOffset = 0.0F;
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
  jumpTo(offset);
}

void ScrollView::jumpTo(float offset) {
  stopScrollAnimation();
  applyScrollOffsetValue(clampOffset(offset));
}

void ScrollView::scrollBy(float delta) {
  if (delta == 0.0F) {
    return;
  }
  const float base = m_scrollAnimId != 0 ? m_targetScrollOffset : m_scrollOffset;
  animateScrollTo(clampOffset(base + delta));
}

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
  stopScrollAnimation();
  constexpr float duration = 3600000.0F;
  m_hoverAnim = animationManager()->animateTimer(
      0.0F, duration, duration, Easing::Linear, [this, last = 0.0F](float elapsed) mutable {
        auto owner = m_hoverToken.lock();
        const float dt = static_cast<float>(desk::motion::frameStepMs(elapsed - last) / 1000.0);
        last = elapsed;
        if (!owner || *owner != this || m_hoverSpeed == 0.0F ||
            (m_hoverSpeed < 0.0F ? m_scrollOffset <= 0.0F : m_scrollOffset >= m_maxScrollOffset)) {
          animationManager()->cancel(std::exchange(m_hoverAnim, 0));
          return;
        }
        applyScrollOffsetValue(m_scrollOffset + m_hoverSpeed * dt);
      },
      [this] { m_hoverAnim = 0; }, this);
  markPaintDirty();
}

void ScrollView::stopScrollAnimation() {
  if (m_scrollAnimId != 0 && animationManager() != nullptr) {
    animationManager()->cancel(m_scrollAnimId);
    m_scrollAnimId = 0;
  }
  m_targetScrollOffset = m_scrollOffset;
}

void ScrollView::animateScrollTo(float target, float velocityPxPerS) {
  const float clampedTarget = clampOffset(target);

  if (animationManager() == nullptr) {
    applyScrollOffsetValue(clampedTarget);
    return;
  }

  const bool running = m_scrollAnimId != 0;
  if (!running) {
    stopScrollAnimation();
  }
  m_targetScrollOffset = clampedTarget;

  if (!running && std::abs(clampedTarget - m_scrollOffset) < 0.5F) {
    applyScrollOffsetValue(clampedTarget);
    return;
  }

  m_scrollAnimId = animationManager()->drive(
      m_scrollAnimId, m_scrollOffset, clampedTarget, Style::spring(Tokens::springMove),
      [this](float value) { applyScrollOffsetValue(value); }, [this] { m_scrollAnimId = 0; }, this, velocityPxPerS,
      Unit::Px
  );
  markPaintDirty();
}

void ScrollView::dragBegin(float position) {
  stopScrollAnimation();
  m_pointerScroll = true;
  m_dragging = true;
  m_dragStartPosition = position;
  m_dragStartOffset = m_scrollOffset;
  m_lastDragPosition = position;
  m_lastDragSampleAt = std::chrono::steady_clock::now();
  m_dragVelocity = 0.0F;
}

void ScrollView::dragMove(float position) {
  if (!m_dragging) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const float dtMs = std::chrono::duration<float, std::milli>(now - m_lastDragSampleAt).count();
  if (dtMs > 0.0F && dtMs < 80.0F) {
    m_dragVelocity = (position - m_lastDragPosition) / dtMs;
  }
  m_lastDragPosition = position;
  m_lastDragSampleAt = now;

  const float delta = position - m_dragStartPosition;
  float target = m_dragStartOffset - delta;
  if (m_pageStep > 0.0F) {
    const float limit = target < 0.0F ? 0.0F : m_maxScrollOffset;
    if (target < 0.0F || target > m_maxScrollOffset) {
      // One page is the dimension the overscroll approaches.
      target = limit + std::copysign(
                           static_cast<float>(desk::motion::rubberBand(std::abs(target - limit), m_pageStep, Tokens::motionRubberBand)),
                           target - limit
                       );
    }
  }
  applyScrollOffsetValue(target, true);
}

void ScrollView::setPaging(float step) { m_pageStep = std::max(step, 0.0F); }

void ScrollView::scrollToPage(std::size_t page) {
  m_pointerScroll = false;
  springToPage(std::min(page, pageCount() - 1), 0.0F);
}

void ScrollView::releaseDrag() {
  if (!m_dragging) {
    return;
  }
  m_dragging = false;
  // A pointer that rested before release carries no speed.
  const float idleMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - m_lastDragSampleAt).count();
  if (idleMs > 80.0F) {
    m_dragVelocity = 0.0F;
  }
  m_pageStep > 0.0F ? settlePage(-m_dragVelocity) : startFling();
}

std::size_t ScrollView::pageCount() const noexcept {
  return m_pageStep > 0.0F ? static_cast<std::size_t>(std::ceil(m_maxScrollOffset / m_pageStep - 0.01F)) + 1 : 1;
}

void ScrollView::springToPage(std::size_t page, float velocityPxPerS) {
  const float target = std::min(static_cast<float>(page) * m_pageStep, m_maxScrollOffset);
  stopScrollAnimation();
  m_targetScrollOffset = target;
  if (animationManager() == nullptr) {
    applyScrollOffsetValue(target);
    return;
  }
  m_scrollAnimId = animationManager()->animateSpring(
      m_scrollOffset, target, Style::spring(Tokens::springPage),
      [this](float value) { applyScrollOffsetValue(value, true); }, [this] { m_scrollAnimId = 0; }, this,
      velocityPxPerS, Unit::Px
  );
  markPaintDirty();
}

// A flick past the slop or the velocity threshold moves one page; otherwise the nearest page after a short projection.
void ScrollView::settlePage(float velocityPxPerMs) {
  const auto last = static_cast<long>(pageCount()) - 1;
  const auto start = std::clamp(static_cast<long>(std::lround(m_dragStartOffset / m_pageStep)), 0L, last);
  const float moved = m_scrollOffset - static_cast<float>(start) * m_pageStep;
  long target = static_cast<long>(std::lround((m_scrollOffset + velocityPxPerMs * kPageProjectionMs) / m_pageStep));
  if (target == start && (std::abs(velocityPxPerMs) > kPageFlickVelocity || std::abs(moved) > 0.12F * m_pageStep)) {
    target += (std::abs(velocityPxPerMs) > kPageFlickVelocity ? velocityPxPerMs : moved) > 0.0F ? 1 : -1;
  }
  target = std::clamp(target, std::max(0L, start - 1), std::min(last, start + 1));
  springToPage(static_cast<std::size_t>(target), velocityPxPerMs * 1000.0F);
}

void ScrollView::startFling() {
  if (animationManager() == nullptr) {
    return;
  }

  const float offsetVelocity = -m_dragVelocity;
  if (std::abs(offsetVelocity) < kMinFlingVelocity) {
    return;
  }

  const float flingDistance = (offsetVelocity * std::abs(offsetVelocity)) / (2.0F * kFlingDeceleration);
  const float target = clampOffset(m_scrollOffset + flingDistance);
  if (std::abs(target - m_scrollOffset) < 1.0F) {
    return;
  }

  animateScrollTo(target, offsetVelocity * 1000.0F);
}

void ScrollView::applyScrollOffsetValue(float offset, bool allowOverscroll) {
  // Overscroll exists only while a paging view is dragged or springs back from a drag.
  const float overscroll = allowOverscroll ? 0.3F * m_pageStep : 0.0F;
  const float clamped = std::clamp(offset, -overscroll, m_maxScrollOffset + overscroll);
  if (std::abs(clamped - m_scrollOffset) < 0.001F) {
    return;
  }
  m_scrollOffset = clamped;
  if (m_boundState != nullptr) {
    m_boundState->offset = m_scrollOffset;
  }
  applyScrollOffset();
  markPaintDirty();
  if (InputDispatcher* input = m_pointerScroll ? InputDispatcher::owning(this) : nullptr) {
    input->syncPointerHover();
  }
  if (m_onScrollChanged) {
    m_onScrollChanged(m_scrollOffset);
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
    m_scrollOffset = m_boundState->offset;
    m_targetScrollOffset = m_scrollOffset;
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
  stopScrollAnimation();
  m_pendingScrollOffset = offset;
  m_pendingScrollToBottom = false;
  markLayoutDirty();
}

void ScrollView::requestScrollToBottom() {
  stopScrollAnimation();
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

  // Capture before the orientation branches recompute m_maxScrollOffset:
  // stick-to-bottom must compare against the extents of the previous pass.
  const bool wasAtBottom = m_scrollOffset >= m_maxScrollOffset - 1.0F;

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

    m_maxScrollOffset = std::max(0.0F, contentWidth - availableW);
    updateTouchScrollAxis();
    if (!m_measuring) {
      m_scrollbar->setPosition(insetLeft, insetV + viewportH + Style::scrollbarGap * m_contentScale);
      m_scrollbar->setVisible(m_showScrollbar);
      m_scrollbar->update(availableW, contentWidth, m_scrollOffset);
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
    m_maxScrollOffset = std::max(0.0F, contentHeight - viewportH);
    updateTouchScrollAxis();
    if (!m_measuring) {
      // An overlay bar takes no room and sits at the view's edge, outside a capped content column.
      const float edgeInset = m_scrollbar->autoHide() ? clipInset
          : Style::rtl()                ? insetLeft
                                        : viewportPaddingRight() + m_backgroundBorderWidth;
      const float scrollbarX = Style::rtl() ? edgeInset : w - edgeInset - m_scrollbar->reservedThickness();
      m_scrollbar->setPosition(scrollbarX, insetV);
      m_scrollbar->setVisible(m_showScrollbar);
      m_scrollbar->update(viewportH, contentHeight, m_scrollOffset);
    }
  }

  if (m_boundState != nullptr) {
    m_scrollOffset = clampOffset(m_boundState->offset);
    m_boundState->offset = m_scrollOffset;
  } else {
    m_scrollOffset = clampOffset(m_scrollOffset);
  }
  if (m_scrollAnimId != 0) {
    m_targetScrollOffset = clampOffset(m_targetScrollOffset);
  } else {
    m_targetScrollOffset = m_scrollOffset;
  }
  // Pending jumps consume their flags even when the requested position is
  // already current, so they cannot fire again on an unrelated layout pass.
  const std::optional<float> requestedOffset = std::exchange(m_pendingScrollOffset, std::nullopt);
  const bool jumpToBottom = std::exchange(m_pendingScrollToBottom, false);
  std::optional<float> nextOffset;
  if (requestedOffset.has_value()) {
    nextOffset = clampOffset(*requestedOffset);
  } else if ((jumpToBottom || (m_stickToBottom && wasAtBottom)) && m_scrollOffset < m_maxScrollOffset) {
    nextOffset = m_maxScrollOffset;
  }
  if (nextOffset.has_value() && std::abs(*nextOffset - m_scrollOffset) >= 0.001F) {
    m_scrollOffset = *nextOffset;
    m_targetScrollOffset = *nextOffset;
    if (m_boundState != nullptr) {
      m_boundState->offset = *nextOffset;
    }
    if (m_onScrollChanged) {
      m_onScrollChanged(m_scrollOffset);
    }
  }

  applyScrollOffset();

  const Node* target = std::exchange(m_pendingScrollIntoView, nullptr);
  if (target != nullptr && m_orientation == ScrollOrientation::Vertical && subtreeContains(*m_content, target)) {
    scrollNodeIntoScrollView(*this, m_boundState, *target, 0.0F);
  }
}

LayoutSize ScrollView::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  // A measure pass lays out the content but must leave the scrollbar and scroll range of the last arrange alone.
  const float maxScrollOffset = m_maxScrollOffset;
  m_measuring = true;
  const LayoutSize measured = measureByLayout(renderer, constraints);
  m_measuring = false;
  m_maxScrollOffset = maxScrollOffset;
  return measured;
}

void ScrollView::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void ScrollView::applyScrollOffset() {
  if (m_content != nullptr) {
    if (m_orientation == ScrollOrientation::Horizontal) {
      m_content->setPosition(viewportPaddingLeft() - m_scrollOffset, m_viewportPaddingV);
    } else {
      const float gutter = Style::rtl() && m_scrollbarShown ? scrollbarGutter() : 0.0F;
      m_content->setPosition(viewportPaddingLeft() + gutter, m_viewportPaddingV - m_scrollOffset);
    }
  }
  if (m_viewportArea != nullptr) {
    const bool vertical = m_orientation == ScrollOrientation::Vertical && m_edgeFade > 0.0F;
    m_viewportArea->setEdgeFade(
        vertical ? std::min(m_edgeFade, m_scrollOffset) : 0.0F,
        vertical ? std::min(m_edgeFade, m_maxScrollOffset - m_scrollOffset) : 0.0F
    );
  }
  if (m_scrollbar != nullptr && m_scrollbarShown) {
    const float viewportExtent = m_orientation == ScrollOrientation::Horizontal ? m_viewportWidth : m_viewportHeight;
    const float contentExtent = m_content != nullptr
        ? (m_orientation == ScrollOrientation::Horizontal ? m_content->width() : m_content->height())
        : 0.0F;
    m_scrollbar->update(viewportExtent, contentExtent, m_scrollOffset);
  }
}

float ScrollView::clampOffset(float offset) const noexcept { return std::clamp(offset, 0.0F, m_maxScrollOffset); }
