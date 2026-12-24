#pragma once

#include "storage.h"

#include <cstdint>
#include <string_view>

namespace editor {
  enum class LineEdit : std::uint8_t { Comment, MoveUp, MoveDown, Duplicate, Delete, Join, Sort, Indent, Outdent };

  struct LineRule {
    std::string_view open, close; // the language's comment markers; no `open`: Comment does nothing
    std::string_view indent = "\t"; // one level
  };

  // Changes whole lines: every line the selection touches (a line it only reaches the start of does not count), or the
  // caret's line. One undo step. The selection stays on the same text, on the copy after Duplicate, and on the next
  // line after Delete. False when nothing changed.
  //  Comment    puts the lines between the markers at their common indentation, or takes them out when every line has
  //             them; blank lines are skipped among others.
  //  Join       puts the lines, or the caret's line and the next one, on one line with one space between.
  //  Sort       orders the selected lines as the user's language does; needs two of them.
  bool editLines(desk::text::Document& document, Selection& view, LineEdit edit, const LineRule& rule);

  // True when the selection covers text of two lines or more: Tab then indents them instead of replacing them.
  [[nodiscard]] bool severalLines(const Snapshot& text, Selection view);
}
