#pragma once

#include "storage.h"

namespace editor {
  // direction 0 puts the caret's line between `open` and `close`, or takes it out (no `open`: nothing to do);
  // -1 and +1 swap that line with its neighbour. The caret keeps its place in the line's text. False when nothing
  // changed.
  bool editLine(desk::text::Document& document, Selection& view, int direction, std::string_view open,
                std::string_view close = {});
}
