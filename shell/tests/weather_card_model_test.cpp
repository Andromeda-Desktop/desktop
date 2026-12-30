#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "shell/desktop/cards/card_paint.h"
#include "shell/desktop/cards/weather_card_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/contrast.h"

#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace {

  using namespace std::chrono;
  using desktop_cards::SkyKind;
  using desktop_cards::WeatherCardData;
  using desktop_cards::WeatherIcon;
  using desktop_cards::WeatherInput;
  using desktop_cards::WeatherState;
  using desktop_widgets::WidgetSize;

  constexpr std::int32_t kOffset = 5 * 3600 + 45 * 60;
  constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

  // The UTC instant of a wall clock reading at the forecast's place.
  system_clock::time_point at(int day, int hour, int minute) {
    return sys_days{year{2026} / December / day} + hours{hour} + minutes{minute} - seconds{kOffset};
  }

  std::string iso(int day, int hour) { return std::format("2026-12-{:02}T{:02}:00", day, hour); }

  // Hourly data from 00:00 on the 23rd; each hour's temperature is its hour of the day.
  WeatherSnapshot snapshot() {
    WeatherSnapshot data;
    data.valid = true;
    data.locationName = "Kathmandu";
    data.utcOffsetSeconds = kOffset;
    data.fetchedAt = at(23, 8, 10);
    data.current.temperatureC = 16.2;
    data.current.weatherCode = 2;
    data.current.isDay = true;
    for (int day = 23; day <= 29; ++day) {
      for (int hour = 0; hour < 24; ++hour) {
        data.forecastHours.push_back(
            {.timeIso = iso(day, hour), .weatherCode = 2, .temperatureC = static_cast<double>(hour)}
        );
      }
      data.forecastDays.push_back(
          {.dateIso = std::format("2026-12-{:02}", day), .weatherCode = 2, .temperatureMaxC = 18.0,
           .temperatureMinC = 9.0, .sunriseIso = {}, .sunsetIso = {}}
      );
    }
    return data;
  }

  WeatherInput input(const WeatherSnapshot& data, system_clock::time_point now) {
    return {.enabled = true, .placeConfigured = true, .snapshot = &data, .now = now};
  }

  std::vector<std::string> hourLabels(const WeatherCardData& card) {
    std::vector<std::string> labels;
    for (const auto& point : card.points) {
      labels.push_back(point.hour);
    }
    return labels;
  }

  void live() {
    const WeatherSnapshot data = snapshot();
    const WeatherCardData card = weatherCard(input(data, at(23, 10, 20)), WidgetSize::Medium);
    TEST_CHECK(card.state == WeatherState::Live);
    TEST_CHECK(card.place == "Kathmandu");
    TEST_CHECK(card.temperature == "16°");
    TEST_CHECK(card.headline == "Partly sunny");
    TEST_CHECK(card.detail == "High 18°, low 9°");
    TEST_CHECK(card.sky == SkyKind::PartlyCloudy);
    TEST_CHECK(!card.night);
    TEST_CHECK((hourLabels(card) == std::vector<std::string>{"08", "10", "12", "14", "16", "18", "20"}));
    TEST_CHECK(card.points[0].temperature == "8°");
    // The point of now carries the live reading.
    TEST_CHECK(card.points[1].temperature == "16°");
    TEST_CHECK(card.points[2].temperature == "12°");
    TEST_CHECK(card.days.empty());
  }

  void smallHasNoCurve() {
    const WeatherSnapshot data = snapshot();
    const WeatherCardData card = weatherCard(input(data, at(23, 10, 20)), WidgetSize::Small);
    TEST_CHECK(card.points.empty());
    TEST_CHECK(card.days.empty());
    TEST_CHECK(card.detail == "High 18°, low 9°");
  }

  void units() {
    const WeatherSnapshot data = snapshot();
    WeatherInput facts = input(data, at(23, 14, 0));
    facts.imperial = true;
    facts.hour24 = false;
    const WeatherCardData card = weatherCard(facts, WidgetSize::Medium);
    TEST_CHECK(card.temperature == "61°");
    TEST_CHECK(card.detail == "High 64°, low 48°");
    TEST_CHECK(card.points[0].hour == "12 PM");
    TEST_CHECK(card.points[0].temperature == "54°");
  }

  void midnight() {
    const WeatherSnapshot data = snapshot();
    const WeatherCardData card = weatherCard(input(data, at(23, 23, 30)), WidgetSize::Large);
    TEST_CHECK((hourLabels(card) == std::vector<std::string>{"21", "23", "01", "03", "05", "07", "09"}));
    TEST_CHECK(card.days.front().name == "Today");
    TEST_CHECK(card.days[1].name == "Thu");
    TEST_CHECK(card.days.size() == desktop_cards::kWeatherDays);
    TEST_CHECK(weatherNextChange(input(data, at(23, 23, 30))) == seconds{1800});

    const WeatherCardData after = weatherCard(input(data, at(24, 0, 0)), WidgetSize::Large);
    TEST_CHECK(after.days.front().name == "Today");
    TEST_CHECK(after.days[1].name == "Fri");
    TEST_CHECK(after.points[1].hour == "00");
  }

  // The clock skips 02:00 where summer time starts, and repeats it where it ends: points stay two readings apart.
  void daylightSaving() {
    WeatherSnapshot skipped = snapshot();
    std::erase_if(skipped.forecastHours, [](const auto& hour) { return hour.timeIso == iso(24, 2); });
    const WeatherCardData forward = weatherCard(input(skipped, at(24, 3, 10)), WidgetSize::Medium);
    TEST_CHECK((hourLabels(forward) == std::vector<std::string>{"00", "03", "05", "07", "09", "11", "13"}));

    WeatherSnapshot repeated = snapshot();
    const auto two = std::ranges::find(repeated.forecastHours, iso(24, 2), &WeatherForecastHour::timeIso);
    repeated.forecastHours.insert(two, *two);
    const WeatherCardData back = weatherCard(input(repeated, at(24, 2, 10)), WidgetSize::Medium);
    TEST_CHECK((hourLabels(back) == std::vector<std::string>{"00", "02", "03", "05", "07", "09", "11"}));
    TEST_CHECK(back.points.size() == desktop_cards::kWeatherPoints);
  }

  void missingValues() {
    WeatherSnapshot data = snapshot();
    data.current.temperatureC = kNaN;
    for (auto& hour : data.forecastHours) {
      hour.temperatureC = kNaN;
    }
    for (auto& day : data.forecastDays) {
      day.temperatureMaxC = kNaN;
    }
    const WeatherCardData card = weatherCard(input(data, at(23, 10, 0)), WidgetSize::Large);
    TEST_CHECK(card.temperature == "–");
    for (const auto& point : card.points) {
      TEST_CHECK(!point.degrees.has_value());
      TEST_CHECK(point.temperature.empty());
    }
    TEST_CHECK(card.days.front().high == "–");
    TEST_CHECK(card.days.front().low == "9°");
    TEST_CHECK(card.days.front().from == 0.0F);
    TEST_CHECK(card.days.front().to == 0.0F);

    // No past readings: the point before now stays blank.
    WeatherSnapshot fresh = snapshot();
    std::erase_if(fresh.forecastHours, [](const auto& hour) { return hour.timeIso < iso(23, 10); });
    const WeatherCardData first = weatherCard(input(fresh, at(23, 10, 0)), WidgetSize::Medium);
    TEST_CHECK(first.points[0].temperature.empty());
    TEST_CHECK(first.points[0].hour == "08");
    TEST_CHECK(first.points[1].temperature == "16°");

    WeatherSnapshot bare = snapshot();
    bare.forecastHours.clear();
    bare.forecastDays.clear();
    const WeatherCardData empty = weatherCard(input(bare, at(23, 10, 0)), WidgetSize::Large);
    TEST_CHECK(empty.points.empty());
    TEST_CHECK(empty.days.empty());
    TEST_CHECK(empty.detail.empty());
  }

  void dayRanges() {
    WeatherSnapshot data = snapshot();
    data.forecastDays[1].temperatureMinC = 7.0;
    data.forecastDays[2].temperatureMaxC = 19.0;
    data.forecastDays[1].weatherCode = 0;
    data.forecastDays[2].weatherCode = 63;
    const WeatherCardData card = weatherCard(input(data, at(23, 10, 0)), WidgetSize::Large);
    TEST_CHECK(std::abs(card.days[0].from - 2.0F / 12.0F) < 0.001F);
    TEST_CHECK(std::abs(card.days[0].to - 11.0F / 12.0F) < 0.001F);
    TEST_CHECK(card.days[1].from == 0.0F);
    TEST_CHECK(card.days[2].to == 1.0F);
    TEST_CHECK(card.days[1].icon == WeatherIcon::Clear);
    TEST_CHECK(card.days[2].icon == WeatherIcon::Rain);
  }

  std::string outlook(WeatherSnapshot data, system_clock::time_point now) {
    return weatherCard(input(data, now), WidgetSize::Large).detail;
  }

  WeatherSnapshot wetFrom(int day, int hour, std::int32_t code) {
    WeatherSnapshot data = snapshot();
    for (auto& entry : data.forecastHours) {
      if (entry.timeIso >= iso(day, hour)) {
        entry.weatherCode = code;
      }
    }
    return data;
  }

  void largeSaysWhenItChanges() {
    TEST_CHECK(outlook(snapshot(), at(23, 10, 0)) == "Dry all week");
    TEST_CHECK(outlook(wetFrom(23, 17, 61), at(23, 10, 0)) == "Rain from 17:00");
    TEST_CHECK(outlook(wetFrom(24, 9, 73), at(23, 10, 0)) == "Snow tomorrow");
    // The 26th of December 2026 is a Saturday.
    TEST_CHECK(outlook(wetFrom(26, 9, 61), at(23, 10, 0)) == "Dry until Saturday");

    WeatherSnapshot raining = snapshot();
    raining.current.weatherCode = 63;
    TEST_CHECK(outlook(raining, at(23, 10, 0)) == "Rain until 11:00");
    WeatherSnapshot all = wetFrom(23, 0, 63);
    all.current.weatherCode = 63;
    TEST_CHECK(outlook(all, at(23, 10, 0)) == "Rain all week");
  }

  void offline() {
    const WeatherSnapshot data = snapshot();
    WeatherInput facts = input(data, at(23, 10, 20));
    facts.fetchFailed = true;
    const WeatherCardData card = weatherCard(facts, WidgetSize::Medium);
    TEST_CHECK(card.state == WeatherState::Offline);
    TEST_CHECK(card.headline == "Offline");
    TEST_CHECK(card.detail == "From 08:10");
    // The old current reading is not the reading of now.
    TEST_CHECK(card.points[1].temperature == "10°");
    facts.hour24 = false;
    TEST_CHECK(weatherCard(facts, WidgetSize::Small).detail == "From 8:10 AM");
  }

  void notices() {
    WeatherInput none;
    none.now = at(23, 10, 0);
    const WeatherCardData noPlace = weatherCard(none, WidgetSize::Medium);
    TEST_CHECK(noPlace.state == WeatherState::NoPlace);
    TEST_CHECK(noPlace.notice.title == "Weather needs a place");
    TEST_CHECK(noPlace.notice.button == "Choose Place");
    TEST_CHECK(!weatherNextChange(none).has_value());

    none.resolving = true;
    TEST_CHECK(weatherCard(none, WidgetSize::Medium).state == WeatherState::Loading);
    none.resolving = false;

    none.placeConfigured = true;
    none.loading = true;
    TEST_CHECK(weatherCard(none, WidgetSize::Medium).state == WeatherState::Loading);
    none.loading = false;
    TEST_CHECK(weatherCard(none, WidgetSize::Medium).state == WeatherState::Loading);
    none.fetchFailed = true;
    none.error = "Weather fetch failed";
    const WeatherCardData failed = weatherCard(none, WidgetSize::Medium);
    TEST_CHECK(failed.state == WeatherState::Unavailable);
    TEST_CHECK(failed.notice.line == "Weather fetch failed");

    none.enabled = false;
    TEST_CHECK(weatherCard(none, WidgetSize::Medium).state == WeatherState::Disabled);
  }

  // The colour of one painted pixel over module glass of grey `glass`.
  Color pixel(const desktop_cards::Raster& raster, int x, int y, float glass) {
    const auto at = static_cast<std::size_t>(y * raster.width + x) * 4U;
    const float alpha = static_cast<float>(raster.rgba[at + 3]) / 255.0F;
    const auto over = [&](std::size_t channel) {
      return static_cast<float>(raster.rgba[at + channel]) / 255.0F * alpha + (1.0F - alpha) * glass;
    };
    return Color{over(0), over(1), over(2)};
  }

  double degrees(double radians) { return radians * 180.0 / std::numbers::pi; }

  bool textHolds(const Color& ground) {
    const auto text = [](float channel) {
      return desktop_cards::kInkSecondary + (1.0F - desktop_cards::kInkSecondary) * channel;
    };
    return contrastRatio(Color{text(ground.r), text(ground.g), text(ground.b)}, ground) >= 4.5;
  }

  // Outside the sun a clear day is one blue, and every part of it carries white text.
  void clearSkyStaysBlue() {
    WeatherCardData card;
    card.state = WeatherState::Live;
    card.sky = SkyKind::Clear;
    const desktop_cards::WeatherLines lines{90.0F, 84.0F, 46.0F, 120.0F};
    for (const WidgetSize size : {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}) {
      const desktop_cards::Raster raster = desktop_cards::paintWeather(card, size, lines, 1.0F);
      const auto [sunX, sunY] = desktop_cards::sunCentre(size, lines);
      for (const float glass : {0.56F, 0.3F}) {
        const Oklch top = toOklch(pixel(raster, 2, 2, glass));
        for (int y = 0; y < raster.height; ++y) {
          for (int x = 0; x < raster.width; ++x) {
            const float ux = desktop_cards::kGroundInset + static_cast<float>(x) + 0.5F;
            const float uy = desktop_cards::kGroundInset + static_cast<float>(y) + 0.5F;
            if (std::hypot(ux - sunX, uy - sunY) <= desktop_cards::kSunReach) {
              continue;
            }
            const Color ground = pixel(raster, x, y, glass);
            const Oklch tone = toOklch(ground);
            TEST_CHECK(std::abs(degrees(tone.hueRadians - top.hueRadians)) <= 15.0);
            TEST_CHECK(tone.chroma >= 0.7 * top.chroma);
            TEST_CHECK(textHolds(ground));
          }
        }
      }
    }
  }

  void greyDaysStayCool() {
    for (const SkyKind sky : {SkyKind::Overcast, SkyKind::Fog}) {
      WeatherCardData card;
      card.state = WeatherState::Live;
      card.sky = sky;
      const desktop_cards::Raster raster =
          desktop_cards::paintWeather(card, WidgetSize::Large, {90.0F, 84.0F, 46.0F, 120.0F}, 1.0F);
      for (int y = 0; y < raster.height; ++y) {
        for (int x = 0; x < raster.width; ++x) {
          const Oklch tone = toOklch(pixel(raster, x, y, 0.56F));
          const double hue = std::fmod(degrees(tone.hueRadians) + 360.0, 360.0);
          TEST_CHECK(tone.chroma < 0.005 || (hue >= 200.0 && hue <= 290.0));
        }
      }
    }
  }

  // The sun keeps clear of the temperature, however wide it is drawn.
  void sunKeepsClearOfTheTemperature() {
    const desktop_cards::WeatherLines wide{90.0F, 110.0F, 100.0F, 140.0F};
    for (const WidgetSize size : {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}) {
      const float right = (size == WidgetSize::Small ? 14.0F : 18.0F) + wide.temperature;
      TEST_CHECK(desktop_cards::sunCentre(size, wide).first - 16.0F >= right);
    }
  }

} // namespace

TEST_MAIN(weather_card_model) {
  i18n::Service::instance().init("en");
  clearSkyStaysBlue();
  greyDaysStayCool();
  sunKeepsClearOfTheTemperature();
  live();
  smallHasNoCurve();
  units();
  midnight();
  daylightSaving();
  missingValues();
  dayRanges();
  largeSaysWhenItChanges();
  offline();
  notices();
  return 0;
}
