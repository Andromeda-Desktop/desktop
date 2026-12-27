#pragma once

#include "document_model.h"
#include "spoken_text.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A page as text that flows to any width.
namespace viewer::flowing {

  enum class Kind : std::uint8_t {
    Text,
    Item,   // its bullet or number begins the text
    Note,   // from the foot of the page
    Figure, // a table, a picture or a page that shows as it is; its words, if any, are in the text
    Heading,
  };
  enum class Align : std::uint8_t { Left, Center, Right, Both };

  // Bytes of the text that look different.
  struct Span {
    std::size_t start = 0;
    std::size_t end = 0;
    bool bold = false;
    bool italic = false;
  };

  struct Block {
    Kind kind = Kind::Text;
    int level = 0; // of a heading: 1 stands out most, 4 is only heavier than the text
    Align align = Align::Left;
    std::size_t page = 0;
    RectF area; // points of the file
    std::string text;
    std::vector<spoken::Word> words;
    std::vector<Span> spans;
  };
  using Blocks = std::vector<Block>;

  // The `count` blocks of a FlowingReply; none when the bytes are not that.
  [[nodiscard]] std::optional<Blocks> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t page);

  // Puts the end of a sentence that turned the page behind its beginning. `next`: the blocks of the page after `one`.
  // False when there is none.
  bool join(Blocks& one, Blocks& next);

  // The sign that begins an item, with the space behind it, in bytes; 0 when there is none.
  [[nodiscard]] std::size_t signOf(const Block& block);

  // Whether its first letter runs from right to left.
  [[nodiscard]] bool rightToLeft(std::string_view text);

  // The words that an area of a page touches, as bytes of the text. With `what`: only that, where it is in them.
  [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>>
  touched(const Block& block, std::size_t page, const RectF& area, std::string_view what = {});

  // The word around a byte, or the byte itself between two words.
  [[nodiscard]] std::pair<std::size_t, std::size_t> wordAt(std::string_view text, std::size_t at);

  // Steps between letters: where a caret can stand.
  [[nodiscard]] std::vector<std::size_t> stops(std::string_view text, std::size_t from, std::size_t to);

} // namespace viewer::flowing
