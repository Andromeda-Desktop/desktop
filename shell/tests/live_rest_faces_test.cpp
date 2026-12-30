// The resting places: the next change of the weather, and the next event.

#include "shell/live_activity/live_rest_faces.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

namespace {

  std::vector<WeatherForecastHour> forecast(std::initializer_list<int> codes) {
    std::vector<WeatherForecastHour> out;
    for (const int code : codes) {
      out.push_back({.weatherCode = code});
    }
    return out;
  }

  using Clock = std::chrono::system_clock;
  const Clock::time_point kNow = Clock::time_point{std::chrono::days{20000}} + std::chrono::hours{9};

  CalendarEvent event(std::string title, int fromHours, int toHours, bool allDay = false) {
    CalendarEvent out;
    out.title = std::move(title);
    out.start = kNow + std::chrono::hours{fromHours};
    out.end = kNow + std::chrono::hours{toHours};
    out.allDay = allDay;
    return out;
  }

  std::string next(const std::vector<CalendarEvent>& events) {
    const CalendarEvent* found = live_rest::nextEvent(events, kNow);
    return found != nullptr ? found->title : "";
  }

} // namespace

TEST_MAIN(live_rest_faces) {
  using live_rest::nextChange;
  TEST_CHECK(nextChange(0, forecast({0, 1, 61, 0})) == 2U);
  TEST_CHECK(nextChange(61, forecast({61, 80, 95, 3})) == 3U);
  TEST_CHECK(!nextChange(0, forecast({0, 1, 2, 3, 45})).has_value());
  TEST_CHECK(!nextChange(0, {}).has_value());
  // Rain past the twelfth hour is not news yet.
  TEST_CHECK(!nextChange(0, forecast({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 61})).has_value());
  TEST_CHECK(nextChange(0, forecast({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 61})) == 12U);

  TEST_CHECK(next({}).empty());
  TEST_CHECK(next({event("past", -3, -1), event("later", 5, 6), event("soon", 1, 2)}) == "soon");
  TEST_CHECK(next({event("now", -1, 1), event("soon", 1, 2)}) == "now");
  TEST_CHECK(next({event("holiday", -9, 15, true), event("review", 2, 3)}) == "review");
  TEST_CHECK(next({event("review", 2, 3), event("holiday", -9, 15, true)}) == "review");
  TEST_CHECK(next({event("holiday", -9, 15, true), event("tomorrow", 25, 26)}) == "holiday");
  TEST_CHECK(next({event("tomorrow", 25, 26), event("holiday", -9, 15, true)}) == "holiday");
  TEST_CHECK(next({event("far", 24 * 8, 24 * 8 + 1)}).empty());
  auto declined = event("declined", 1, 2);
  declined.declined = true;
  TEST_CHECK(next({declined}).empty());
  return 0;
}
