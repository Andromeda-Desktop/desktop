#pragma once

#include "core/signal.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/lens_motion.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/palette.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

class Button;
class InputArea;
class LensTrack;
class Separator;

class Segmented : public Flex {
public:
  // The type token its segments are set in; Symbol is for a row of symbols without labels.
  enum class Text : std::uint8_t { Caption, Footnote, Body, Symbol };

  Segmented();
  ~Segmented() override;

  std::size_t addOption(std::string_view label);
  std::size_t addOption(std::string_view label, std::string_view glyph);

  void setSelectedIndex(std::size_t index);
  // No segment is selected; selectedIndex() then equals the number of options. Calls no onChange.
  void clearSelection();
  [[nodiscard]] std::size_t selectedIndex() const noexcept { return m_selected; }
  [[nodiscard]] const Button* segment(std::size_t index) const { return m_buttons.at(index); }

  void setText(Text text);
  void setScale(float scale);

  void setOnChange(std::function<void(std::size_t)> callback);

  void setOptionTooltip(std::size_t index, std::string_view text);
  void setCompact(bool compact);
  void clearOptions();

  void setPadding(float padding);
  void setPadding(float vertical, float horizontal);
  void setPadding(float top, float right, float bottom, float left);

  void setEnabled(bool enabled);
  void setSurfaceOpacity(float opacity);
  void setSurfaceRole(ColorRole role);
  // An outline around the group in this role; none by default.
  void setSurfaceStroke(ColorRole role);
  // The selected segment's fill and label (default lens and label_1, with the lens edge).
  void setThumbRoles(ColorRole fill, ColorRole label);
  // For a control on a glass surface: the selected segment is a clear pane with lit edges and no shadow.
  void setGlassThumb(bool glass);
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }

  // When true, the segments fill the available width in equal parts. Where a label does not fit its part, each segment
  // gets its own width and an equal part of what is left.
  void setEqualSegmentWidths(bool equalWidths);
  // The room beside a segment's label, in logical px (default 12): a narrow group of equal widths gives it up.
  void setSegmentPadding(float padding);
  // Every segment `width` wide before scale, its symbol centred in it; for a row of symbols.
  void setSegmentWidth(float width);
  // Draws `mark` over a segment, at its position from the segment's corner; presses go through it.
  void addMark(std::size_t index, std::unique_ptr<Node> mark);

  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focusArea; }

  // The lens as shown, for a control that takes this one's place (ControlMotion): it travels on from there once it is
  // laid out.
  struct Motion {
    std::size_t selected = 0;
    LensMotion lens;
  };
  [[nodiscard]] Motion motion() const;
  void continueFrom(const Motion& motion);

  void setAnimationManager(AnimationManager* animations) override;
  void doLayout(Renderer& renderer) override;

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  [[nodiscard]] std::unique_ptr<Separator> makeSegmentSeparator();
  [[nodiscard]] std::unique_ptr<Button>
  makeSegmentButton(std::string_view label, std::string_view glyph, std::size_t index);
  void applyButtonMetrics(Button& button) const;
  void refreshVariants();
  void paintSegment(std::size_t index);
  void applyWeights();
  void crossWeights();
  // The widest a segment gets: its label at the selected weight. Keeps the widths when the selection moves.
  [[nodiscard]] float heldWidth(Renderer& renderer, Button& button) const;
  void holdWidths(Renderer& renderer);
  void shareWidth(Renderer& renderer, float width);
  void settleLayout();
  void placeLens(bool animate);
  void restyleLens();
  void syncFocusRing();
  void applyOuterStyle();
  [[nodiscard]] float effectiveFontSize() const noexcept;

  RovingListNavController m_rovingNav;
  std::vector<Separator*> m_separators;
  std::vector<Button*> m_buttons;
  InputArea* m_focusArea = nullptr;
  std::size_t m_selected = 0;
  std::function<void(std::size_t)> m_onChange;
  Text m_text = Text::Body;
  float m_scale = 1.0F;
  float m_segmentWidth = 0.0F; // 0 = as wide as the content
  bool m_equalSegmentWidths = false;
  bool m_compact = false;
  float m_outerPadding = 2.0F;
  std::optional<float> m_segmentPadding;
  float m_surfaceOpacity = 1.0F;
  ColorRole m_surfaceRole = ColorRole::Fill1;
  std::optional<ColorRole> m_surfaceStroke;
  ColorRole m_thumbFill = ColorRole::Lens;
  ColorRole m_thumbLabel = ColorRole::Label1;
  bool m_enabled = true;
  std::unique_ptr<LensTrack> m_lens;
  std::optional<Motion> m_continued; // from continueFrom(), until the first layout
  FocusRing m_focusRing;
  std::uint32_t m_weightAnimId = 0;
  Signal<>::ScopedConnection m_paletteConn;
};
