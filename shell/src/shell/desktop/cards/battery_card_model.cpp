#include "shell/desktop/cards/battery_card_model.h"

#include "i18n/i18n.h"
#include "shell/bar/widgets/battery_tone.h"
#include "system/battery_history.h"
#include "time/time_format.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <tuple>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;
    using std::chrono::seconds;
    using TimePoint = std::chrono::system_clock::time_point;

    // A longer estimate is a reading gone wrong.
    constexpr std::int64_t kLongestEstimate = 100 * 3600;
    constexpr seconds kShortestPast{6 * 3600};
    constexpr std::size_t kCurveSlots = 64;
    constexpr int kRoundMinutes = 10;

    std::tm localTm(TimePoint time) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(time);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return tm;
    }

    std::optional<int> wholePercent(double percent) {
      if (!std::isfinite(percent)) {
        return std::nullopt;
      }
      return static_cast<int>(std::lround(std::clamp(percent, 0.0, 100.0)));
    }

    bool low(BatteryState state, int percent, bool pluggedIn, int threshold) {
      const BatteryTone tone = batteryTone(state, percent, pluggedIn, threshold, false);
      return tone == BatteryTone::Low || tone == BatteryTone::Critical;
    }

    bool sane(std::int64_t estimate) { return estimate > 0 && estimate <= kLongestEstimate; }

    std::string durationText(std::int64_t length) {
      const std::int64_t total = std::max<std::int64_t>(1, (length + 30) / 60);
      const std::int64_t hours = total / 60;
      const std::int64_t minutes = total % 60;
      if (hours > 0 && minutes > 0) {
        return i18n::tr("desktop-widgets.cards.battery.hours-minutes", "hours", hours, "minutes", minutes);
      }
      if (hours > 0) {
        return i18n::tr("desktop-widgets.cards.battery.hours", "hours", hours);
      }
      return i18n::tr("desktop-widgets.cards.battery.minutes", "minutes", minutes);
    }

    // The clock `ahead` from now, to the nearest ten minutes of the wall clock; a day or more ahead names its day.
    std::string aboutTime(TimePoint now, std::int64_t ahead, bool hour24) {
      const TimePoint then = now + seconds{ahead};
      const std::tm tm = localTm(then);
      const int rounded =
          static_cast<int>(std::lround((tm.tm_min + tm.tm_sec / 60.0) / kRoundMinutes)) * kRoundMinutes;
      const TimePoint shown = then + seconds{(rounded - tm.tm_min) * 60 - tm.tm_sec};
      const std::string format = std::string(ahead >= 24 * 3600 ? "%a " : "") + (hour24 ? "%H:%M" : "%-I:%M %p");
      return formatStrftime(format, localTm(shown));
    }

    void computerLines(const BatteryInput& input, BatteryCardData& card) {
      const BatteryComputer& computer = *input.computer;
      const std::optional<int> percent = wholePercent(computer.percent);
      card.computer = true;
      card.percent = percent.has_value() ? std::format("{}%", *percent) : std::string("–");
      card.level = static_cast<float>(percent.value_or(0)) / 100.0F;
      card.low = percent.has_value() && low(computer.state, *percent, computer.pluggedIn, computer.lowThreshold);
      card.charging = computer.state == BatteryState::Charging;
      if (card.charging) {
        if (sane(computer.timeToFull)) {
          card.time = i18n::tr("desktop-widgets.cards.battery.to-full", "time", durationText(computer.timeToFull));
          card.until = i18n::tr(
              "desktop-widgets.cards.battery.full-about", "time",
              aboutTime(input.now, computer.timeToFull, input.hour24)
          );
        } else {
          card.time = i18n::tr("desktop-widgets.cards.battery.charging");
        }
      } else if (computer.state == BatteryState::FullyCharged) {
        card.time = i18n::tr("desktop-widgets.cards.battery.charged");
      } else if (computer.pluggedIn) {
        card.time = i18n::tr("desktop-widgets.cards.battery.plugged");
      } else if (sane(computer.timeToEmpty)) {
        card.time = i18n::tr("desktop-widgets.cards.battery.left", "time", durationText(computer.timeToEmpty));
        card.until = i18n::tr(
            "desktop-widgets.cards.battery.until-about", "time",
            aboutTime(input.now, computer.timeToEmpty, input.hour24)
        );
      }
    }

    void curve(const BatteryInput& input, BatteryCardData& card) {
      const BatteryComputer& computer = *input.computer;
      const seconds past = batteryCurvePast(input.curveAt);
      const seconds future = past / 2;
      for (const seconds back : {past, past / 2, seconds{0}, -future}) {
        card.hours.push_back(
            back == seconds{0} ? i18n::tr("desktop-widgets.cards.battery.now")
                               : formatStrftime(input.hour24 ? "%H" : "%-I %p", localTm(input.curveAt - back))
        );
      }
      if (!wholePercent(computer.percent).has_value()) {
        return;
      }
      const float level = static_cast<float>(std::clamp(computer.percent, 0.0, 100.0) / 100.0);
      card.curve.level = level;

      const auto end = static_cast<std::uint32_t>(
          std::chrono::floor<seconds>(input.curveAt.time_since_epoch()).count()
      );
      const BatteryLevelSeries series =
          batteryLevelSeries(input.history, end, static_cast<std::uint32_t>(past.count()), kCurveSlots);
      if (!series.level.empty()) {
        card.curve.past.emplace_back(series.startFraction * kBatteryNowAt, series.level.front());
        const float slot = 1.0F / static_cast<float>(kCurveSlots);
        for (std::size_t i = 0; i < series.level.size(); ++i) {
          const float end = series.startFraction + static_cast<float>(i + 1) * slot;
          card.curve.past.emplace_back(std::min(end, 1.0F) * kBatteryNowAt, series.level[i]);
        }
        card.curve.past.back() = {kBatteryNowAt, level};
      }

      const bool charging = computer.state == BatteryState::Charging;
      const bool draining = computer.state == BatteryState::Discharging && !computer.pluggedIn;
      const std::int64_t estimate = charging ? computer.timeToFull : computer.timeToEmpty;
      if ((!charging && !draining) || !sane(estimate)) {
        return;
      }
      const float target = charging ? 1.0F : 0.0F;
      const auto reach = static_cast<float>(estimate) / static_cast<float>(future.count());
      card.curve.ahead = reach <= 1.0F
          ? std::pair{kBatteryNowAt + reach * (1.0F - kBatteryNowAt), target}
          : std::pair{1.0F, level + (target - level) / reach};
    }

    void rows(const BatteryInput& input, WidgetSize size, BatteryCardData& card) {
      std::vector<BatteryDevice> devices;
      for (const BatteryDevice& device : input.devices) {
        if (std::isfinite(device.percent)) {
          devices.push_back(device);
        }
      }
      std::size_t fit = 3;
      if (!card.computer && size == WidgetSize::Small) {
        fit = 4;
      } else if (!card.computer && size == WidgetSize::Large) {
        fit = 7;
      }
      // When not all fit, the ones that run out first are the ones to see.
      if (devices.size() > fit) {
        std::ranges::stable_sort(devices, [](const BatteryDevice& a, const BatteryDevice& b) {
          return std::tie(a.percent, a.name) < std::tie(b.percent, b.name);
        });
        card.more = i18n::tr("desktop-widgets.cards.battery.more", "count", devices.size() - (fit - 1));
        devices.resize(fit - 1);
      } else {
        std::ranges::stable_sort(devices, [](const BatteryDevice& a, const BatteryDevice& b) {
          return std::tie(a.order, a.name) < std::tie(b.order, b.name);
        });
      }
      for (const BatteryDevice& device : devices) {
        const int percent = wholePercent(device.percent).value_or(0);
        const BatteryState state = device.charging ? BatteryState::Charging : BatteryState::Discharging;
        card.rows.push_back({
            .name = device.name,
            .glyph = device.glyph,
            .percent = std::format("{}%", percent),
            .level = static_cast<float>(percent) / 100.0F,
            .low = low(state, percent, device.charging, device.lowThreshold),
            .charging = device.charging,
        });
      }
    }

  } // namespace

  std::chrono::seconds batteryCurvePast(std::chrono::system_clock::time_point now) {
    std::tm tm = localTm(now);
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    const TimePoint midnight = std::chrono::system_clock::from_time_t(std::mktime(&tm));
    return std::max(kShortestPast, std::chrono::floor<seconds>(now - midnight));
  }

  BatteryCardData batteryCard(const BatteryInput& input, WidgetSize size) {
    BatteryCardData card;
    if (input.computer.has_value()) {
      computerLines(input, card);
      if (size == WidgetSize::Large) {
        curve(input, card);
      }
    }
    rows(input, size, card);
    if (!card.computer && card.rows.empty()) {
      card.notice = {
          .symbol = "battery-off",
          .title = i18n::tr("desktop-widgets.cards.battery.none-title"),
          .line = i18n::tr("desktop-widgets.cards.battery.none-line"),
          .button = {},
      };
    }
    return card;
  }

} // namespace desktop_cards
