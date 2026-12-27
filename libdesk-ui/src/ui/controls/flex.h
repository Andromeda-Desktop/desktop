#pragma once

#include "render/core/render_styles.h"
#include "render/scene/node.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <array>
#include <optional>
#include <utility>
#include <unordered_set>

class Renderer;
class RectNode;
struct Radii;

enum class FlexDirection : std::uint8_t {
  Horizontal,
  Vertical,
};

enum class FlexAlign : std::uint8_t {
  Start,
  Center,
  End,
  Stretch,
};

enum class FlexJustify : std::uint8_t {
  Start,
  Center,
  End,
  SpaceBetween,
};

enum class FlexSizePolicy : std::uint8_t {
  Content,
  Fill,
};

class Flex : public Node {
public:
  Flex();

  void setDirection(FlexDirection direction);
  // When enabled, children that exceed the main-axis extent flow onto a new line
  // (cross-axis spacing reuses the gap). Only engages when the main extent is known.
  void setWrap(bool wrap);
  void setGap(float gap);
  void setAlign(FlexAlign align);
  void setJustify(FlexJustify justify);
  void setPadding(float top, float right, float bottom, float left);
  void setPadding(float all);
  void setPadding(float vertical, float horizontal);
  void setMirrorInRtl(bool mirror);

  void setFill(const ColorSpec& color);
  // Explicit fixed color.
  void setFill(const Color& color);
  // An illustration fill (a wallpaper in a preview); setFill returns to a solid fill.
  void setFillGradient(GradientDirection direction, const std::array<GradientStop, 4>& stops);
  void clearFill();
  [[nodiscard]] const ColorSpec& fill() const noexcept { return m_fill; }
  void setRadius(float radius);
  [[nodiscard]] float radius() const noexcept;
  void setRadii(const Radii& radii);
  // With radii, the fill paints only the padding ring, outside the content box whose corners take radii (it replaces
  // the radius): a see-through child then does not lie on the fill. nullopt fills the whole rect again.
  void setFillPaddingRing(std::optional<Radii> radii);
  void setBorder(const ColorSpec& color, float width);
  // Explicit fixed color.
  void setBorder(const Color& color, float width);
  // Dash and gap lengths along the border; 0 dash draws it solid.
  void setBorderDash(float dash, float gap);
  void clearBorder();
  void setSoftness(float softness);
  // Draws the level's key and contact shadows under the background, with its radius; nullptr removes them.
  // The level's values are read at each size or palette change.
  void setElevation(const Tokens::Elevation* level, float scale);

  // Default app card chrome: filled surface variant with a soft outline.
  // Section card background. The outline follows the [shell].card_borders
  // toggle unless a caller passes an explicit showBorder.
  void setCardStyle(float scale = 1.0F, float fillOpacity = 1.0F, bool showBorder = Style::cardBordersEnabled());

  void setMinWidth(float minWidth);
  void setMinHeight(float minHeight);
  void setMaxWidth(float maxWidth);
  void setMaxHeight(float maxHeight);
  void setWidthPolicy(FlexSizePolicy policy);
  void setHeightPolicy(FlexSizePolicy policy);
  void setFillWidth(bool fill);
  void setFillHeight(bool fill);

  void setRowLayout();
  void setChildGapExcluded(Node* child, bool excluded);
  // Whether the row puts a gap between the child, were it not excluded itself, and its shown neighbour on each side.
  [[nodiscard]] std::pair<bool, bool> gapsBeside(const Node* child) const;

  // Keep the gap-excluded set in sync with the child list so a freed-then-reused Node address never inherits
  // a stale exclusion (which would collapse the gap around it).
  Node* addChild(std::unique_ptr<Node> child) override;
  Node* insertChildAt(std::size_t index, std::unique_ptr<Node> child) override;
  std::unique_ptr<Node> removeChild(Node* child) override;

  [[nodiscard]] FlexDirection direction() const noexcept { return m_direction; }
  [[nodiscard]] bool wrap() const noexcept { return m_wrap; }
  [[nodiscard]] float gap() const noexcept { return m_gap; }
  [[nodiscard]] FlexAlign align() const noexcept { return m_align; }
  [[nodiscard]] FlexJustify justify() const noexcept { return m_justify; }
  [[nodiscard]] bool mirrorInRtl() const noexcept { return m_mirrorInRtl; }
  [[nodiscard]] FlexSizePolicy widthPolicy() const noexcept { return m_widthPolicy; }
  [[nodiscard]] FlexSizePolicy heightPolicy() const noexcept { return m_heightPolicy; }
  [[nodiscard]] float minWidth() const noexcept { return m_minWidth; }
  [[nodiscard]] float minHeight() const noexcept { return m_minHeight; }
  [[nodiscard]] float maxWidth() const noexcept { return m_maxWidth; }
  [[nodiscard]] float maxHeight() const noexcept { return m_maxHeight; }
  [[nodiscard]] float paddingTop() const noexcept { return m_paddingTop; }
  [[nodiscard]] float paddingRight() const noexcept { return m_paddingRight; }
  [[nodiscard]] float paddingBottom() const noexcept { return m_paddingBottom; }
  [[nodiscard]] float paddingLeft() const noexcept { return m_paddingLeft; }

  void setSize(float width, float height) override;
  void setFrameSize(float width, float height);
  // Draws and clips the flex at this size while its children keep their layout; the next layout sets the size again.
  void showFrameSize(float width, float height);
  // With setFillPaddingRing: draws the ring at these insets; the padding of the layout stays.
  void showPaddingRing(const RectInsets& insets);
  // A node over the whole flex, outside layout, at z index 1 above the children (a click area for a pressable row);
  // a child control that must stay pressable sets a higher z index.
  void setCover(std::unique_ptr<Node> cover);
  [[nodiscard]] bool hasCover() const noexcept { return m_cover != nullptr; }
  // The fill and the cover reach this far past the left and right edges, so a pressable row's hover fill has room
  // around text that sits on the card's inset.
  void setRowOutset(float outset);

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  LayoutSize measureByLayout(Renderer& renderer, const LayoutConstraints& constraints);
  void arrangeByLayout(Renderer& renderer, const LayoutRect& rect);
  // Set the node size as part of a layout pass without marking it as an explicit (caller-pinned)
  // size. Subclasses must use this — not setSize() — for sizes they compute inside doLayout, so a
  // later measure can still re-derive the size from content/min instead of being pinned to a stale
  // value.
  void setSizeFromLayout(float width, float height);
  void onPaletteToneChanged() override { applyPalette(); }

public:
  struct ChildLayout;

private:
  void setExplicitSize(bool width, bool height);
  void ensureBackground();
  void placeBackgroundAndCover();
  void applyPaddingRing();
  void applyPalette();
  void applyElevation();
  LayoutSize runLayout(Renderer& renderer, const LayoutConstraints& constraints, bool arrangeChildren);

  RectNode* m_background = nullptr;
  std::optional<Radii> m_paddingRing;
  Node* m_cover = nullptr;
  float m_rowOutset = 0.0F;
  const Tokens::Elevation* m_elevation = nullptr;
  float m_elevationScale = 1.0F;
  std::array<RectNode*, 2> m_shadows{};
  ColorSpec m_fill = clearColorSpec();
  std::optional<std::pair<GradientDirection, std::array<GradientStop, 4>>> m_fillGradient;
  ColorSpec m_border = clearColorSpec();
  Signal<>::ScopedConnection m_paletteConn;
  FlexDirection m_direction = FlexDirection::Horizontal;
  bool m_wrap = false;
  bool m_mirrorInRtl = true;
  FlexAlign m_align = FlexAlign::Center;
  FlexJustify m_justify = FlexJustify::Start;
  FlexSizePolicy m_widthPolicy = FlexSizePolicy::Content;
  FlexSizePolicy m_heightPolicy = FlexSizePolicy::Content;
  float m_gap = 0.0F;
  float m_paddingTop = 0.0F;
  float m_paddingRight = 0.0F;
  float m_paddingBottom = 0.0F;
  float m_paddingLeft = 0.0F;
  float m_minWidth = 0.0F;
  float m_minHeight = 0.0F;
  float m_maxWidth = 0.0F;
  float m_maxHeight = 0.0F;
  bool m_sizingFromLayout = false;
  bool m_explicitWidth = false;
  bool m_explicitHeight = false;
  std::unordered_set<const Node*> m_gapExcludedChildren;
};
