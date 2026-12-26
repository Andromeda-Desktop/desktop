#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The arithmetic of the Time app, on Unix seconds: a day in a zone, waking
// hours, what is free. No drawing.
namespace time_rules {

  inline constexpr std::int64_t kMinute = 60;
  inline constexpr std::int64_t kHour = 3600;

  struct Span {
    std::int64_t from = 0;
    std::int64_t to = 0;

    [[nodiscard]] std::int64_t length() const noexcept { return to - from; }
    [[nodiscard]] bool holds(std::int64_t at) const noexcept { return at >= from && at < to; }
    bool operator==(const Span&) const = default;
  };

  // A place with someone in it.
  struct City {
    std::string zone;
    std::string name;
    std::string who;      // empty: nobody named
    int wakes = 7 * 60;   // minutes after midnight there
    int sleeps = 22 * 60; // before `wakes`: after midnight

    bool operator==(const City&) const = default;
  };

  // Seconds that `zone` is ahead of UTC then; 0 for an unknown zone. "" is this
  // computer's zone.
  [[nodiscard]] std::int64_t offsetAt(const std::string& zone, std::int64_t at);
  // The instant when clocks in `zone` show `local`. A time that a clock change
  // skips is the one after the gap.
  [[nodiscard]] std::int64_t instant(const std::string& zone, std::chrono::local_seconds local);
  [[nodiscard]] std::chrono::local_seconds localTime(const std::string& zone, std::int64_t at);
  [[nodiscard]] std::chrono::local_days dayOf(const std::string& zone, std::int64_t at);
  // Midnight to midnight there; 23 or 25 hours long when the clocks change.
  [[nodiscard]] Span dayIn(const std::string& zone, std::chrono::local_days day);
  // The zone of this computer by name, "UTC" when it has none.
  [[nodiscard]] std::string localZone();

  // When the city is awake inside `within`, in order.
  [[nodiscard]] std::vector<Span> awake(const City& city, Span within);
  [[nodiscard]] bool awakeAt(const City& city, std::int64_t at);
  // When all of them are.
  [[nodiscard]] std::vector<Span> together(std::span<const City> cities, Span within);
  // The hour to offer: the first one from `now` on in which everyone is awake,
  // else the first of the day, cut to a shorter overlap; nullopt when there is
  // none.
  [[nodiscard]] std::optional<Span> bestHour(std::span<const City> cities, Span day, std::int64_t now);

  // What `busy` leaves of `within`, in order. The spans of `busy` may overlap.
  [[nodiscard]] std::vector<Span> freeIn(std::span<const Span> busy, Span within);
  [[nodiscard]] std::int64_t total(std::span<const Span> spans) noexcept;

  // Side by side where events overlap: the row of each one and how many rows its
  // group takes.
  struct Row {
    std::size_t row = 0;
    std::size_t rows = 1;
    bool operator==(const Row&) const = default;
  };
  // `spans` are in order of their start.
  [[nodiscard]] std::vector<Row> rowsOf(std::span<const Span> spans);

  // A bar over the days that an event covers, in a week that starts at column 0. Bars that share a day are in lanes
  // under each other; `days` are in order of their first day, and may begin before the week and end after it.
  struct Days {
    int first = 0;
    int last = 0; // with it
    bool operator==(const Days&) const = default;
  };
  [[nodiscard]] std::vector<std::size_t> lanesOf(std::span<const Days> days);

  // The first day of the week that holds `day`; `firstWeekday` as struct tm has it, 0 is Sunday.
  [[nodiscard]] std::chrono::local_days weekStart(std::chrono::local_days day, int firstWeekday);
  // The ISO 8601 number of the week that begins then: that of its Thursday.
  [[nodiscard]] int weekNumber(std::chrono::local_days start);

  // How an event repeats, as a form offers it.
  enum class Repeat : std::uint8_t { Never, Day, Weekday, Week, Month, Year, Other };
  // `rule` is an RRULE, `day` the event's own: "every Thursday" is Week for an event on a Thursday.
  [[nodiscard]] Repeat repeatOf(const std::string& rule, std::chrono::local_days day);
  // Empty for Never and Other.
  [[nodiscard]] std::string ruleOf(Repeat repeat);

  // The mark of a ruler at `at`, for a clock in `zone`: which hour it stands on,
  // or none between two hours.
  [[nodiscard]] std::optional<int> hourAt(const std::string& zone, std::int64_t at);

  // The places that can be picked, from the system's time zone table;
  // "Asia/Kathmandu" is Kathmandu.
  struct Place {
    std::string zone;
    std::string name;
    std::string country; // its two letters
  };
  [[nodiscard]] std::vector<Place> places(std::string_view zoneTable);
  // Large cities whose zone is named after another one.
  [[nodiscard]] const std::vector<Place>& morePlaces();

} // namespace time_rules
