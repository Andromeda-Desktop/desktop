#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The text of a picture as org.andromeda.PictureText1 reports it, put together and selected. No I/O.
namespace picture_text {

  struct Point {
    float x = 0.0F;
    float y = 0.0F;
    bool operator==(const Point&) const = default;
  };
  // Four corners clockwise from the start of the text: top left, top right, bottom right, bottom left.
  using Quad = std::array<Point, 4>;

  struct Word {
    std::uint32_t start = 0; // bytes of the line's text
    std::uint32_t end = 0;
    Quad quad{};
    bool operator==(const Word&) const = default;
  };

  struct Line {
    std::uint32_t number = 0; // the service's, in reading order
    std::uint32_t block = 0;
    Quad quad{};
    std::string text; // empty: not read yet, or nothing readable there
    std::vector<Word> words;
    double confidence = 0.0;
    bool operator==(const Line&) const = default;
  };

  // Lines in reading order as one text: columns of one row by a tab, blocks by an empty line, lines of a block by a
  // line break, or without `keepBreaks` by a space (a hyphen at a line's end joins the word).
  [[nodiscard]] std::string joined(std::span<const Line> lines, bool keepBreaks);

  // A word of `lines`, by index.
  struct Position {
    std::size_t line = 0;
    std::size_t word = 0;
    auto operator<=>(const Position&) const = default;
  };
  // The words from `first` to `last`, both included, in reading order.
  struct Range {
    Position first;
    Position last;
    bool operator==(const Range&) const = default;
  };
  enum class Unit : std::uint8_t { Word, Line };

  [[nodiscard]] std::optional<Position> wordAt(std::span<const Line> lines, Point point);
  // The word under the point, else the closest one; empty without any word.
  [[nodiscard]] std::optional<Position> wordNear(std::span<const Line> lines, Point point);
  // From one word to another, in either order; Unit::Line takes both lines whole.
  [[nodiscard]] Range between(std::span<const Line> lines, Position anchor, Position focus, Unit unit);
  [[nodiscard]] std::optional<Range> everything(std::span<const Line> lines);
  // One outline for each line the range touches.
  [[nodiscard]] std::vector<Quad> outlines(std::span<const Line> lines, const Range& range);
  [[nodiscard]] std::string textOf(std::span<const Line> lines, const Range& range, bool keepBreaks);

} // namespace picture_text
