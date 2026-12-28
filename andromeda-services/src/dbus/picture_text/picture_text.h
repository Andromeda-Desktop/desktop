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
    bool read = false; // the text is final, also when it is empty
    bool operator==(const Line&) const = default;
  };

  // Pixels of the picture; right and bottom are outside.
  struct Box {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    bool operator==(const Box&) const = default;
  };

  // Lines in reading order as one text: columns of one row by a tab, blocks by an empty line, lines of a block by a
  // line break, or without `keepBreaks` by a space (a hyphen at a line's end joins the word).
  [[nodiscard]] std::string joined(std::span<const Line> lines, bool keepBreaks);
  // How many lines a reader sees: joined() puts the columns of one row on one line.
  [[nodiscard]] std::size_t rows(std::span<const Quad> lines);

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

  // The box of an outline before it is turned around its middle, `scale` times as large.
  struct Turned {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    float radians = 0.0F;
  };
  [[nodiscard]] Turned turned(const Quad& quad, float scale);

  // Whether the outline has a part in the box.
  [[nodiscard]] bool touches(const Quad& quad, const Box& box);
  // The outline along the text as far as its middle line runs through the box.
  [[nodiscard]] std::optional<Quad> cut(const Quad& quad, const Box& box);
  // The lines with a word whose middle is in the box, each cut to those words.
  [[nodiscard]] std::vector<Line> within(std::span<const Line> lines, const Box& box);
  // The block of the line under the point.
  [[nodiscard]] std::optional<std::uint32_t> blockAt(std::span<const Line> lines, Point point);

} // namespace picture_text
