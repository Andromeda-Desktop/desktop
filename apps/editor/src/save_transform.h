#pragma once

#include "editorconfig.h"
#include "settings.h"
#include "ui/text/document.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace editor {

  struct SaveOptions {
    bool trimTrailing = false;
    bool finalNewline = false;
  };

  // The file's .editorconfig (when the setting allows it) decides each transform it names; the settings decide the rest.
  [[nodiscard]] SaveOptions saveOptions(const EditorSettings& settings, const EditorConfig& config);

  // Replace the bytes [start, end) with `text`.
  struct TextEdit {
    std::size_t start = 0, end = 0;
    std::string text;
    bool operator==(const TextEdit&) const = default;
  };

  // The edits (ascending, not overlapping) that turn the buffer into the text saved for it. The buffer holds "\n"
  // line ends whatever the file's ending is. `text` is the buffer from byte `base`; trimming needs the whole buffer
  // (base 0), the final newline only its last byte.
  //  - trimTrailing: spaces and tabs before each line end and before the end of the text go.
  //  - finalNewline: text that is not empty (after trimming) and does not end in "\n" gets one.
  [[nodiscard]] std::vector<TextEdit> saveEdits(std::string_view text, SaveOptions options, std::size_t base = 0);

  // The offset `position` has after `edits`; a position inside a replaced range lands at its start.
  [[nodiscard]] std::size_t mapOffset(const std::vector<TextEdit>& edits, std::size_t position);

  // Applies `edits` to `document` as one undo step. `view` goes in as the selection undo restores and comes out
  // mapped through the edits.
  bool applyEdits(desk::text::Document& document, const std::vector<TextEdit>& edits, desk::text::Selection& view);

} // namespace editor
