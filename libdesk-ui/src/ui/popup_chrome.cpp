#include "ui/popup_chrome.h"
#include "ui/popup_motion.h"

#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/style.h"
#include "platform/popup.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>

namespace {

  constexpr std::int32_t kShadowSafetyPadding = 2;

  std::uint32_t extentFor(float value) noexcept { return static_cast<std::uint32_t>(std::max(1.0F, std::ceil(value))); }

  int roundedInt(float value) noexcept { return static_cast<int>(std::lround(value)); }

  // The side a positioner edge names on each axis: 1 right or bottom, -1 left or top, 0 the middle.
  struct Sides {
    int x = 0;
    int y = 0;
  };

  Sides sidesOf(PopupAnchor anchor) noexcept {
    using A = PopupAnchor;
    return {
        .x = anchor == A::Right || anchor == A::TopRight || anchor == A::BottomRight ? 1
            : anchor == A::Left || anchor == A::TopLeft || anchor == A::BottomLeft   ? -1
                                                                                     : 0,
        .y = anchor == A::Bottom || anchor == A::BottomLeft || anchor == A::BottomRight ? 1
            : anchor == A::Top || anchor == A::TopLeft || anchor == A::TopRight         ? -1
                                                                                        : 0,
    };
  }

  static_assert(static_cast<std::uint32_t>(PopupAnchor::BottomRight) == static_cast<std::uint32_t>(PopupGravity::BottomRight));
  Sides sidesOf(PopupGravity gravity) noexcept { return sidesOf(static_cast<PopupAnchor>(gravity)); }

  PopupAnchor anchorAt(Sides sides) noexcept {
    using A = PopupAnchor;
    constexpr A kGrid[3][3] = {
        {A::TopLeft, A::Top, A::TopRight}, {A::Left, A::None, A::Right}, {A::BottomLeft, A::Bottom, A::BottomRight}
    };
    return kGrid[sides.y + 1][sides.x + 1];
  }

  // Moves the shadow, and the gap of a popup beside its anchor, from the offset into the anchor. A flip mirrors the
  // anchor but not the offset, so only then does the card sit right on both sides.
  void placeCard(
      std::int32_t& start, std::int32_t& extent, std::int32_t& offset, int& anchor, int gravity, int before, int after
  ) noexcept {
    if (anchor == 0 || gravity == 0) {
      offset += gravity > 0 ? -before : gravity < 0 ? after : (after - before) / 2;
      return;
    }
    const std::int32_t end = start + extent;
    if (anchor != gravity) {
      start -= before;
      extent = end + after - start;
      return;
    }
    const std::int32_t gap = std::exchange(offset, 0) * gravity;
    const std::int32_t first = start - gap + after;
    const std::int32_t last = end + gap - before;
    // An anchor too small for the shadow turns inside out, so the popup counts from its other end.
    if (first >= last) {
      anchor = -anchor;
    }
    start = std::min(first, last);
    extent = std::max(1, std::abs(last - first));
  }

} // namespace

namespace popup_chrome {

  InputRect Geometry::inputRect() const noexcept {
    return InputRect{
        .x = bleed.left,
        .y = bleed.up,
        .width = roundedInt(contentWidth),
        .height = roundedInt(contentHeight),
    };
  }

  Geometry computeGeometry(
      float contentWidth, float contentHeight, const ShadowStyle& shadow, bool componentShadow
  ) noexcept {
    Geometry geometry{
        .contentWidth = std::max(1.0F, contentWidth),
        .contentHeight = std::max(1.0F, contentHeight),
    };

    if (ui::surface_shadow::enabled(componentShadow, shadow)) {
      geometry.bleed = ui::surface_shadow::bleed(componentShadow, shadow);
      geometry.bleed.left += kShadowSafetyPadding;
      geometry.bleed.right += kShadowSafetyPadding;
      geometry.bleed.up += kShadowSafetyPadding;
      geometry.bleed.down += kShadowSafetyPadding;
    }

    geometry.surfaceWidth =
        extentFor(geometry.contentWidth + static_cast<float>(geometry.bleed.left + geometry.bleed.right));
    geometry.surfaceHeight =
        extentFor(geometry.contentHeight + static_cast<float>(geometry.bleed.up + geometry.bleed.down));
    return geometry;
  }

  void applyToConfig(PopupSurfaceConfig& config, const Geometry& geometry) noexcept {
    config.width = geometry.surfaceWidth;
    config.height = geometry.surfaceHeight;
    config.anchorWidth = std::max(1, config.anchorWidth);
    config.anchorHeight = std::max(1, config.anchorHeight);
    Sides anchor = sidesOf(config.anchor);
    const Sides gravity = sidesOf(config.gravity);
    const auto& bleed = geometry.bleed;
    placeCard(config.anchorX, config.anchorWidth, config.offsetX, anchor.x, gravity.x, bleed.left, bleed.right);
    placeCard(config.anchorY, config.anchorHeight, config.offsetY, anchor.y, gravity.y, bleed.up, bleed.down);
    config.anchor = anchorAt(anchor);
    config.opening = OpeningGlass{.role = glass::Role::Menu, .rect = geometry.inputRect()};
  }

  Attachment drawnAttachment(
      const PopupSurfaceConfig& config, const Geometry& geometry, Attachment attachment, std::int32_t x, std::int32_t y
  ) noexcept {
    const Sides anchor = sidesOf(config.anchor);
    const Sides gravity = sidesOf(config.gravity);
    const auto after = [](std::int32_t start, float content, float extent, std::int32_t anchor, std::int32_t size) {
      return static_cast<float>(start) + content + extent * 0.5F >
             static_cast<float>(anchor) + static_cast<float>(size) * 0.5F;
    };
    if (anchor.x != 0 && anchor.x == gravity.x) {
      attachment.horizontal =
          after(x, geometry.contentX(), geometry.contentWidth, config.anchorX, config.anchorWidth)
          ? HorizontalAttachment::Left
          : HorizontalAttachment::Right;
    }
    if (anchor.y != 0 && anchor.y == gravity.y) {
      attachment.vertical =
          after(y, geometry.contentY(), geometry.contentHeight, config.anchorY, config.anchorHeight)
          ? VerticalAttachment::Top
          : VerticalAttachment::Bottom;
    }
    return attachment;
  }

  void setContentInputRegion(Surface& surface, const Geometry& geometry) {
    surface.setInputRegion({geometry.inputRect()});
  }

  CardShape menuCardShape(const Geometry& geometry, float contentScale, bool shellLayer) {
    return CardShape{
        .rect = {std::round(geometry.contentX()), std::round(geometry.contentY()), std::round(geometry.contentWidth),
                 std::round(geometry.contentHeight)},
        .radius = Style::scaledMenuRadius(contentScale),
        .shellLayer = shellLayer,
    };
  }

  void setCardGlass(Surface& surface, const Geometry& geometry, float contentScale, Box& card, Node& root) {
    CardGlass glass;
    glass.build(surface, menuCardShape(geometry, contentScale, true), card, root, 0.0F, 0.0F, 1.0F, 1.0F);
  }

  void CardGlass::build(
      Surface& surface, const CardShape& shape, Box& card, Node& root, float originX, float originY, float scale,
      float opacity
  ) {
    m_surface = &surface;
    m_card = &card;
    m_root = &root;
    m_shape = shape;
    m_originX = originX;
    m_originY = originY;
    m_motion = surface.supportsPopupGlassMotion();
    m_staticShown = false;
    if (m_motion) {
      setFullCard();
    } else {
      clearCard();
    }
    apply(scale, opacity);
  }

  void CardGlass::setFullCard() {
    const auto& r = m_shape.rect;
    const bool roleGlass = m_surface->supportsGlassRoles();
    const GlassCard card{
        .rect = GlassRect::from({roundedInt(r.x), roundedInt(r.y), roundedInt(r.width), roundedInt(r.height)}),
        .radius = m_shape.radius,
        .material = m_shape.shellLayer ? Style::islandGlass() : glass::kBlurOnly,
        .node = m_shape.shellLayer ? m_root : nullptr,
        .role = m_shape.role,
        .shadow = Style::popupShadowsEnabled(),
        .inkRoot = m_shape.shellLayer || roleGlass ? m_root : nullptr,
    };
    if (m_surface->setGlassCard(card) && (m_shape.shellLayer || roleGlass)) {
      m_card->setFill(clearColorSpec());
    }
    if (roleGlass) {
      m_card->clearBorder();
    }
  }

  void CardGlass::clearCard() {
    m_surface->clearGlassCard();
    if (m_shape.shellLayer) {
      m_card->setGlassFill(glass::Kind::Shape);
    }
  }

  void CardGlass::apply(float scale, float opacity) {
    if (m_surface == nullptr) {
      return;
    }
    if (!m_motion) {
      const bool want = opacity >= kStaticGlassOpacity;
      if (want == m_staticShown) {
        return;
      }
      m_staticShown = want;
      if (want) {
        setFullCard();
      } else {
        clearCard();
      }
      return;
    }
    // At rest the card keeps its whole-pixel box, so the compositor draws it as a still card.
    const auto& rest = m_shape.rect;
    const auto frame = scale == 1.0F
                           ? popup_motion::Frame{.rect = rest, .radius = m_shape.radius, .opacity = opacity}
                           : popup_motion::glassFrame(rest, m_shape.radius, scale, opacity, m_originX, m_originY);
    m_surface->moveGlassCard(
        {frame.rect.x, frame.rect.y, frame.rect.width, frame.rect.height}, frame.radius, frame.opacity
    );
  }

  void CardGlass::reshape(const popup_motion::Rect& rect, float originX, float originY, float scale, float opacity) {
    if (m_surface == nullptr) {
      return;
    }
    m_shape.rect = rect;
    m_originX = originX;
    m_originY = originY;
    if (!m_motion && m_staticShown) {
      setFullCard();
      return;
    }
    apply(scale, opacity);
  }

  void CardGlass::reset() {
    m_surface = nullptr;
    m_card = nullptr;
    m_root = nullptr;
    m_staticShown = false;
  }

  RectNode* addShadow(
      Node& parent, Surface* glass, const Geometry& geometry, const ShadowStyle& shadow, float radius,
      float backgroundOpacity
  ) {
    if (!ui::surface_shadow::enabled(Style::popupShadowsEnabled(), shadow)
        || (glass != nullptr && glass->supportsGlassRoles())) {
      return nullptr;
    }

    auto shadowNode = std::make_unique<RectNode>();
    shadowNode->setStyle(
        ui::surface_shadow::style(
            shadow, backgroundOpacity, ui::surface_shadow::Shape{.radius = Radii{radius, radius, radius, radius}}
        )
    );
    const auto offset = shadowDirectionOffset(shadow.direction);
    shadowNode->setPosition(
        geometry.contentX() + static_cast<float>(offset.x), geometry.contentY() + static_cast<float>(offset.y)
    );
    shadowNode->setFrameSize(geometry.contentWidth, geometry.contentHeight);
    shadowNode->setZIndex(-1);
    return static_cast<RectNode*>(parent.addChild(std::move(shadowNode)));
  }

  Box* addCardBackground(Node& parent, const Geometry& geometry, float contentScale, bool shellLayer) {
    // App menus are over-plane surfaces: thick glass with a hairline stroke (rulebook 5, 9 menu); shell menus take the
    // one island glass.
    auto box = ui::box({});
    box->setGlassFill(shellLayer ? glass::Kind::Shape : glass::Kind::Menu);
    box->setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);
    box->setRadius(Style::scaledMenuRadius(contentScale));
    box->setPosition(geometry.contentX(), geometry.contentY());
    box->setFrameSize(geometry.contentWidth, geometry.contentHeight);
    return static_cast<Box*>(parent.addChild(std::move(box)));
  }

} // namespace popup_chrome
