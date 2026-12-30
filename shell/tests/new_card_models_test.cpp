#include "i18n/i18n.h"
#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/cards/countdown_card.h"
#include "shell/desktop/cards/month_card.h"
#include "shell/desktop/cards/phone_card.h"
#include "shell/desktop/cards/system_card_model.h"
#include "shell/desktop/cards/world_clock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "widgets/setting_date.h"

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

  void testNepaliMonth() {
    // 15 Poush 2083, a Wednesday; the month began on one too.
    const auto card = desktop_cards::nepaliMonthCard(at(2026, 12, 30, 4, 24), false);
    TEST_CHECK(card.month == "पुस" && card.year == "२०८३" && card.today == 15 && card.days == 30);
    TEST_CHECK(card.offset == 3 && card.weeks == 5 && card.restColumn == 6 && card.weekday == "बुधबार");
    TEST_CHECK(card.numbers.size() == 30 && card.numbers.back() == "३०" && card.other == "30 Dec");
    const auto latin = desktop_cards::nepaliMonthCard(at(2026, 12, 30, 4, 24), true);
    TEST_CHECK(latin.month == "Poush" && latin.year == "2083" && latin.numbers.empty() && latin.weekdays[6] == "S");
    // Past the end of the table it is a Gregorian month.
    TEST_CHECK(desktop_cards::nepaliMonthCard(at(2035, 1, 1, 4, 0), false).month == "January");
  }

  void testCountdown() {
    using namespace std::chrono;
    using desktop_cards::countdownCard;
    const sys_days today{2026y / December / 30};
    const auto settings = desktop_cards::countdownSettingsFrom(
        {{"name", std::string("Exam")}, {"date", std::string("2027-01-20")}}
    );
    const auto exam = countdownCard(settings, today);
    TEST_CHECK(exam.name == "Exam" && exam.count == "21" && exam.unit == "days left" && exam.weeks == "3 weeks");
    TEST_CHECK(exam.date == "Wed, 20 Jan 2027" && !exam.today && exam.notice.title.empty());
    TEST_CHECK(countdownCard(settings, sys_days{2027y / January / 19}).unit == "day left");
    const auto there = countdownCard(settings, sys_days{2027y / January / 20});
    TEST_CHECK(there.today && there.count == "Today" && there.unit.empty());
    TEST_CHECK(countdownCard(settings, sys_days{2027y / January / 25}).unit == "days ago");

    // A birthday comes round, and one of the 29th of February on the 28th.
    desktop_cards::CountdownSettings birthday{.name = {}, .date = 1999y / March / 14, .yearly = true};
    TEST_CHECK(desktop_cards::countdownDay(birthday, today) == sys_days{2027y / March / 14});
    TEST_CHECK(desktop_cards::countdownDay(birthday, sys_days{2027y / March / 14}) == sys_days{2027y / March / 14});
    birthday.date = 2000y / February / 29;
    TEST_CHECK(desktop_cards::countdownDay(birthday, today) == sys_days{2027y / February / 28});
    TEST_CHECK(desktop_cards::countdownDay(birthday, sys_days{2028y / January / 1}) == sys_days{2028y / February / 29});

    for (const char* bad : {"", "tomorrow", "2027-02-30", "2027-1-020", "2027-01-20x"}) {
      const auto none = desktop_cards::countdownSettingsFrom({{"date", std::string(bad)}});
      TEST_CHECK(!none.date.has_value() && !countdownCard(none, today).notice.title.empty());
    }
    TEST_CHECK(settings::settingDateText(2027y / January / 5) == "2027-01-05");
  }

  void testPhone() {
    desktop_cards::PhoneInput input{.name = "Pixel", .symbol = "device-mobile", .connection = "Wi-Fi", .connected = true};
    TEST_CHECK(!desktop_cards::phoneCard({}, WidgetSize::Small).notice.button.empty());
    TEST_CHECK(desktop_cards::phoneCard(input, WidgetSize::Small).state == "–");
    input.battery = 12;
    input.notifications = 2;
    const auto small = desktop_cards::phoneCard(input, WidgetSize::Small);
    TEST_CHECK(small.state == "12%" && small.low && small.line == "2 notifications");
    input.charging = true;
    TEST_CHECK(!desktop_cards::phoneCard(input, WidgetSize::Small).low);
    // While the screen is shared the card says how many, not what.
    input.shared = true;
    const auto shared = desktop_cards::phoneCard(input, WidgetSize::Medium);
    TEST_CHECK(shared.alerts.empty() && shared.quiet == "2 notifications" && shared.line == "Wi-Fi");
    input.alerts = {{.id = 7, .app = "Mail", .title = "Hello"}};
    TEST_CHECK(desktop_cards::phoneCard(input, WidgetSize::Medium).quiet.empty());
    input.connected = false;
    TEST_CHECK(desktop_cards::phoneCard(input, WidgetSize::Small).away);
  }

} // namespace

TEST_MAIN(new_card_models) {
  ::setenv("TZ", "Asia/Kathmandu", 1);
  ::tzset();
  i18n::Service::instance().init("en");
  testSystemCard();
  testWorldClock();
  testMonth();
  testNepaliMonth();
  testCountdown();
  testPhone();
  std::println("new_card_models_test: ok");
  return 0;
}
