#include "shell/bar/widgets/live_pill_widget.h"

#include "calendar/calendar_service.h"
#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "dbus/mpris/mpris_service.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"
#include "render/scene/node.h"
#include "shell/live_activity/left_behind.h"
#include "shell/live_activity/live_activity.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <utility>

namespace {

  using center_pick::AheadFace;
  using Time = center_pick::Clock;
  using center_pick::LeftFace;

  // The clock, both pills and their gaps take 496; the longest app pill ends at 356 on the start side, a full status row
  // needs less on the end side. A narrower bar keeps the clock alone, and its island shows what runs.
  constexpr float kNarrowestBar = 2.0F * (356.0F + 8.0F) + 496.0F;

  constexpr std::int64_t kFocusMinutes = 25;
  constexpr std::string_view kFocusId = "work";
  constexpr auto kCopiedShown = std::chrono::milliseconds(1500);

  std::string_view fileGlyph(const std::filesystem::path& path) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 14> kKinds{{
        {".png", "photo"}, {".jpg", "photo"}, {".jpeg", "photo"}, {".webp", "photo"}, {".svg", "photo"},
        {".mp4", "video"}, {".mkv", "video"}, {".webm", "video"}, {".mov", "video"},
        {".mp3", "music"}, {".flac", "music"}, {".ogg", "music"}, {".wav", "music"}, {".m4a", "music"},
    }};
    std::string end = path.extension().string();
    std::ranges::transform(end, end.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto kind = std::ranges::find(kKinds, end, &std::pair<std::string_view, std::string_view>::first);
    return kind != kKinds.end() ? kind->second : "file";
  }

  Time::time_point endOfToday() {
    const std::time_t now = Time::to_time_t(Time::now());
    std::tm local{};
    localtime_r(&now, &local);
    local.tm_hour = 0;
    local.tm_min = 0;
    local.tm_sec = 0;
    ++local.tm_mday;
    local.tm_isdst = -1;
    return Time::from_time_t(std::mktime(&local));
  }

} // namespace

LivePillWidget::LivePillWidget(Side side, Services services, ConfigService& config, wl_output* output, Options options)
    : m_side(side), m_services(services), m_config(config), m_output(output), m_options(options) {}

LivePillWidget::~LivePillWidget() = default;

void LivePillWidget::create() {
  m_view = std::make_unique<LivePlaceView>(
      m_contentScale,
      LivePlaceView::Callbacks{
          .open = [this] { open(); },
          .action = [this] { act(); },
          .hover = [this](bool) { requestUpdate(); }, // the words change to what a press does
          .redraw = [this] { requestRedraw(); },
      },
      LivePlaceView::Form::Pill
  );
  m_view->setAnimationManager(m_animations);
  setRoot(m_view->takeRoot());
  sync();
  waitForMinute();
}

bool LivePillWidget::vacant() const noexcept { return m_view == nullptr || !m_view->face().has_value(); }

void LivePillWidget::doLayout(Renderer& renderer, float containerWidth, float /*containerHeight*/) {
  if (m_view == nullptr) {
    return;
  }
  const bool fits = containerWidth >= kNarrowestBar * m_contentScale;
  root()->setVisible(fits);
  root()->setParticipatesInLayout(fits);
  if (!fits) {
    return;
  }
  // The root is the whole pill: the bar gives it no inset of its own.
  m_view->layout(
      renderer, root()->x(), std::round(Tokens::componentIslandCenterRestWidth * m_contentScale),
      std::round(Tokens::sizeControlM * m_contentScale)
  );
}

void LivePillWidget::doUpdate(Renderer& renderer) {
  if (m_view == nullptr) {
    return;
  }
  m_view->setAnimationManager(m_animations);
  sync();
  m_view->layout(renderer, root()->x(), root()->width(), root()->height());
}

void LivePillWidget::setCovered(bool covered) {
  if (std::exchange(m_covered, covered) != covered) {
    requestUpdate();
  }
}

void LivePillWidget::sync() {
  m_open = {};
  m_act = {};
  if (m_view->show(m_covered ? std::nullopt : m_side == Side::Left ? leftFace() : aheadFace())) {
    requestRedraw();
  }
}

// Times on the pill move on the minute; nothing wakes in between.
void LivePillWidget::waitForMinute() {
  const auto now = Time::now().time_since_epoch();
  const auto rest = std::chrono::ceil<std::chrono::milliseconds>(std::chrono::floor<std::chrono::minutes>(now) + std::chrono::minutes(1) - now);
  m_minute.start(rest + std::chrono::milliseconds(20), [this] {
    requestUpdate();
    waitForMinute();
  });
}

std::string LivePillWidget::clock(std::int64_t unixTime) const {
  return formatLocalUnixTime(unixTime, m_config.config().shell.timeFormat);
}

bool LivePillWidget::watched() const { return m_services.activities != nullptr && m_services.activities->watched(); }

std::optional<LivePlaceFace> LivePillWidget::leftFace() {
  const bool watched = this->watched();
  const auto now = Time::now();
  if (m_copied) {
    return LivePlaceFace{.key = "code", .glyph = "check", .title = i18n::tr("live-pill.copied")};
  }
  const LeftBehind* left = m_services.left;
  std::optional<MprisPlayerInfo> player = m_options.song && m_services.mpris != nullptr ? m_services.mpris->activePlayer() : std::nullopt;
  if (player.has_value() && player->title.empty()) {
    player.reset();
  }
  const bool playing = player.has_value() && player->playbackStatus == PlaybackStatus::Playing;
  const std::string songKey = player.has_value() ? player->busName + player->title : std::string();
  if (playing) {
    m_paused.reset();
    m_songKey = songKey;
  } else if (songKey != m_songKey || songKey.empty()) {
    m_paused.reset(); // paused before it ever played here: nothing the user left just now
    m_songKey = songKey;
  } else if (!m_paused.has_value() && player.has_value() && player->playbackStatus == PlaybackStatus::Paused) {
    m_paused = now;
  }
  std::optional<LivePlaceFace> weather = weatherFace();
  center_pick::Left facts{.playing = playing, .paused = m_paused, .weather = weather.has_value()};
  if (left != nullptr) {
    if (m_options.codes && left->code().has_value() && !watched) {
      facts.code = left->code()->at;
    }
    if (m_options.downloads && left->download().has_value()) {
      facts.download = left->download()->at;
    }
    facts.file = m_options.files && left->file().has_value();
  }
  switch (center_pick::pickLeft(facts, now)) {
  case LeftFace::Code:
    m_open = [this] {
      if (m_services.clipboard != nullptr && m_services.left->code().has_value()
          && m_services.clipboard->copySecretText(m_services.left->code()->code)) {
        m_copied = true;
        m_copiedEnd.start(kCopiedShown, [this] {
          m_copied = false;
          requestUpdate();
        });
        m_services.left->codeUsed();
      }
    };
    return LivePlaceFace{
        .key = "code",
        .glyph = "key",
        .title = left->code()->code,
        .hoverTitle = i18n::tr("live-pill.copy-code"),
        .opens = true,
        .tooltip = left->code()->from,
    };
  case LeftFace::Download:
    m_open = [this, path = left->download()->path] {
      (void)net::openFile(path.string());
      m_services.left->downloadUsed();
    };
    return LivePlaceFace{
        .key = "download-" + left->download()->path.string(),
        .glyph = "download",
        .title = watched ? i18n::tr("live-pill.download") : left->download()->path.stem().string(),
        .hoverTitle = i18n::tr("live-pill.open"),
        .opens = true,
        .tooltip = watched ? std::string() : left->download()->path.filename().string(),
    };
  case LeftFace::Song:
    m_open = [this] { requestPanelToggle("control-center", "detail-media"); };
    m_act = [this, bus = player->busName] { (void)m_services.mpris->playPause(bus); };
    return LivePlaceFace{
        .key = "song",
        .glyph = "music",
        .title = watched ? i18n::tr("live-pill.song") : player->title,
        .actionGlyph = playing ? "player-pause" : "player-play",
        .opens = true,
        .tooltip = watched ? std::string() : trackLine(player->title, joinedArtists(player->artists)),
    };
  case LeftFace::File:
    m_open = [path = left->file()->path] { (void)net::openFile(path.string()); };
    return LivePlaceFace{
        .key = "file-" + left->file()->path.string(),
        .glyph = std::string(fileGlyph(left->file()->path)),
        .title = watched ? i18n::tr("live-pill.file") : left->file()->path.stem().string(),
        .hoverTitle = i18n::tr("live-pill.open-again"),
        .opens = true,
        .tooltip = watched ? std::string() : left->file()->path.string(),
    };
  case LeftFace::Weather:
    m_open = [this] { requestPanelToggle("control-center", "weather"); };
    return weather;
  case LeftFace::None: break;
  }
  return std::nullopt;
}

std::optional<LivePlaceFace> LivePillWidget::weatherFace() const {
  if (!m_options.weather || m_services.weather == nullptr || !m_services.weather->enabled() || !m_services.weather->hasData()) {
    return std::nullopt;
  }
  const auto& current = m_services.weather->snapshot().current;
  return LivePlaceFace{
      .key = "weather",
      .glyph = std::string(WeatherService::glyphForCode(current.weatherCode, current.isDay)),
      .title = WeatherService::shortDescriptionForCode(current.weatherCode),
      .subtitle = std::format("{}°", std::lround(m_services.weather->displayTemperature(current.temperatureC))),
      .hoverTitle = i18n::tr("live-pill.show-weather"),
      .opens = true,
  };
}

std::optional<LivePlaceFace> LivePillWidget::focusFace() {
  const std::int64_t now = std::time(nullptr);
  const focus::Focus* on = m_services.notifications != nullptr ? m_services.notifications->focus().current(now) : nullptr;
  if (on == nullptr) {
    return std::nullopt;
  }
  const std::string name = watched() ? i18n::tr("live-pill.focus")
      : on->id == "dnd"              ? i18n::tr("control-center.detail.focus.dnd")
                                     : on->name;
  LivePlaceFace face{
      .key = "focus-on",
      .glyph = on->glyph.empty() ? "moon" : on->glyph,
      .title = name,
  };
  if (const auto until = m_services.notifications->focus().active()->untilEpochSec; until.has_value()) {
    m_act = [this] {
      m_services.notifications->endFocus();
      requestUpdate();
    };
    // Beside the time and the button there is room for about five letters: the symbol and the tooltip say which one.
    face.title = i18n::tr("live-pill.focus");
    face.tooltip = name;
    face.subtitle = i18n::tr("live-pill.minutes", "minutes", std::to_string((*until - now + 59) / 60));
    face.actionGlyph = "player-stop";
  }
  return face;
}

std::optional<LivePlaceFace> LivePillWidget::aheadFace() {
  static const std::vector<CalendarEvent> kNone;
  // Calls and recordings live in the clock itself; everything else the user started runs here.
  const LiveActivity* running = nullptr;
  std::size_t waiting = 0;
  if (m_services.activities != nullptr) {
    for (const LiveActivity& item : m_services.activities->items()) {
      if (item.overFullscreen || item.since.has_value()) {
        continue;
      }
      if (running == nullptr) {
        running = &item;
      } else {
        // The one that shows keeps the pill until it ends.
        ++waiting;
        if (m_view->face().has_value() && m_view->face()->key == item.key) {
          running = &item;
        }
      }
    }
  }
  const CalendarService* calendar = m_services.calendar;
  const bool events = m_options.events && calendar != nullptr && calendar->enabled() && calendar->hasData();
  const WeatherService* weather = m_services.weather;
  const bool forecast = m_options.weather && weather != nullptr && weather->enabled() && weather->hasData();
  const auto hours = forecast ? std::span<const WeatherForecastHour>(weather->snapshot().forecastHours)
                              : std::span<const WeatherForecastHour>();
  const std::int32_t weatherNow = forecast ? weather->snapshot().current.weatherCode : 0;
  const auto pick = center_pick::pickAhead(
      running != nullptr, events ? calendar->snapshot().events : kNone, weatherNow, hours, Time::now(), endOfToday()
  );
  std::optional<LivePlaceFace> focusOn = focusFace();
  // A press on a pill with only words to show starts a Focus, unless one is on: that one is the user's own choice, and a
  // press must not swap it for another (user, 2026-12-24). Then the pill opens what it speaks of.
  const auto focusOffer = [this, on = focusOn.has_value()](LivePlaceFace face, std::string panel, std::string tab, const char* opens) {
    if (on || m_services.notifications == nullptr || m_services.notifications->focus().find(kFocusId) == nullptr) {
      m_open = [this, panel = std::move(panel), tab = std::move(tab)] { requestPanelToggle(panel, tab); };
      face.hoverTitle = i18n::tr(opens);
      face.opens = true;
      return face;
    }
    m_open = [this] {
      if (!m_services.notifications->doNotDisturb()) { // one can have come on while the words were under the pointer
        (void)m_services.notifications->startFocus(kFocusId, std::time(nullptr) + kFocusMinutes * 60, "user");
      }
      requestUpdate();
    };
    face.hoverTitle = i18n::tr("live-pill.start-focus");
    if (face.tooltip.empty()) {
      face.tooltip = i18n::tr("live-pill.start-focus-tip", "minutes", std::to_string(kFocusMinutes));
    }
    face.opens = true;
    return face;
  };

  const auto openEvent = [this](const std::string& url) {
    m_open = [this, url] {
      if (url.empty()) {
        requestPanelToggle("calendar");
      } else {
        (void)net::openInBrowser(url);
      }
    };
  };

  switch (pick.face) {
  case AheadFace::Running: {
    if (running->open) {
      m_open = [this, open = running->open] { open(m_output); };
    }
    m_act = running->action;
    LivePlaceFace face{
        .key = running->key,
        .glyph = running->glyph,
        .title = running->placeTitle.empty() ? running->title : running->placeTitle,
        .progress = running->progress,
        .actionGlyph = running->action ? running->actionGlyph : std::string(),
        .actionDestructive = running->actionDestructive,
        .more = waiting,
        .opens = static_cast<bool>(running->open),
        .tooltip = running->subtitle.empty() ? running->title : running->title + "\n" + running->subtitle,
    };
    if (running->progress.has_value()) {
      face.subtitle = std::format("{}%", std::lround(std::clamp(*running->progress, 0.0F, 1.0F) * 100.0F));
    }
    return face;
  }
  case AheadFace::Event: {
    const CalendarEvent& event = *pick.event;
    const bool joins = !event.url.empty();
    openEvent(event.url);
    const bool watched = this->watched();
    return LivePlaceFace{
        .key = "event-" + event.id,
        .glyph = "calendar-event",
        .title = watched ? i18n::tr("live-pill.event") : event.title,
        .subtitle = event.start <= Time::now() ? i18n::tr("live-pill.now") : clock(Time::to_time_t(event.start)),
        .hoverTitle = i18n::tr(joins ? "live-pill.join" : "live-pill.show-day"),
        .opens = true,
        .tooltip = watched ? std::string() : event.location.empty() ? event.title : event.title + "\n" + event.location,
    };
  }
  case AheadFace::Rain: {
    const WeatherForecastHour& hour = hours[pick.hour];
    m_open = [this] { requestPanelToggle("control-center", "weather"); };
    return LivePlaceFace{
        .key = "rain",
        .glyph = std::string(WeatherService::glyphForCode(hour.weatherCode, hour.isDay)),
        .title = WeatherService::shortDescriptionForCode(hour.weatherCode),
        .subtitle = formatIsoTime(hour.timeIso, m_config.config().shell.timeFormat.c_str()),
        .hoverTitle = i18n::tr("live-pill.show-weather"),
        .opens = true,
    };
  }
  default: break;
  }

  // Nothing runs and nothing is near. A timed Focus shows what is left of it; else the pill says how long the user is
  // busy, or how long it stays free or dry, and a press uses that time.
  if (focusOn.has_value() && !focusOn->actionGlyph.empty()) {
    return focusOn;
  }
  switch (pick.face) {
  case AheadFace::Busy:
    openEvent(pick.event->url);
    return LivePlaceFace{
        .key = "busy",
        .glyph = "calendar-event",
        .title = i18n::tr("live-pill.busy-till"),
        .subtitle = clock(Time::to_time_t(pick.till)),
        .hoverTitle = i18n::tr(pick.event->url.empty() ? "live-pill.show-day" : "live-pill.join"),
        .opens = true,
        .tooltip = watched() ? std::string() : pick.event->title,
    };
  case AheadFace::FreeTill:
    return focusOffer(
        LivePlaceFace{
            .key = "free",
            .glyph = "calendar-event",
            .title = i18n::tr("live-pill.free-till"),
            .subtitle = clock(Time::to_time_t(pick.event->start)),
        },
        "calendar", {}, "live-pill.show-day"
    );
  case AheadFace::WeatherTill: {
    const bool wet = live_rest::wet(weatherNow);
    return focusOffer(
        LivePlaceFace{
            .key = "weather-till",
            .glyph = std::string(WeatherService::glyphForCode(weatherNow, weather->snapshot().current.isDay)),
            .title = wet ? i18n::tr("live-pill.till", "condition", WeatherService::shortDescriptionForCode(weatherNow))
                         : i18n::tr(weatherNow <= 1 ? "live-pill.clear-till" : "live-pill.dry-till"),
            .subtitle = formatIsoTime(hours[pick.hour].timeIso, m_config.config().shell.timeFormat.c_str()),
        },
        "control-center", "weather", "live-pill.show-weather"
    );
  }
  case AheadFace::Dry:
    return focusOffer(
        LivePlaceFace{
            .key = "dry",
            .glyph = std::string(WeatherService::glyphForCode(weatherNow, weather->snapshot().current.isDay)),
            .title = i18n::tr(live_rest::wet(weatherNow) ? "live-pill.wet-all-day" : "live-pill.dry"),
        },
        "control-center", "weather", "live-pill.show-weather"
    );
  default:
    return focusOffer(
        focusOn.has_value() ? *std::move(focusOn)
                            : LivePlaceFace{
                                  .key = "focus",
                                  .glyph = "focus-2",
                                  .title = i18n::tr("live-pill.focus"),
                                  .subtitle = i18n::tr("live-pill.minutes", "minutes", std::to_string(kFocusMinutes)),
                              },
        "control-center", "detail-focus", "live-pill.show-focus"
    );
  }
}

void LivePillWidget::open() {
  if (const auto open = m_open; open) { // a copy: what it opens can bring a new face, and with it a new action
    open();
    requestUpdate();
  }
}

void LivePillWidget::act() {
  if (const auto act = m_act; act) {
    act();
    requestUpdate();
  }
}

std::string LivePillWidget::describe() const {
  if (vacant()) {
    return "-";
  }
  const LivePlaceFace& face = *m_view->face();
  return face.title + "|" + face.subtitle + "|" + face.actionGlyph;
}
