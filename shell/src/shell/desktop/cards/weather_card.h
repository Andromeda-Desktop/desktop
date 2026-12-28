#pragma once

#include "shell/desktop/cards/weather_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>

class ConfigService;
class LocationService;
class WeatherService;

namespace desktop_cards {

  class WeatherCard final : public WidgetCard {
  public:
    WeatherCard(
        desktop_widgets::WidgetSize size, const WeatherService& weather, const LocationService* location,
        const ConfigService* config
    );

  private:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

    [[nodiscard]] WeatherInput facts() const;
    void presentDays(Renderer& renderer);
    void updateGround();

    const WeatherService& m_weather;
    const LocationService* m_location;
    const ConfigService* m_config;
    WeatherCardData m_card;
    // What the painted ground was last asked for.
    WeatherCardData m_painted;
    WeatherLines m_paintedLines;
    bool m_hasGround = false;
    bool m_synced = false;
    bool m_fetchFailed = false;

    Label* m_place = nullptr;
    Label* m_temperature = nullptr;
    Label* m_headline = nullptr;
    Label* m_detail = nullptr;
    std::array<Label*, kWeatherPoints> m_degrees{};
    std::array<Label*, kWeatherPoints> m_hours{};
    struct DayLabels {
      Label* name = nullptr;
      Label* low = nullptr;
      Label* high = nullptr;
    };
    std::array<DayLabels, kWeatherDays> m_days{};
  };

} // namespace desktop_cards
