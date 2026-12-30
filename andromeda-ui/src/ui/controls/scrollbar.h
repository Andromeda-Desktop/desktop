#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/scene/node.h"
#include "tokens/scrollbar.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace Style {

  // Base scrollbar thickness at rest, and while the pointer is over it. The bar overlays the
  // content as it expands, so hovering never reflows the scroll view.
  inline constexpr const float& scrollbarWidth = Tokens::componentScrollbarWidth;
  inline constexpr const float& scrollbarHoverWidth = Tokens::componentScrollbarHoverWidth;
  inline constexpr const float& scrollbarGap = Tokens::componentScrollbarInset;
  // Shortest the thumb gets on a long document; it must stay a usable drag target.
  inline constexpr const float& scrollbarMinThumbHeight = Tokens::componentScrollbarMinLength;
  // Pointer margin on the content side of the bar, so a thin bar stays an easy grab target.
  inline constexpr const float& scrollbarHitSlop = Tokens::motionSlop;

} // namespace Style

class InputArea;
class RectNode;

enum class ScrollOrientation {
  Vertical,
  Horizontal,
};

// Lies over the content and takes no room: hidden at rest, shown while the offset changes or the pointer is on it.
class Scrollbar : public Node {
public:
  Scrollbar();

  void setOrientation(ScrollOrientation orientation);

  void setOnScrollChanged(std::function<void(float)> callback);

  // Layout scale of the surface hosting this bar (1.0 = base logical px).
  void setContentScale(float scale);

  // Insets the track from both viewport ends (e.g. rounded-corner clearance in popup cards).
  // Scroll semantics keep using the full viewport height; only track geometry shrinks.
  void setTrackInset(float inset);

  void update(float viewportExtent, float contentExtent, float scrollOffset);

  // Marks along the bar (commands, find hits), as fractions of the content extent, 0 = start.
  void setMarks(std::vector<float> marks);
  // One mark drawn over the others in `color` (the current find hit); nullopt removes it.
  void setCurrentMark(std::optional<float> mark, const ColorSpec& color);

  [[nodiscard]] float thumbTravel() const noexcept { return m_thumbTravel; }
  [[nodiscard]] bool visible() const noexcept { return m_shown; }

  [[nodiscard]] ScrollOrientation orientation() const noexcept { return m_orientation; }

  // Without the hover expansion, which grows inward from the outer edge.
  [[nodiscard]] float restThickness() const noexcept { return Style::scrollbarWidth * m_contentScale; }

private:
  [[nodiscard]] float currentOffset() const noexcept;
  [[nodiscard]] float thickness() const noexcept;
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  void applyThumbPosition(float scrollOffset, float maxScroll);
  void applyMarks(float trackExtent);
  void applyGeometry();
  void updateExpanded();
  void setExpanded(bool expanded);
  void applyExpansion(float expansion);
  void reveal();
  void driveReveal(float target);

  RectNode* m_thumb = nullptr;
  std::vector<float> m_marks;
  std::vector<RectNode*> m_markNodes; // drawn below the thumb
  std::optional<float> m_currentMark;
  ColorSpec m_currentMarkColor;
  RectNode* m_currentMarkNode = nullptr; // above the other marks, below the thumb
  InputArea* m_trackArea = nullptr;
  InputArea* m_thumbArea = nullptr;

  Signal<>::ScopedConnection m_paletteConn;
  std::function<void(float)> m_onScrollChanged;

  float m_contentScale = 1.0F;
  float m_expansion = 0.0F;
  std::uint32_t m_expandAnim = 0;
  // Cross-axis offset of the bar's parts: negative while the hover expansion overlays content.
  float m_crossOffset = 0.0F;
  float m_viewportExtent = 0.0F;
  float m_contentExtent = 0.0F;
  float m_trackInset = 0.0F;
  float m_maxScroll = 0.0F;
  float m_thumbTravel = 0.0F;
  float m_dragStartPosition = 0.0F;
  float m_dragStartOffset = 0.0F;
  float m_lastScrollOffset = 0.0F;
  bool m_shown = false;
  float m_reveal = 0.0F;
  std::uint32_t m_revealAnim = 0;
  Timer m_hideTimer;
  ScrollOrientation m_orientation = ScrollOrientation::Vertical;
};
