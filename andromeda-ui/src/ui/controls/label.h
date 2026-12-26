#pragma once

#include "render/core/color.h"
#include "render/scene/input_area.h"
#include "render/scene/text_node.h"
#include "ui/palette.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class Renderer;

enum class LabelBaselineMode : std::uint8_t {
  // Normal text: cap band centered from the baseline, box from per-string metrics.
  Text,
  // Center the current glyph's ink.
  InkCentered,
  // Cap-band centering like Text, but the box height comes from the primary
  // font's line extent (measureFont) instead of the per-string metrics. Prevents
  // fallback fonts for unusual Unicode characters from inflating the label height
  // — useful in lists with unpredictable content.
  TextFixedHeight,
  // Centers a cap-height band anchored at the glyph's ink top instead of the
  // baseline. For pictographic script/icon fonts (e.g. bongocat poses) the ink top
  // is the fixed part of the art and lower ink moves per glyph: this keeps the art
  // vertically put (no bob, unlike InkCentered) and centered (cap-band-from-baseline
  // sits it too high). Degrades to cap-band centering for normal text.
  Pictographic,
};

// Map a plugin-facing baseline token ("text", "textFixedHeight", "inkCentered",
// "pictographic") to a mode. Returns nullopt for an unknown token.
[[nodiscard]] std::optional<LabelBaselineMode> labelBaselineModeFromToken(std::string_view token);

class Label : public InputArea {
public:
  Label();
  ~Label() override;

  bool setText(std::string_view text);
  // Sensitive text (a revealed password): no accessible name, no text cache, wiped on change and destroy.
  void setSensitive(bool sensitive);
  void setFontSize(float size);
  void setFontFamily(std::string family);
  void setFontFeatures(std::string features);
  // Wrapped rows start under their paragraph's leading whitespace (code).
  void setHangWraps(bool hang);
  // A tab character spans this many space advances; 0 = the default of 8.
  void setTabWidth(int columns);
  // Row height as a factor of the font's (1.2 = 20% taller); 0 = the default.
  void setLineSpacing(float factor);
  // Draws spaces and tabs as visible marks; advances and carets do not change.
  void setShowWhitespace(ShowWhitespace mode);
  // Ink of the whitespace marks, packed 0xRRGGBBAA; 0 = the label color at 40% alpha.
  void setWhitespaceInk(std::uint32_t rgba);
  // Letter spacing in em; nullopt = the Inter dynamic tracking.
  void setTracking(std::optional<float> em);
  // Glyph outlines only, `em` wide; 0 = filled glyphs.
  void setStroke(float em);
  // Extra font axes ("wdth=75"); empty = the font's defaults.
  void setVariations(std::string variations);
  // Diagonal ink gradient, packed 0xRRGGBBAA; both 0 = the label color.
  void setGradient(std::uint32_t from, std::uint32_t to);
  void setColor(const ColorSpec& color);
  // Explicit fixed color.
  void setColor(const Color& color);
  void setMinWidth(float minWidth);
  void setMaxWidth(float maxWidth);
  void setMaxLines(int maxLines);
  void setFontWeight(FontWeight fontWeight);
  void setTextAlign(TextAlign align);
  // Which end of an overflowing single line gets the ellipsis (Start keeps the tail, e.g. file paths).
  void setEllipsize(TextEllipsize ellipsize);
  void setUseMarkup(bool markup);
  void setSpans(std::shared_ptr<const TextSpans> spans);
  // Text uses the resolved font line box; InkCentered centers the current glyph ink.
  void setBaselineMode(LabelBaselineMode mode);
  // A single-line label box this tall (px), text centered by font ascent and descent as CSS line-height does; 0 = font height.
  void setLineHeight(float lineHeight);
  void setShadow(const ColorSpec& color, float offsetX, float offsetY);
  void setShadow(const Color& color, float offsetX, float offsetY);
  void clearShadow();
  // Single-line horizontal marquee when the line is wider than the laid-out width.
  // Constrain width with parent layout and/or setMaxWidth() — Flex ignores preset setSize().
  // Requires an AnimationManager on the scene (via setAnimationManager).
  void setAutoScroll(bool enabled);
  void setAutoScrollSpeed(float pixelsPerSecond);
  // When true (with auto-scroll), marquee runs only while the pointer is over the label.
  void setAutoScrollOnlyWhenHovered(bool enabled);
  [[nodiscard]] bool autoScroll() const noexcept { return m_autoScroll; }
  [[nodiscard]] float autoScrollSpeed() const noexcept { return m_scrollSpeedPxPerSec; }
  [[nodiscard]] bool autoScrollOnlyWhenHovered() const noexcept { return m_autoScrollHoverOnly; }

  [[nodiscard]] const std::string& text() const noexcept;
  [[nodiscard]] float fontSize() const noexcept;
  [[nodiscard]] const Color& color() const noexcept;
  [[nodiscard]] float maxWidth() const noexcept;
  [[nodiscard]] const TextFont& font() const noexcept;
  [[nodiscard]] TextAlign textAlign() const noexcept;
  [[nodiscard]] TextEllipsize ellipsize() const noexcept;
  // The last layout cut the text; valid after arrange.
  [[nodiscard]] bool ellipsized() const noexcept { return m_ellipsized; }
  [[nodiscard]] LabelBaselineMode baselineMode() const noexcept { return m_baselineMode; }
  [[nodiscard]] float baselineOffset() const noexcept { return m_baselineOffset; }
  // Left edge of the drawn text inside the label (alignment and scroll included).
  [[nodiscard]] float textBaseX() const noexcept { return m_textBaseX; }

  void measure(Renderer& renderer);

private:
  // A measure input changed: the own cache and the node measure results of this pass are stale.
  void dropMeasureCache() noexcept {
    m_measureCached = false;
    dropMeasures();
  }
  // Labels opt out of hit-testing by default; a tooltip needs hits to reach the label.
  void onTooltipChanged() override { syncHoverInteraction(); }
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  void applyPalette();
  void onPaletteToneChanged() override { applyPalette(); }
  LayoutSize measureWithConstraints(Renderer& renderer, const LayoutConstraints& constraints, bool fromArrange = false);
  void syncTextNodeConstraints();
  void restartScrollIfNeeded();
  void stopMarqueeAnimation();
  void stopSnapAnimation();
  void stopScrollAnimations();
  void startMarqueeLoop();
  void startSnapToZero();
  void applyScrollPosition();
  void syncHoverInteraction();

  // Guard token for deferred callbacks that run on the next main-loop tick.
  // Callbacks capture a weak_ptr so they can detect destruction without
  // relying on a raw this pointer staying valid.
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);

  TextNode* m_textNode = nullptr;
  float m_minWidth = 0.0F;
  float m_baselineOffset = 0.0F;
  ColorSpec m_color = colorSpecFromRole(ColorRole::Label1);
  Signal<>::ScopedConnection m_paletteConn;
  std::optional<ColorSpec> m_shadowColor;
  float m_shadowOffsetX = 0.0F;
  float m_shadowOffsetY = 0.0F;

  // User-visible text (wire text may duplicate for seamless marquee).
  std::string m_plainText;
  bool m_sensitive = false;

  // Memoized measure() inputs — lets repeated layout passes with identical
  // text skip the Pango/fontconfig path entirely.
  std::string m_cachedText;
  float m_cachedFontSize = 0.0F;
  float m_cachedMaxWidth = 0.0F;
  float m_cachedMinWidth = 0.0F;
  float m_cachedConstraintMinWidth = 0.0F;
  float m_cachedConstraintMaxWidth = 0.0F;
  float m_cachedRenderScale = 0.0F;
  std::uint64_t m_cachedTextMetricsGeneration = 0;
  int m_cachedMaxLines = 0;
  TextAlign m_cachedTextAlign = TextAlign::Start;
  LabelBaselineMode m_cachedBaselineMode = LabelBaselineMode::Text;
  TextFont m_cachedFont;
  bool m_cachedAutoScroll = false;
  bool m_cachedHasConstraintMaxWidth = false;
  bool m_measureCached = false;
  LabelBaselineMode m_baselineMode = LabelBaselineMode::Text;
  float m_lineHeight = 0.0F;

  // Line count from the last measure pass; the arrange re-measure must agree
  // (line breaking is decided once, on measure). -1 until first measure.
  int m_measuredLineCount = -1;
  bool m_ellipsized = false;

  float m_userMaxWidth = 0.0F;
  int m_userMaxLines = 0;
  bool m_autoScroll = false;
  bool m_autoScrollHoverOnly = false;
  // True while syncHoverInteraction owns enter/leave for hover-only marquee.
  bool m_ownsHoverHandlers = false;
  float m_scrollSpeedPxPerSec = 48.0F;
  float m_scrollOffset = 0.0F;
  float m_fullTextWidth = 0.0F;
  float m_marqueeLoopPeriod = 0.0F;
  float m_marqueeRenderScale = 1.0F;
  float m_textBaseX = 0.0F;
  std::uint32_t m_marqueeAnimId = 0;
  std::uint32_t m_snapAnimId = 0;

  // Last-applied marquee inputs. restartScrollIfNeeded() resets the scroll
  // offset to 0 and re-arms the animation, so we must avoid calling it on
  // every measure pass — Flex layout calls Label::measureWithConstraints()
  // multiple times per layout (measure → arrange → next pass) with slightly
  // different constraints, each of which is a measure-cache miss.
  bool m_marqueeStateValid = false;
  bool m_marqueeStateAutoScroll = false;
  bool m_marqueeStateHoverOnly = false;
  bool m_marqueeStateHovered = false;
  float m_marqueeStateWidth = 0.0F;
  float m_marqueeStateFullTextWidth = 0.0F;
  float m_marqueeStateLoopPeriod = 0.0F;
  float m_marqueeStateSpeed = 0.0F;
};
