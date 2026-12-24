#pragma once

#include "library.h"
#include "page_time.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

// The places of the sidebar and what each lists.
namespace notes {

  enum class Place : std::uint8_t { Today, KeyPoints, OnDesktop, All, Notebook, Deleted };

  struct Selection {
    Place place = Place::All;
    std::string notebook; // with Place::Notebook
    bool operator==(const Selection&) const = default;
  };

  struct Counts {
    std::size_t today = 0;     // the lines Today lists
    std::size_t keyPoints = 0; // open key points
    std::size_t onDesktop = 0;
    std::size_t all = 0;
    std::vector<std::size_t> notebooks; // as Catalogue::notebooks
    bool operator==(const Counts&) const = default;
  };

  [[nodiscard]] std::chrono::year_month_day dayOf(std::chrono::system_clock::time_point time);

  // What Today lists and counts: an open line with a day of today or earlier, a key point or not.
  [[nodiscard]] bool dueToday(const desk::notes::ListedLine& line, std::chrono::year_month_day today);

  [[nodiscard]] Counts countPlaces(const Catalogue& catalogue, std::chrono::year_month_day today);

  // `found` keeps its order; search skips Recently Deleted, so there `query` filters titles and previews.
  [[nodiscard]] std::vector<const desk::notes::Row*> notesIn(
      const Catalogue& catalogue, const Selection& selection, std::chrono::year_month_day today,
      const std::vector<desk::notes::Row>* found = nullptr, std::string_view query = {}
  );

  // "10:02" (or "10:02 AM"), "Yesterday", "Mon", "12 Dec" or "12 Dec 2025".
  [[nodiscard]] std::string timeLabel(
      std::chrono::system_clock::time_point time, std::chrono::system_clock::time_point now, const when::Clock& clock
  );

  // The dot of a notebook, 0xRRGGBB: the same name always has the same colour.
  [[nodiscard]] std::uint32_t notebookColour(std::string_view name);

} // namespace notes
