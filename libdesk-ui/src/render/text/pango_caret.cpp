#include "render/text/pango_caret.h"

#include <climits>
#include <vector>

namespace {

  struct RunRect {
    const PangoLayoutRun* run = nullptr;
    PangoRectangle rect{};
  };

  bool holds(const PangoLayoutRun* run, int index) {
    return run->item->offset <= index && index < run->item->offset + run->item->length;
  }

  int levelAt(const PangoLayoutLine* line, int index) {
    for (const GSList* link = line->runs; link != nullptr; link = link->next) {
      if (const auto* run = static_cast<const PangoLayoutRun*>(link->data); holds(run, index)) {
        return run->item->analysis.level;
      }
    }
    return 0;
  }

  // The character offset of a byte index, stepped from the last one asked: the walk asks for nearby indices.
  class CharOffsets {
  public:
    explicit CharOffsets(const char* text) : m_text(text) {}
    int at(int index) {
      while (m_byte < index) {
        m_byte = static_cast<int>(g_utf8_next_char(m_text + m_byte) - m_text);
        ++m_chars;
      }
      while (m_byte > index) {
        m_byte = static_cast<int>(g_utf8_prev_char(m_text + m_byte) - m_text);
        --m_chars;
      }
      return m_chars;
    }

  private:
    const char* m_text;
    int m_byte = 0;
    int m_chars = 0;
  };

  // pango_layout_line_index_to_x without its count of characters from the start of the text on every call.
  int indexToX(
      const PangoLayoutLine* line, const char* text, const PangoLogAttr* attrs, int chars, CharOffsets& offsets,
      std::span<const int> runChars, int index, bool trailing
  ) {
    int width = 0;
    std::size_t r = 0;
    for (const GSList* link = line->runs; link != nullptr; link = link->next, ++r) {
      auto* run = static_cast<PangoLayoutRun*>(link->data);
      if (!holds(run, index)) {
        width += pango_glyph_string_get_width(run->glyphs);
        continue;
      }
      int offset = offsets.at(index);
      if (trailing) {
        while (index < line->start_index + line->length && offset + 1 < chars
               && attrs[offset + 1].is_cursor_position == 0U) {
          ++offset;
          index = static_cast<int>(g_utf8_next_char(text + index) - text);
        }
      } else {
        while (index > line->start_index && attrs[offset].is_cursor_position == 0U) {
          --offset;
          index = static_cast<int>(g_utf8_prev_char(text + index) - text);
        }
      }
      int x = 0;
      pango_glyph_string_index_to_x_full(
          run->glyphs, text + run->item->offset, run->item->length, &run->item->analysis,
          const_cast<PangoLogAttr*>(attrs + runChars[r]), index - run->item->offset,
          trailing ? TRUE : FALSE, &x
      );
      return x + width;
    }
    return width;
  }

} // namespace

// Mirrors pango_layout_get_cursor_pos and pango_layout_index_to_line_and_extents (pango-layout.c, 1.59).
void pangoStrongCarets(PangoLayout* layout, std::span<const int> indices, std::span<PangoRectangle> out) {
  if (indices.empty()) {
    return;
  }
  const char* text = pango_layout_get_text(layout);
  int attrCount = 0;
  const PangoLogAttr* attrs = pango_layout_get_log_attrs_readonly(layout, &attrCount);
  const int chars = attrCount - 1;
  CharOffsets offsets(text);
  std::vector<RunRect> runs;
  std::vector<int> runChars; // character offset of each run's item, in line->runs order
  PangoLayoutIter* iter = pango_layout_get_iter(layout);
  const GSList* link = pango_layout_get_lines_readonly(layout);
  std::size_t k = 0;
  do {
    PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
    const int next = link->next != nullptr ? static_cast<const PangoLayoutLine*>(link->next->data)->start_index : INT_MAX;
    link = link->next;
    if (indices[k] >= next) {
      continue;
    }
    PangoRectangle lineRect{};
    pango_layout_iter_get_line_extents(iter, nullptr, &lineRect);
    runs.clear();
    while (true) {
      RunRect& entry = runs.emplace_back();
      entry.run = pango_layout_iter_get_run_readonly(iter);
      pango_layout_iter_get_run_extents(iter, nullptr, &entry.rect);
      if (entry.run == nullptr || !pango_layout_iter_next_run(iter)) {
        break;
      }
    }
    runChars.clear();
    for (const GSList* r = line->runs; r != nullptr; r = r->next) {
      runChars.push_back(offsets.at(static_cast<const PangoLayoutRun*>(r->data)->item->offset));
    }
    const auto lineDir = static_cast<PangoDirection>(line->resolved_dir);
    const int lineLevel = lineDir == PANGO_DIRECTION_LTR ? 0 : 1;
    for (; k < indices.size() && indices[k] < next; ++k) {
      const int index = indices[k];
      const PangoRectangle* runRect = &runs.back().rect;
      for (const RunRect& entry : runs) {
        if (entry.run == nullptr || holds(entry.run, index)) {
          runRect = &entry.rect;
          break;
        }
      }
      int x1 = 0;
      int level1 = lineLevel;
      if (index == line->start_index) {
        x1 = lineDir == PANGO_DIRECTION_LTR ? 0 : lineRect.width;
      } else {
        const auto prev = static_cast<int>(g_utf8_prev_char(text + index) - text);
        level1 = levelAt(line, prev);
        x1 = indexToX(line, text, attrs, chars, offsets, runChars, prev, true);
      }
      int x2 = 0;
      int level2 = lineLevel;
      if (index >= line->start_index + line->length) {
        x2 = lineDir == PANGO_DIRECTION_LTR ? lineRect.width : 0;
      } else {
        x2 = indexToX(line, text, attrs, chars, offsets, runChars, index, false);
        level2 = levelAt(line, index);
      }
      const PangoDirection dir1 = level1 % 2 != 0 ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR;
      const PangoDirection dir2 = level2 % 2 != 0 ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR;
      const bool trailing = dir1 == lineDir && (dir2 != dir1 || level1 < level2);
      out[k] = PangoRectangle{lineRect.x + (trailing ? x1 : x2), runRect->y, 0, runRect->height};
    }
  } while (k < indices.size() && pango_layout_iter_next_line(iter));
  pango_layout_iter_free(iter);
}
