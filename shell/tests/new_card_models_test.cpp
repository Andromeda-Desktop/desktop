#include "i18n/i18n.h"
#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/cards/month_card.h"
#include "shell/desktop/cards/system_card_model.h"
#include "shell/desktop/cards/world_clock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <print>

namespace {

  using desktop_widgets::WidgetSize;
  using namespace std::chrono_literals;

  std::chrono::system_clock::time_point at(int year, int month, int day, int hour, int minute) {
    using namespace std::chrono;
    return sys_days{std::chrono::year{year} / month / day} + hours{hour} + minutes{minute};
  }

  void testSystemCard() {
    desktop_cards::SystemInput input{
        .cpuPercent = 24.4, .cores = 8, .memoryPercent = 95.0, .memoryUsedMb = 6349, .memoryTotalMb = 16384
    };
    const auto small = desktop_cards::systemCard(input, WidgetSize::Small);
    // No disk was read yet.
    TEST_CHECK(small.meters.size() == 2 && small.history.empty() && small.down.empty());
    TEST_CHECK(small.meters[0].value == "24%" && !small.meters[0].high && small.meters[0].level == 0.24F);
    TEST_CHECK(small.meters[1].high && small.meters[1].detail == "6.2 of 16 GB");
    // A hair's breadth draws nothing anew.
    input.cpuPercent = 24.1;
    TEST_CHECK(desktop_cards::systemCard(input, WidgetSize::Small) == small);

    input.cpuPercent = std::nullopt;
    input.diskPercent = 50.0;
    input.history.assign(100, {.cpu = 0.5F, .memory = 0.25F});
    const auto large = desktop_cards::systemCard(input, WidgetSize::Large);
    TEST_CHECK(large.meters.size() == 3 && large.meters[0].level == 0.0F && large.meters[0].value != "0%");
    TEST_CHECK(large.history.size() == 60 && !large.down.empty() && !large.up.empty());

    for (const WidgetSize size : {WidgetSize::Medium, WidgetSize::Large}) {
      TEST_CHECK(!desktop_cards::paintSystem(large, size, 1.0F).empty());
    }
  }

  void testWorldClock() {
    // The test runs in Kathmandu: 10:09 there is 04:24 in London and yesterday evening in New York.
    const auto now = at(2026, 1, 15, 4, 24);
    const auto home = desktop_cards::worldClockFace("", now, true);
    TEST_CHECK(home.hour == 10 && home.minute == 9 && !home.night && home.time == "10:09");
    TEST_CHECK(home.name == "Thursday" && home.line == "15 January");
    const auto london = desktop_cards::worldClockFace("Europe/London", now, true);
    TEST_CHECK(london.name == "London" && london.hour == 4 && london.minute == 24 && london.night);
    TEST_CHECK(london.line == "Today, −5:45");
    const auto newYork = desktop_cards::worldClockFace("America/New_York", now, true);
    TEST_CHECK(newYork.name == "New York" && newYork.hour == 23 && newYork.line == "Wed, −10:45");
    const auto tokyo = desktop_cards::worldClockFace("Asia/Tokyo", now + 10h, true);
    TEST_CHECK(tokyo.line == "Today, +3:15");
    // An unknown zone shows the time here.
    TEST_CHECK(desktop_cards::worldClockFace("Nowhere/At_All", now, true) == home);
    TEST_CHECK(desktop_cards::zoneCity("America/Argentina/Buenos_Aires") == "Buenos Aires");
    const auto& zones = desktop_cards::zoneChoices();
    TEST_CHECK(std::ranges::contains(zones, "Asia/Kathmandu", &desktop_cards::ZoneChoice::zone));
    TEST_CHECK(std::ranges::is_sorted(zones, {}, &desktop_cards::ZoneChoice::label));
    TEST_CHECK(!desktop_cards::paintDials({home, london, newYork}, WidgetSize::Medium, 1.0F).empty());
  }

  void testMonth() {
    const auto january = desktop_cards::monthCard(at(2026, 1, 15, 4, 24), 0);
    // 1 January 2026 is a Thursday.
    TEST_CHECK(january.month == "January" && january.offset == 4 && january.days == 31 && january.today == 15);
    TEST_CHECK(january.weeks == 5 && january.weekdays[0] == "S" && january.weekdays[1] == "M");
    const auto monday = desktop_cards::monthCard(at(2026, 1, 15, 4, 24), 1);
    TEST_CHECK(monday.offset == 3 && monday.weekdays[0] == "M" && monday.weekdays[6] == "S");
    // Midnight is the user's: 18:15 UTC is the next day in Kathmandu.
    TEST_CHECK(desktop_cards::monthCard(at(2024, 2, 28, 18, 20), 0).today == 29);
    TEST_CHECK(desktop_cards::monthCard(at(2024, 2, 28, 18, 20), 0).days == 29);
    // 1 August 2026 is a Saturday: six weeks.
    TEST_CHECK(desktop_cards::monthCard(at(2026, 8, 10, 0, 0), 0).weeks == 6);
  }

} // namespace

TEST_MAIN(new_card_models) {
  ::setenv("TZ", "Asia/Kathmandu", 1);
  ::tzset();
  i18n::Service::instance().init("en");
  testSystemCard();
  testWorldClock();
  testMonth();
  std::println("new_card_models_test: ok");
  return 0;
}
