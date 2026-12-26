#pragma once

#include "editorconfig.h"
#include "settings.h"

#include <optional>
#include <string>
#include <string_view>

namespace editor {

  // The indentation the first 64 KB of a file uses, or nullopt when it has fewer than 4 indented lines or no clear step.
  // A tab-indented file gives {Tabs, 0}: width 0 means the file names no width.
  [[nodiscard]] std::optional<IndentRule> detectIndent(std::string_view head);

  struct ResolvedIndent {
    enum class Source : std::uint8_t { Document, EditorConfig, File, Language, Default };
    IndentStyle style = IndentStyle::Spaces;
    int width = 4;
    int tabWidth = 4; // columns one tab character displays as
    Source source = Source::Default;
    bool operator==(const ResolvedIndent&) const = default;
  };
  // One level: what Tab writes.
  [[nodiscard]] std::string indentText(const ResolvedIndent& indent);

  // Chain: the pick for this document > .editorconfig (when settings.editorconfig and it sets indent_style or
  // indent_size) > the file's own indentation (when settings.matchFile) > the language's rule > the settings default.
  // `source` is the first link that applies; the style and the width each come from the first link that gives one
  // (a width <= 0 means none), so a tab file takes its width from the language rule or the default.
  // tabWidth is the .editorconfig tab_width when that applies and the document has no pick, else the width.
  [[nodiscard]] ResolvedIndent resolveIndent(const EditorSettings& settings, std::string_view language,
                                             const std::optional<IndentRule>& documentPick,
                                             const EditorConfig& editorConfig,
                                             const std::optional<IndentRule>& detected);

} // namespace editor
