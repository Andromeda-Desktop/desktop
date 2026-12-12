#include "lines.h"

namespace editor {
  bool editLine(desk::text::Document& document, Selection& view, int direction, std::string_view marker) {
    const auto& doc = document.text();
    const auto line = doc.lineAt(view.caret);
    const auto origin = doc.lineStart(line);
    auto a = origin, b = doc.lineStart(line + 1);
    auto edited = doc.read(a, b - a);
    const auto width = edited.size() - (edited.ends_with('\n') ? 1 : 0);
    const auto column = std::min(view.caret - origin, width);
    std::size_t caret = a;
    if (!direction) {
      edited = edited.starts_with(marker) ? edited.substr(marker.size()) : std::string(marker) + edited;
    } else {
      if ((direction < 0 && line == 0) || (direction > 0 && line + 1 == doc.lines())) return false;
      const auto start = direction < 0 ? doc.lineStart(line - 1) : b;
      const auto end = direction < 0 ? a : doc.lineStart(line + 2);
      std::string adjacent = doc.read(start, end - start);
      auto& last = direction < 0 ? edited : adjacent;
      auto& first = direction < 0 ? adjacent : edited;
      if (!last.ends_with('\n') && first.ends_with('\n')) { last += '\n'; first.pop_back(); }
      edited = last + first;
      a = std::min(a, start);
      b = std::max(b, end);
      caret = (direction < 0 ? a : a + adjacent.size()) + column;
    }
    if (!document.replace({a, b}, edited, view)) return false;
    view = {caret, caret};
    return true;
  }
}
