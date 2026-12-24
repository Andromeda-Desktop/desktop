#include "time_rules.h"

#include "core/sys/sys.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace time_rules {

  using std::chrono::days;
  using std::chrono::floor;
  using std::chrono::local_days;
  using std::chrono::local_seconds;
  using std::chrono::minutes;
  using std::chrono::seconds;

  std::int64_t offsetAt(const std::string& zone, std::int64_t at) {
    if (zone.empty()) {
      const std::time_t time = at;
      std::tm local{};
      return localtime_r(&time, &local) != nullptr ? local.tm_gmtoff : 0;
    }
    const auto info = sys::zoneAt(zone, at);
    return info.has_value() ? info->offsetSeconds : 0;
  }

  std::int64_t instant(const std::string& zone, local_seconds local) {
    const std::int64_t clock = local.time_since_epoch().count();
    // The offsets of the day before and the day after: they differ only around a
    // clock change.
    const std::int64_t before = clock - offsetAt(zone, clock - 24 * kHour);
    const std::int64_t after = clock - offsetAt(zone, clock + 24 * kHour);
    if (before + offsetAt(zone, before) == clock) {
      return before;
    }
    return after + offsetAt(zone, after) == clock ? after : before;
  }

  local_seconds localTime(const std::string& zone, std::int64_t at) {
    return local_seconds{seconds{at + offsetAt(zone, at)}};
  }

  local_days dayOf(const std::string& zone, std::int64_t at) { return floor<days>(localTime(zone, at)); }

  Span dayIn(const std::string& zone, local_days day) {
    return {.from = instant(zone, day), .to = instant(zone, day + days{1})};
  }

  std::string localZone() {
    try {
      return std::string(std::chrono::current_zone()->name());
    } catch (const std::runtime_error&) {
      return "UTC";
    }
  }

  std::vector<Span> awake(const City& city, Span within) {
    std::vector<Span> spans;
    if (within.length() <= 0 || city.wakes == city.sleeps) {
      return spans; // the same time twice: nothing says which half is the day
    }
    const int sleeps = city.sleeps > city.wakes ? city.sleeps : city.sleeps + 24 * 60;
    for (local_days day = dayOf(city.zone, within.from) - days{1}; day <= dayOf(city.zone, within.to); day += days{1}) {
      const Span one{
          .from = std::max(within.from, instant(city.zone, day + minutes{city.wakes})),
          .to = std::min(within.to, instant(city.zone, day + minutes{sleeps}))
      };
      if (one.length() > 0) {
        spans.push_back(one);
      }
    }
    return spans;
  }

  bool awakeAt(const City& city, std::int64_t at) { return !awake(city, {.from = at, .to = at + 1}).empty(); }

  std::vector<Span> together(std::span<const City> cities, Span within) {
    std::vector<Span> all;
    if (cities.empty() || within.length() <= 0) {
      return all;
    }
    all.push_back(within);
    for (const City& city : cities) {
      const std::vector<Span> theirs = awake(city, within);
      std::vector<Span> both;
      for (const Span& a : all) {
        for (const Span& b : theirs) {
          const Span cut{.from = std::max(a.from, b.from), .to = std::min(a.to, b.to)};
          if (cut.length() > 0) {
            both.push_back(cut);
          }
        }
      }
      all = std::move(both);
    }
    return all;
  }

  std::optional<Span> bestHour(std::span<const City> cities, Span day, std::int64_t now) {
    const std::vector<Span> spans = together(cities, day);
    if (spans.empty()) {
      return std::nullopt;
    }
    const auto hourFrom = [](const Span& span, std::int64_t from) {
      return Span{.from = from, .to = std::min(span.to, from + kHour)};
    };
    for (const Span& span : spans) {
      // A quarter of an hour is the step of the ruler; less than half an hour
      // left is not worth offering.
      const std::int64_t from =
          now <= span.from ? span.from : (now + 15 * kMinute - 1) / (15 * kMinute) * (15 * kMinute);
      if (span.to - from >= std::min<std::int64_t>(kHour / 2, span.length())) {
        return hourFrom(span, from);
      }
    }
    return hourFrom(spans.front(), spans.front().from);
  }

  std::vector<Span> freeIn(std::span<const Span> busy, Span within) {
    std::vector<Span> sorted(busy.begin(), busy.end());
    std::ranges::sort(sorted, {}, &Span::from);
    std::vector<Span> free;
    std::int64_t at = within.from;
    for (const Span& span : sorted) {
      if (span.from > at && at < within.to) {
        free.push_back({.from = at, .to = std::min(span.from, within.to)});
      }
      at = std::max(at, span.to);
    }
    if (at < within.to) {
      free.push_back({.from = at, .to = within.to});
    }
    return free;
  }

  std::int64_t total(std::span<const Span> spans) noexcept {
    std::int64_t sum = 0;
    for (const Span& span : spans) {
      sum += span.length();
    }
    return sum;
  }

  std::vector<Row> rowsOf(std::span<const Span> spans) {
    std::vector<Row> rows(spans.size());
    std::vector<std::int64_t> ends; // of each row in the group that is open
    std::size_t groupFrom = 0;
    const auto close = [&](std::size_t to) {
      for (std::size_t i = groupFrom; i < to; ++i) {
        rows[i].rows = std::max<std::size_t>(ends.size(), 1);
      }
      groupFrom = to;
      ends.clear();
    };
    for (std::size_t i = 0; i < spans.size(); ++i) {
      if (!ends.empty() && std::ranges::all_of(ends, [&](std::int64_t end) { return end <= spans[i].from; })) {
        close(i);
      }
      const auto room = std::ranges::find_if(ends, [&](std::int64_t end) { return end <= spans[i].from; });
      rows[i].row = static_cast<std::size_t>(room - ends.begin());
      if (room == ends.end()) {
        ends.push_back(spans[i].to);
      } else {
        *room = spans[i].to;
      }
    }
    close(spans.size());
    return rows;
  }

  std::vector<std::size_t> lanesOf(std::span<const Days> days) {
    std::vector<std::size_t> lanes;
    lanes.reserve(days.size());
    std::vector<int> ends; // the last day of each lane
    for (const Days& bar : days) {
      const auto room = std::ranges::find_if(ends, [&](int end) { return end < bar.first; });
      lanes.push_back(static_cast<std::size_t>(room - ends.begin()));
      if (room == ends.end()) {
        ends.push_back(bar.last);
      } else {
        *room = bar.last;
      }
    }
    return lanes;
  }

  local_days weekStart(local_days day, int firstWeekday) {
    return day - days{(static_cast<int>(std::chrono::weekday{day}.c_encoding()) - firstWeekday + 7) % 7};
  }

  int weekNumber(local_days start) {
    local_days thursday = start;
    while (std::chrono::weekday{thursday} != std::chrono::Thursday) {
      thursday += days{1};
    }
    const std::chrono::year_month_day date{thursday};
    return static_cast<int>((thursday - local_days{date.year() / std::chrono::January / 1}).count() / 7) + 1;
  }

  Repeat repeatOf(const std::string& rule, local_days day) {
    if (rule.empty()) {
      return Repeat::Never;
    }
    constexpr std::array<std::string_view, 7> kDays{"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
    const std::chrono::year_month_day date{day};
    std::string every;
    std::string on;
    std::string inMonth;
    for (const auto part : std::views::split(rule, ';')) {
      const std::string_view text(part.begin(), part.end());
      if (text.starts_with("FREQ=")) {
        every = text.substr(5);
      } else if (text.starts_with("BYDAY=")) {
        on = text.substr(6);
      } else if (text.starts_with("BYMONTHDAY=")) {
        inMonth = text.substr(11);
      } else if (!text.empty() && text != "INTERVAL=1" && !text.starts_with("WKST=")) {
        return Repeat::Other;
      }
    }
    const bool ownDay = inMonth.empty() || inMonth == std::to_string(static_cast<unsigned>(date.day()));
    if (every == "WEEKLY" && on == "MO,TU,WE,TH,FR") {
      return Repeat::Weekday;
    }
    if (every == "WEEKLY" && inMonth.empty() && (on.empty() || on == kDays[std::chrono::weekday{day}.c_encoding()])) {
      return Repeat::Week;
    }
    if (!on.empty() || !ownDay) {
      return Repeat::Other;
    }
    return every == "DAILY" && inMonth.empty() ? Repeat::Day
        : every == "MONTHLY"                   ? Repeat::Month
        : every == "YEARLY" && inMonth.empty() ? Repeat::Year
                                               : Repeat::Other;
  }

  std::string ruleOf(Repeat repeat) {
    switch (repeat) {
    case Repeat::Day:
      return "FREQ=DAILY";
    case Repeat::Weekday:
      return "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR";
    case Repeat::Week:
      return "FREQ=WEEKLY";
    case Repeat::Month:
      return "FREQ=MONTHLY";
    case Repeat::Year:
      return "FREQ=YEARLY";
    case Repeat::Never:
    case Repeat::Other:
      break;
    }
    return {};
  }

  std::optional<int> hourAt(const std::string& zone, std::int64_t at) {
    const local_seconds local = localTime(zone, at);
    const seconds inDay = local - floor<days>(local);
    return inDay.count() % kHour == 0 ? std::optional<int>(static_cast<int>(inDay.count() / kHour)) : std::nullopt;
  }

  std::vector<Place> places(std::string_view zoneTable) {
    std::vector<Place> found;
    for (const auto line : std::views::split(zoneTable, '\n')) {
      const std::string_view text(line.begin(), line.end());
      if (text.empty() || text.front() == '#') {
        continue;
      }
      // Country code, coordinates, zone, comment, with tabs between.
      std::vector<std::string_view> fields;
      for (const auto field : std::views::split(text, '\t')) {
        fields.emplace_back(field.begin(), field.end());
      }
      if (fields.size() < 3) {
        continue;
      }
      const std::string zone(fields[2]);
      std::string name = zone.substr(zone.rfind('/') + 1);
      std::ranges::replace(name, '_', ' ');
      found.push_back({.zone = zone, .name = std::move(name), .country = std::string(fields[0].substr(0, 2))});
    }
    return found;
  }

  const std::vector<Place>& morePlaces() {
    static const std::vector<Place> kPlaces{
        {"Asia/Kolkata", "Bengaluru", "IN"},
        {"Asia/Kolkata", "Chennai", "IN"},
        {"Asia/Kolkata", "Delhi", "IN"},
        {"Asia/Kolkata", "Hyderabad", "IN"},
        {"Asia/Kolkata", "Mumbai", "IN"},
        {"Asia/Kathmandu", "Pokhara", "NP"},
        {"Asia/Kathmandu", "Janakpur", "NP"},
        {"Asia/Shanghai", "Beijing", "CN"},
        {"Asia/Shanghai", "Shenzhen", "CN"},
        {"Asia/Tokyo", "Osaka", "JP"},
        {"Asia/Dubai", "Abu Dhabi", "AE"},
        {"Asia/Riyadh", "Jeddah", "SA"},
        {"Asia/Ho_Chi_Minh", "Hanoi", "VN"},
        {"Asia/Karachi", "Islamabad", "PK"},
        {"Asia/Karachi", "Lahore", "PK"},
        {"Australia/Sydney", "Canberra", "AU"},
        {"America/New_York", "Atlanta", "US"},
        {"America/New_York", "Boston", "US"},
        {"America/New_York", "Miami", "US"},
        {"America/New_York", "Washington", "US"},
        {"America/Chicago", "Austin", "US"},
        {"America/Chicago", "Dallas", "US"},
        {"America/Chicago", "Houston", "US"},
        {"America/Los_Angeles", "Las Vegas", "US"},
        {"America/Los_Angeles", "San Diego", "US"},
        {"America/Los_Angeles", "San Francisco", "US"},
        {"America/Los_Angeles", "Seattle", "US"},
        {"America/Toronto", "Montreal", "CA"},
        {"America/Toronto", "Ottawa", "CA"},
        {"America/Sao_Paulo", "Rio de Janeiro", "BR"},
        {"Europe/London", "Edinburgh", "GB"},
        {"Europe/London", "Manchester", "GB"},
        {"Europe/Berlin", "Frankfurt", "DE"},
        {"Europe/Berlin", "Hamburg", "DE"},
        {"Europe/Berlin", "Munich", "DE"},
        {"Europe/Madrid", "Barcelona", "ES"},
        {"Europe/Rome", "Milan", "IT"},
        {"Europe/Zurich", "Geneva", "CH"},
        {"Africa/Johannesburg", "Cape Town", "ZA"},
        {"Africa/Casablanca", "Marrakesh", "MA"},
    };
    return kPlaces;
  }

} // namespace time_rules
