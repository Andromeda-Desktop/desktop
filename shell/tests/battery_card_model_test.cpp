#include "i18n/i18n_service.h"
#include "shell/desktop/cards/battery_card_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <limits>

namespace {

  using namespace std::chrono;
  using desktop_cards::batteryCard;
  using desktop_cards::BatteryCardData;
  using desktop_cards::BatteryComputer;
  using desktop_cards::batteryCurvePast;
  using desktop_cards::BatteryDevice;
  using desktop_cards::BatteryInput;
  using desktop_cards::kBatteryNowAt;
  using desktop_widgets::WidgetSize;
  using TimePoint = system_clock::time_point;

  void zone(const char* name) {
    setenv("TZ", name, 1);
    tzset();
  }

  TimePoint at(int year, int month, int day, int hour, int minute = 0) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_isdst = -1;
    return system_clock::from_time_t(std::mktime(&tm));
  }

  BatteryDevice device(const char* name, double percent, int order = 3) {
    return {.id = name, .name = name, .glyph = "bluetooth", .percent = percent, .order = order};
  }

  // A laptop at 82 % with 5 h 20 min left at 10:09.
  BatteryInput laptop() {
    BatteryInput input;
    input.computer = BatteryComputer{
        .percent = 82.0, .state = BatteryState::Discharging, .timeToEmpty = 5 * 3600 + 20 * 60, .lowThreshold = 15
    };
    input.now = at(2026, 12, 23, 10, 9);
    return input;
  }

  void timeLeft() {
    BatteryInput input = laptop();
    const BatteryCardData card = batteryCard(input, WidgetSize::Medium);
    TEST_CHECK(card.computer && card.notice.title.empty());
    TEST_CHECK(card.percent == "82%");
    TEST_CHECK(card.time == "5 h 20 min left");
    TEST_CHECK(card.until == "Until about 15:30");
    TEST_CHECK(!card.low && !card.charging);
    input.hour24 = false;
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).until == "Until about 3:30 PM");
    input.hour24 = true;
    input.computer->timeToEmpty = 30 * 3600;
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).until == "Until about Thu 16:10");
  }

  void chargingAndPluggedIn() {
    BatteryInput input = laptop();
    input.computer->state = BatteryState::Charging;
    input.computer->pluggedIn = true;
    input.computer->timeToFull = 3900;
    BatteryCardData card = batteryCard(input, WidgetSize::Small);
    TEST_CHECK(card.charging);
    TEST_CHECK(card.time == "1 h 5 min until full");
    TEST_CHECK(card.until == "Full about 11:10");
    input.computer->timeToFull = 0;
    card = batteryCard(input, WidgetSize::Small);
    TEST_CHECK(card.time == "Charging" && card.until.empty());
    input.computer->state = BatteryState::FullyCharged;
    TEST_CHECK(batteryCard(input, WidgetSize::Small).time == "Fully charged");
    input.computer->state = BatteryState::PendingCharge;
    TEST_CHECK(batteryCard(input, WidgetSize::Small).time == "Plugged in");
  }

  void lowIsAmber() {
    BatteryInput input = laptop();
    input.computer->percent = 14.0;
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).low);
    input.computer->state = BatteryState::Charging;
    input.computer->pluggedIn = true;
    TEST_CHECK(!batteryCard(input, WidgetSize::Medium).low);
    input.devices = {device("Mouse", 14.0)};
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).rows[0].low);
    input.devices[0].percent = 60.0;
    TEST_CHECK(!batteryCard(input, WidgetSize::Medium).rows[0].low);
  }

  void brokenReadings() {
    BatteryInput input = laptop();
    input.computer->timeToEmpty = 400 * 3600;
    BatteryCardData card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(card.time.empty() && card.until.empty() && !card.curve.ahead.has_value());
    input.computer->percent = std::numeric_limits<double>::quiet_NaN();
    card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(card.percent == "–" && !card.low && card.curve.past.empty());
    input.computer->percent = 250.0;
    TEST_CHECK(batteryCard(input, WidgetSize::Large).percent == "100%");
    input.devices = {device("Broken", std::numeric_limits<double>::infinity())};
    TEST_CHECK(batteryCard(input, WidgetSize::Large).rows.empty());
  }

  void devicesInOrder() {
    BatteryInput input = laptop();
    input.devices = {device("Mouse", 14.0, 2), device("Buds", 91.0, 1), device("Phone", 64.0, 0)};
    const BatteryCardData card = batteryCard(input, WidgetSize::Medium);
    TEST_CHECK(card.rows.size() == 3 && card.more.empty());
    TEST_CHECK(card.rows[0].name == "Phone" && card.rows[1].name == "Buds" && card.rows[2].name == "Mouse");
    // A device that went away is simply not there.
    input.devices.pop_back();
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).rows.size() == 2);
  }

  void moreThanFit() {
    BatteryInput input = laptop();
    input.devices = {
        device("A", 90.0), device("B", 40.0), device("C", 8.0), device("D", 55.0),
    };
    const BatteryCardData card = batteryCard(input, WidgetSize::Medium);
    TEST_CHECK(card.rows.size() == 2);
    TEST_CHECK(card.rows[0].name == "C" && card.rows[1].name == "B");
    TEST_CHECK(card.more == "2 more");
    TEST_CHECK(batteryCard(input, WidgetSize::Large).rows.size() == 2);

    input.computer.reset();
    TEST_CHECK(batteryCard(input, WidgetSize::Small).rows.size() == 4);
    TEST_CHECK(batteryCard(input, WidgetSize::Small).more.empty());
    TEST_CHECK(batteryCard(input, WidgetSize::Large).rows.size() == 4);
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).rows.size() == 2);
  }

  void noComputerBattery() {
    BatteryInput input;
    input.now = at(2026, 12, 23, 10, 9);
    BatteryCardData card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(!card.computer && card.notice.title == "No batteries");
    TEST_CHECK(card.notice.button.empty());
    input.devices = {device("Mouse", 64.0)};
    card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(card.notice.title.empty() && !card.computer);
    TEST_CHECK(card.rows.size() == 1 && card.hours.empty());
  }

  void curve() {
    BatteryInput input = laptop();
    input.now = at(2026, 12, 23, 12);
    const auto stamp = [](TimePoint time) {
      return static_cast<std::uint32_t>(duration_cast<std::chrono::seconds>(time.time_since_epoch()).count());
    };
    const std::vector<UPowerHistoryPoint> history = {
        {.time = stamp(at(2026, 12, 23, 11)), .value = 90.0, .state = BatteryState::Discharging},
        {.time = stamp(at(2026, 12, 23, 6)), .value = 100.0, .state = BatteryState::FullyCharged},
    };
    input.history = history;
    input.curveAt = input.now;
    BatteryCardData card = batteryCard(input, WidgetSize::Large);
    // Time passing alone does not move the curve: it waits for the next reading.
    input.now = at(2026, 12, 23, 12, 45);
    TEST_CHECK(batteryCard(input, WidgetSize::Large).curve == card.curve);
    TEST_CHECK(batteryCard(input, WidgetSize::Large).hours == card.hours);
    TEST_CHECK(card.hours.size() == 4);
    TEST_CHECK(card.hours[0] == "00" && card.hours[1] == "06" && card.hours[2] == "Now" && card.hours[3] == "18");
    // The history begins at 06:00, halfway through the past; nothing is drawn before it.
    TEST_CHECK(std::abs(card.curve.past.front().first - kBatteryNowAt / 2.0F) < 0.02F);
    TEST_CHECK(card.curve.past.front().second == 1.0F);
    TEST_CHECK(card.curve.past.back().first == kBatteryNowAt);
    TEST_CHECK(std::abs(card.curve.past.back().second - 0.82F) < 0.001F);
    // 5 h 20 min ahead empties it, inside the six hours shown.
    TEST_CHECK(card.curve.ahead.has_value() && card.curve.ahead->second == 0.0F);
    TEST_CHECK(card.curve.ahead->first > kBatteryNowAt && card.curve.ahead->first < 1.0F);
    input.computer->timeToEmpty = 12 * 3600;
    card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(card.curve.ahead->first == 1.0F && std::abs(card.curve.ahead->second - 0.41F) < 0.001F);
    input.history = {};
    TEST_CHECK(batteryCard(input, WidgetSize::Large).curve.past.empty());
    TEST_CHECK(batteryCard(input, WidgetSize::Medium).hours.empty());
  }

  void curveAroundMidnight() {
    BatteryInput input = laptop();
    input.now = at(2026, 12, 23, 1);
    input.curveAt = input.now;
    const BatteryCardData card = batteryCard(input, WidgetSize::Large);
    TEST_CHECK(card.hours[0] == "19" && card.hours[1] == "22" && card.hours[3] == "04");

    zone("Europe/Berlin");
    // The clocks went forward at 02:00: noon is eleven hours after midnight.
    TEST_CHECK(batteryCurvePast(at(2026, 3, 29, 12)) == std::chrono::hours{11});
    TEST_CHECK(batteryCurvePast(at(2026, 10, 25, 12)) == std::chrono::hours{13});
    zone("UTC");
  }

} // namespace

TEST_MAIN(battery_card_model) {
  zone("UTC");
  i18n::Service::instance().init("en");
  timeLeft();
  chargingAndPluggedIn();
  lowIsAmber();
  brokenReadings();
  devicesInOrder();
  moreThanFit();
  noComputerBattery();
  curve();
  curveAroundMidnight();
  return 0;
}
