#pragma once

#include "render/core/mat3.h"
#include "render/core/terminal_grid_draw.h"
#include "render/core/texture_handle.h"
#include "render/scene/node.h"
#include "render/text/terminal_glyph_atlas.h"

#include <cstdint>
#include <memory>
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

// A monospace cell grid drawn from one glyph atlas. The owner feeds changed rows; only those rows rebuild their quads,
// and a frame sends only the rows its repaint area shows. Quads are in device px, so glyphs stay on device pixels.
class TerminalGridNode : public Node {
public:
  // Children with zIndex <= kBelowBackgroundZ draw between the background fill and the cell backgrounds; those up to
  // kBelowTextZ between the cell backgrounds and the text; the rest above the text.
  static constexpr int kBelowBackgroundZ = -2;
  static constexpr int kBelowTextZ = -1;
  TerminalGridNode();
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
  // Row y takes the cells of row from[y], with what was built for them; no two rows take the same one. Where from[y] is
  // negative, row y holds the cells of another row until the caller sets it.
  void moveRows(std::span<const int> from);
  void setCursor(std::optional<TerminalCursor> cursor);
  // Rows hold logical cells; a row with right-to-left text draws reordered. These map a column between the two.
  [[nodiscard]] int visualColumn(int row, int column) const noexcept;
  [[nodiscard]] int logicalColumn(int row, int visual) const noexcept;
  // Sets the accessible text to rows [0, rows) (trailing blanks cut, except up to the cursor) and the caret to cursor.
  void syncAccessibleText(int rows, const std::optional<TerminalCursor>& cursor);

  // Uploads new glyphs to the atlas texture. Call with the render context current, before the frame renders.
  void commit(TextureManager& textures);
  // True when commit has work: new glyphs, a full atlas, no texture yet, or a frame of this grid drawn without glyphs.
  [[nodiscard]] bool commitPending() const noexcept {
    return m_atlas != nullptr && (m_drewWithoutGlyphs || m_atlas->full() || m_atlas->commitPending());
  }
  // The last commit could not send its glyphs: the frame after it draws without them. The first commit after they
  // are sent, by this grid or by another on the same atlas, repaints the grid.
  [[nodiscard]] bool uploadFailed() const noexcept { return m_atlas != nullptr && m_atlas->uploadFailed(); }

  [[nodiscard]] std::uint32_t background() const noexcept { return m_background; }
  // The background fill's alpha: below 1 the window's glass shows through the default-background cells.
  void setBackgroundAlpha(float alpha);
  [[nodiscard]] float backgroundAlpha() const noexcept { return m_backgroundAlpha; }
  // Over a see-through background: the background colour at this alpha behind each run of text (runs join across
  // gaps of fewer than kBackingGap blank cells), so the text keeps its contrast while empty cells stay clear. 0 = off.
  void setTextBacking(float alpha);
  [[nodiscard]] float textBacking() const noexcept { return m_textBacking; }
  static constexpr int kBackingGap = 4;
  [[nodiscard]] TextureHandle atlasTexture() const noexcept { return m_atlas ? m_atlas->texture() : TextureHandle{}; }
  // From the quads' device px to node px, at the grid origin snapped to device px. The quads exclude the origin, so a
  // scroll step rebuilds no rows.
  [[nodiscard]] Mat3 cellTransform() const noexcept;
  [[nodiscard]] std::span<const TerminalGridRow> quadRows() const noexcept { return m_quads; }
  [[nodiscard]] int rowHeight() const noexcept { return m_atlas ? m_atlas->cellHeight() : 0; } // device px
  [[nodiscard]] const TerminalGridRow* cursorQuads() const noexcept { return m_cursor ? &m_cursorQuads : nullptr; }
  [[nodiscard]] int cursorRow() const noexcept { return m_cursor ? m_cursor->row : 0; }

private:
  void doInvalidateGpuResources(Renderer& renderer) override;
  void buildRow(int row);
  // The character of the accessible text at a surface-local point, -1 on an empty row.
  [[nodiscard]] std::int32_t accessibleOffsetAt(float x, float y) const;
  [[nodiscard]] const std::vector<TerminalCell>& drawnCells(int row) const;
  template <typename Rect>
  void underline(const TerminalCell& cell, int x, int right, int top, std::uint32_t rgb, Rect& rect) const;
  struct Extent {
    int end = 0;   // the cells from here on equal the row's last one
    int below = 0; // the rows a sized run in the row reaches under it
  };
  // Damages the columns of `row` that differ between the two; whole: a change can move any cell of the row.
  void markChanged(int row, std::span<const TerminalCell> before, Extent was, std::span<const TerminalCell> after, Extent is, bool whole);
  void markRowDirty(int row);
  void markRowDirty(int row, float left, float right, int below = 0); // node-local logical x range; below: extra rows
  void appendSizedRun(TerminalGridQuads& out, std::span<const TerminalCell> run, int x, int y);
  void buildCursor();
  void rebuildAll();
  // Sets m_shaped for one row: shaped glyphs for runs of ligature symbols of one face and colour.
  void shapeRow(std::span<const TerminalCell> cells);
  void appendGlyph(TerminalGridQuads& out, const TerminalGlyphAtlas::Glyph* glyph, int x, int y, std::uint32_t rgb,
                   float scale);
  void appendGlyph(TerminalGridQuads& out, char32_t codepoint, std::uint16_t flags, int x, int y, std::uint32_t rgb,
                   float scale = 1.0F);
  [[nodiscard]] float logical(int devicePx) const noexcept;

  std::shared_ptr<TerminalGlyphAtlas> m_atlas; // null before setFont
  bool m_drewWithoutGlyphs = false; // a commit of this grid failed and no commit since found the atlas sent
  std::vector<std::uint32_t> m_shaped; // buildRow scratch: TerminalGlyphAtlas::shape output per cell
  std::vector<char32_t> m_run;          // buildRow scratch: one run of ligature symbols
  std::vector<int> m_order;             // moveRows scratch: the old row at each place
  std::vector<TerminalCell> m_before;   // setRow scratch: the row's cells before the change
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

  std::vector<Extent> m_extents;
  std::vector<TerminalGridRow> m_quads;
  TerminalGridRow m_cursorQuads;
};
