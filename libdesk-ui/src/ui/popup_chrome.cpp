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
#include <memory>

namespace {

  constexpr std::int32_t kShadowSafetyPadding = 2;

  std::uint32_t extentFor(float value) noexcept { return static_cast<std::uint32_t>(std::max(1.0F, std::ceil(value))); }

  int roundedInt(float value) noexcept { return static_cast<int>(std::lround(value)); }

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

  std::int32_t
  adjustedOffsetX(std::int32_t baseOffset, const Geometry& geometry, HorizontalAttachment attachment) noexcept {
    switch (attachment) {
    case HorizontalAttachment::Left:
      return baseOffset - geometry.bleed.left;
    case HorizontalAttachment::Right:
      return baseOffset + geometry.bleed.right;
    case HorizontalAttachment::Center:
      return baseOffset
          + static_cast<std::int32_t>(
                 std::lround(static_cast<float>(geometry.bleed.right - geometry.bleed.left) * 0.5F)
          );
    }
    return baseOffset;
  }

  std::int32_t
  adjustedOffsetY(std::int32_t baseOffset, const Geometry& geometry, VerticalAttachment attachment) noexcept {
    switch (attachment) {
    case VerticalAttachment::Top:
      return baseOffset - geometry.bleed.up;
    case VerticalAttachment::Bottom:
      return baseOffset + geometry.bleed.down;
    case VerticalAttachment::Center:
      return baseOffset
          + static_cast<std::int32_t>(std::lround(static_cast<float>(geometry.bleed.down - geometry.bleed.up) * 0.5F));
    }
    return baseOffset;
  }

  void applyToConfig(PopupSurfaceConfig& config, const Geometry& geometry, Attachment attachment) noexcept {
    config.width = geometry.surfaceWidth;
    config.height = geometry.surfaceHeight;
    config.offsetX = adjustedOffsetX(config.offsetX, geometry, attachment.horizontal);
    config.offsetY = adjustedOffsetY(config.offsetY, geometry, attachment.vertical);
  }

  void setContentInputRegion(Surface& surface, const Geometry& geometry) {
    surface.setInputRegion({geometry.inputRect()});
  }

  std::function<void(float)> inkLiftOnDensity(Node& root) {
    return [node = &root](float density) { node->setInkLift(std::round(density * 32.0F) / 32.0F); };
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
    const GlassCard card{
        .rect = GlassRect::from({roundedInt(r.x), roundedInt(r.y), roundedInt(r.width), roundedInt(r.height)}),
        .radius = m_shape.radius,
        .material = m_shape.shellLayer ? Style::popoverMaterial() : glass::kBlurOnly,
        .node = m_shape.shellLayer ? m_root : nullptr,
        .onDensity = m_shape.shellLayer ? inkLiftOnDensity(*m_root) : std::function<void(float)>{},
        .role = m_shape.role,
        .inkRoot = m_root,
    };
    const bool roleGlass = m_surface->supportsGlassRoles();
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
      Node& parent, const Geometry& geometry, const ShadowStyle& shadow, float radius,
      float backgroundOpacity
  ) {
    if (!ui::surface_shadow::enabled(true, shadow)) {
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
