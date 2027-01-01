#include "shell/bar/widgets/live_places_widget.h"

#include "calendar/calendar_service.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "shell/bar/bar_fixed_start.h"
#include "shell/live_activity/live_running_face.h"
#include "shell/live_activity.h"
#include "shell/live_activity/live_rest_faces.h"
#include "shell/live_activity/live_rest_plan.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "ui/style.h"
#include "tokens/island_center.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <utility>

namespace {

  // How many capsules a menu bar this wide has: its width alone sets it, so nothing comes or goes with the app's menus.
  // Without room for one it has a single symbol. The stats beside them take the room of one, on all but a wide bar.
  int menuBarPlaces(float width, bool besideStats) {
    const int places = width >= 1600.0F ? 2 : width >= 1280.0F ? 1 : 0;
    return besideStats && width < 1920.0F ? places - 1 : places;
  }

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
    Look look, LiveFaces::Services services, ConfigService& config, wl_output* output, Options options
)
    : m_look(look), m_options(options), m_activities(services.activities), m_weather(services.weather),
      m_calendar(services.calendar), m_config(config), m_output(output),
      // The taskbar's weather has a place of its own.
      m_faces(services, config, {.weather = look == Look::Capsules}, LiveFaces::Hooks{
                                                                         .changed = [this] { requestUpdate(); },
                                                                         .panel = [this](std::string_view panel, std::string_view page) {
                                                                           requestPanelToggle(panel, page);
                                                                         },
                                                                     }) {}

LivePlacesWidget::~LivePlacesWidget() { dropCapsules(0); }

void LivePlacesWidget::create() {
  auto row = std::make_unique<Node>();
  m_row = row.get();
  m_row->setVisible(false);
  m_row->setParticipatesInLayout(false);
  setRoot(std::move(row));
}

bool LivePlacesWidget::setPlaces(int places, bool dot) {
  const bool formChanged = std::exchange(m_dot, dot) != dot;
  if (formChanged) {
    requestUpdate();
  }
  const auto count = static_cast<std::size_t>(std::max(0, places));
  if (m_row == nullptr || count == m_views.size()) {
    return formChanged;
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
              if (!inside || m_look == Look::Capsules) { // a capsule's words change to what a press does
                requestUpdate();
              }
            },
            .redraw = [this] { requestRedraw(); },
        },
        m_look == Look::Capsules ? LivePlaceView::Form::Capsule : LivePlaceView::Form::Place
    ));
    m_views.back()->setAnimationManager(m_animations);
    m_nodes.push_back(m_row->addChild(m_views.back()->takeRoot()));
  }
  m_ended.resize(count);
  dropCapsules(count);
  sync();
  showRow();
  return true;
}

std::size_t LivePlacesWidget::firstPlace() const {
  if (m_options.atRest) {
    return 0;
  }
  const auto shown = std::ranges::find_if(m_views, [](const auto& view) { return view->face().has_value(); });
  return static_cast<std::size_t>(shown - m_views.begin());
}

void LivePlacesWidget::showRow() {
  const bool leaving = std::ranges::any_of(m_capsules, [](const Capsule& capsule) { return capsule.drawn > 0.0F; });
  const bool shows = leaving || firstPlace() < m_views.size();
  m_row->setVisible(shows);
  m_row->setParticipatesInLayout(shows);
}

float LivePlacesWidget::placeWidth() const noexcept {
  if (m_dot) {
    return m_look == Look::Capsules ? Tokens::sizeControlS : bar_fixed_start::kDot;
  }
  return m_look == Look::Capsules ? Tokens::componentIslandCenterRestWidth : bar_fixed_start::kPlace;
}

float LivePlacesWidget::gap() const noexcept {
  return m_look == Look::Capsules ? Tokens::spaceP8 : bar_fixed_start::kGap;
}

void LivePlacesWidget::doLayout(Renderer& renderer, float containerWidth, float /*containerHeight*/) {
  if (m_row == nullptr) {
    return;
  }
  if (m_look == Look::Capsules) {
    const int places = std::max(0, menuBarPlaces(containerWidth / std::max(0.1F, m_contentScale), m_besideStats));
    setPlaces(std::max(1, places), places == 0);
    m_row->setSize(m_row->width(), Tokens::sizeControlS * m_contentScale);
    layoutCapsules(renderer);
    return;
  }
  const auto count = static_cast<float>(m_views.size() - firstPlace());
  const float width = count > 0.0F ? count * (placeWidth() + gap()) - gap() : 0.0F;
  m_row->setSize(std::round(width * m_contentScale), count > 0.0F ? Tokens::sizeControlL * m_contentScale : 0.0F);
  layoutViews(renderer);
}

void LivePlacesWidget::dropCapsules(std::size_t count) {
  for (std::size_t i = count; i < m_capsules.size(); ++i) {
    if (m_animations != nullptr) {
      m_animations->cancel(m_capsules[i].id);
    }
  }
  m_capsules.resize(count);
}

void LivePlacesWidget::layoutCapsules(Renderer& renderer) {
  const float height = m_row->height();
  const float widest = std::round(placeWidth() * m_contentScale);
  const bool jump = m_animations == nullptr || m_dot || !std::exchange(m_capsulesShown, true);
  for (std::size_t i = 0; i < m_capsules.size(); ++i) {
    LivePlaceView& view = *m_views[i];
    Capsule& capsule = m_capsules[i];
    float to = 0.0F;
    if (view.face().has_value()) {
      to = m_dot ? widest : std::min(widest, view.pillWidth(renderer));
      if (view.hovered()) {
        to = std::max(to, capsule.goal); // never away from under the pointer
      }
    }
    // An emptied one keeps the layout of its last words while it closes.
    view.layout(renderer, m_nodes[i]->x(), to > 0.0F ? to : std::max(capsule.goal, height), height);
    if (jump) {
      if (m_animations != nullptr) {
        m_animations->cancel(std::exchange(capsule.id, 0));
      }
      capsule.drawn = to;
    } else if (std::abs(to - capsule.goal) >= 0.5F) {
      capsule.id = m_animations->drive(
          capsule.id, capsule.drawn, to, Style::spring(to > capsule.drawn ? Tokens::springMorph : Tokens::springCollapse),
          [this, i](float v) {
            m_capsules[i].drawn = std::max(0.0F, v);
            resizeLaidOut(placeCapsules(), m_row->height());
          },
          [this, i] {
            m_capsules[i].id = 0;
            requestUpdate();
          },
          this, 0.0F, Unit::Px
      );
    }
    capsule.goal = to;
  }
  m_row->setSize(placeCapsules(), height);
}

float LivePlacesWidget::placeCapsules() {
  const float height = std::max(1.0F, m_row->height());
  float x = 0.0F;
  for (std::size_t i = 0; i < m_capsules.size(); ++i) {
    const float width = m_capsules[i].drawn;
    // The gap comes and goes with the capsule after it.
    if (x > 0.0F) {
      x += gap() * m_contentScale * std::min(1.0F, width / height);
    }
    m_views[i]->stretch(x, width);
    x += width;
  }
  return std::round(x);
}

void LivePlacesWidget::layoutViews(Renderer& renderer) {
  if (m_look == Look::Capsules) {
    layoutCapsules(renderer);
    return;
  }
  const float step = (placeWidth() + gap()) * m_contentScale;
  const std::size_t first = firstPlace();
  for (std::size_t i = first; i < m_views.size(); ++i) {
    m_views[i]->layout(
        renderer, std::round(static_cast<float>(i - first) * step), std::round(placeWidth() * m_contentScale),
        m_row->height()
    );
  }
}

void LivePlacesWidget::doUpdate(Renderer& renderer) {
  if (m_row == nullptr || m_views.empty()) {
    return;
  }
  sync();
  showRow(); // the bar lays its widgets out after each update, so the row takes its new width there
  layoutViews(renderer);
}

void LivePlacesWidget::sync() {
  std::vector<std::string> running;
  std::size_t firm = 0; // a call, a recording and the timers come first in the list
  if (m_activities != nullptr) {
    for (const LiveActivity& item : m_activities->items()) {
      // A ringing call takes the whole width of its card, over everything; it moves in once it is answered.
      if (!item.overFullscreen) {
        firm += (item.since.has_value() || item.timers.has_value()) && firm == running.size() ? 1 : 0;
        running.push_back(item.key);
      }
    }
  }
  m_rest = restFaces();
  std::vector<std::optional<LivePlaceFace>> resting(m_views.size());
  std::vector<bool> rests(m_views.size());
  std::optional<std::size_t> held;
  for (std::size_t i = 0; i < m_views.size(); ++i) {
    if (i < m_rest.size()) {
      resting[i] = m_rest[i].face;
    }
    // With nothing said at rest every place counts as taken alike, so what runs starts beside the symbols.
    rests[i] = resting[i].has_value() || !m_options.atRest;
    if (m_views[i]->hovered()) {
      held = i;
    }
  }
  (void)m_places.sync(running, rests, held, firm);

  // What rests moves on to an empty place while a running thing has its own, the most useful first.
  std::vector<std::size_t> pushed;
  for (std::size_t i = 0; i < std::min(m_rest.size(), m_views.size()); ++i) {
    if (!m_places.places()[i].key.empty()) {
      pushed.push_back(i);
    }
  }
  const std::size_t base = m_rest.size();
  m_rest.resize(std::max(base, m_views.size()));
  auto next = pushed.begin();
  for (std::size_t i = base; i < m_views.size() && next != pushed.end(); ++i) {
    if (m_places.places()[i].key.empty()) {
      resting[i] = resting[*next];
      m_rest[i] = m_rest[*next];
      ++next;
    }
  }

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
      face->opens = true;
    }
    if (const LiveActivity* item = itemAt(i); item != nullptr && face.has_value()) {
      // "On call, 12:04" and "40% of 412" have no room beside the count, and "On call, 1:12:04" has none at all.
      std::string value = item->timers.has_value()
          ? live_activity::timerText(item->timers->first, countdown::Clock::now())
          : runningPillFace(*item).subtitle;
      if (!value.empty() && (face->more > 0 || (item->since.has_value() && value.size() > std::string_view("12:04").size()))) {
        face->subtitle = std::move(value);
      }
    }
    if (m_dot && face.has_value()) {
      face->opens = true;
      if (face->tooltip.empty()) {
        face->tooltip = face->subtitle.empty() ? face->title : face->title + "\n" + face->subtitle;
      }
    }
    changed = m_views[i]->show(std::move(face)) || changed;
  }
  if (changed) {
    requestRedraw();
  }
  count();
}

// The next moment the time of a timer reads differently.
void LivePlacesWidget::count() {
  std::optional<std::chrono::milliseconds> wait;
  for (std::size_t i = 0; i < m_views.size() && !wait.has_value(); ++i) {
    if (const LiveActivity* item = itemAt(i); item != nullptr) {
      wait = live_activity::untilNextText(*item, countdown::Clock::now());
    }
  }
  if (!wait.has_value()) {
    m_second.stop();
    return;
  }
  m_second.start(*wait, [this] {
    requestUpdate();
    count(); // a hidden bar takes no update, and must count on when it shows
  });
}

const LiveActivity* LivePlacesWidget::itemAt(std::size_t place) const {
  if (m_activities == nullptr || place >= m_places.places().size() || m_places.places()[place].key.empty()) {
    return nullptr;
  }
  return m_activities->find(m_places.places()[place].key);
}

const Node* LivePlacesWidget::panelSource(std::string_view panelId) const {
  for (std::size_t i = 0; i < m_nodes.size(); ++i) {
    if (const LiveActivity* item = itemAt(i); item != nullptr && item->panel == panelId) {
      return m_nodes[i];
    }
  }
  return nullptr;
}

LivePlaceFace LivePlacesWidget::liveFace(const LiveActivity& item) const {
  if (m_look == Look::Capsules) {
    return runningPillFace(item);
  }
  return runningPlaceFace(item);
}

std::vector<LiveFaces::Shown> LivePlacesWidget::restFaces() {
  std::vector<LiveFaces::Shown> out;
  if (m_views.empty() || !m_options.atRest) {
    return out;
  }
  auto left = m_faces.left();
  if (m_look == Look::Capsules) {
    auto ahead = m_faces.ahead();
    // One capsule: what is about to happen, else what the user left.
    if (left.has_value() && (m_views.size() > 1 || !ahead.has_value() || !ahead->pressing)) {
      out.push_back(*std::move(left));
    }
    if (ahead.has_value() && out.size() < m_views.size()) {
      out.push_back(*std::move(ahead));
    }
    return out;
  }
  auto weather = weatherFace();
  auto event = eventFace();
  auto focus = m_faces.focus();
  const bool atHand = event.has_value() && center_pick::eventAtHand(m_calendar->snapshot().events, std::chrono::system_clock::now()) != nullptr;
  const live_rest::Have have{
      .left = left.has_value(), .weather = weather.has_value(), .event = event.has_value(), .eventAtHand = atHand,
      .focusOn = focus.pressing,
  };
  for (const live_rest::Rest rest : live_rest::plan(m_views.size(), have)) {
    switch (rest) {
    case live_rest::Rest::Left: out.push_back(LiveFaces::twoLines(*std::move(left))); break;
    case live_rest::Rest::Weather:
      out.push_back({.face = *std::move(weather), .open = [this] { requestPanelToggle("control-center", "weather"); }, .act = {}});
      break;
    case live_rest::Rest::Event:
      out.push_back({.face = *std::move(event), .open = [this] { requestPanelToggle("calendar"); }, .act = {}});
      break;
    case live_rest::Rest::Focus: out.push_back(LiveFaces::twoLines(std::move(focus))); break;
    }
  }
  return out;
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
    const std::string at = formatIsoTime(hour.timeIso, localeSettings(m_config.config()).timeFormat.c_str());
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
        "live-activity.event-at", "day", day, "time", formatLocalUnixTime(start, localeSettings(m_config.config()).timeFormat)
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
  if (m_dot) {
    requestPanelToggle("live");
    return;
  }
  if (const LiveActivity* item = itemAt(place); item != nullptr) {
    if (m_places.countPlace() == place) {
      requestPanelToggle("live"); // the place that says "+1": all of them
    } else if (!item->panel.empty()) {
      requestPanelToggle(item->panel);
    } else if (item->open) {
      item->open(m_output);
    }
    return;
  }
  if (const auto open = restAction(place, &LiveFaces::Shown::open); open) {
    open();
    requestUpdate();
  }
}

void LivePlacesWidget::act(std::size_t place) {
  if (const LiveActivity* item = itemAt(place); item != nullptr && item->action) {
    // A copy: the action can end the thing, which replaces the list this one is in.
    const auto action = item->action;
    action();
    return;
  }
  if (const auto act = restAction(place, &LiveFaces::Shown::act); act) {
    act();
    requestUpdate();
  }
}

// What a press does on a place that rests; empty while a thing runs, or has just ended, in it.
std::function<void()> LivePlacesWidget::restAction(std::size_t place, std::function<void()> LiveFaces::Shown::* action) const {
  if (place >= m_places.places().size() || !m_places.places()[place].key.empty() || place >= m_rest.size()) {
    return {};
  }
  return m_rest[place].*action;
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
