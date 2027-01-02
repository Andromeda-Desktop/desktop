#pragma once

#include "render/core/image_file_loader.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class AsyncTextureCache;
class Node;
class TextureManager;

enum class TextAlign : std::uint8_t { Start, Center, End };

// Which end of an overflowing single line is replaced with the ellipsis.
// Start keeps the tail (useful for file paths: "…/long/mount/point").
enum class TextEllipsize : std::uint8_t { End, Start, Middle };

enum class FontWeight : int {
  Thin = 100,
  UltraLight = 200,
  Light = 300,
  SemiLight = 350,
  Book = 380,
  Normal = 400,
  Medium = 500,
  SemiBold = 600,
  Bold = 700,
  UltraBold = 800,
  Heavy = 900,
  UltraHeavy = 1000,
};

// Rulebook tracking in em: Inter dynamic metrics below 20 px; the display optical size spaces itself from 20 px.
[[nodiscard]] inline float dynamicTracking(float sizePx) noexcept {
  return sizePx >= 20.0F ? 0.0F : -0.0223F + 0.185F * std::exp(-0.1745F * sizePx);
}

// Which spaces and tabs a text draws as visible marks (a centred dot per space, an arrow per tab); None draws
// nothing extra. The marks are drawn over the text's own layout: advances, carets and wrapping never change.
enum class ShowWhitespace : std::uint8_t { None, Trailing, All };

// A range of a text drawn differently, in bytes of the text; the text itself keeps its bytes.
struct TextSpan {
  std::uint32_t first = 0;
  std::uint32_t last = 0;
  // Type of the range in logical px (times the text scale); size 0 keeps the text's size, weight and tracking.
  float size = 0.0F;
  FontWeight weight = FontWeight::Normal;
  float tracking = 0.0F;   // em
  float lineHeight = 0.0F; // 0 keeps the line's own
  std::uint32_t ink = 0;   // 0xRRGGBBAA, its alpha times the draw colour's; 0 = the draw colour
  // For the paragraph that holds `first`: the gap above it and how far its continuation rows start in. Sizes, line
  // heights and gaps follow the Text Size setting; `hang` and `conceal` do not. An empty last line holds no byte: its
  // gap comes from a last span with `first` and `last` at the text's end.
  float above = 0.0F;
  float hang = 0.0F;
  // >= 0: the range draws as one blank this wide (0 hides it) and no caret stops inside it.
  float conceal = -1.0F;
  bool caretAfter = false; // a concealed range's one caret stop is `last`, not `first`
  bool italic = false;

  bool operator==(const TextSpan&) const = default;
};
using TextSpans = std::vector<TextSpan>;

// Font selection for a run of text. An empty family means the renderer-global
// family (shell.font_family). `features` is an OpenType feature list in Pango's
// font-features syntax (e.g. "tnum"); empty applies the font defaults.
struct TextFont {
  FontWeight weight = FontWeight::Normal;
  std::string family;
  std::string features;
  float tracking = 0.0F; // letter spacing in em, from dynamicTracking(size)
  float stroke = 0.0F;   // > 0: glyph outlines only, this wide in em
  std::string variations; // extra font axes, "wdth=75"; opsz is set from the size
  // Diagonal ink gradient, top left to bottom right, packed 0xRRGGBBAA; both 0 = the draw color.
  std::uint32_t gradientFrom = 0;
  std::uint32_t gradientTo = 0;
  // Wrapped text: a paragraph's continuation rows start under its leading whitespace (code views).
  bool hangWraps = false;
  // Columns a tab character spans, in advances of a space of this font; 0 = Pango's default of 8.
  int tabWidth = 0;
  // Pango's line-height factor (1.2 = 20% taller rows); 0 = Pango's default.
  float lineSpacing = 0.0F;
  ShowWhitespace showWhitespace = ShowWhitespace::None;
  // Ink of the whitespace marks, packed 0xRRGGBBAA like gradientFrom; 0 = the draw colour at 40% alpha.
  std::uint32_t whitespaceInk = 0;
  // Ranges drawn differently, in order of `first`. Compared and cached by identity: a new list is a new text.
  std::shared_ptr<const TextSpans> spans;

  bool operator==(const TextFont&) const = default;
};

// Caret geometry for one byte offset in a laid-out text: caret x, top and
// height in logical px from the layout origin. The wrapped variant of the
// cursor-stops query fills these so editors can place carets and selections
// in multi-line text.
struct TextCursorStop {
  float x = 0.0F;
  float y = 0.0F;
  float height = 0.0F;
  float caret = 0.0F; // height of the drawn caret, centred in `height`; 0 = all of it
};

struct TextCharSpan {
  float left = 0.0F;
  float right = 0.0F;
};

struct TextMetrics {
  float width = 0.0F;
  float left = 0.0F;
  float right = 0.0F;
  float top = 0.0F;
  float bottom = 0.0F;
  float inkTop = 0.0F;
  float inkBottom = 0.0F;
  float inkLeft = 0.0F;
  float inkRight = 0.0F;
  // Measured baseline-to-cap-top of 'H' for this font/size (0 if unavailable).
  // A stable font property (not per-string ink), used to optically center text
  // by its cap band so caps/digits sit dead-centre. measureFont() populates it.
  float capHeight = 0.0F;
  // Number of laid-out lines for the measured text (0 for empty text). Lets a
  // consumer tell single-line from wrapped text from the measured result rather
  // than re-deriving it from the requested width/line budget.
  int lineCount = 0;
  // Left edge of the leftmost line within maxWidth for wrapped text. Drawn text starts at the draw x, so a
  // caller that needs each line where Pango placed it (e.g. right-aligned RTL paragraphs) offsets by this.
  float alignOffsetX = 0.0F;
  // Pango cut the text to fit maxWidth/maxLines.
  bool ellipsized = false;
};

// One line of text as 8-bit coverage at the renderer scale (a compositor glass mask). left/top: the bitmap's
// top-left from the text origin (left edge, baseline), logical px; scale: bitmap pixels per logical px.
struct TextAlphaRaster {
  std::vector<std::uint8_t> alpha;
  int width = 0;
  int height = 0;
  float left = 0.0F;
  float top = 0.0F;
  float scale = 1.0F;
};

class Renderer {
public:
  virtual ~Renderer() = default;

  // Coverage of `text` as drawn with the same layout as draw(); empty when the renderer has no text path.
  [[nodiscard]] virtual TextAlphaRaster
  rasterizeTextAlpha(std::string_view /*text*/, float /*fontSize*/, const TextFont& /*font*/) {
    return {};
  }

  // rasterizeTextAlpha with the text shaped here and its outlines filled by the returned job, on any thread; no job
  // when the renderer has no text path.
  [[nodiscard]] virtual std::function<TextAlphaRaster()>
  deferTextAlpha(std::string_view /*text*/, float /*fontSize*/, const TextFont& /*font*/) {
    return {};
  }

  [[nodiscard]] virtual TextMetrics measureText(
      std::string_view text, float fontSize, const TextFont& font = {}, float maxWidth = 0.0F, int maxLines = 0,
      TextAlign align = TextAlign::Start, TextEllipsize ellipsize = TextEllipsize::End, bool useMarkup = false
  ) = 0;
  // Metrics of `font` at the given size.
  [[nodiscard]] virtual TextMetrics measureFont(float fontSize, const TextFont& font = {}) = 0;
  // Its top and bottom only: the height of a capital has to be looked for in other fonts when `font` has none.
  [[nodiscard]] virtual TextMetrics measureLine(float fontSize, const TextFont& font) {
    return measureFont(fontSize, font);
  }
  // False while measuring sensitive text (a revealed password), so no text cache keeps a copy.
  virtual void setTextCaching(bool /*enabled*/) {}

  // Canonical "as tall as a line of text" row height: the rounded vertical
  // extent of the given font. Bar capsule heights and content widgets that must
  // align with text (e.g. the audio visualizer) size their cross-axis to this
  // instead of re-deriving font metrics by hand. Backed by measureFont(), which
  // is memoized — safe to call from every layout pass.
  [[nodiscard]] virtual float fontRowExtent(float fontSize, const TextFont& font = {}) {
    const TextMetrics m = measureFont(fontSize, font);
    return std::round(m.bottom - m.top);
  }
  virtual void measureTextCursorStops(
      std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, std::vector<float>& outStops,
      const TextFont& font = {}
  ) = 0;
  // Like measureTextCursorStops, but lays the text out wrapped at maxWidth
  // (word-char wrap, '\n' honored — the same layout the draw path uses for a
  // maxLines=0 text node) and reports full caret rects instead of x only.
  virtual void measureTextCursorStopsWrapped(
      std::string_view text, float fontSize, const std::vector<std::size_t>& byteOffsets, float maxWidth,
      std::vector<TextCursorStop>& outStops, const TextFont& font = {}
  ) = 0;
  // Shapes the paragraphs of text that is about to join a wrapped one, so that its measure finds them ready.
  virtual void prepareText(
      std::string_view /*text*/, float /*fontSize*/, float /*maxWidth*/, const TextFont& /*font*/
  ) {}
  // Horizontal extent of each character on screen: span i covers the bytes from byteOffsets[i] to
  // byteOffsets[i + 1], laid out on one line like measureTextCursorStops. Right-to-left runs put the
  // spans out of byte order. Leaves outSpans empty when the renderer cannot shape text.
  virtual void measureTextCharSpans(
      std::string_view /*text*/, float /*fontSize*/, const std::vector<std::size_t>& /*byteOffsets*/,
      std::vector<TextCharSpan>& outSpans, const TextFont& /*font*/ = {}
  ) {
    outSpans.clear();
  }
  [[nodiscard]] virtual TextMetrics measureGlyph(char32_t codepoint, float fontSize) = 0;
  [[nodiscard]] virtual TextureManager& textureManager() = 0;
  // `scene` laid out and drawn once on a transparent width x height px surface at renderScale(), outside any frame.
  // Empty without a GPU context.
  [[nodiscard]] virtual std::optional<LoadedImageFile> renderToImage(Node& /*scene*/, int /*width*/, int /*height*/) {
    return std::nullopt;
  }
  // Decodes file images off the main loop; null: Image loads decode at once.
  [[nodiscard]] virtual AsyncTextureCache* asyncTextures() noexcept { return nullptr; }
  [[nodiscard]] virtual float renderScale() const noexcept = 0;
  [[nodiscard]] virtual std::uint64_t textMetricsGeneration() const noexcept { return 0; }
  // The user Text Size factor the text renderer applies to every font size; fixed line boxes grow with it.
  [[nodiscard]] virtual float textScale() const noexcept { return 1.0F; }
  virtual void notifyFontConfigChanged() {}
};
