#include "indentation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>

namespace editor {
  namespace {
    constexpr std::size_t kHeadBytes = 64 * 1024;
    constexpr int kMinIndentedLines = 4;
    constexpr std::array<int, 3> kSteps{2, 4, 8};

    bool blank(std::string_view line) { return line.find_first_not_of(" \t\r") == std::string_view::npos; }

    bool continuesBlockComment(std::string_view afterSpaces) {
      if (afterSpaces.empty() || afterSpaces.front() != '*') {
        return false;
      }
      return afterSpaces.size() == 1 || afterSpaces[1] == ' ' || afterSpaces[1] == '/' || afterSpaces[1] == '\r';
    }
  } // namespace

  std::optional<IndentRule> detectIndent(std::string_view head) {
    if (head.size() > kHeadBytes) {
      head = head.substr(0, kHeadBytes);
    }
    if (head.size() == kHeadBytes && head.back() != '\n') {
      const std::size_t cut = head.rfind('\n');
      head = cut == std::string_view::npos ? std::string_view{} : head.substr(0, cut + 1);
    }
    int tabLines = 0;
    int spaceLines = 0;
    std::map<int, int> steps;
    std::optional<int> previous; // depth of the previous space-indented or unindented line; nullopt after a tab line
    while (!head.empty()) {
      const std::size_t newline = head.find('\n');
      const std::string_view line = head.substr(0, newline);
      head = newline == std::string_view::npos ? std::string_view{} : head.substr(newline + 1);
      if (blank(line)) {
        continue;
      }
      if (line.front() == '\t') {
        ++tabLines;
        previous.reset();
        continue;
      }
      const std::size_t spaces = line.find_first_not_of(' ');
      if (spaces >= 1 && continuesBlockComment(line.substr(spaces))) {
        continue;
      }
      const int depth = static_cast<int>(spaces);
      if (depth >= 2) {
        ++spaceLines;
      }
      if (previous && depth > *previous) {
        ++steps[depth - *previous];
      }
      previous = depth;
    }
    if (tabLines + spaceLines < kMinIndentedLines) {
      return std::nullopt;
    }
    if (tabLines > spaceLines) {
      return IndentRule{IndentStyle::Tabs, 0};
    }
    int best = 0;
    int bestCount = 0;
    for (const int step : kSteps) {
      const auto it = steps.find(step);
      const int count = it == steps.end() ? 0 : it->second;
      if (count > bestCount) {
        best = step;
        bestCount = count;
      }
    }
    if (best == 0) {
      return std::nullopt;
    }
    return IndentRule{IndentStyle::Spaces, best};
  }

  std::string indentText(const ResolvedIndent& indent) {
    return indent.style == IndentStyle::Tabs ? std::string("\t")
                                             : std::string(static_cast<std::size_t>(std::max(indent.width, 1)), ' ');
  }

  ResolvedIndent resolveIndent(const EditorSettings& settings, std::string_view language,
                               const std::optional<IndentRule>& documentPick, const EditorConfig& editorConfig,
                               const std::optional<IndentRule>& detected) {
    struct Link {
      ResolvedIndent::Source source;
      std::optional<IndentStyle> style;
      std::optional<int> width;
    };
    std::array<Link, 5> chain{};
    std::size_t count = 0;
    auto add = [&](ResolvedIndent::Source source, std::optional<IndentStyle> style, std::optional<int> width) {
      if (width && *width <= 0) {
        width.reset();
      }
      if (style || width) {
        chain[count++] = {source, style, width};
      }
    };
    if (documentPick) {
      add(ResolvedIndent::Source::Document, documentPick->style, documentPick->width);
    }
    const bool useEditorConfig = settings.editorconfig && (editorConfig.style || editorConfig.indentSize);
    if (useEditorConfig) {
      add(ResolvedIndent::Source::EditorConfig, editorConfig.style, editorConfig.indentSize);
    }
    if (settings.matchFile && detected) {
      add(ResolvedIndent::Source::File, detected->style, detected->width);
    }
    const auto rule = settings.languages.find(std::string(language));
    if (rule != settings.languages.end()) {
      add(ResolvedIndent::Source::Language, rule->second.style, rule->second.width);
    }
    add(ResolvedIndent::Source::Default, settings.indentStyle, settings.indentWidth);

    ResolvedIndent out;
    out.source = chain[0].source;
    std::optional<IndentStyle> style;
    std::optional<int> width;
    for (std::size_t i = 0; i < count; ++i) {
      if (!style) {
        style = chain[i].style;
      }
      if (!width) {
        width = chain[i].width;
      }
    }
    out.style = style.value_or(settings.indentStyle);
    out.width = width.value_or(settings.indentWidth);
    const bool tabWidthApplies = settings.editorconfig && !documentPick && editorConfig.tabWidth;
    out.tabWidth = tabWidthApplies ? *editorConfig.tabWidth : out.width;
    return out;
  }

} // namespace editor
