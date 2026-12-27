#pragma once

#include "document_model.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace viewer {

  // Where two versions of a document differ, as the helper tells it (andromeda-preview/helper/src/compare.rs). A place
  // is in points of the file's page; one without a width is where nothing stands.
  struct ComparePlace {
    std::size_t page = 0;
    RectF area;
  };

  struct Difference {
    enum class Kind : std::uint8_t { Words, Moved, Look };
    Kind kind = Kind::Words;
    std::array<std::vector<ComparePlace>, 2> places; // of the older version, and of the newer
    std::array<std::string, 2> said;
  };

  class CompareList {
  public:
    // The words: `changes`, `lines` and `pairs` as the reply counts them. Nothing for bytes that do not add up.
    static std::optional<CompareList> read(std::uint32_t changes, std::uint32_t lines, std::uint32_t pairs, std::span<const std::uint8_t> bytes);
    // What looks different on a pair of pages, put where it stands among the rest. Returns how many came before `current`
    // now, so that the one in hand stays in hand.
    std::size_t addLooks(std::size_t pair, std::uint32_t count, std::span<const std::uint8_t> bytes, std::size_t current);

    [[nodiscard]] const std::vector<Difference>& all() const { return m_all; }
    [[nodiscard]] std::size_t pairs() const { return m_pairs.size(); }
    // Whether a difference stands on this pair of pages or one before it.
    [[nodiscard]] bool upTo(const Difference& d, std::size_t pair) const;
    // The place in the other version for one in this: `side` 0 is the older.
    [[nodiscard]] std::pair<std::size_t, float> across(std::size_t side, std::size_t page, float y) const;

  private:
    struct Spot {
      std::size_t page = 0;
      float y = 0.0F;
      [[nodiscard]] bool operator<=(const Spot& o) const { return page < o.page || (page == o.page && y <= o.y); }
    };
    // Where a difference stands, to put them in order.
    [[nodiscard]] Spot spot(const Difference& d) const;

    std::vector<Difference> m_all;
    std::vector<std::array<Spot, 2>> m_lines; // both rising
    std::vector<std::array<std::optional<std::size_t>, 2>> m_pairs;
  };

} // namespace viewer
