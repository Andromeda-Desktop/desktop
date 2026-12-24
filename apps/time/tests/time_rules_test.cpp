#include "core/sys/sys.h"
#include "time_rules.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace {

  using namespace time_rules;
  using std::chrono::local_days;
  using std::chrono::year;

  int failures = 0;

  void check(bool ok, const char* what, const std::string& got = {}) {
    if (!ok) {
      std::printf("FAIL: %s %s\n", what, got.c_str());
      ++failures;
    }
  }

  std::string text(const std::vector<Span>& spans, const std::string& zone) {
    std::string out;
    for (const Span& span : spans) {
      out += std::format("{:%d %R}-{:%d %R} ", localTime(zone, span.from), localTime(zone, span.to));
    }
    return out;
  }

  const std::string kHome = "Asia/Kathmandu";

} // namespace

int main() {
  const Span day = dayIn(kHome, local_days{year{2026} / 12 / 24});
  const City london{.zone = "Europe/London", .name = "London", .who = {}};
  const City newYork{.zone = "America/New_York", .name = "New York", .who = {}};
  const City tokyo{.zone = "Asia/Tokyo", .name = "Tokyo", .who = {}};
  const City home{.zone = kHome, .name = "Kathmandu", .who = {}};

  check(day.length() == 24 * kHour, "a day");
  // Tokyo is 3:15 ahead of Kathmandu, London 5:45 behind, New York 10:45.
  check(text(awake(home, day), kHome) == "24 07:00-24 22:00 ", "home", text(awake(home, day), kHome));
  check(
      text(awake(london, day), kHome) == "24 00:00-24 03:45 24 12:45-25 00:00 ", "london",
      text(awake(london, day), kHome)
  );
  check(
      text(awake(newYork, day), kHome) == "24 00:00-24 08:45 24 17:45-25 00:00 ", "new york",
      text(awake(newYork, day), kHome)
  );
  check(text(awake(tokyo, day), kHome) == "24 03:45-24 18:45 ", "tokyo", text(awake(tokyo, day), kHome));

  const std::array all{home, london, newYork, tokyo};
  check(text(together(all, day), kHome) == "24 17:45-24 18:45 ", "together", text(together(all, day), kHome));
  const std::int64_t now = instant(kHome, local_days{year{2026} / 12 / 24} + std::chrono::minutes{14 * 60 + 20});
  check(bestHour(all, day, now) == Span{day.from + 63'900, day.from + 67'500}, "the hour");
  check(bestHour(all, day, day.to) == Span{day.from + 63'900, day.from + 67'500}, "the hour of a day that is over");
  const std::array two{home, london};
  check(bestHour(two, day, now)->from == now + 10 * kMinute, "the next quarter");
  City night = tokyo;
  night.wakes = 23 * 60;
  night.sleeps = 5 * 60;
  check(
      text(awake(night, day), "Asia/Tokyo") == "24 03:15-24 05:00 24 23:00-25 03:15 ", "a night shift",
      text(awake(night, day), "Asia/Tokyo")
  );
  check(
      awakeAt(night, instant("Asia/Tokyo", local_days{year{2026} / 12 / 24} + std::chrono::hours{2})), "awake at two"
  );
  const std::array none{home, night};
  check(
      text(together(none, day), kHome) == "24 19:45-24 22:00 ", "a late shift and home",
      text(together(none, day), kHome)
  );

  // Clock changes: a day of 23 hours, one of 25, and a time that is skipped.
  check(dayIn("Europe/London", local_days{year{2027} / 3 / 28}).length() == 23 * kHour, "spring");
  check(dayIn("Europe/London", local_days{year{2026} / 10 / 25}).length() == 25 * kHour, "autumn");
  const std::int64_t skipped = instant("Europe/London", local_days{year{2027} / 3 / 28} + std::chrono::minutes{90});
  check(std::format("{:%R}", localTime("Europe/London", skipped)) == "02:30", "a skipped time");
  check(
      awake(london, dayIn("Europe/London", local_days{year{2027} / 3 / 28})).front().length() == 15 * kHour,
      "awake in spring"
  );

  // Free time: overlaps, events that start before and end after.
  const std::array busy{Span{0, 10}, Span{20, 30}, Span{25, 40}, Span{90, 200}};
  check(freeIn(busy, {5, 100}) == std::vector<Span>{{10, 20}, {40, 90}}, "free");
  check(total(freeIn(busy, {5, 100})) == 60, "free in all");
  check(freeIn({}, {5, 100}) == std::vector<Span>{{5, 100}}, "all free");
  check(freeIn(busy, {92, 100}).empty(), "nothing free");

  const std::array lanes{Span{0, 10}, Span{5, 20}, Span{10, 15}, Span{20, 30}, Span{40, 50}};
  check(rowsOf(lanes) == std::vector<Row>{{0, 2}, {1, 2}, {0, 2}, {0, 1}, {0, 1}}, "rows");
  check(rowsOf({}).empty(), "no rows");

  check(hourAt("Europe/London", day.from + 45 * kMinute) == 19, "an hour mark");
  check(!hourAt("Europe/London", day.from).has_value(), "between two hours");
  check(offsetAt("Not/AZone", 0) == 0, "an unknown zone");

  const auto found = places(
      "# "
      "comment\nNP\t+2743+08519\tAsia/Kathmandu\nAR\t-3436-05827\tAmerica/"
      "Argentina/Buenos_Aires\tmost\nbroken\n"
  );
  check(
      found.size() == 2 && found[0].name == "Kathmandu" && found[1].name == "Buenos Aires" && found[1].country == "AR",
      "places"
  );
  for (const Place& place : morePlaces()) {
    check(sys::zoneAt(place.zone, 1'800'000'000).has_value(), place.name.c_str());
  }

  // This computer's own zone is the one of TZ.
  setenv("TZ", "Asia/Kathmandu", 1);
  tzset();
  check(offsetAt("", 0) != 0 && offsetAt("", 1'800'000'000) == 20'700, "the local zone");
  if (failures == 0) {
    std::puts("ok");
  }
  return failures == 0 ? 0 : 1;
}
