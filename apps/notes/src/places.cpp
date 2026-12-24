#include "places.h"

#include "files/tag_colors.h"
#include "i18n/i18n.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <unordered_set>

namespace notes {

  namespace {
    std::unordered_set<std::string_view> duePaths(const Catalogue& catalogue, std::chrono::year_month_day today) {
      std::unordered_set<std::string_view> due;
      for (const desk::notes::ListedNote& note : catalogue.listed) {
        if (std::ranges::any_of(catalogue.linesOf(note), [&](const desk::notes::ListedLine& line) {
              return dueToday(line, today);
            })) {
          due.insert(catalogue.rows[note.row].path.native());
        }
      }
      return due;
    }

    std::tm localTime(std::chrono::system_clock::time_point time) {
      const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
      std::tm parts{};
      localtime_r(&seconds, &parts);
      return parts;
    }

    std::chrono::year_month_day dateOf(const std::tm& parts) {
      return std::chrono::year(parts.tm_year + 1900) / std::chrono::month(static_cast<unsigned>(parts.tm_mon + 1))
          / std::chrono::day(static_cast<unsigned>(parts.tm_mday));
    }
  } // namespace

  std::chrono::year_month_day dayOf(std::chrono::system_clock::time_point time) { return dateOf(localTime(time)); }

  bool dueToday(const desk::notes::ListedLine& line, std::chrono::year_month_day today) {
    return !line.done && line.when && line.when->date <= today;
  }

  Counts countPlaces(const Catalogue& catalogue, std::chrono::year_month_day today) {
    Counts counts;
    counts.all = catalogue.rows.size();
    counts.notebooks.assign(catalogue.notebooks.size(), 0);
    for (const desk::notes::Row& row : catalogue.rows) {
      counts.keyPoints += row.keyPoints - row.keyPointsDone;
      counts.onDesktop += row.paper.empty() ? 0U : 1U;
      const auto notebook = std::ranges::find(catalogue.notebooks, row.notebook);
      if (notebook != catalogue.notebooks.end()) {
        ++counts.notebooks[static_cast<std::size_t>(notebook - catalogue.notebooks.begin())];
      }
    }
    counts.today = static_cast<std::size_t>(std::ranges::count_if(
        catalogue.lines, [&](const desk::notes::ListedLine& line) { return dueToday(line, today); }
    ));
    return counts;
  }

  std::vector<const desk::notes::Row*> notesIn(
      const Catalogue& catalogue, const Selection& selection, std::chrono::year_month_day today,
      const std::vector<desk::notes::Row>* found, std::string_view query
  ) {
    const auto due =
        selection.place == Place::Today ? duePaths(catalogue, today) : std::unordered_set<std::string_view>();
    const auto holds = [&](const desk::notes::Row& row) {
      switch (selection.place) {
      case Place::Today:
        return due.contains(row.path.native());
      case Place::KeyPoints:
        return row.keyPoints > row.keyPointsDone;
      case Place::OnDesktop:
        return !row.paper.empty();
      case Place::Notebook:
        return row.notebook == selection.notebook;
      case Place::All:
      case Place::Deleted:
        break;
      }
      return true;
    };
    const bool deleted = selection.place == Place::Deleted;
    const std::vector<desk::notes::Row>& rows = deleted ? catalogue.deleted : found != nullptr ? *found : catalogue.rows;
    std::vector<std::string> words;
    if (deleted) {
      const std::string folded = StringUtils::foldForSearch(query);
      for (std::size_t at = folded.find_first_not_of(' '); at != std::string::npos;) {
        const std::size_t end = std::min(folded.find(' ', at), folded.size());
        words.push_back(folded.substr(at, end - at));
        at = folded.find_first_not_of(' ', end);
      }
    }
    std::vector<const desk::notes::Row*> notes;
    notes.reserve(rows.size());
    for (const desk::notes::Row& row : rows) {
      if (!holds(row)) {
        continue;
      }
      if (!words.empty()) {
        const std::string text = StringUtils::foldForSearch(row.title + "\n" + row.preview);
        if (!std::ranges::all_of(words, [&](const std::string& word) { return text.contains(word); })) {
          continue;
        }
      }
      notes.push_back(&row);
    }
    return notes;
  }

  std::string timeLabel(
      std::chrono::system_clock::time_point time, std::chrono::system_clock::time_point now, const when::Clock& clock
  ) {
    const std::tm then = localTime(time);
    const std::tm current = localTime(now);
    const auto age = std::chrono::sys_days(dateOf(current)) - std::chrono::sys_days(dateOf(then));
    if (age == std::chrono::days(0)) {
      return when::timeText(std::chrono::hours(then.tm_hour) + std::chrono::minutes(then.tm_min), clock);
    }
    if (age == std::chrono::days(1)) {
      return i18n::tr("notes.time.yesterday");
    }
    if (age > std::chrono::days(1) && age < std::chrono::days(7)) {
      return formatStrftime("%a", then);
    }
    return formatStrftime(then.tm_year == current.tm_year ? "%-d %b" : "%-d %b %Y", then);
  }

  std::uint32_t notebookColour(std::string_view name) {
    std::uint32_t hash = 2166136261U;
    for (const char c : name) {
      hash = (hash ^ static_cast<unsigned char>(c)) * 16777619U;
    }
    return desk::kTagColors[hash % desk::kTagColors.size()];
  }

} // namespace notes
