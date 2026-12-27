#pragma once

#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What the pages say, for reading them aloud.
namespace viewer::spoken {

  // What stands between a text and the one before it.
  enum class After : std::uint8_t {
    Break, // a paragraph
    Cell,  // it is the next cell of a row
    Same,  // nothing: the sentence goes on in the next column
  };

  // A word, or its part on one line.
  struct Word {
    std::size_t start = 0; // bytes of the text it is in
    std::size_t end = 0;
    std::size_t page = 0;
    RectF area; // points of the file
  };

  struct Text {
    After after = After::Break;
    std::string text;
    std::vector<Word> words;
  };
  using Texts = std::vector<Text>;

  // Longer than any paragraph. The service takes no more than 100000 characters at once.
  constexpr std::size_t kLongest = 30000;

  // The answer of the helper to op::Flow: `count` texts of `page`. None when it is not one.
  [[nodiscard]] std::optional<Texts> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t page);

  // A tag of the language, by the letters and a few common words; empty when there are no letters.
  [[nodiscard]] std::string language(std::string_view text);

  // Whether a sentence that ends one page or column goes on in `next`.
  [[nodiscard]] bool goesOn(std::string_view one, std::string_view next);

  // Where the sentence begins that `at` is in.
  [[nodiscard]] std::size_t sentenceStart(std::string_view text, std::size_t at);

  // What is spoken in one go: some texts, one after the other.
  struct Piece {
    std::string text;
    std::vector<Word> words; // in the order of the text

    // `join`: the text goes on in the sentence before it, whatever it says itself.
    void add(const Text& more, bool join);
    // The words that stand between two places of the text.
    [[nodiscard]] std::span<const Word> between(std::size_t start, std::size_t end) const;
  };

  // The lines that words are on: the words of a line that stand side by side are one.
  struct Line {
    std::size_t page = 0;
    RectF area;
  };
  [[nodiscard]] std::vector<Line> lines(std::span<const Word> words);

  struct Place {
    std::size_t text = 0;
    std::size_t at = 0; // byte
  };
  // The word at a point of the page, or the one closest to it.
  [[nodiscard]] std::optional<Place> nearest(const Texts& texts, float x, float y);
  // The first word below `y`.
  [[nodiscard]] std::optional<Place> below(const Texts& texts, float y);

} // namespace viewer::spoken
