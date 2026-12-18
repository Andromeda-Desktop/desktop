#pragma once

#include "ui/text/document_input.h"
#include "ui/themes/theme_package.h"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace editor {
  // `fixedPitch`: the view's font keeps advances under bold and italic; a proportional view gets colours and strike only.
  // `scheme`: a built-in theme paints with its token colours; a package paints with its ANSI colours.
  [[nodiscard]] desk::text::DocumentInput::Markup syntax(std::string_view language, bool fixedPitch,
                                                         std::function<void()> ready,
                                                         desk::themes::ThemeSpec scheme = desk::themes::Theme::System);

  // One painted range: a vocabulary name ("keyword", "markup.heading") over bytes [start, end).
  struct Highlight {
    std::uint32_t start, end;
    std::string_view name;
  };
  // Every highlight of `text`, host and injected layers, outer before inner, in paint order; an error names a query
  // that does not compile. Synchronous: compiles the language's queries on first use.
  [[nodiscard]] std::expected<std::vector<Highlight>, std::string> highlights(std::string_view language,
                                                                             std::string_view text);
}
