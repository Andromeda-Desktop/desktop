#pragma once

#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace viewer {

  // The kinds of a HideFound reply.
  namespace find {
    inline constexpr std::uint32_t Phone = 1;
    inline constexpr std::uint32_t Mail = 2;
    inline constexpr std::uint32_t Account = 3;
    inline constexpr std::uint32_t Birth = 4;
    inline constexpr std::uint32_t Paper = 5; // citizenship, passport, tax
    inline constexpr std::uint32_t Name = 6;
    inline constexpr std::uint32_t Capitals = 7; // a name when the document says it more than once
    inline constexpr std::uint32_t Words = 256; // the first of the words asked for; the next ones count on
    inline constexpr std::uint32_t Spelled = 0x10000; // added to it: another spelling of them, as in the other script
    inline constexpr std::uint32_t Maybe = 0x20000;   // added to it: likely one, but it may be another name
  } // namespace find

  // What a document says that a person may want to hide, and which places of it go. Areas are points of the page as the
  // file has it.
  struct HidePlace {
    std::size_t page = 0;
    std::vector<RectF> areas; // one for each line
    std::string text;
    std::uint32_t kind = 0; // find::*; 0: words someone asked for, or a part of a page
    bool hidden = false;
    bool spelled = false; // the same words in another spelling
  };

  struct HideRow {
    enum class What : std::uint8_t { Words, Maybe, Kind, Parts };
    What what = What::Words;
    std::uint32_t kind = 0; // of a Kind row
    std::string words;      // of a Words row; of a Maybe row the ones it may be a spelling of
    bool asked = false;     // someone asked for these words; else the document announces them as a name
    bool all = false;       // new places go too
    std::vector<HidePlace> places;

    [[nodiscard]] std::size_t hidden() const;
    [[nodiscard]] std::string spelled() const; // the other spelling of its words; empty when there is none
  };

  // The finds of one HideFound reply; none when it is malformed.
  [[nodiscard]] std::vector<HidePlace> readFinds(std::size_t page, std::size_t count, std::span<const std::uint8_t> bytes);

  class HideList {
  public:
    static constexpr std::size_t kMostNames = 5;

    [[nodiscard]] const std::vector<HideRow>& rows() const noexcept { return m_rows; }
    // What the page says of the kinds the document reader knows. Names become rows of words that still have to be looked for:
    // true when there is a new one.
    bool addKinds(std::vector<HidePlace> finds);
    // Where `words` stand on a page, in other spellings too. What only may be one gets a row of its own below. A place that was hidden before it was looked for stays hidden.
    void addWords(std::string_view words, std::vector<HidePlace> finds);
    // Words to look for; `asked` ones come first in the list. The row they have.
    std::size_t ask(const std::string& words, bool asked, bool all);
    void hideWords(const std::string& words, std::size_t page, std::vector<RectF> areas); // one place of them
    void hidePart(std::size_t page, const RectF& area);
    void setAll(std::size_t row, bool hidden);
    void toggle(std::size_t row, std::size_t place); // a part that is shown again is gone from the list
    void drop(std::size_t row);
    // The document changed: the places are looked for again, and those that were hidden are hidden again.
    void again();

    // The place under a point of a page: the smallest one.
    struct At {
      std::size_t row = 0;
      std::size_t place = 0;
      bool operator==(const At&) const = default;
    };
    [[nodiscard]] std::optional<At> at(std::size_t page, float x, float y) const;
    // Of all that goes, without what lies in another one of them.
    struct Box {
      std::size_t page = 0;
      RectF area;
      bool words = true;
    };
    [[nodiscard]] std::vector<Box> boxes() const;

  private:
    void place(HideRow& row, HidePlace find);
    void dropWords(const std::string& words);
    std::vector<HideRow> m_rows;
    std::map<std::string, std::size_t> m_capitals; // how often
    std::vector<Box> m_before; // hidden one by one when the document changed
  };

  // For CopyHide.
  [[nodiscard]] std::vector<std::uint8_t> hideBody(const std::vector<HideList::Box>& boxes, std::uint32_t flags);
  // Words as they are looked for: in one line, without signs around them; empty when nothing is left.
  [[nodiscard]] std::string wordsToHide(std::string_view text);

} // namespace viewer
