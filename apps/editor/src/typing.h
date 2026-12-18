#pragma once

#include "settings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace editor {

  enum class TypingKey : std::uint8_t { Text, Enter, Backspace };

  struct TypingRule {
    bool indentNewLines = true; // Enter keeps the line's indentation and indents after an opener
    bool closePairs = true;     // typing an opener adds its closer; the closer steps over; Backspace removes a pair
    IndentStyle style = IndentStyle::Spaces;
    int width = 4; // spaces per indent unit when style is Spaces
  };

  // The text around the selection: `before` runs from the start of the selection's line to the selection, `after` is
  // the text following it (at least its first character, when there is one).
  struct TypingContext {
    std::string_view before, selected, after;
  };

  // Replace the `eraseBefore` bytes before the selection, the selection and the `eraseAfter` bytes after it by `text`,
  // and select anchor..caret (byte offsets into `text`, counted from the start of what is replaced).
  struct TypingEdit {
    std::size_t eraseBefore = 0, eraseAfter = 0;
    std::string text;
    std::size_t anchor = 0, caret = 0;
  };

  // The edit a key makes in a code editor, or nullopt when the key keeps its plain effect. `typed` is the character of
  // a Text key (one printable ASCII character).
  [[nodiscard]] std::optional<TypingEdit> typingEdit(TypingKey key, std::string_view typed, const TypingContext& context,
                                                     const TypingRule& rule);

} // namespace editor
