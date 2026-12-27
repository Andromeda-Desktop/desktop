#pragma once

#include "shell/desktop/cards/card_model.h"
#include "shell/desktop/widget_grid.h"
#include "system/weather_service.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace desktop_cards {

  enum class WeatherState : std::uint8_t { Disabled, NoPlace, Loading, Unavailable, Offline, Live };
  enum class SkyKind : std::uint8_t { Clear, FewClouds, PartlyCloudy, Overcast, Fog, Rain, Snow, Storm };
  enum class WeatherIcon : std::uint8_t { Clear, Partly, Cloud, Fog, Rain, Snow, Storm };

  struct WeatherInput {
    bool enabled = true;
    bool placeConfigured = false;
    // A place is set up and is still being looked up.
    bool resolving = false;
    bool loading = false;
    // The last completed fetch failed, so the data is old.
    bool fetchFailed = false;
    std::string error;
    const WeatherSnapshot* snapshot = nullptr;
    bool imperial = false;
    bool hour24 = true;
    std::chrono::system_clock::time_point now;
  };

  // Points on the day curve: the one two hours before now, now, and five more at two hour steps.
  inline constexpr std::size_t kWeatherPoints = 7;
  inline constexpr std::size_t kWeatherNowPoint = 1;
  inline constexpr std::size_t kWeatherDays = 5;

  struct WeatherPoint {
    // Whole degrees in the shown unit; empty when the data has none for this hour.
    std::optional<int> degrees;
    std::string temperature;
    std::string hour;

    bool operator==(const WeatherPoint&) const = default;
  };

  struct WeatherDayRow {
    std::string name;
    WeatherIcon icon = WeatherIcon::Cloud;
    std::string low;
    std::string high;
    // The day's range inside the shown days' range, 0 to 1.
    float from = 0.0F;
    float to = 0.0F;

    bool operator==(const WeatherDayRow&) const = default;
  };

  // Every line and state a weather card of one size shows.
  struct WeatherCardData {
    WeatherState state = WeatherState::Loading;
    CardNotice notice;
    std::string place;
    std::string temperature;
    std::string headline;
    std::string detail;
    SkyKind sky = SkyKind::Clear;
    bool night = false;
    std::vector<WeatherPoint> points;
    std::vector<WeatherDayRow> days;

    bool operator==(const WeatherCardData&) const = default;
  };

  [[nodiscard]] WeatherCardData weatherCard(const WeatherInput& input, desktop_widgets::WidgetSize size);

  // How long until the shown hours or days move on; empty when nothing shown depends on the clock.
  [[nodiscard]] std::optional<std::chrono::seconds> weatherNextChange(const WeatherInput& input);

} // namespace desktop_cards
