#include "save_transform.h"

#include <algorithm>

namespace editor {
  namespace {
    using desk::text::Selection;
  }

  SaveOptions saveOptions(const EditorSettings& settings, const EditorConfig& config) {
    const bool project = settings.editorconfig;
    return {.trimTrailing = project && config.trimTrailing ? *config.trimTrailing : settings.trimTrailing,
            .finalNewline = project && config.finalNewline ? *config.finalNewline : settings.finalNewline};
  }

  std::vector<TextEdit> saveEdits(std::string_view text, SaveOptions options, std::size_t base) {
    std::vector<TextEdit> edits;
    if (options.trimTrailing) {
      for (std::size_t line = 0; line <= text.size();) {
        auto end = text.find_first_of("\r\n", line);
        if (end == std::string_view::npos) end = text.size();
        auto start = end;
        while (start > line && (text[start - 1] == ' ' || text[start - 1] == '\t')) --start;
        if (start < end) edits.push_back({base + start, base + end, {}});
        line = end + 1;
      }
    }
    if (!options.finalNewline || text.empty()) return edits;
    const bool trimsEnd = !edits.empty() && edits.back().end == base + text.size();
    if (trimsEnd) {
      const auto start = edits.back().start - base;
      if (start > 0 && text[start - 1] != '\n' && text[start - 1] != '\r') edits.back().text = "\n";
    } else if (text.back() != '\n' && text.back() != '\r') {
      edits.push_back({base + text.size(), base + text.size(), "\n"});
    }
    return edits;
  }

  std::size_t mapOffset(const std::vector<TextEdit>& edits, std::size_t position) {
    std::ptrdiff_t shift = 0;
    for (const auto& edit : edits) {
      if (position <= edit.start) break;
      if (position <= edit.end) return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(edit.start) + shift);
      shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.end - edit.start);
    }
    return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(position) + shift);
  }

  bool applyEdits(desk::text::Document& document, const std::vector<TextEdit>& edits, Selection& view) {
    if (edits.empty()) return false;
    const Selection mapped{mapOffset(edits, view.anchor), mapOffset(edits, view.caret)};
    Selection scratch = view;
    const bool uniform = std::ranges::all_of(edits, [&](const auto& edit) { return edit.text == edits.front().text; });
    bool changed;
    if (uniform) {
      std::vector<Selection> ranges;
      ranges.reserve(edits.size());
      for (const auto& edit : edits) ranges.push_back({edit.start, edit.end});
      changed = document.replaceMany(ranges, edits.front().text, scratch);
    } else {
      // Different replacements in one undo step: rewrite the span from the first edit to the last.
      const auto first = edits.front().start, last = edits.back().end;
      std::string span;
      std::size_t cursor = first;
      const auto text = document.text();
      for (const auto& edit : edits) {
        span += text.read(cursor, edit.start - cursor);
        span += edit.text;
        cursor = edit.end;
      }
      span += text.read(cursor, last - cursor);
      changed = document.replace({first, last}, span, scratch);
    }
    if (changed) view = mapped;
    return changed;
  }

} // namespace editor
