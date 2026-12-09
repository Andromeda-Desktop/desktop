#pragma once

#include "ui/shadow_style.h"
#include "ui/surface_shadow.h"

#include <cstdint>
#include <functional>

class Box;
class Node;
class Surface;
class RectNode;
struct InputRect;
struct PopupSurfaceConfig;

namespace popup_chrome {

  enum class HorizontalAttachment : std::uint8_t {
    Left,
    Center,
    Right,
  };

  enum class VerticalAttachment : std::uint8_t {
    Top,
    Center,
    Bottom,
  };

  struct Attachment {
    HorizontalAttachment horizontal = HorizontalAttachment::Center;
    VerticalAttachment vertical = VerticalAttachment::Top;
  };

  struct Geometry {
    ui::surface_shadow::Bleed bleed{};
    float contentWidth = 1.0F;
    float contentHeight = 1.0F;
    std::uint32_t surfaceWidth = 1;
    std::uint32_t surfaceHeight = 1;

    [[nodiscard]] float contentX() const noexcept { return static_cast<float>(bleed.left); }
    [[nodiscard]] float contentY() const noexcept { return static_cast<float>(bleed.up); }
    [[nodiscard]] float contentRight() const noexcept { return contentX() + contentWidth; }
    [[nodiscard]] float contentBottom() const noexcept { return contentY() + contentHeight; }
    [[nodiscard]] InputRect inputRect() const noexcept;
  };

  [[nodiscard]] Geometry computeGeometry(
      float contentWidth, float contentHeight, const ShadowStyle& shadow, bool componentShadow = true
  ) noexcept;
  [[nodiscard]] std::int32_t
  adjustedOffsetX(std::int32_t baseOffset, const Geometry& geometry, HorizontalAttachment attachment) noexcept;
  [[nodiscard]] std::int32_t
  adjustedOffsetY(std::int32_t baseOffset, const Geometry& geometry, VerticalAttachment attachment) noexcept;

  void applyToConfig(PopupSurfaceConfig& config, const Geometry& geometry, Attachment attachment) noexcept;
  void setContentInputRegion(Surface& surface, const Geometry& geometry);
  // An app popup's card as one compositor shape with glass::kBlurOnly, so the window text reads through its fill.
  void setAppCardGlass(Surface& surface, const Geometry& geometry, float contentScale);
  // A shell popup's card as one compositor glass shape (popover glass, density lifts the ink of `root`). When the
  // compositor draws the tint, `card` drops its own fill. `root` must outlive the surface or be passed again.
  void setCardGlass(Surface& surface, const Geometry& geometry, float contentScale, Box& card, Node& root);
  // Transform the glass with the same scale, pivot and opacity as its content. Old compositors keep the client fill.
  void trackCardGlass(
      Surface& surface, const Geometry& geometry, float contentScale, Box& card, Node& root,
      float scale, float opacity, float originX, float originY
  );
  // GlassCard::onDensity that lifts the ink of `root`.
  [[nodiscard]] std::function<void(float)> inkLiftOnDensity(Node& root);
  [[nodiscard]] RectNode* addShadow(
      Node& parent, const Geometry& geometry, const ShadowStyle& shadow, float radius,
      float backgroundOpacity = 1.0F
  );
  // Rounded popup card background at the fixed content rect. Hosts that scroll a
  // ContextMenuControl draw the card here so its corners stay pinned to the viewport
  // instead of scrolling away with the rows.
  Box* addCardBackground(Node& parent, const Geometry& geometry, float contentScale, bool shellLayer);

} // namespace popup_chrome
