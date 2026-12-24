#pragma once

#include "library.h"
#include "notes/note.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What Key Points and Today show: lines of the catalogue as one card per note.
namespace notes {

  // Open, Due and Done take key points; Today takes every line due today, a key point or not.
  enum class PointFilter : std::uint8_t { Open, Due, Done, Today };

  // The points point into the catalogue the cards were made from.
  struct Card {
    std::filesystem::path path;
    std::string title;
    std::string notebook;
    std::string noteId;
    bool editable = true;
    std::vector<const desk::notes::ListedLine*> points; // in the note's order
  };

  // Due and Today order the cards by their soonest point, the others by the note's last change. `found`: a search,
  // which leaves the cards of its notes.
  [[nodiscard]] std::vector<Card> keyCards(
      const Catalogue& catalogue, PointFilter filter, std::chrono::year_month_day today,
      const std::vector<desk::notes::Row>* found = nullptr
  );

  // `next` without cards or lines moving: those of `shown` stay where they are, with the state the catalogue has now,
  // even when the filter no longer takes them; what is new comes after.
  [[nodiscard]] std::vector<Card>
  keepPlaces(const std::vector<Card>& shown, std::vector<Card> next, const Catalogue& catalogue);

  // A line of a card: the words the page shows, and the highlighted ranges of them.
  struct ShownLine {
    std::string text;
    std::vector<desk::notes::Range> highlights;
  };
  [[nodiscard]] ShownLine shownLine(const desk::notes::ListedLine& point);

  struct CardPlace {
    std::size_t column = 0;
    float y = 0.0F;
    float height = 0.0F;
  };

  // Each card into the shortest column, the first of equals. A card is `head`, its lines of `line`, and `tail`.
  [[nodiscard]] std::vector<CardPlace>
  placeCards(std::span<const Card> cards, std::size_t columns, float head, float line, float tail, float gap);

} // namespace notes
