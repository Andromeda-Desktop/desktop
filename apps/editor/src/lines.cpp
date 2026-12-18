#include "lines.h"

#include <optional>

namespace editor {
  bool editLine(desk::text::Document& document, Selection& view, int direction, std::string_view open,
                std::string_view close) {
    const auto& doc = document.text();
    const auto line = doc.lineAt(view.caret);
    const auto origin = doc.lineStart(line);
    auto a = origin, b = doc.lineStart(line + 1);
    auto edited = doc.read(a, b - a);
    const auto width = edited.size() - (edited.ends_with('\n') ? 1 : 0);
    const auto column = std::min(view.caret - origin, width);
    std::size_t caret = a;
    if (!direction) {
      if (open.empty()) return false;
      const std::size_t ending = edited.ends_with("\r\n") ? 2 : edited.ends_with('\n') ? 1 : 0;
      const std::string_view body = std::string_view(edited).substr(0, edited.size() - ending);
      const std::string tail = edited.substr(body.size());
      // The markers as written, or without their inner space ("#x" for "# ").
      const auto strip = [&](std::string_view before, std::string_view after) -> std::optional<std::string> {
        if (before.empty() || body.size() < before.size() + after.size() || !body.starts_with(before) ||
            !body.ends_with(after)) return std::nullopt;
        caret = a + (column > before.size() ? std::min(column - before.size(), body.size() - before.size() - after.size()) : 0);
        return std::string(body.substr(before.size(), body.size() - before.size() - after.size())) + tail;
      };
      const auto trim = [](std::string_view s) {
        while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
        while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
        return s;
      };
      if (auto out = strip(open, close)) edited = std::move(*out);
      else if (auto bare = strip(trim(open), trim(close))) edited = std::move(*bare);
      else {
        edited = std::string(open) + std::string(body) + std::string(close) + tail;
        caret = a + open.size() + std::min(column, body.size());
      }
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
