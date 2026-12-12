#pragma once

#include "storage.h"

namespace editor {
  // direction 0 toggles `marker` on the caret's line; -1 and +1 swap that line with its neighbour and keep the
  // caret in the same column of the moved line. False when nothing changed.
  bool editLine(desk::text::Document& document, Selection& view, int direction, std::string_view marker);
}
