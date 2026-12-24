#include "shell/bar/widgets/live_places_widget.h"

#include "calendar/calendar_service.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "shell/bar/bar_fixed_start.h"
#include "shell/live_activity/live_activity.h"
#include "shell/live_activity/live_rest_faces.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <utility>

namespace {

  constexpr std::size_t kWeatherPlace = 0;
  constexpr std::size_t kEventPlace = 1;

  // Whole local days from today to `when`.
  int daysFromToday(std::chrono::system_clock::time_point when) {
    const auto midnight = [](std::chrono::system_clock::time_point at) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(at);
      std::tm local{};
      localtime_r(&raw, &local);
      using namespace std::chrono;
      return sys_days{year{local.tm_year + 1900} / month{static_cast<unsigned>(local.tm_mon + 1)}
                      / day{static_cast<unsigned>(local.tm_mday)}};
    };
    return static_cast<int>((midnight(when) - midnight(std::chrono::system_clock::now())).count());
  }

} // namespace

LivePlacesWidget::LivePlacesWidget(
    const LiveActivities* activities, WeatherService* weather, CalendarService* calendar, ConfigService& config,
    wl_output* output
)
    : m_activities(activities), m_weather(weather), m_calendar(calendar), m_config(config), m_output(output) {}

LivePlacesWidget::~LivePlacesWidget() = default;

void LivePlacesWidget::create() {
  auto row = std::make_unique<Node>();
  m_row = row.get();
  m_row->setVisible(false);
  m_row->setParticipatesInLayout(false);
  setRoot(std::move(row));
}

void LivePlacesWidget::setPlaces(int places) {
  const auto count = static_cast<std::size_t>(std::max(0, places));
  if (m_row == nullptr || count == m_views.size()) {
    return;
  }
  while (m_views.size() > count) {
    m_row->removeChild(m_nodes.back());
    m_nodes.pop_back();
    m_views.pop_back();
  }
  while (m_views.size() < count) {
    const std::size_t place = m_views.size();
    m_views.push_back(std::make_unique<LivePlaceView>(
        m_contentScale,
        LivePlaceView::Callbacks{
            .open = [this, place] { open(place); },
            .action = [this, place] { act(place); },
            // What waited for the pointer to leave shows now.
            .hover = [this](bool inside) {
              if (!inside) {
                requestUpdate();
              }
            },
            .redraw = [this] { requestRedraw(); },
        }
    ));
    m_views.back()->setAnimationManager(m_animations);
    m_nodes.push_back(m_row->addChild(m_views.back()->takeRoot()));
  }
  m_ended.resize(count);
  m_row->setVisible(count > 0);
  m_row->setParticipatesInLayout(count > 0);
  sync();
}

void LivePlacesWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_row == nullptr) {
    return;
  }
  const auto count = static_cast<float>(m_views.size());
  const float width = count > 0.0F ? (count * (bar_fixed_start::kPlace + bar_fixed_start::kGap) - bar_fixed_start::kGap) : 0.0F;
  m_row->setSize(std::round(width * m_contentScale), count > 0.0F ? Tokens::sizeControlL * m_contentScale : 0.0F);
  layoutViews(renderer);
}

void LivePlacesWidget::layoutViews(Renderer& renderer) {
  const float step = (bar_fixed_start::kPlace + bar_fixed_start::kGap) * m_contentScale;
  for (std::size_t i = 0; i < m_views.size(); ++i) {
    m_views[i]->layout(
        renderer, std::round(static_cast<float>(i) * step), std::round(bar_fixed_start::kPlace * m_contentScale), m_row->height()
    );
  }
}

void LivePlacesWidget::doUpdate(Renderer& renderer) {
  if (m_row == nullptr || m_views.empty()) {
    return;
  }
  sync();
  layoutViews(renderer);
}

void LivePlacesWidget::sync() {
  std::vector<std::string> running;
  if (m_activities != nullptr) {
    for (const LiveActivity& item : m_activities->items()) {
      // A ringing call takes the whole width of its card, over everything; it moves in once it is answered.
      if (!item.overFullscreen) {
        running.push_back(item.key);
      }
    }
  }
  std::vector<std::optional<LivePlaceFace>> resting(m_views.size());
  std::vector<bool> rests(m_views.size());
  std::optional<std::size_t> held;
  for (std::size_t i = 0; i < m_views.size(); ++i) {
    resting[i] = restFace(i);
    rests[i] = resting[i].has_value();
    if (m_views[i]->hovered()) {
      held = i;
    }
  }
  (void)m_places.sync(running, rests, held);

  const auto countPlace = m_places.countPlace();
  m_timed = false;
  bool changed = false;
  for (std::size_t i = 0; i < m_views.size(); ++i) {
    std::optional<LivePlaceFace> face = std::move(resting[i]);
    if (const LiveActivity* item = itemAt(i); item != nullptr) {
      m_timed = m_timed || item->since.has_value();
      face = liveFace(*item);
      m_ended[i] = face;
    } else if (m_places.places()[i].ended && m_ended[i].has_value()) {
      face = m_ended[i];
      face->subtitle = i18n::tr("live-activity.ended");
      if (m_activities != nullptr && m_activities->watched()) { // it may have ended before anyone watched, with a name
        face->title = std::exchange(face->subtitle, {});
        face->tooltip.clear();
      }
      face->tone = LivePlaceFace::Tone::Quiet;
      face->opens = false;
      face->actionGlyph.clear();
    }
    if (face.has_value() && countPlace == i) {
      face->more = m_places.waiting().size();
    }
    changed = m_views[i]->show(std::move(face)) || changed;
  }
  if (changed) {
    requestRedraw();
  }
}

const LiveActivity* LivePlacesWidget::itemAt(std::size_t place) const {
  if (m_activities == nullptr || place >= m_places.places().size() || m_places.places()[place].key.empty()) {
    return nullptr;
  }
  return m_activities->find(m_places.places()[place].key);
}

LivePlaceFace LivePlacesWidget::liveFace(const LiveActivity& item) {
  LivePlaceFace face{
      .key = item.key,
      .glyph = item.glyph,
      .title = item.placeTitle.empty() ? item.title : item.placeTitle,
      .subtitle = item.placeSubtitle.empty() ? item.subtitle : item.placeSubtitle,
      .progress = item.progress,
      .actionGlyph = item.action ? item.actionGlyph : std::string(),
      .actionDestructive = item.actionDestructive,
      .opens = static_cast<bool>(item.open),
      .tooltip = item.subtitle.empty() ? item.title : item.title + "\n" + item.subtitle,
  };
  if (item.since.has_value()) {
    const std::string elapsed = live_activity::elapsedText(*item.since);
    if (item.compact == LiveActivity::Compact::Call) {
      face.tone = LivePlaceFace::Tone::Good;
      face.subtitle = i18n::tr("live-activity.on-call", "time", elapsed);
    } else {
      face.subtitle = elapsed;
    }
  }
  return face;
}

std::optional<LivePlaceFace> LivePlacesWidget::restFace(std::size_t place) const {
  return place == kWeatherPlace ? weatherFace() : place == kEventPlace ? eventFace() : std::nullopt;
}

std::optional<LivePlaceFace> LivePlacesWidget::weatherFace() const {
  if (m_weather == nullptr || !m_weather->enabled() || !m_weather->hasData()) {
    return std::nullopt;
  }
  const WeatherSnapshot& snapshot = m_weather->snapshot();
  const auto degrees = [this](double celsius) {
    return static_cast<int>(std::lround(m_weather->displayTemperature(celsius)));
  };
  const std::string condition = WeatherService::shortDescriptionForCode(snapshot.current.weatherCode);
  LivePlaceFace face{
      .key = "rest-weather",
      .glyph = std::string(WeatherService::glyphForCode(snapshot.current.weatherCode, snapshot.current.isDay)),
      .title = std::format("{}{}  {}", degrees(snapshot.current.temperatureC), m_weather->displayTemperatureUnit(), condition),
      .opens = true,
  };
  if (const auto change = live_rest::nextChange(snapshot.current.weatherCode, snapshot.forecastHours); change.has_value()) {
    const WeatherForecastHour& hour = snapshot.forecastHours[*change];
    const std::string at = formatIsoTime(hour.timeIso, m_config.config().shell.timeFormat.c_str());
    face.subtitle = live_rest::wet(hour.weatherCode)
        ? i18n::tr("live-activity.weather-from", "condition", WeatherService::shortDescriptionForCode(hour.weatherCode), "time", at)
        : i18n::tr("live-activity.weather-dry-from", "time", at);
  } else if (!snapshot.forecastDays.empty()) {
    const WeatherForecastDay& today = snapshot.forecastDays.front();
    face.subtitle = i18n::tr(
        "live-activity.weather-range", "low", std::to_string(degrees(today.temperatureMinC)), "high",
        std::to_string(degrees(today.temperatureMaxC))
    );
  }
  return face;
}

std::optional<LivePlaceFace> LivePlacesWidget::eventFace() const {
  if (m_calendar == nullptr || !m_calendar->enabled() || !m_calendar->hasData()) {
    return std::nullopt;
  }
  const auto now = std::chrono::system_clock::now();
  const CalendarEvent* event = live_rest::nextEvent(m_calendar->snapshot().events, now);
  if (event == nullptr) {
    return std::nullopt;
  }
  const auto start = std::chrono::system_clock::to_time_t(event->start);
  const int days = std::max(0, daysFromToday(event->start));
  const std::string day = days == 0 ? i18n::tr("live-activity.event-today")
      : days == 1                   ? i18n::tr("live-activity.event-tomorrow")
                                    : formatLocalUnixTime(start, "%A");
  std::string when;
  if (event->allDay) {
    when = i18n::tr("live-activity.event-all-day", "day", day);
  } else if (event->start <= now) {
    when = i18n::tr("live-activity.event-now");
  } else {
    when = i18n::tr(
        "live-activity.event-at", "day", day, "time", formatLocalUnixTime(start, m_config.config().shell.timeFormat)
    );
  }
  const bool watched = m_activities != nullptr && m_activities->watched();
  return LivePlaceFace{
      .key = "rest-event-" + event->id,
      .glyph = "calendar-event",
      .title = watched ? i18n::tr("live-activity.event") : event->title,
      .subtitle = when,
      .opens = true,
      .tooltip = watched ? std::string() : event->location.empty() ? event->title : event->title + "\n" + event->location,
  };
}

void LivePlacesWidget::open(std::size_t place) {
  if (const LiveActivity* item = itemAt(place); item != nullptr) {
    if (item->open) {
      item->open(m_output);
    }
    return;
  }
  if (place >= m_places.places().size() || !m_places.places()[place].key.empty()) {
    return;
  }
  if (place == kWeatherPlace) {
    requestPanelToggle("control-center", "weather");
  } else if (place == kEventPlace) {
    requestPanelToggle("calendar");
  }
}

void LivePlacesWidget::act(std::size_t place) {
  if (const LiveActivity* item = itemAt(place); item != nullptr && item->action) {
    // A copy: the action can end the thing, which replaces the list this one is in.
    const auto action = item->action;
    action();
  }
}

std::string LivePlacesWidget::describe() const {
  std::string out;
  for (const auto& view : m_views) {
    const auto& face = view->face();
    out += out.empty() ? "" : "\n";
    out += face.has_value() ? face->title + "|" + face->subtitle + "|" + face->actionGlyph : "-";
  }
  if (!m_places.waiting().empty()) {
    out += std::format("\n+{}", m_places.waiting().size());
  }
  return out;
}
