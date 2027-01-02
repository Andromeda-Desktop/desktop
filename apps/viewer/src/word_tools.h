#pragma once

#include "core/input/key_chord.h"
#include "word_edit.h"

#include <cstdint>
#include <string>

// What can be done to the words in hand in a Word file. The calm bar, its menus and the tools of Office mode all take it
// from here, so that one thing has one name, one sign, one key and one result.
namespace viewer {

  enum class WordTool : std::uint8_t { Bold, Italic, Under, Struck, Above, Below, Larger, Smaller, Plain, Left, Center, Right, Justified, In, Out, Count };
  inline constexpr std::size_t kWordToolCount = static_cast<std::size_t>(WordTool::Count);

  struct WordToolInfo {
    const char* id; // for Find a tool
    const char* glyph;
    const char* name;
    KeyChord key;
  };
  [[nodiscard]] const WordToolInfo& infoOf(WordTool tool);
  [[nodiscard]] bool isOn(WordTool tool, const WordEdit::Looks& now);
  // What a press on it asks for, as WordEdit::look() takes it; empty for nothing.
  [[nodiscard]] std::string lookOf(WordTool tool, const WordEdit::Looks& now);

  // In points; the sizes that Word offers.
  inline constexpr std::array kWordSizes{8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72};
  inline constexpr float kLeastWordSize = 1.0F; // as Word takes them
  inline constexpr float kMostWordSize = 1638.0F;

} // namespace viewer
