#pragma once

#include "motion/desk_motion.h"
#include "render/scene/input_area.h"
#include "ui/controls/flex.h"
#include "ui/controls/scrollbar.h"
#include "ui/palette.h"
#include "ui/signal.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class InputArea;
class RectNode;

struct ScrollViewState {
  float offset = 0.0F;
};

class ScrollView : public Flex {
public:
  ScrollView();
  void setOrientation(ScrollOrientation orientation);

  [[nodiscard]] Flex* content() noexcept { return m_content; }
  [[nodiscard]] const Flex* content() const noexcept { return m_content; }

  void setScrollOffset(float offset);
  [[nodiscard]] bool dragging() const noexcept { return m_dragging; }
  // Keep the view pinned to the bottom while content grows, as long as the user has not scrolled away from the bottom.
  void setStickToBottom(bool enabled);
  // Scrollbar marks: fractions of the content extent, 0 = start.
  void setMarks(std::vector<float> marks);
  // One-shot absolute jump deferred until the next layout pass, after the
  // content extent and maxScrollOffset() have been computed.
  void requestScrollToOffset(float offset);
  // One-shot jump to the bottom under the same layout-time semantics.
  void requestScrollToBottom();
  // One-shot minimal scroll that brings a descendant of content() fully into the
  // viewport, under the same layout-time semantics. Ignored once the node has
  // left content(), so callers need not clear it when they drop the node.
  void requestScrollIntoView(const Node* target);
  void scrollBy(float delta);
  using DragHover = std::shared_ptr<const ScrollView*>;
  void dragHover(DragHover& token, float sceneX, float sceneY);
  void setScrollbarVisible(bool visible);
  [[nodiscard]] bool scrollbarVisible() const noexcept { return m_showScrollbar; }
  void setScrollbarAutoHide(bool autoHide) {
    if (m_scrollbar != nullptr) {
      m_scrollbar->setAutoHide(autoHide);
    }
  }
  void setReserveScrollbarGutter(bool reserve);
  // Vertical clearance at both track ends (e.g. the host card's corner radius).
  void setScrollbarInsetV(float inset);
  // Layout scale of the surface hosting this view (1.0 = base logical px). Scales the
  // scrollbar geometry the same way surfaces scale their own padding and radii.
  void setContentScale(float scale);
  void setViewportPaddingH(float padding);
  void setViewportPaddingV(float padding);
  // A vertical view fades its content to clear over up to `length` px at an edge with more content past it.
  void setEdgeFade(float length);
  void setFill(const ColorSpec& fill);
  void setFill(const Color& fill);
  void clearFill();
  void setBorder(const ColorSpec& border, float width);
  void setBorder(const Color& border, float width);
  void clearBorder();
  void setRadius(float radius);
  void setSoftness(float softness);
  // Section card background. The outline follows the [shell].card_borders
  // toggle unless a caller passes an explicit showBorder.
  void setCardStyle(float scale = 1.0F, float fillOpacity = 1.0F, bool showBorder = Style::cardBordersEnabled());
  void bindState(ScrollViewState* state);
  // Paging: the view rests on multiples of `step` (0 = off). A release or a wheel gesture springs to one page
  // (spring.page, carrying the release velocity).
  void setPaging(float step);
  void scrollToPage(std::size_t page);
  void setOnScrollChanged(std::function<void(float)> callback);
  // Runs before the view scrolls; returning true takes the event (Ctrl+wheel zoom in a document view).
  void setAxisFilter(std::function<bool(const InputArea::PointerData&)> filter) { m_axisFilter = std::move(filter); }
  // A touchpad pinch anywhere over the viewport.
  void setOnPinch(std::function<void(const InputArea::PinchData&)> callback);
  // A drag driven from outside the viewport area (a child that took the press): `position` is the pointer along
  // the scroll axis in the view's own frame.
  void dragBegin(float position);
  void dragMove(float position);
  void dragEnd() { releaseDrag(); }

  // Always within 0 and maxScrollOffset().
  [[nodiscard]] float scrollOffset() const noexcept { return m_scrollOffset; }
  // Where the content is drawn: past the range while an end gives way to a finger or springs back.
  [[nodiscard]] float scrollPosition() const noexcept { return m_scrollOffset + m_overscroll; }
  [[nodiscard]] float maxScrollOffset() const noexcept { return m_maxScrollOffset; }
  [[nodiscard]] bool scrollable() const noexcept { return m_maxScrollOffset > 0.0F; }
  [[nodiscard]] ScrollOrientation orientation() const noexcept { return m_orientation; }

  [[nodiscard]] float contentViewportWidth(bool reserveScrollbarGutter = false) const noexcept;
  [[nodiscard]] float contentViewportHeight() const noexcept;
  // Where content narrower than the view sits: centred, or at the reading start (left; right in RTL).
  enum class ContentAlign : std::uint8_t { Centre, Start };
  // The horizontal insets grow past the set padding when the view is wider than the max content width.
  [[nodiscard]] float viewportPaddingLeft() const noexcept;
  [[nodiscard]] float viewportPaddingRight() const noexcept;
  void setMaxContentWidth(float width, ContentAlign align = ContentAlign::Centre) {
    m_maxContentWidth = width;
    m_contentAlign = align;
  }
  [[nodiscard]] float viewportPaddingV() const noexcept { return m_viewportPaddingV; }
  [[nodiscard]] bool reservesScrollbarGutter() const noexcept { return m_reserveScrollbarGutter; }
  // Width reserved for the vertical scrollbar plus its gap, at the current content scale.
  [[nodiscard]] float scrollbarGutter() const noexcept;
  [[nodiscard]] float contentScale() const noexcept { return m_contentScale; }

private:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  void applyScrollOffset();
  // Rest: nothing moves the view. Finger: a touchpad, touch or drag holds it, 1:1 (rulebook 7.7). Glide: it slows
  // down freely after a release. Settle: a spring brings it to a page or back from past an end. Seek: a wheel step or
  // the app sends it to m_targetScrollOffset.
  enum class Motion : std::uint8_t { Rest, Finger, Glide, Settle, Seek };
  void grip();
  void track(float offset);
  // Velocities are px/s.
  void release();
  void glide(float velocity);
  void glideTo(float position);
  void settleTo(float target, float velocity);
  void settlePage(float velocity);
  void springToPage(std::size_t page, float velocity);
  void showPosition(float position);
  void fitScrollToRange();
  [[nodiscard]] float bandDimension() const noexcept;
  void releaseDrag();
  void stopScrollAnimation();
  void restScroll();
  void jumpTo(float offset);
  void animateScrollTo(float target);
  [[nodiscard]] std::size_t pageCount() const noexcept;
  void updateTouchScrollAxis();
  [[nodiscard]] float clampOffset(float offset) const noexcept;

  RectNode* m_background = nullptr;
  InputArea* m_viewportArea = nullptr;
  Flex* m_content = nullptr;
  Scrollbar* m_scrollbar = nullptr;

  ScrollViewState* m_boundState = nullptr;
  bool m_stickToBottom = false;
  bool m_pendingScrollToBottom = false;
  std::optional<float> m_pendingScrollOffset;
  // May dangle by layout time; located under content() before it is dereferenced.
  const Node* m_pendingScrollIntoView = nullptr;
  std::function<void(float)> m_onScrollChanged;
  std::function<bool(const InputArea::PointerData&)> m_axisFilter;
  ColorSpec m_backgroundFill = clearColorSpec();
  ColorSpec m_backgroundBorder = clearColorSpec();
  Signal<>::ScopedConnection m_paletteConn;

  float m_viewportPaddingH = Style::spaceXs;
  float m_maxContentWidth = 0.0F;
  ContentAlign m_contentAlign = ContentAlign::Centre;
  float m_viewportPaddingV = Style::spaceSm;
  float m_edgeFade = 0.0F;
  float m_scrollOffset = 0.0F;
  float m_targetScrollOffset = 0.0F;
  float m_maxScrollOffset = 0.0F;
  bool m_measuring = false;
  float m_contentScale = 1.0F;
  float m_scrollWheelStep = Style::scrollWheelStep;
  float m_overscroll = 0.0F;   // signed px shown past the nearest end
  float m_fingerOffset = 0.0F; // where the finger would have the view without the give at the ends
  float m_gripOffset = 0.0F;
  desk::motion::VelocityTracker m_fingerSpeed;
  float m_lastDragPosition = 0.0F;
  float m_pixelScale = 1.0F;
  Motion m_motion = Motion::Rest;
  std::uint32_t m_scrollAnimId = 0;
  std::weak_ptr<const ScrollView*> m_hoverToken;
  std::uint32_t m_hoverAnim = 0;
  float m_hoverSpeed = 0;
  float m_viewportHeight = 0.0F;
  float m_viewportWidth = 0.0F;
  float m_backgroundBorderWidth = 0.0F;
  float m_backgroundRadius = Style::scaledRadiusMd();
  float m_backgroundSoftness = 1.0F;
  bool m_scrollbarShown = false;
  bool m_showScrollbar = true;
  bool m_reserveScrollbarGutter = false;
  bool m_dragging = false;
  // The pointer moves the content (wheel, touchpad, drag, scrollbar): hover follows the rows passing under it.
  // A scroll the app asks for (keyboard highlight, scroll into view) leaves hover until the pointer moves.
  bool m_pointerScroll = false;
  float m_pageStep = 0.0F;
  ScrollOrientation m_orientation = ScrollOrientation::Vertical;
};
