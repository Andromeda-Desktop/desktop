#include "shell/desktop/cards/weather_card.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "system/location_service.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "ui/controls/label.h"

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    void openWeather() {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel("control-center", PanelOpenRequest{.context = "weather"});
      }
    }

    void openPlaceSettings() {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openSettingsWindow("location", true);
      }
    }

    bool showsData(WeatherState state) { return state == WeatherState::Live || state == WeatherState::Offline; }

    // The part of a card the ground is painted from.
    WeatherCardData painted(const WeatherCardData& card) {
      WeatherCardData ground;
      ground.state = card.state;
      ground.sky = card.sky;
      ground.night = card.night;
      ground.points = card.points;
      for (WeatherPoint& point : ground.points) {
        point.hour.clear();
      }
      ground.days = card.days;
      for (WeatherDayRow& day : ground.days) {
        day.name.clear();
      }
      return ground;
    }

  } // namespace

  WeatherCard::WeatherCard(
      WidgetSize size, const WeatherService& weather, const LocationService* location, const ConfigService* config
  )
      : WidgetCard(size), m_weather(weather), m_location(location), m_config(config) {}

  void WeatherCard::build(Node& content) {
    m_place = addText(content);
    m_temperature = addText(content);
    m_headline = addText(content);
    m_detail = addText(content);
    if (size() == WidgetSize::Medium || size() == WidgetSize::Large) {
      for (std::size_t i = 0; i < kWeatherPoints; ++i) {
        m_degrees[i] = addText(content);
        m_hours[i] = addText(content);
      }
    }
    if (size() == WidgetSize::Large) {
      for (DayLabels& day : m_days) {
        day = {addText(content), addText(content), addText(content)};
      }
    }
  }

  WeatherInput WeatherCard::facts() const {
    const std::string format = m_config != nullptr ? localeSettings(m_config->config()).timeFormat : std::string{};
    if (sampled()) {
      return {
          .placeConfigured = true,
          .snapshot = &sample::weather(),
          .hour24 = format.empty() || formatIs24Hour(format),
          .now = sample::now(),
      };
    }
    return {
        .enabled = m_weather.enabled(),
        .placeConfigured = m_weather.locationConfigured(),
        .resolving = m_location != nullptr && m_location->resolving() && m_location->error().empty(),
        .loading = m_weather.loading(),
        .fetchFailed = m_fetchFailed,
        .error = m_weather.error(),
        .snapshot = m_weather.hasData() ? &m_weather.snapshot() : nullptr,
        .imperial = m_weather.useImperial(),
        .hour24 = format.empty() || formatIs24Hour(format),
        .now = std::chrono::system_clock::now(),
    };
  }

  bool WeatherCard::sync() {
    // A new attempt clears the error before it has an answer; the last answer stands until then.
    if (!sampled() && !m_weather.loading()) {
      m_fetchFailed = !m_weather.error().empty();
    }
    WeatherCardData card = weatherCard(facts(), size());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> WeatherCard::nextChange() const {
    if (const auto next = weatherNextChange(facts()); next.has_value()) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(*next);
    }
    return std::nullopt;
  }

  void WeatherCard::updateGround() {
    if (!showsData(m_card.state)) {
      if (m_hasGround) {
        m_hasGround = false;
        setGround({});
      }
      return;
    }
    // The picture keeps clear of the lines, so it follows their drawn widths, in whole units.
    const auto width = [this](const Label& label) {
      return label.visible() ? std::ceil(label.width() / px(1.0F)) : 0.0F;
    };
    const WeatherLines lines{width(*m_place), width(*m_temperature), width(*m_headline), width(*m_detail)};
    WeatherCardData ground = painted(m_card);
    if (m_hasGround && ground == m_painted && lines == m_paintedLines) {
      return;
    }
    m_painted = std::move(ground);
    m_paintedLines = lines;
    m_hasGround = true;
    setGround([card = m_painted, lines, size = size()](float pixelsPerUnit) {
      return paintWeather(card, size, lines, pixelsPerUnit);
    });
  }

  void WeatherCard::present(Renderer& renderer) {
    const bool data = showsData(m_card.state);
    const bool offline = m_card.state == WeatherState::Offline;
    const bool small = size() == WidgetSize::Small;
    const float left = small ? 16.0F : 20.0F;

    if (m_card.state == WeatherState::NoPlace || m_card.state == WeatherState::Disabled) {
      showNotice(renderer, m_card.notice, openPlaceSettings);
      setCardAction(m_card.notice.button, openPlaceSettings);
    } else {
      showNotice(renderer, m_card.notice, openWeather);
      setCardAction(i18n::tr("desktop-widgets.cards.weather.open"), openWeather);
    }

    const auto shown = [data](const std::string& value) { return data ? std::string_view(value) : std::string_view(); };
    text(*m_place, renderer, CardText::Footnote, shown(m_card.place), left, 16.0F, small ? 128.0F : 170.0F,
         kInkSecondary);
    text(*m_temperature, renderer, CardText::Hero, shown(m_card.temperature), left - 2.0F, 32.0F,
         small ? 132.0F : 150.0F, offline ? kInkDimmed : kInk);
    if (small) {
      text(*m_headline, renderer, CardText::Body, shown(m_card.headline), left, 108.0F, 128.0F);
      text(*m_detail, renderer, CardText::Footnote, shown(m_card.detail), left, 128.0F, 128.0F, kInkSecondary);
      updateGround();
      return;
    }
    textRight(*m_headline, renderer, CardText::Body, shown(m_card.headline), 316.0F, 16.0F, 130.0F);
    textRight(*m_detail, renderer, CardText::Footnote, shown(m_card.detail), 316.0F, 32.0F, 140.0F, kInkSecondary);
    updateGround();

    for (std::size_t i = 0; i < kWeatherPoints; ++i) {
      const float x = kCurveFirstX + static_cast<float>(i) * kCurveStepX;
      const bool point = data && i < m_card.points.size();
      const auto y = point ? curveY(m_card.points, i) : std::nullopt;
      const bool labelled = y.has_value() && !offline;
      // The degree sign hangs: the figures stay centred on their point.
      textCentred(
          *m_degrees[i], renderer, CardText::Caption,
          labelled ? std::string_view(m_card.points[i].temperature) : std::string_view(), x + 1.5F,
          labelled ? *y - 20.0F : 0.0F, 34.0F
      );
      textCentred(
          *m_hours[i], renderer, CardText::Caption,
          point ? std::string_view(m_card.points[i].hour) : std::string_view(), x, 136.0F, 46.0F,
          i == kWeatherNowPoint && !offline ? kInk : kInkSecondary
      );
    }

    if (size() == WidgetSize::Large) {
      presentDays(renderer);
    }
  }

  void WeatherCard::presentDays(Renderer& renderer) {
    const float ink = m_card.state == WeatherState::Offline ? kInkDimmed : kInk;
    for (std::size_t i = 0; i < kWeatherDays; ++i) {
      const bool row = showsData(m_card.state) && i < m_card.days.size();
      const float top = 180.0F + static_cast<float>(i) * 30.0F;
      const WeatherDayRow day = row ? m_card.days[i] : WeatherDayRow{};
      text(*m_days[i].name, renderer, CardText::Body, day.name, 20.0F, top, 52.0F, ink);
      textRight(
          *m_days[i].low, renderer, CardText::Body, day.low, 144.0F, top, 40.0F, std::min(ink, kInkSecondary)
      );
      textRight(*m_days[i].high, renderer, CardText::Body, day.high, 316.0F, top, 36.0F, ink);
    }
  }

} // namespace desktop_cards
