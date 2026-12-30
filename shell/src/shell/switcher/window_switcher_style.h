#pragma once

#include "tokens/switcher.h"
#include "ui/style.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Style {

  // Window switcher carousel geometry and depth treatment.
  inline constexpr const float& windowSwitcherDimOpacity = Tokens::componentSwitcherDimOpacity;
  inline constexpr const float& windowSwitcherSelectedCardWidth = Tokens::componentSwitcherCardSelected;
  inline constexpr const float& windowSwitcherNearCardWidth = Tokens::componentSwitcherCardNear;
  inline constexpr const float& windowSwitcherFarCardWidth = Tokens::componentSwitcherCardFar;
  inline constexpr const float& windowSwitcherCompactCardWidth = Tokens::componentSwitcherCardCompact;
  inline constexpr const float& windowSwitcherPreviewAspect = Tokens::componentSwitcherPreviewAspect;
  TOKENS_LIVE(windowSwitcherCardOverlap, controlHeightLg + spaceLg);
  inline constexpr const float& windowSwitcherNarrowLayoutThreshold = Tokens::componentSwitcherNarrowThreshold;
  inline constexpr const float& windowSwitcherPreviewIconScale = Tokens::componentSwitcherPreviewIconScale;
  inline constexpr const float& windowSwitcherFallbackIconScale = Tokens::componentSwitcherFallbackIconScale;
  TOKENS_LIVE(windowSwitcherCaptionHeight, controlHeightLg);
  TOKENS_LIVE(windowSwitcherCaptionLineGap, -spaceXs);
  inline constexpr const float& windowSwitcherIncomingCardScale = Tokens::componentSwitcherIncomingScale;
  inline constexpr const float& windowSwitcherIncomingCardSlide = Tokens::componentSwitcherIncomingSlide;
  inline constexpr const float& windowSwitcherOutgoingCardSlide = Tokens::componentSwitcherOutgoingSlide;
  inline constexpr const float& windowSwitcherRevealScale = Tokens::componentSwitcherRevealScale;

} // namespace Style

enum class WindowSwitcherTileDepth : std::uint8_t {
  Selected,
  Near,
  Far,
};

enum class WindowSwitcherHorizontalPlacement : std::uint8_t {
  Left,
  Right,
};

struct WindowSwitcherStyleContext {
  float screenWidth = 0.0F;
  float screenHeight = 0.0F;
  float scale = 1.0F;
  std::size_t windowCount = 0;
  std::size_t selectedIndex = 0;
  bool showCaption = true;
  bool showCount = true;
};

struct WindowSwitcherCardTarget {
  bool visible = false;
  bool showCaption = false;
  WindowSwitcherHorizontalPlacement iconPlacement = WindowSwitcherHorizontalPlacement::Left;
  WindowSwitcherHorizontalPlacement closePlacement = WindowSwitcherHorizontalPlacement::Right;
  WindowSwitcherTileDepth depth = WindowSwitcherTileDepth::Far;
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  float opacity = 0.0F;
  float direction = 0.0F;
  std::int32_t zIndex = 0;
};

struct WindowSwitcherStyleLayout {
  std::vector<WindowSwitcherCardTarget> cards;
  std::size_t visibleCards = 0;
  float panelWidth = 0.0F;
  float panelHeight = 0.0F;
  float stripX = 0.0F;
  float stripY = 0.0F;
  float stripWidth = 0.0F;
  float stripHeight = 0.0F;
  float countX = 0.0F;
  float countY = 0.0F;
  float countWidth = 0.0F;
  float countHeight = 0.0F;
  // The selected window's title on its own plate, below every card's path: a card would cover the plate's glass.
  // No width: each card shows its own.
  float captionX = 0.0F;
  float captionY = 0.0F;
  float captionWidth = 0.0F;
  float captionHeight = 0.0F;
  bool boxed = false;

  [[nodiscard]] bool sameGeometryAs(const WindowSwitcherStyleLayout& other) const noexcept;
};
