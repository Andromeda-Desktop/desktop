#include "render/scene/terminal_grid_node.h"

#include "render/scene/accessible.h"
#include "render/scene/terminal_bidi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>

namespace {

  using Rgba = std::array<std::uint8_t, 4>;

  Rgba rgba(std::uint32_t rgb, float alpha = 1.0F) {
    return {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb),
            static_cast<std::uint8_t>(std::lround(alpha * 255.0F))};
  }

  struct Box {
    int x0, y0, x1, y1;
  };

  // quad in device px, texels in atlas px.
  void pushQuad(TerminalGridQuads& out, const Box& quad, const Box& texels, const Rgba& color) {
    const auto corner = [&](int x, int y, int u, int v) {
      out.push_back({.x = static_cast<std::int16_t>(x),
                     .y = static_cast<std::int16_t>(y),
                     .u = static_cast<std::uint16_t>(u),
                     .v = static_cast<std::uint16_t>(v),
                     .color = color});
    };
    corner(quad.x0, quad.y0, texels.x0, texels.y0);
    corner(quad.x1, quad.y0, texels.x1, texels.y0);
    corner(quad.x0, quad.y1, texels.x0, texels.y1);
    corner(quad.x1, quad.y1, texels.x1, texels.y1);
  }

  void pushRect(TerminalGridQuads& out, const Box& quad, const Rgba& color) {
    constexpr int kWhite = TerminalGlyphAtlas::kWhiteTexel;
    pushQuad(out, quad, {kWhite, kWhite, kWhite, kWhite}, color);
  }

  void clearQuads(TerminalGridRow& row) {
    row.backgrounds.clear();
    row.text.clear();
    row.top = row.bottom = 0;
  }

  void measureReach(TerminalGridRow& row) {
    int top = std::numeric_limits<int>::max();
    int bottom = std::numeric_limits<int>::min();
    for (const TerminalGridQuads* quads : {&row.backgrounds, &row.text}) {
      for (std::size_t i = 0; i < quads->size(); i += 4) {
        top = std::min<int>(top, (*quads)[i].y);
        bottom = std::max<int>(bottom, (*quads)[i + 3].y);
      }
    }
    row.top = std::min(top, bottom);
    row.bottom = top < bottom ? bottom : row.top;
  }

  TerminalGlyphAtlas::Face faceFor(std::uint16_t flags) {
    const bool bold = (flags & TerminalCell::Bold) != 0;
    const bool italic = (flags & TerminalCell::Italic) != 0;
    if (bold && italic) {
      return TerminalGlyphAtlas::Face::BoldItalic;
    }
    if (bold) {
      return TerminalGlyphAtlas::Face::Bold;
    }
    if (italic) {
      return TerminalGlyphAtlas::Face::Italic;
    }
    return (flags & TerminalCell::Command) != 0 ? TerminalGlyphAtlas::Face::Medium : TerminalGlyphAtlas::Face::Regular;
  }

} // namespace

TerminalGridNode::TerminalGridNode() : Node(NodeType::TerminalGrid) {}

bool TerminalGridNode::setFont(const std::string& family, float size, float lineHeight, float scale) {
  m_scale = std::max(scale, 0.25F);
  auto atlas = TerminalGlyphAtlas::shared(family, size * m_scale, lineHeight * m_scale);
  if (atlas == nullptr) {
    return false;
  }
  m_atlas = std::move(atlas);
  rebuildAll();
  markPaintDirty();
  return true;
}

float TerminalGridNode::cellWidth() const noexcept { return m_atlas ? logical(m_atlas->cellWidth()) : 0.0F; }

float TerminalGridNode::cellHeight() const noexcept { return m_atlas ? logical(m_atlas->cellHeight()) : 0.0F; }

Mat3 TerminalGridNode::cellTransform() const noexcept {
  return Mat3::translation(logical(static_cast<int>(std::lround(m_originX * m_scale))),
                           logical(static_cast<int>(std::lround(m_originY * m_scale))))
         * Mat3::scale(1.0F / m_scale, 1.0F / m_scale);
}

float TerminalGridNode::logical(int devicePx) const noexcept { return static_cast<float>(devicePx) / m_scale; }

void TerminalGridNode::setGridSize(int columns, int rows) {
  m_columns = std::max(columns, 0);
  rows = std::max(rows, 0);
  m_cells.assign(static_cast<std::size_t>(rows), std::vector<TerminalCell>(static_cast<std::size_t>(m_columns)));
  m_bidi.assign(static_cast<std::size_t>(rows), std::nullopt);
  m_extents.assign(static_cast<std::size_t>(rows), {});
  m_quads.assign(static_cast<std::size_t>(rows), {});
  buildCursor();
  markPaintDirty();
}

void TerminalGridNode::setGridOrigin(float x, float y) {
  if (x == m_originX && y == m_originY) {
    return;
  }
  m_originX = x;
  m_originY = y;
  markPaintDirty();
}

void TerminalGridNode::setBackground(std::uint32_t rgb) {
  if (rgb == m_background) {
    return;
  }
  m_background = rgb;
  if (m_textBacking > 0.0F) {
    rebuildAll();
  }
  markPaintDirty();
}

void TerminalGridNode::setTextBacking(float alpha) {
  if (alpha == m_textBacking) {
    return;
  }
  m_textBacking = alpha;
  rebuildAll();
  markPaintDirty();
}

void TerminalGridNode::setBackgroundAlpha(float alpha) {
  if (alpha == m_backgroundAlpha) {
    return;
  }
  m_backgroundAlpha = alpha;
  markPaintDirty();
}

void TerminalGridNode::setRow(int row, std::span<const TerminalCell> cells) {
  if (row < 0 || row >= rows()) {
    return;
  }
  auto& stored = m_cells[static_cast<std::size_t>(row)];
  const std::size_t n = std::min(cells.size(), stored.size());
  if (std::equal(cells.begin(), cells.begin() + static_cast<std::ptrdiff_t>(n), stored.begin())
      && std::all_of(stored.begin() + static_cast<std::ptrdiff_t>(n), stored.end(),
                     [](const TerminalCell& c) { return c == TerminalCell{}; })) {
    return;
  }
  m_before.assign(stored.begin(), stored.end());
  std::copy_n(cells.begin(), n, stored.begin());
  std::fill(stored.begin() + static_cast<std::ptrdiff_t>(n), stored.end(), TerminalCell{});
  auto& bidi = m_bidi[static_cast<std::size_t>(row)];
  const bool reordered = bidi.has_value();
  bidi = terminalBidi(stored);
  Extent& extent = m_extents[static_cast<std::size_t>(row)];
  const Extent was = extent;
  const auto tail = std::find_if(stored.rbegin(), stored.rend(), [&](const TerminalCell& c) { return c != stored.back(); });
  extent.end = static_cast<int>(stored.rend() - tail);
  buildRow(row);
  if (m_cursor && m_cursor->row == row) {
    buildCursor();
  }
  markChanged(row, m_before, was, stored, extent, reordered || bidi);
}

void TerminalGridNode::moveRows(std::span<const int> from) {
  std::vector<bool> taken(m_cells.size(), false);
  m_order.assign(m_cells.size(), -1);
  for (std::size_t row = 0; row < std::min(from.size(), m_cells.size()); ++row) {
    if (from[row] >= 0 && from[row] < rows()) {
      m_order[row] = from[row];
      taken[static_cast<std::size_t>(from[row])] = true;
    }
  }
  std::size_t spare = 0;
  for (int& old : m_order) {
    if (old < 0) {
      while (taken[spare]) {
        ++spare;
      }
      old = static_cast<int>(spare++);
    }
  }
  for (std::size_t row = 0; row < m_order.size(); ++row) {
    if (const auto old = static_cast<std::size_t>(m_order[row]); old != row) {
      markChanged(static_cast<int>(row), m_cells[row], m_extents[row], m_cells[old], m_extents[old],
                  m_bidi[row] || m_bidi[old]);
    }
  }
  const auto reorder = [this](auto& list) {
    std::remove_reference_t<decltype(list)> moved;
    moved.reserve(list.size());
    for (const int old : m_order) {
      moved.push_back(std::move(list[static_cast<std::size_t>(old)]));
    }
    list = std::move(moved);
  };
  reorder(m_cells);
  reorder(m_bidi);
  reorder(m_extents);
  reorder(m_quads);
  buildCursor();
}

void TerminalGridNode::markChanged(int row, std::span<const TerminalCell> before, Extent was,
                                   std::span<const TerminalCell> after, Extent is, bool whole) {
  const auto differs = [&](int column) {
    return before[static_cast<std::size_t>(column)] != after[static_cast<std::size_t>(column)];
  };
  int first = 0;
  int last = static_cast<int>(after.size()) - 1;
  if (last >= 0 && !differs(last)) {
    last = std::max(was.end, is.end) - 1;
  }
  while (first <= last && !differs(first)) {
    ++first;
  }
  if (first > last) {
    return;
  }
  while (!differs(last)) {
    --last;
  }
  const float w = cellWidth();
  if (const int below = std::max(was.below, is.below); below > 0) {
    // A cell of a sized run moves every glyph after it in the run.
    markRowDirty(row, m_originX - w, m_originX + static_cast<float>(m_columns + 1) * w, below);
  } else if (whole || m_textBacking > 0.0F) {
    markRowDirty(row); // a backing run joins text across blanks, so one cell can change the whole row's backing
  } else {
    // One cell of slack each side: a wide cell's other half and glyph overhang.
    const float left = m_originX + static_cast<float>(first - 1) * w;
    markRowDirty(row, left, left + static_cast<float>(last - first + 3) * w);
  }
}

void TerminalGridNode::markRowDirty(int row) {
  // One cell of slack each side, as for a cell span; the padding outside the cells never changes with a row.
  const float w = cellWidth();
  markRowDirty(row, m_originX - w, m_originX + static_cast<float>(m_columns + 1) * w);
}

void TerminalGridNode::markRowDirty(int row, float left, float right, int below) {
  // Half a cell above and below: glyphs that overhang their cell (italic, tall emoji) leave pixels in the next rows.
  const float h = cellHeight();
  const float top = m_originY + static_cast<float>(row) * h;
  markPaintDirty(DamageRect{std::max(left, 0.0F), top - h * 0.5F, std::min(right, width()),
                            top + h * (1.5F + static_cast<float>(below))});
}

void TerminalGridNode::syncAccessibleText(int rows, const std::optional<TerminalCursor>& cursor) {
  std::string text;
  std::int32_t caret = 0;
  std::int32_t chars = 0;
  const auto put = [&](char32_t c) {
    if (c < 0x80) {
      text += static_cast<char>(c);
    } else if (c < 0x800) {
      text += static_cast<char>(0xC0 | (c >> 6));
      text += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      text += static_cast<char>(0xE0 | (c >> 12));
      text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      text += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      text += static_cast<char>(0xF0 | (c >> 18));
      text += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      text += static_cast<char>(0x80 | (c & 0x3F));
    }
    ++chars;
  };
  rows = std::min(rows, static_cast<int>(m_cells.size()));
  for (int row = 0; row < rows; ++row) {
    if (row > 0) {
      put(U'\n');
    }
    const auto& cells = m_cells[static_cast<std::size_t>(row)];
    const bool cursorRow = cursor && cursor->row == row;
    int end = static_cast<int>(cells.size());
    while (end > 0 && (cells[static_cast<std::size_t>(end - 1)].codepoint == 0 || cells[static_cast<std::size_t>(end - 1)].codepoint == U' ')) {
      --end;
    }
    if (cursorRow) {
      end = std::max(end, std::min(cursor->column, static_cast<int>(cells.size())));
    }
    for (int col = 0; col < end; ++col) {
      if (cursorRow && col == cursor->column) {
        caret = chars;
      }
      if (col > 0 && (cells[static_cast<std::size_t>(col - 1)].flags & TerminalCell::Wide) != 0) {
        continue;
      }
      const char32_t c = cells[static_cast<std::size_t>(col)].codepoint;
      put(c == 0 ? U' ' : c);
    }
    if (cursorRow && cursor->column >= end) {
      caret = chars;
    }
  }
  auto& accessible = accessibleState();
  accessible.text = std::move(text);
  accessible.caretOffset = caret;
  accessible.offsetAtPoint = [this](float x, float y) { return accessibleOffsetAt(x, y); };
}

std::int32_t TerminalGridNode::accessibleOffsetAt(float x, float y) const {
  float localX = 0.0F;
  float localY = 0.0F;
  (void)Node::mapFromScene(this, x, y, localX, localY);
  const Accessible* record = accessible();
  if (record == nullptr || !record->text || m_cells.empty() || cellWidth() <= 0.0F || cellHeight() <= 0.0F) {
    return -1;
  }
  const std::string_view text = *record->text;
  const int row = std::clamp(
      static_cast<int>(std::floor((localY - m_originY) / cellHeight())), 0, static_cast<int>(m_cells.size()) - 1
  );
  std::size_t start = 0;
  for (int line = 0; line < row; ++line) {
    const std::size_t end = text.find('\n', start);
    if (end == std::string_view::npos) {
      return -1;
    }
    start = end + 1;
  }
  const std::size_t end = text.find('\n', start);
  const std::string_view line = text.substr(start, end == std::string_view::npos ? end : end - start);
  if (line.empty()) {
    return -1;
  }
  const auto& cells = m_cells[static_cast<std::size_t>(row)];
  const int visual = std::max(0, static_cast<int>(std::floor((localX - m_originX) / cellWidth())));
  const int column = logicalColumn(row, std::min(visual, static_cast<int>(cells.size()) - 1));
  std::int32_t within = 0;
  for (int col = 1; col <= column && col < static_cast<int>(cells.size()); ++col) {
    if ((cells[static_cast<std::size_t>(col - 1)].flags & TerminalCell::Wide) == 0) {
      ++within;
    }
  }
  return accessibleCharCount(text.substr(0, start)) + std::min(within, accessibleCharCount(line) - 1);
}

const std::vector<TerminalCell>& TerminalGridNode::drawnCells(int row) const {
  const auto& bidi = m_bidi[static_cast<std::size_t>(row)];
  return bidi ? bidi->cells : m_cells[static_cast<std::size_t>(row)];
}

int TerminalGridNode::visualColumn(int row, int column) const noexcept {
  if (row < 0 || row >= rows() || !m_bidi[static_cast<std::size_t>(row)]) {
    return column;
  }
  const auto& logical = m_bidi[static_cast<std::size_t>(row)]->logical;
  const auto at = std::ranges::find(logical, column);
  return at == logical.end() ? column : static_cast<int>(at - logical.begin());
}

int TerminalGridNode::logicalColumn(int row, int visual) const noexcept {
  if (row < 0 || row >= rows() || !m_bidi[static_cast<std::size_t>(row)]) {
    return visual;
  }
  const auto& logical = m_bidi[static_cast<std::size_t>(row)]->logical;
  return visual >= 0 && visual < static_cast<int>(logical.size()) ? logical[static_cast<std::size_t>(visual)] : visual;
}

void TerminalGridNode::setCursor(std::optional<TerminalCursor> cursor) {
  if (cursor == m_cursor) {
    return;
  }
  const auto markCursor = [this] {
    if (m_cursor) {
      const float w = cellWidth();
      const float left = m_originX + static_cast<float>(visualColumn(m_cursor->row, m_cursor->column) - 1) * w;
      markRowDirty(m_cursor->row, left, left + static_cast<float>(m_cursor->wide ? 4 : 3) * w);
    }
  };
  markCursor();
  m_cursor = cursor;
  buildCursor();
  markCursor();
}

void TerminalGridNode::commit(TextureManager& textures) {
  if (m_atlas == nullptr) {
    return;
  }
  if (m_atlas->full()) {
    if (auto atlas = m_atlas->successor()) {
      m_atlas = std::move(atlas);
      rebuildAll();
      markPaintDirty();
    }
  }
  const bool renewed = m_atlas->commit(textures);
  if (m_atlas->uploadFailed()) {
    m_drewWithoutGlyphs = true;
    return;
  }
  if (renewed || m_drewWithoutGlyphs) {
    m_drewWithoutGlyphs = false;
    markPaintDirty();
  }
}

void TerminalGridNode::doInvalidateGpuResources(Renderer& renderer) {
  (void)renderer;
  if (m_atlas != nullptr && m_atlas->textures() != nullptr) {
    commit(*m_atlas->textures());
  }
  markPaintDirty();
}

void TerminalGridNode::rebuildAll() {
  for (int row = 0; row < rows(); ++row) {
    buildRow(row);
  }
  buildCursor();
}

namespace {

  // Programming ligatures (->, =>, !=, <=, ::, /*) join only these characters.
  bool ligatureSymbol(char32_t c) {
    return c < 0x80 && std::string_view("!#$%&*+-./:;<=>?@\\^_|~").find(static_cast<char>(c)) != std::string_view::npos;
  }

} // namespace

void TerminalGridNode::shapeRow(std::span<const TerminalCell> cells) {
  m_shaped.assign(cells.size(), TerminalGlyphAtlas::kCodepoint);
  const auto joins = [&](std::size_t a, std::size_t b) {
    constexpr std::uint16_t kAlone = TerminalCell::Wide | TerminalCell::Sized;
    return (cells[b].flags & kAlone) == 0 && ligatureSymbol(cells[b].codepoint) && cells[b].fg == cells[a].fg
           && faceFor(cells[b].flags) == faceFor(cells[a].flags);
  };
  for (std::size_t start = 0; start < cells.size();) {
    std::size_t end = start + 1;
    if (joins(start, start)) {
      while (end < cells.size() && joins(start, end)) {
        ++end;
      }
    }
    if (end - start >= 2) {
      m_run.clear();
      for (std::size_t i = start; i < end; ++i) {
        m_run.push_back(cells[i].codepoint);
      }
      m_atlas->shape(m_run, faceFor(cells[start].flags), std::span(m_shaped).subspan(start, end - start));
    }
    start = end;
  }
}

void TerminalGridNode::appendGlyph(TerminalGridQuads& out, char32_t codepoint, std::uint16_t flags, int x, int y,
                                   std::uint32_t rgb, float scale) {
  appendGlyph(out, m_atlas->glyph(codepoint, faceFor(flags), scale), x, y, rgb, scale);
}

void TerminalGridNode::appendGlyph(TerminalGridQuads& out, const TerminalGlyphAtlas::Glyph* g, int x, int y,
                                   std::uint32_t rgb, float scale) {
  if (g == nullptr) {
    return;
  }
  const int baseline = static_cast<int>(std::lround(static_cast<float>(m_atlas->baseline()) * scale));
  const int left = x + g->left;
  const int top = y + baseline - g->top;
  pushQuad(out, {left, top, left + g->width, top + g->height}, {g->x, g->y, g->x + g->width, g->y + g->height},
           rgba(g->color ? 0xFFFFFF : rgb));
}

// Patterns use absolute x, so they run on across cells.
template <typename Rect>
void TerminalGridNode::underline(const TerminalCell& cell, int x, int right, int top, std::uint32_t rgb, Rect& rect) const {
  const int t = m_atlas->strokeThickness();
  const int ch = m_atlas->cellHeight();
  const int y = top + m_atlas->underlinePosition();
  const int bottom = top + ch;
  switch (cell.underline) {
    case TerminalCell::UnderlineStyle::Single: rect(x, y, right, y + t, rgb); break;
    case TerminalCell::UnderlineStyle::Double: {
      const int second = std::min(y + 2 * t, bottom - t);
      const int first = std::min(y, second - 2 * t);
      rect(x, first, right, first + t, rgb);
      rect(x, second, right, second + t, rgb);
      break;
    }
    case TerminalCell::UnderlineStyle::Dotted: {
      const int period = 2 * t;
      for (int px = x - x % period; px < right; px += period) {
        rect(std::max(px, x), y, std::min(px + t, right), y + t, rgb);
      }
      break;
    }
    case TerminalCell::UnderlineStyle::Dashed: {
      const int period = std::max(4 * t, m_atlas->cellWidth());
      const int dash = period * 2 / 3;
      for (int px = x - x % period; px < right; px += period) {
        rect(std::max(px, x), y, std::min(px + dash, right), y + t, rgb);
      }
      break;
    }
    case TerminalCell::UnderlineStyle::Curly: {
      // One wave per cell width, as tall as the room under the baseline allows.
      const float amplitude = std::max(1.0F, std::min(1.5F * static_cast<float>(t), static_cast<float>(bottom - y - t) / 2.0F));
      const float period = static_cast<float>(std::max(4, m_atlas->cellWidth()));
      const float centre = static_cast<float>(y) + amplitude / 2.0F;
      const auto at = [&](int px) {
        return static_cast<int>(std::lround(centre - amplitude * std::sin(6.2831853F * static_cast<float>(px) / period)));
      };
      for (int px = x; px < right; ++px) {
        const int a = at(px);
        const int b = at(px + 1);
        rect(px, std::max(top, std::min(a, b)), px + 1, std::min(bottom, std::max(a, b) + t), rgb);
      }
      break;
    }
  }
}

// The run's cells hold its text, then blank padding to the block width.
void TerminalGridNode::appendSizedRun(TerminalGridQuads& out, std::span<const TerminalCell> run, int x, int y) {
  const TerminalCell& first = run.front();
  const int n = first.textFraction >> 4;
  const int d = first.textFraction & 0xF;
  const float fraction = n > 0 && d > n ? static_cast<float>(n) / static_cast<float>(d) : 1.0F;
  const float scale = static_cast<float>(first.textScale) * fraction;
  std::size_t end = run.size();
  while (end > 0 && run[end - 1].codepoint <= U' ' && (end < 2 || (run[end - 2].flags & TerminalCell::Wide) == 0)) {
    --end;
  }
  int natural = 0;
  for (std::size_t i = 0; i < end; i += (run[i].flags & TerminalCell::Wide) != 0 ? 2 : 1) {
    natural += (run[i].flags & TerminalCell::Wide) != 0 ? 2 : 1;
  }
  const float cw = static_cast<float>(m_atlas->cellWidth());
  const float ch = static_cast<float>(m_atlas->cellHeight());
  const auto offset = [](int align, float room) { return align == 1 ? room : align == 2 ? room / 2.0F : 0.0F; };
  float pen = static_cast<float>(x)
              + offset(first.textAlign & 0x3, static_cast<float>(run.size()) * cw - static_cast<float>(natural) * cw * scale);
  const int top = y + static_cast<int>(std::lround(
                          offset(first.textAlign >> 2, static_cast<float>(first.textScale) * ch - ch * scale)));
  for (std::size_t i = 0; i < end;) {
    const TerminalCell& cell = run[i];
    const int cells = (cell.flags & TerminalCell::Wide) != 0 ? 2 : 1;
    if (cell.codepoint > U' ') {
      appendGlyph(out, cell.codepoint, cell.flags, static_cast<int>(std::lround(pen)), top, cell.fg, scale);
    }
    pen += static_cast<float>(cells) * cw * scale;
    i += static_cast<std::size_t>(cells);
  }
}

void TerminalGridNode::buildRow(int row) {
  TerminalGridRow& quads = m_quads[static_cast<std::size_t>(row)];
  int& below = m_extents[static_cast<std::size_t>(row)].below;
  clearQuads(quads);
  below = 0;
  if (m_atlas == nullptr) {
    return;
  }
  const int cw = m_atlas->cellWidth();
  const int ch = m_atlas->cellHeight();
  constexpr int top = 0;
  const int thickness = m_atlas->strokeThickness();
  const auto& cells = drawnCells(row);
  auto rect = [&](int x0, int y0, int x1, int y1, std::uint32_t rgb) {
    pushRect(quads.backgrounds, {x0, y0, x1, y1}, rgba(rgb));
  };
  if (m_textBacking > 0.0F) {
    const int n = static_cast<int>(cells.size());
    int start = -1;
    int end = -1; // one past the last text cell of the open run
    auto flush = [&] {
      if (start >= 0) {
        pushRect(quads.backgrounds, {start * cw, top, end * cw, top + ch}, rgba(m_background, m_textBacking));
      }
    };
    for (int col = 0; col < n; ++col) {
      const TerminalCell& cell = cells[static_cast<std::size_t>(col)];
      if (cell.codepoint <= U' ') {
        continue;
      }
      if (start >= 0 && col - end >= kBackingGap) {
        flush();
        start = -1;
      }
      if (start < 0) {
        start = col;
      }
      end = col + ((cell.flags & TerminalCell::Wide) != 0 ? 2 : 1);
    }
    flush();
  }
  shapeRow(cells);
  for (int col = 0; col < static_cast<int>(cells.size()); ++col) {
    const TerminalCell& cell = cells[static_cast<std::size_t>(col)];
    const int x = col * cw;
    const int right = x + ((cell.flags & TerminalCell::Wide) != 0 ? 2 : 1) * cw;
    const std::uint32_t shaped = m_shaped[static_cast<std::size_t>(col)];
    const bool sized = (cell.flags & TerminalCell::Sized) != 0;
    below = sized ? std::max(below, cell.textScale - 1) : below;
    if ((cell.flags & TerminalCell::Background) != 0) {
      rect(x, top, right, top + ch * (sized ? cell.textScale : 1), cell.bg);
    }
    if (sized && (cell.flags & TerminalCell::SizedStart) != 0) {
      std::size_t end = static_cast<std::size_t>(col) + 1;
      while (end < cells.size() && (cells[end].flags & (TerminalCell::Sized | TerminalCell::SizedStart)) == TerminalCell::Sized) {
        ++end;
      }
      appendSizedRun(quads.text, std::span(cells).subspan(static_cast<std::size_t>(col), end - static_cast<std::size_t>(col)),
                     x, top);
    } else if (shaped != TerminalGlyphAtlas::kCodepoint) {
      if (shaped != TerminalGlyphAtlas::kCovered) {
        appendGlyph(quads.text, m_atlas->shapedGlyph(shaped, faceFor(cell.flags)), x, top, cell.fg, 1.0F);
      }
    } else if (!sized && cell.codepoint > U' ') {
      appendGlyph(quads.text, cell.codepoint, cell.flags, x, top, cell.fg);
    }
    if ((cell.flags & TerminalCell::Underline) != 0) {
      underline(cell, x, right, top, (cell.flags & TerminalCell::DecorationColor) != 0 ? cell.decoration : cell.fg, rect);
    }
    if ((cell.flags & TerminalCell::Strikethrough) != 0) {
      const int y = top + m_atlas->baseline() - ch / 4;
      rect(x, y, right, y + thickness, cell.fg);
    }
    if ((cell.flags & TerminalCell::Overline) != 0) {
      rect(x, top, right, top + thickness, cell.fg);
    }
    // A wide cell draws both columns; its tail cell would paint over the right half.
    if ((cell.flags & TerminalCell::Wide) != 0) {
      ++col;
    }
  }
  measureReach(quads);
}

void TerminalGridNode::buildCursor() {
  clearQuads(m_cursorQuads);
  if (m_atlas == nullptr || !m_cursor || m_cursor->row < 0 || m_cursor->row >= rows() || m_cursor->column < 0
      || m_cursor->column >= m_columns) {
    return;
  }
  const int cw = m_atlas->cellWidth();
  const int ch = m_atlas->cellHeight();
  const TerminalCursor& c = *m_cursor;
  const int column = visualColumn(c.row, c.column);
  const int x0 = column * cw;
  constexpr int y0 = 0;
  const int x1 = x0 + (c.wide ? 2 : 1) * cw;
  const int y1 = y0 + ch;
  const int stroke = std::max(1, static_cast<int>(std::lround(1.5F * m_scale)));
  auto rect = [&](int a, int b, int r, int d) {
    pushRect(m_cursorQuads.backgrounds, {a, b, r, d}, rgba(c.color));
  };
  switch (c.style) {
  case TerminalCursorStyle::Block: {
    rect(x0, y0, x1, y1);
    const TerminalCell& cell = drawnCells(c.row)[static_cast<std::size_t>(column)];
    if (cell.codepoint > U' ') {
      appendGlyph(m_cursorQuads.text, cell.codepoint, cell.flags, x0, y0, c.textColor);
    }
    break;
  }
  case TerminalCursorStyle::HollowBlock:
    rect(x0, y0, x1, y0 + stroke);
    rect(x0, y1 - stroke, x1, y1);
    rect(x0, y0 + stroke, x0 + stroke, y1 - stroke);
    rect(x1 - stroke, y0 + stroke, x1, y1 - stroke);
    break;
  case TerminalCursorStyle::Bar:
    rect(x0, y0 + m_atlas->glyphTop(), x0 + stroke, y0 + m_atlas->glyphBottom());
    break;
  case TerminalCursorStyle::Underline:
    rect(x0, y1 - stroke, x1, y1);
    break;
  }
  measureReach(m_cursorQuads);
}
