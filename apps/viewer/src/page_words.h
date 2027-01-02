#pragma once

#include "annotations.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The words of a line or paragraph of a page while a person changes them: letters with their looks, the caret and the
// selection, and the way back. Where the letters stand the helper tells (andromeda-preview/helper/src/page_edit.rs).
namespace viewer {

  // Letters that look alike.
  struct WordPiece {
    std::string text;
    annot::Look look;
    bool under = false;
    bool operator==(const WordPiece&) const = default;
  };

  // Where a caret can stand: before a letter, its foot and head on the page, in points.
  struct CaretStop {
    std::size_t at = 0;
    annot::Point foot;
    annot::Point head;
  };

  enum class WordAlign : std::uint8_t { Left, Center, Right, Both };

  // What the helper made of the words, in points.
  struct WordPlaces {
    RectF box;
    RectF touched; // all that looks another way now
    bool standIn = false; // some letters are not in the file's own font
    std::vector<CaretStop> stops;
  };
  // Reads it from the front of `bytes`, which then begin behind it; nullopt when it is not whole.
  [[nodiscard]] std::optional<WordPlaces> readPlaces(std::span<const std::uint8_t>& bytes);

  // A block that was opened.
  struct WordBlock {
    WordPlaces places;
    WordAlign align = WordAlign::Left;
    std::vector<WordPiece> pieces;
    std::map<std::uint32_t, std::string> fonts; // of the file, by annot::Look::font
  };
  // The data of a BlockReply.
  [[nodiscard]] std::optional<WordBlock> readWords(std::span<const std::uint8_t> bytes);

  class PageWords {
  public:
    enum class Step : std::uint8_t { Letter, Word, Line, All };

    // The words with their looks, and where the caret is in them.
    struct State;

    PageWords() = default;
    PageWords(const std::vector<WordPiece>& pieces, WordAlign align);

    // The body for BlockWrite: `again` tells the alignment too.
    [[nodiscard]] std::vector<std::uint8_t> body() const;
    [[nodiscard]] std::vector<WordPiece> pieces() const;
    [[nodiscard]] std::string text() const { return text(0, m_letters.size()); }
    [[nodiscard]] std::string selectedText() const { return text(from(), to()); }
    [[nodiscard]] std::size_t size() const { return m_letters.size(); }
    [[nodiscard]] bool changed() const; // from what it was made of
    [[nodiscard]] State state() const;
    void restore(State state); // to words the page could take

    void setPlaces(WordPlaces places) { m_places = std::move(places); }
    [[nodiscard]] const WordPlaces& places() const { return m_places; }

    [[nodiscard]] std::size_t caret() const { return m_caret; }
    [[nodiscard]] std::size_t from() const { return m_caret < m_anchor ? m_caret : m_anchor; }
    [[nodiscard]] std::size_t to() const { return m_caret < m_anchor ? m_anchor : m_caret; }
    [[nodiscard]] bool selected() const { return m_caret != m_anchor; }

    void insert(const std::string& text);
    void erase(bool back, Step step); // the selection, or from the caret on
    void move(bool left, Step step, bool keep);
    void moveLine(bool up, bool keep);
    void moveTo(annot::Point at, bool keep); // the nearest place
    void selectWord();
    void selectLine();
    void selectAll();
    // An input method shows `text` at the caret until the next call; an empty one takes it away.
    void preview(const std::string& text);
    [[nodiscard]] bool previewing() const { return m_preview > 0; }

    // The look at the caret, or of the selection: what the next letter gets.
    [[nodiscard]] annot::Look look() const;
    [[nodiscard]] bool under() const;
    [[nodiscard]] WordAlign align() const { return m_state.align; }
    // `change` gets each look of the selection, or of everything without one.
    template <typename F>
    void restyle(F change) {
      keepState(false);
      const auto [a, z] = selected() ? std::pair{from(), to()} : std::pair{std::size_t{0}, m_letters.size()};
      for (std::size_t i = a; i < z; ++i) {
        annot::Look look = m_looks[m_letters[i].look];
        bool under = m_letters[i].under;
        change(look, under);
        m_letters[i].look = lookIndex(look);
        m_letters[i].under = under;
      }
      if (m_letters.empty()) {
        change(m_next, m_nextUnder);
      }
    }
    void setAlign(WordAlign align);

    bool undo();
    /// Takes empty lines off the end, and says whether there were any.
    bool trim();
    bool redo();
    [[nodiscard]] bool canUndo() const { return !m_undo.empty(); }
    [[nodiscard]] bool canRedo() const { return !m_redo.empty(); }

    // Where the caret stands, or would before letter `at`, and the lines of the selection.
    [[nodiscard]] std::optional<CaretStop> placeOf(std::size_t at) const;
    [[nodiscard]] std::optional<CaretStop> caretPlace() const;
    [[nodiscard]] std::vector<RectF> selection() const;

  private:
    struct Letter {
      char32_t c = 0;
      std::uint16_t look = 0;
      bool under = false;
      bool operator==(const Letter&) const = default;
    };

  public:
    struct State {
      std::vector<Letter> letters;
      std::size_t caret = 0;
      std::size_t anchor = 0;
      WordAlign align = WordAlign::Left;
    };

  private:
    [[nodiscard]] std::uint16_t lookIndex(const annot::Look& look);
    [[nodiscard]] std::string text(std::size_t a, std::size_t z) const;
    void keepState(bool typing); // the state now, to come back to
    void take(State&& state);
    void eraseRange(std::size_t a, std::size_t z);
    // In m_places.stops: the one at or before `at`.
    [[nodiscard]] std::size_t stopOf(std::size_t at) const;
    [[nodiscard]] std::size_t wordFrom(std::size_t at, bool left) const;
    // Along the lines and across them, in points.
    struct Axes {
      annot::Point along{.x = 1.0F, .y = 0.0F};
      annot::Point down{.x = 0.0F, .y = 1.0F};
    };
    [[nodiscard]] Axes axes() const;
    // The stops of each line, first and last.
    [[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> lines() const;

    std::vector<Letter> m_letters;
    std::vector<annot::Look> m_looks;
    annot::Look m_next; // for the first letter of a block that was emptied
    bool m_nextUnder = false;
    std::size_t m_caret = 0;
    std::size_t m_anchor = 0;
    std::size_t m_preview = 0; // letters before the caret that an input method shows
    std::optional<float> m_goal; // along the line, for a run of up and down
    WordPlaces m_places;
    State m_state; // only its alignment, and what the block was at first
    std::vector<State> m_undo;
    std::vector<State> m_redo;
    bool m_typing = false; // the last change was a typed letter: the next one goes with it
  };

} // namespace viewer
