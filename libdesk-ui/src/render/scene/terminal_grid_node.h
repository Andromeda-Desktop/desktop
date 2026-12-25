#pragma once

#include "render/core/mat3.h"
#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "render/text/terminal_glyph_atlas.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

class TextureManager;

struct TerminalCell {
  enum Flag : std::uint16_t {
    Background = 1 << 0, // bg is drawn; without it the grid background shows
    Bold = 1 << 1,
    Italic = 1 << 2,
    Underline = 1 << 3,
    Strikethrough = 1 << 4,
    Overline = 1 << 5,
    Wide = 1 << 6, // the glyph and background span this cell and the next
    DecorationColor = 1 << 7, // underline in decoration, not fg
    Sized = 1 << 8, // OSC 66 text: textScale, textFraction and textAlign apply
    SizedStart = 1 << 9, // the first cell of a sized run; the run ends before the next start or unsized cell
    Command = 1 << 10, // the shell's command line (OSC 133 B to C): weight 500 unless Bold
  };
  enum class UnderlineStyle : std::uint8_t { Single, Double, Curly, Dotted, Dashed };
  char32_t codepoint = 0;      // 0 = no glyph
  std::uint32_t fg = 0;        // 0xRRGGBB
  std::uint32_t bg = 0;        // 0xRRGGBB
  std::uint32_t decoration = 0; // 0xRRGGBB, with DecorationColor
  std::uint16_t flags = 0;
  UnderlineStyle underline = UnderlineStyle::Single; // with Underline
  // With Sized: the run's text draws s times larger in a block s rows tall, from this row down, and n/d (n < d)
  // smaller again inside it, aligned by v (0 top, 1 bottom, 2 centre) and h (0 left, 1 right, 2 centre).
  std::uint8_t textScale = 1;    // s, 1-7
  std::uint8_t textFraction = 0; // n << 4 | d
  std::uint8_t textAlign = 0;    // v << 2 | h
  bool operator==(const TerminalCell&) const = default;
};

// One terminal row in display order (Unicode BiDi, left-to-right base): right-to-left runs reversed, Arabic letters
// in their joined presentation forms, brackets mirrored inside right-to-left runs. A wide cell keeps its tail after it.
struct TerminalBidiRow {
  std::vector<TerminalCell> cells;
  std::vector<std::uint16_t> logical; // logical column of each visual column
};

enum class TerminalCursorStyle : std::uint8_t { Block, HollowBlock, Bar, Underline };

struct TerminalCursor {
  int column = 0;
  int row = 0;
  TerminalCursorStyle style = TerminalCursorStyle::Block;
  std::uint32_t color = 0;     // 0xRRGGBB
  std::uint32_t textColor = 0; // the glyph under a block cursor
  bool wide = false;
  bool operator==(const TerminalCursor&) const = default;
};

// A monospace cell grid drawn in two batched passes (backgrounds, then glyphs from one atlas). The owner feeds
// changed rows; only those rows rebuild their vertices. Positions are logical px; glyphs stay on device pixels.
class TerminalGridNode : public Node {
public:
  // Children with zIndex <= kBelowBackgroundZ draw between the background fill and the cell backgrounds; those up to
  // kBelowTextZ between the cell backgrounds and the text; the rest above the text.
  static constexpr int kBelowBackgroundZ = -2;
  static constexpr int kBelowTextZ = -1;
  TerminalGridNode();
  ~TerminalGridNode() override;
  TerminalGridNode(const TerminalGridNode&) = delete;
  TerminalGridNode& operator=(const TerminalGridNode&) = delete;

  // size and lineHeight in logical px; scale = device px per logical px. False when no font loads.
  bool setFont(const std::string& family, float size, float lineHeight, float scale);
  [[nodiscard]] float cellWidth() const noexcept;
  [[nodiscard]] float cellHeight() const noexcept;

  void setGridSize(int columns, int rows);
  [[nodiscard]] int columns() const noexcept { return m_columns; }
  [[nodiscard]] int rows() const noexcept { return static_cast<int>(m_cells.size()); }
  // Offset of cell (0, 0) from the node origin, logical px.
  void setGridOrigin(float x, float y);
  void setBackground(std::uint32_t rgb);
  void setRow(int row, std::span<const TerminalCell> cells);
  void setCursor(std::optional<TerminalCursor> cursor);
  // Rows hold logical cells; a row with right-to-left text draws reordered. These map a column between the two.
  [[nodiscard]] int visualColumn(int row, int column) const noexcept;
  [[nodiscard]] int logicalColumn(int row, int visual) const noexcept;
  // Sets the accessible text to rows [0, rows) (trailing blanks cut, except up to the cursor) and the caret to cursor.
  void syncAccessibleText(int rows, const std::optional<TerminalCursor>& cursor);

  // Uploads new glyphs to the atlas texture. Call with the render context current, before the frame renders.
  void commit(TextureManager& textures);
  // True when commit has GPU work: new glyphs, a rebuilt atlas, or no texture yet.
  [[nodiscard]] bool commitPending() const noexcept {
    return m_atlas.generation() != m_builtGeneration || !m_texture.valid() || m_texture.height != m_atlas.height()
           || m_atlas.dirtyTop() < m_atlas.dirtyBottom();
  }

  [[nodiscard]] std::uint32_t background() const noexcept { return m_background; }
  // The background fill's alpha: below 1 the window's glass shows through the default-background cells.
  void setBackgroundAlpha(float alpha);
  [[nodiscard]] float backgroundAlpha() const noexcept { return m_backgroundAlpha; }
  // Over a see-through background: the background colour at this alpha behind each run of text (runs join across
  // gaps of fewer than kBackingGap blank cells), so the text keeps its contrast while empty cells stay clear. 0 = off.
  void setTextBacking(float alpha);
  [[nodiscard]] float textBacking() const noexcept { return m_textBacking; }
  static constexpr int kBackingGap = 4;
  [[nodiscard]] TextureId atlasTexture() const noexcept { return m_texture.id; }
  [[nodiscard]] int atlasWidth() const noexcept { return m_atlas.width(); }
  [[nodiscard]] int atlasHeight() const noexcept { return m_texture.height; }
  // The grid origin snapped to device px; cell vertices exclude it, so a scroll step rebuilds no rows.
  [[nodiscard]] Vec2 cellOffset() const noexcept;
  [[nodiscard]] std::span<const std::vector<float>> rectLists() const noexcept { return m_rects; }
  [[nodiscard]] std::span<const std::vector<float>> glyphLists() const noexcept { return m_glyphs; }
  [[nodiscard]] std::span<const std::vector<float>> cursorRectLists() const noexcept { return {&m_cursorRects, 1}; }
  [[nodiscard]] std::span<const std::vector<float>> cursorGlyphLists() const noexcept { return {&m_cursorGlyphs, 1}; }

private:
  void doInvalidateGpuResources(Renderer& renderer) override;
  void buildRow(int row);
  // The character of the accessible text at a surface-local point, -1 on an empty row.
  [[nodiscard]] std::int32_t accessibleOffsetAt(float x, float y) const;
  [[nodiscard]] const std::vector<TerminalCell>& drawnCells(int row) const;
  template <typename Rect>
  void underline(const TerminalCell& cell, int x, int right, int top, std::uint32_t rgb, Rect& rect) const;
  void markRowDirty(int row);
  void markRowDirty(int row, float left, float right, int below = 0); // node-local logical x range; below: extra rows
  void appendSizedRun(std::vector<float>& out, std::span<const TerminalCell> run, int x, int y);
  void buildCursor();
  void rebuildAll();
  // Sets m_shaped for one row: shaped glyphs for runs of ligature symbols of one face and colour.
  void shapeRow(std::span<const TerminalCell> cells);
  void appendGlyph(std::vector<float>& out, const TerminalGlyphAtlas::Glyph* glyph, int x, int y, std::uint32_t rgb,
                   float scale);
  void appendGlyph(std::vector<float>& out, char32_t codepoint, std::uint16_t flags, int x, int y, std::uint32_t rgb,
                   float scale = 1.0F);
  [[nodiscard]] float logical(int devicePx) const noexcept;

  TerminalGlyphAtlas m_atlas;
  std::vector<std::uint32_t> m_shaped; // buildRow scratch: TerminalGlyphAtlas::shape output per cell
  std::vector<char32_t> m_run;          // buildRow scratch: one run of ligature symbols
  float m_scale = 1.0F;
  int m_columns = 0;
  float m_originX = 0.0F;
  float m_originY = 0.0F;
  std::uint32_t m_background = 0;
  float m_backgroundAlpha = 1.0F;
  float m_textBacking = 0.0F;
  std::vector<std::vector<TerminalCell>> m_cells;
  std::vector<std::optional<TerminalBidiRow>> m_bidi; // per row; empty = draws as stored
  std::optional<TerminalCursor> m_cursor;
  std::uint64_t m_builtGeneration = 0;

  // One list per row.
  std::vector<std::vector<float>> m_rects;
  std::vector<std::vector<float>> m_glyphs;
  std::vector<float> m_cursorRects;
  std::vector<float> m_cursorGlyphs;

  TextureManager* m_textureManager = nullptr;
  TextureHandle m_texture;
};
