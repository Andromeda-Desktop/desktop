#pragma once

#include "protocols/glass_role.h"
#include "ui/shadow_style.h"
#include "ui/popup_motion.h"
#include "ui/surface_shadow.h"

#include <cstdint>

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
  // `attachment` as the platform placed the surface at (x, y): a popup flipped past its anchor hangs from its other
  // edge. `config` as it was before applyToConfig.
  [[nodiscard]] Attachment drawnAttachment(
      const PopupSurfaceConfig& config, const Geometry& geometry, Attachment attachment, std::int32_t x, std::int32_t y
  ) noexcept;
  void setContentInputRegion(Surface& surface, const Geometry& geometry);
  // A shell popup's card as one compositor glass shape, whose ink `root` shows. When the
  // compositor draws the tint, `card` drops its own fill. `root` must outlive the surface or be passed again.
  void setCardGlass(Surface& surface, const Geometry& geometry, float contentScale, Box& card, Node& root);
  // A popup card's glass at rest; `rect` is surface-local in whole pixels, `shellLayer` matters only without glass roles.
  struct CardShape {
    popup_motion::Rect rect;
    float radius = 0.0F;
    bool shellLayer = true;
    glass::Role role = glass::Role::Menu;
  };
  // The menu card of `geometry` (content rect, Style::scaledMenuRadius).
  [[nodiscard]] CardShape menuCardShape(const Geometry& geometry, float contentScale, bool shellLayer);

  // A popup card's glass that grows and fades with its content (scale about an origin, opacity). Without popup
  // glass motion in the compositor the full-size glass shows while the card is at least kStaticGlassOpacity opaque.
  class CardGlass {
  public:
    static constexpr float kStaticGlassOpacity = 0.9F;

    // Sets the material once per scene build, then applies the current transform; `card` and `root` live until
    // reset() or the next build.
    void build(
        Surface& surface, const CardShape& shape, Box& card, Node& root, float originX, float originY, float scale,
        float opacity
    );
    // Per animation frame: sends only geometry and opacity.
    void apply(float scale, float opacity);
    // The card takes a new rest `rect` and transform origin (surface-local), keeping its material: a Morph frame or
    // a surface that changed size under the card.
    void reshape(const popup_motion::Rect& rect, float originX, float originY, float scale, float opacity);
    void reset();

  private:
    void setFullCard();
    void clearCard();

    Surface* m_surface = nullptr;
    Box* m_card = nullptr;
    Node* m_root = nullptr;
    CardShape m_shape;
    float m_originX = 0.0F;
    float m_originY = 0.0F;
    bool m_motion = false;
    bool m_staticShown = false;
  };
  // The shadow of a popup card. Null when popup shadows are off, or when the compositor draws the shadow of the glass card
  // on `glass`; pass null there for a card that is not glass.
  RectNode* addShadow(
      Node& parent, Surface* glass, const Geometry& geometry, const ShadowStyle& shadow, float radius,
      float backgroundOpacity = 1.0F
  );
  // Rounded popup card background at the fixed content rect. Hosts that scroll a
  // ContextMenuControl draw the card here so its corners stay pinned to the viewport
  // instead of scrolling away with the rows.
  Box* addCardBackground(Node& parent, const Geometry& geometry, float contentScale, bool shellLayer);

} // namespace popup_chrome
