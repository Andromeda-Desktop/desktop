#include "calendar/event_merge.h"

#include "util/string_utils.h"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

namespace calendar {

  namespace {
    int metadataRichness(const CalendarEvent& event) {
      return (event.colorHex.empty() ? 0 : 1) + (event.url.empty() ? 0 : 1) + (event.location.empty() ? 0 : 1);
    }

    // A representative is "better" when it shows more: more filled-in fields, then a longer title
    // (the copy that keeps the extra detail rather than the bare version).
    bool showsMore(const CalendarEvent& candidate, const CalendarEvent& current) {
      return std::tuple(metadataRichness(candidate), candidate.title.size())
          > std::tuple(metadataRichness(current), current.title.size());
    }

    bool sameSpan(const CalendarEvent& a, const CalendarEvent& b) {
      return a.allDay == b.allDay && a.start == b.start && a.end == b.end;
    }

  } // namespace

  std::vector<CalendarEvent> mergeCalendarEvents(
      const std::map<std::string, std::vector<CalendarEvent>>& eventsByAccount, bool dedupe
  ) {
    std::vector<CalendarEvent> merged;
    for (const auto& [accountId, events] : eventsByAccount) {
      merged.insert(merged.end(), events.begin(), events.end());
    }

    if (dedupe && merged.size() > 1) {
      std::vector<std::pair<std::string, CalendarEvent>> keyed;
      keyed.reserve(merged.size());
      for (auto& event : merged) {
        keyed.emplace_back(StringUtils::windowTitleSingleLine(event.title), std::move(event));
      }
      // The id is the last key so equally rich copies keep the same representative across refreshes.
      std::ranges::sort(keyed, [](const auto& a, const auto& b) {
        return std::tie(a.second.start, a.second.end, a.second.allDay, a.first, a.second.id)
            < std::tie(b.second.start, b.second.end, b.second.allDay, b.first, b.second.id);
      });

      std::vector<CalendarEvent> deduped;
      deduped.reserve(keyed.size());
      std::string lastKey;
      for (auto& [key, event] : keyed) {
        if (!deduped.empty() && key == lastKey && sameSpan(deduped.back(), event)) {
          const bool declined = deduped.back().declined && event.declined;
          if (showsMore(event, deduped.back())) {
            deduped.back() = std::move(event);
          }
          deduped.back().declined = declined;
          continue;
        }
        lastKey = key;
        deduped.push_back(std::move(event));
      }
      merged = std::move(deduped);
    }

    std::ranges::sort(merged, {}, &CalendarEvent::start);
    return merged;
  }

  std::vector<CalendarEvent> keepFailedCalendars(
      std::vector<CalendarEvent> synced, std::vector<CalendarEvent> known,
      const std::vector<std::string>& failedCalendars
  ) {
    std::ranges::copy_if(
        std::make_move_iterator(known.begin()), std::make_move_iterator(known.end()), std::back_inserter(synced),
        [&](const CalendarEvent& event) { return std::ranges::contains(failedCalendars, event.calendarId); }
    );
    return synced;
  }

} // namespace calendar
