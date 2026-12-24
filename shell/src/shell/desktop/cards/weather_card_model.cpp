#include "shell/desktop/cards/weather_card_model.h"

#include "i18n/i18n.h"
#include "time/time_format.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <string_view>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;
    using std::chrono::seconds;
    using TimePoint = std::chrono::system_clock::time_point;

    constexpr std::string_view kMissing = "–";

    std::tm utcTm(TimePoint time) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(time);
      std::tm tm{};
      gmtime_r(&raw, &tm);
      return tm;
    }

    // The wall clock at the forecast's place; its timestamps are local to it.
    TimePoint localTime(TimePoint utc, const WeatherSnapshot& snapshot) { return utc + seconds{snapshot.utcOffsetSeconds}; }

    std::string isoDate(TimePoint local) { return formatStrftime("%Y-%m-%d", utcTm(local)); }
    std::string isoHour(TimePoint local) { return formatStrftime("%Y-%m-%dT%H", utcTm(local)); }

    // "YYYY-MM-DD" as a tm with its weekday; empty when the text is no date.
    std::optional<std::tm> dateTm(std::string_view iso) {
      if (iso.size() < 10 || iso[4] != '-' || iso[7] != '-') {
        return std::nullopt;
      }
      int year = 0;
      int month = 0;
      int day = 0;
      for (std::size_t i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) {
          continue;
        }
        if (iso[i] < '0' || iso[i] > '9') {
          return std::nullopt;
        }
        const int digit = iso[i] - '0';
        if (i < 4) {
          year = year * 10 + digit;
        } else if (i < 7) {
          month = month * 10 + digit;
        } else {
          day = day * 10 + digit;
        }
      }
      const std::chrono::year_month_day date{
          std::chrono::year{year}, std::chrono::month{static_cast<unsigned>(month)},
          std::chrono::day{static_cast<unsigned>(day)}
      };
      if (!date.ok()) {
        return std::nullopt;
      }
      std::tm tm{};
      tm.tm_year = year - 1900;
      tm.tm_mon = month - 1;
      tm.tm_mday = day;
      tm.tm_wday = static_cast<int>(std::chrono::weekday{std::chrono::sys_days{date}}.c_encoding());
      return tm;
    }

    std::optional<int> degrees(double celsius, bool imperial) {
      if (!std::isfinite(celsius)) {
        return std::nullopt;
      }
      return static_cast<int>(std::lround(imperial ? celsius * 9.0 / 5.0 + 32.0 : celsius));
    }

    std::string degreeText(const std::optional<int>& value) {
      return value.has_value() ? std::format("{}°", *value) : std::string(kMissing);
    }

    bool isSnow(std::int32_t code) { return (code >= 71 && code <= 77) || code == 85 || code == 86; }
    // Every WMO code from drizzle up falls from the sky.
    bool isWet(std::int32_t code) { return code >= 51 && code <= 99; }

    SkyKind skyFor(std::int32_t code) {
      if (code == 0) {
        return SkyKind::Clear;
      }
      if (code == 1) {
        return SkyKind::FewClouds;
      }
      if (code == 2) {
        return SkyKind::PartlyCloudy;
      }
      if (code == 45 || code == 48) {
        return SkyKind::Fog;
      }
      if (code >= 95) {
        return SkyKind::Storm;
      }
      if (isSnow(code)) {
        return SkyKind::Snow;
      }
      return isWet(code) ? SkyKind::Rain : SkyKind::Overcast;
    }

    WeatherIcon iconFor(std::int32_t code) {
      switch (skyFor(code)) {
      case SkyKind::Clear:
        return WeatherIcon::Clear;
      case SkyKind::FewClouds:
      case SkyKind::PartlyCloudy:
        return WeatherIcon::Partly;
      case SkyKind::Overcast:
        return WeatherIcon::Cloud;
      case SkyKind::Fog:
        return WeatherIcon::Fog;
      case SkyKind::Rain:
        return WeatherIcon::Rain;
      case SkyKind::Snow:
        return WeatherIcon::Snow;
      case SkyKind::Storm:
        return WeatherIcon::Storm;
      }
      return WeatherIcon::Cloud;
    }

    std::string conditionText(std::int32_t code, bool day) {
      if (code == 2) {
        return day ? i18n::tr("desktop-widgets.cards.weather.partly-sunny")
                   : i18n::tr("weather.conditions.full.partly-cloudy");
      }
      return WeatherService::shortDescriptionForCode(code);
    }

    std::string clockText(TimePoint local, bool hour24) {
      return formatStrftime(hour24 ? "%H:%M" : "%-I:%M %p", utcTm(local));
    }

    std::string hourText(std::string_view iso, bool hour24) {
      const std::string text(iso);
      return formatIsoTime(text, hour24 ? "%H" : "%-I %p");
    }

    // The index of the current hour in the hourly data.
    std::optional<std::size_t> nowIndex(const WeatherSnapshot& snapshot, TimePoint local) {
      const std::string hour = isoHour(local);
      for (std::size_t i = 0; i < snapshot.forecastHours.size(); ++i) {
        const std::string& iso = snapshot.forecastHours[i].timeIso;
        if (iso.size() >= 13 && std::string_view(iso).substr(0, 13) >= hour) {
          return i;
        }
      }
      return std::nullopt;
    }

    const WeatherForecastDay* dayOn(const WeatherSnapshot& snapshot, const std::string& date) {
      const auto it = std::ranges::find(snapshot.forecastDays, date, &WeatherForecastDay::dateIso);
      return it != snapshot.forecastDays.end() ? &*it : nullptr;
    }

    std::vector<WeatherPoint> curvePoints(const WeatherInput& input, const WeatherSnapshot& snapshot, TimePoint local) {
      std::vector<WeatherPoint> points;
      const auto now = nowIndex(snapshot, local);
      if (!now.has_value()) {
        return points;
      }
      for (std::size_t k = 0; k < kWeatherPoints; ++k) {
        WeatherPoint point;
        const auto offset = (static_cast<std::ptrdiff_t>(k) - static_cast<std::ptrdiff_t>(kWeatherNowPoint)) * 2;
        const auto index = static_cast<std::ptrdiff_t>(*now) + offset;
        const bool known = index >= 0 && index < static_cast<std::ptrdiff_t>(snapshot.forecastHours.size());
        if (known) {
          const WeatherForecastHour& hour = snapshot.forecastHours[static_cast<std::size_t>(index)];
          point.degrees = degrees(hour.temperatureC, input.imperial);
          point.hour = hourText(hour.timeIso, input.hour24);
        } else {
          point.hour = formatStrftime(input.hour24 ? "%H" : "%-I %p", utcTm(local + std::chrono::hours{offset}));
        }
        // The live reading, so the dot and the large figure agree.
        if (k == kWeatherNowPoint && !input.fetchFailed) {
          if (const auto current = degrees(snapshot.current.temperatureC, input.imperial); current.has_value()) {
            point.degrees = current;
          }
        }
        if (point.degrees.has_value()) {
          point.temperature = degreeText(point.degrees);
        }
        points.push_back(std::move(point));
      }
      return points;
    }

    std::vector<WeatherDayRow> dayRows(const WeatherInput& input, const WeatherSnapshot& snapshot, TimePoint local) {
      const std::string today = isoDate(local);
      std::vector<const WeatherForecastDay*> shown;
      for (const WeatherForecastDay& day : snapshot.forecastDays) {
        if (day.dateIso >= today && shown.size() < kWeatherDays) {
          shown.push_back(&day);
        }
      }

      std::optional<double> lowest;
      std::optional<double> highest;
      for (const WeatherForecastDay* day : shown) {
        if (std::isfinite(day->temperatureMinC)) {
          lowest = std::min(lowest.value_or(day->temperatureMinC), day->temperatureMinC);
        }
        if (std::isfinite(day->temperatureMaxC)) {
          highest = std::max(highest.value_or(day->temperatureMaxC), day->temperatureMaxC);
        }
      }

      std::vector<WeatherDayRow> rows;
      for (const WeatherForecastDay* day : shown) {
        WeatherDayRow row;
        const auto tm = dateTm(day->dateIso);
        row.name = day->dateIso == today
            ? i18n::tr("control-center.calendar.today")
            : (tm.has_value() ? formatStrftime("%a", *tm) : day->dateIso);
        row.icon = iconFor(day->weatherCode);
        row.low = degreeText(degrees(day->temperatureMinC, input.imperial));
        row.high = degreeText(degrees(day->temperatureMaxC, input.imperial));
        if (std::isfinite(day->temperatureMinC) && std::isfinite(day->temperatureMaxC) && lowest && highest) {
          const double span = *highest - *lowest;
          row.from = span > 0.0 ? static_cast<float>((day->temperatureMinC - *lowest) / span) : 0.0F;
          row.to = span > 0.0 ? static_cast<float>((day->temperatureMaxC - *lowest) / span) : 1.0F;
        }
        rows.push_back(std::move(row));
      }
      return rows;
    }

    // When the weather next changes between dry and falling; empty without hourly data.
    std::string outlookText(const WeatherInput& input, const WeatherSnapshot& snapshot, TimePoint local) {
      const auto now = nowIndex(snapshot, local);
      if (!now.has_value()) {
        return {};
      }
      const bool wetNow = isWet(snapshot.current.weatherCode);
      const std::string today = isoDate(local);
      const std::string tomorrow = isoDate(local + std::chrono::days{1});
      std::int32_t wetCode = snapshot.current.weatherCode;

      for (std::size_t i = *now + 1; i < snapshot.forecastHours.size(); ++i) {
        const WeatherForecastHour& hour = snapshot.forecastHours[i];
        if (isWet(hour.weatherCode) == wetNow) {
          continue;
        }
        const auto date = dateTm(hour.timeIso);
        if (!date.has_value()) {
          return {};
        }
        const std::string day = hour.timeIso.substr(0, 10);
        const std::string time = formatIsoTime(hour.timeIso, input.hour24 ? "%H:%M" : "%-I %p");
        if (!wetNow) {
          wetCode = hour.weatherCode;
          const bool snow = isSnow(wetCode);
          if (day == today) {
            return i18n::tr(
                snow ? "desktop-widgets.cards.weather.snow-from" : "desktop-widgets.cards.weather.rain-from", "time", time
            );
          }
          if (day == tomorrow) {
            return i18n::tr(
                snow ? "desktop-widgets.cards.weather.snow-tomorrow" : "desktop-widgets.cards.weather.rain-tomorrow"
            );
          }
          return i18n::tr("desktop-widgets.cards.weather.dry-until", "day", formatStrftime("%A", *date));
        }
        const bool snow = isSnow(wetCode);
        const char* key = snow ? "desktop-widgets.cards.weather.snow-until" : "desktop-widgets.cards.weather.rain-until";
        if (day == today) {
          return i18n::tr(key, "time", time);
        }
        if (day == tomorrow) {
          return i18n::tr(key, "time", i18n::tr("desktop-widgets.cards.weather.tomorrow"));
        }
        return i18n::tr(key, "time", formatStrftime("%A", *date));
      }

      if (!wetNow) {
        return i18n::tr("desktop-widgets.cards.weather.dry-all-week");
      }
      return i18n::tr(
          isSnow(wetCode) ? "desktop-widgets.cards.weather.snow-all-week"
                          : "desktop-widgets.cards.weather.rain-all-week"
      );
    }

    bool hasData(const WeatherInput& input) { return input.snapshot != nullptr && input.snapshot->valid; }

    WeatherCardData noticeCard(WeatherState state, CardNotice notice) {
      WeatherCardData card;
      card.state = state;
      card.notice = std::move(notice);
      return card;
    }

  } // namespace

  WeatherCardData weatherCard(const WeatherInput& input, WidgetSize size) {
    if (!input.enabled) {
      return noticeCard(
          WeatherState::Disabled,
          {.symbol = "weather-cloud",
           .title = i18n::tr("desktop-widgets.cards.weather.off-title"),
           .line = i18n::tr("desktop-widgets.cards.weather.off-line"),
           .button = i18n::tr("desktop-widgets.cards.weather.open-settings")}
      );
    }
    if (!hasData(input)) {
      if (!input.placeConfigured && !input.resolving) {
        return noticeCard(
            WeatherState::NoPlace,
            {.symbol = "map-pin",
             .title = i18n::tr("desktop-widgets.cards.weather.no-place-title"),
             .line = i18n::tr("desktop-widgets.cards.weather.no-place-line"),
             .button = i18n::tr("desktop-widgets.cards.weather.choose-place")}
        );
      }
      if (input.resolving || input.loading || !input.fetchFailed) {
        return noticeCard(
            WeatherState::Loading,
            {.symbol = "weather-cloud",
             .title = i18n::tr("desktop-widgets.cards.weather.loading-title"),
             .line = i18n::tr("desktop-widgets.cards.weather.loading-line"),
             .button = {}}
        );
      }
      return noticeCard(
          WeatherState::Unavailable,
          {.symbol = "cloud-off",
           .title = i18n::tr("desktop-widgets.cards.weather.unavailable-title"),
           .line = input.error,
           .button = {}}
      );
    }

    const WeatherSnapshot& snapshot = *input.snapshot;
    const TimePoint local = localTime(input.now, snapshot);
    const bool offline = input.fetchFailed;

    WeatherCardData card;
    card.state = offline ? WeatherState::Offline : WeatherState::Live;
    card.place = snapshot.locationName;
    card.temperature = degreeText(degrees(snapshot.current.temperatureC, input.imperial));
    card.sky = skyFor(snapshot.current.weatherCode);
    card.night = !snapshot.current.isDay;

    std::string highLow;
    if (const WeatherForecastDay* today = dayOn(snapshot, isoDate(local)); today != nullptr) {
      highLow = i18n::tr(
          "desktop-widgets.cards.weather.high-low", "high", degreeText(degrees(today->temperatureMaxC, input.imperial)),
          "low", degreeText(degrees(today->temperatureMinC, input.imperial))
      );
    }

    if (offline) {
      card.headline = i18n::tr("desktop-widgets.cards.weather.offline");
      if (snapshot.fetchedAt != TimePoint{}) {
        card.detail = i18n::tr(
            "desktop-widgets.cards.weather.from", "time",
            clockText(localTime(snapshot.fetchedAt, snapshot), input.hour24)
        );
      }
    } else {
      card.headline = conditionText(snapshot.current.weatherCode, snapshot.current.isDay);
      card.detail = highLow;
      if (size == WidgetSize::Large) {
        if (std::string outlook = outlookText(input, snapshot, local); !outlook.empty()) {
          card.detail = std::move(outlook);
        }
      }
    }

    if (size == WidgetSize::Medium || size == WidgetSize::Large) {
      card.points = curvePoints(input, snapshot, local);
    }
    if (size == WidgetSize::Large) {
      card.days = dayRows(input, snapshot, local);
    }
    return card;
  }

  std::optional<seconds> weatherNextChange(const WeatherInput& input) {
    if (!input.enabled || !hasData(input)) {
      return std::nullopt;
    }
    const auto local = std::chrono::floor<seconds>(localTime(input.now, *input.snapshot)).time_since_epoch();
    constexpr seconds kHour{3600};
    return kHour - (local % kHour);
  }

} // namespace desktop_cards
