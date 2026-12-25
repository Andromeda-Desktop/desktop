#pragma once

#include "storage.h"

#include <functional>

namespace editor {
  struct Pattern {
    std::string source;
    bool caseless = false;
  };

  enum class Found { Hit, None, Limit, Stopped };
  // Polled between chunks; true abandons the search.
  using Stop = std::function<bool()>;

  struct Hit {
    Found state = Found::None;
    Selection range;
  };

  // Reads the snapshot in bounded chunks and stops at the first match, so it costs the distance to the match, never
  // the document. Forward finds the first match starting at or after selected.end() (also selected itself when
  // includeSelected), then wraps to the top; reverse finds the last match ending at or before selected.start(), then
  // wraps to the end. Matches longer than the chunk overlap (64 KiB) are not found.
  [[nodiscard]] Hit findNext(const Snapshot& text, const Pattern& pattern, Selection selected, bool reverse,
                             bool includeSelected, const Stop& stop);

  struct All {
    Found state = Found::None;
    std::vector<Selection> ranges;
  };
  // Every match, left to right. Collects at most limit + 1 ranges.
  [[nodiscard]] All findAll(const Snapshot& text, const Pattern& pattern, std::size_t limit, const Stop& stop);

  // Where a line that starts at `byte` stands in the text, 0 = top; the marks of `ranges` on a scrollbar, one for all that
  // would fall on the same pixels.
  [[nodiscard]] float heightOf(const Snapshot& text, std::size_t byte);
  [[nodiscard]] std::vector<float> scrollMarks(const Snapshot& text, const std::vector<Selection>& ranges);

  // The place of `selected` among the ranges, from 1; 0 when it is none of them.
  [[nodiscard]] std::size_t ordinal(const std::vector<Selection>& ranges, Selection selected);
}
