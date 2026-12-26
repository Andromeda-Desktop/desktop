#include "i18n/i18n.h"
#include "time_data.h"
#include "time_words.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace {

  using namespace time_rules;
  using namespace time_words;
  using std::chrono::local_days;
  using std::chrono::year;

  int failures = 0;

  void same(const std::string& got, const std::string& want) {
    if (got != want) {
      std::printf("FAIL: got \"%s\", want \"%s\"\n", got.c_str(), want.c_str());
      ++failures;
    }
  }

} // namespace

int main() {
  setenv("TZ", "Asia/Kathmandu", 1);
  tzset();
  i18n::Service::instance().addDomain("time", ANDROMEDA_TRANSLATIONS_DIR);
  i18n::Service::instance().init("en");

  same(length(45 * kMinute), "45 min");
  same(length(kHour), "1 h");
  same(length(90 * kMinute), "1 h 30 min");
  same(length(59 * kMinute + 40), "1 h");
  const local_days day{year{2026} / 12 / 24};
  same(dayTitle(day), "Thursday 24 December");
  same(
      shortDay(day, day) + shortDay(day + std::chrono::days{1}, day) + shortDay(day + std::chrono::days{5}, day),
      "TodayTomorrowTue"
  );
  same(shortDay(day + std::chrono::days{8}, day), "1 Jan");

  // When an alarm rings; bit 0 is Sunday.
  same(daysText(0, 0), "Once");
  same(daysText(0x7F, 0), "Every day");
  same(daysText(0x3F, 0), "Sunday to Friday");
  same(daysText(0x3E, 0), "Monday to Friday");
  same(daysText(0x43, 0), "Saturday to Monday");
  same(daysText(0x40, 0), "Every Saturday");
  same(daysText(0x41, 1), "Sat, Sun");
  same(daysText(0x2A, 0), "Mon, Wed, Fri");
  same(daysText(0x3D, 0), "Sun, Tue, Wed, Thu, Fri");

  // The hour under the ruler.
  const Span whole = dayIn({}, day);
  const std::array cities{
      City{.zone = {}, .name = "Kathmandu", .who = {}}, City{.zone = "Europe/London", .name = "London", .who = "Maya"},
      City{.zone = "America/New_York", .name = "New York", .who = "Sam and Lee"},
      City{.zone = "Asia/Tokyo", .name = "Tokyo", .who = "Kenji"}
  };
  const auto at = [&](int minutes) {
    return Span{whole.from + minutes * kMinute, whole.from + (minutes + 60) * kMinute};
  };
  const std::vector<TimeEvent> events{
      {.id = {},
       .title = "Focus",
       .calendar = {},
       .location = {},
       .url = {},
       .span = {whole.from + 1050 * kMinute, whole.from + 1110 * kMinute}}
  };
  same(hourStory(cities, whole, at(1065), events).title, "17:45 to 18:45 is the only hour when everyone is awake");
  same(hourStory(cities, whole, at(1065), events).note, "It overlaps Focus until 18:30.");
  same(hourStory(cities, whole, at(900), events).title, "15:00 to 16:00, but New York is asleep");
  same(hourStory(cities, whole, at(900), events).note, "You're free then. Everyone is awake from 17:45 to 18:45.");
  same(hourStory(cities, whole, at(1140), events).title, "19:00 to 20:00, but Tokyo is asleep");
  same(hourStory(cities, whole, at(600), events).title, "10:00 to 11:00, but London and New York are asleep");
  same(hourStory(std::span(cities).first(2), whole, at(900), {}).title, "Everyone is awake from 12:45 to 22:00");
  same(
      hourStory(std::span(cities).first(2), whole, at(180), {}).title, "03:00 to 04:00, but you and London are asleep"
  );
  same(hourStory(std::span(cities).first(1), whole, at(180), {}).title, "03:00 to 04:00 is outside your waking hours");

  // time.toml there and back.
  City home{.zone = {}, .name = "Kathmandu", .who = {}, .wakes = 390, .sleeps = 1410};
  const std::vector<City> list(cities.begin() + 1, cities.end());
  City readHome{.zone = {}, .name = "Kathmandu", .who = {}};
  std::vector<City> readList;
  TimeData::read(TimeData::write(home, list), readHome, readList);
  same(readHome == home && readList == list ? "same" : TimeData::write(readHome, readList), "same");
  TimeData::read(
      "[[city]]\nzone = \"America/New_York\"\nsleeps = "
      "\"25:00\"\n[[city]]\nzone = \"Mars/Base\"\n",
      readHome, readList
  );
  same(
      readList.size() == 1 ? readList[0].name + clock({}, whole.from + readList[0].sleeps * kMinute) : "?",
      "New York22:00"
  );
  // A file that is not TOML leaves the cities as they were.
  same(TimeData::read("not toml [", readHome, readList) == TimeData::Read::None ? "none" : "?", "none");
  same(std::to_string(readList.size()), "1");

  same(
      TimeData::guessSign("Work") + " " + TimeData::guessSign("Nepal holidays") + " " + TimeData::guessSign("Anything"),
      "briefcase flag calendar"
  );
  if (failures == 0) {
    std::puts("ok");
  }
  return failures == 0 ? 0 : 1;
}
