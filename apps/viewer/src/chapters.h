#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace viewer {

  // An entry of a document's list of chapters. The list is in reading order; what is under an entry follows it, one step
  // deeper or more.
  struct Chapter {
    std::uint32_t id = 0; // the document's own for it, 0: not in it yet
    std::uint32_t depth = 0;
    std::optional<std::size_t> page;
    float down = -1.0F; // points from the top of the page, less than 0: it does not say
    std::string title;
    bool operator==(const Chapter&) const = default;
  };
  using Chapters = std::vector<Chapter>;

  namespace chapters {
    constexpr std::uint32_t kDeepest = 7; // made here; a file may have more

    // What the helper sends (`count` of them, for a document of `pages`), and what it takes.
    [[nodiscard]] std::optional<Chapters> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t pages);
    [[nodiscard]] std::vector<std::uint8_t> bytes(const Chapters& all);

    // The one behind `at` and all that is under it.
    [[nodiscard]] std::size_t end(const Chapters& all, std::size_t at);
    // The one that `at` is under.
    [[nodiscard]] std::optional<std::size_t> over(const Chapters& all, std::size_t at);
    // The last one that begins at this place or before it.
    [[nodiscard]] std::optional<std::size_t> at(const Chapters& all, std::size_t page, float down);

    // Each of these leaves the list as it is and says nothing when it cannot be done.
    [[nodiscard]] bool canMoveIn(const Chapters& all, std::size_t at);
    [[nodiscard]] bool canMoveOut(const Chapters& all, std::size_t at);
    bool moveIn(Chapters& all, std::size_t at);
    bool moveOut(Chapters& all, std::size_t at); // what follows under the same one goes under it, as in every outline
    // Takes it away; what was under it stays, one step higher.
    void remove(Chapters& all, std::size_t at);
    // Puts it where it stands in the reading order, beside the one before it. Its place in the list.
    std::size_t add(Chapters& all, Chapter one);

    // How deep something can go in before `gap` once `moving` and what is under it are gone from there: least and most.
    struct Depths {
      std::uint32_t least = 0;
      std::uint32_t most = 0;
    };
    [[nodiscard]] Depths depths(const Chapters& all, std::size_t moving, std::size_t gap);
    // Moves `from` with all that is under it before `gap`, that deep. Its new place; none when that is where it was.
    std::optional<std::size_t> move(Chapters& all, std::size_t from, std::size_t gap, std::uint32_t depth);
    // Past the one before or after it at the same depth.
    std::optional<std::size_t> step(Chapters& all, std::size_t at, bool up);
  } // namespace chapters

} // namespace viewer
