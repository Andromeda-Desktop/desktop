#include "shell/live_activity/live_faces.h"

#include "calendar/calendar_service.h"
#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "dbus/mpris/mpris_service.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"
#include "shell/live_activity/left_behind.h"
#include "shell/live_activity.h"
#include "system/weather_service.h"
#include "time/time_format.h"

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

} // namespace

LiveFaces::LiveFaces(Services services, ConfigService& config, Options options, Hooks hooks)
    : m_services(services), m_config(config), m_options(options), m_hooks(std::move(hooks)) {
  waitForMinute();
}

void LiveFaces::setMinutes(bool on) {
  if (!on) {
    m_minute.stop();
  } else if (!m_minute.active()) {
    waitForMinute();
  }
}

// Times move on the minute; nothing wakes in between.
void LiveFaces::waitForMinute() {
  const auto now = Time::now().time_since_epoch();
  const auto rest = std::chrono::ceil<std::chrono::milliseconds>(std::chrono::floor<std::chrono::minutes>(now) + std::chrono::minutes(1) - now);
  m_minute.start(rest + std::chrono::milliseconds(20), [this] {
    m_hooks.changed();
    waitForMinute();
  });
}

std::optional<LiveFaces::Shown> LiveFaces::take(std::optional<LivePlaceFace> face) {
  auto open = std::exchange(m_open, {});
  auto act = std::exchange(m_act, {});
  const bool pressing = std::exchange(m_pressing, false);
  if (!face.has_value()) {
    return std::nullopt;
  }
  return Shown{.face = *std::move(face), .open = std::move(open), .act = std::move(act), .pressing = pressing};
}

LiveFaces::Shown LiveFaces::twoLines(Shown shown) {
  LivePlaceFace& face = shown.face;
  if (!face.subtitle.empty() && !face.actionGlyph.empty()) {
    face.detail.clear(); // beside a button the name and its value take a line each
  } else {
    if (!face.subtitle.empty()) {
      face.title += " " + face.subtitle;
    }
    face.subtitle = std::exchange(face.detail, {});
  }
  face.hoverTitle.clear();
  return shown;
}

std::optional<LiveFaces::Shown> LiveFaces::left() { return take(leftFace()); }

std::optional<LiveFaces::Shown> LiveFaces::ahead() { return take(aheadFace()); }

std::optional<LiveFaces::Shown> LiveFaces::both() {
  std::optional<Shown> left = this->left();
  std::optional<Shown> ahead = this->ahead();
  if (!left.has_value() || !ahead.has_value()) {
    return left.has_value() ? std::move(left) : std::move(ahead);
  }
  return center_pick::leftFirst(m_leftKind, m_aheadKind, m_focusRuns) ? std::move(left) : std::move(ahead);
}

bool LiveFaces::fresh() {
  (void)left();
  return m_leftKind == LeftFace::Code || m_leftKind == LeftFace::Download;
}

LiveFaces::Shown LiveFaces::focus() { return *take(plainFocus()); }

bool LiveFaces::watched() const { return m_services.activities != nullptr && m_services.activities->watched(); }

std::optional<LivePlaceFace> LiveFaces::focusOn() {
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
      .detail = i18n::tr("live-pill.focus-muted"),
  };
  if (const auto until = m_services.notifications->focus().active()->untilEpochSec; until.has_value()) {
    m_pressing = true;
    m_act = [this] {
      m_services.notifications->endFocus();
      m_hooks.changed();
    };
    // Beside the time and the button there is room for about five letters: the symbol and the tooltip say which one.
    face.title = i18n::tr("live-pill.focus");
    face.tooltip = name;
    face.subtitle = i18n::tr("live-pill.minutes", "minutes", std::to_string((*until - now + 59) / 60));
    face.actionGlyph = "player-stop";
  }
  return face;
}

// A press on a pill with only words to show starts a Focus, unless one is on: that one is the user's own choice, and a
// press must not swap it for another (user, 2026-12-24). Then the pill opens what it speaks of.
LivePlaceFace LiveFaces::offerFocus(LivePlaceFace face, std::string panel, std::string page, const char* opens) {
  NotificationManager* notifications = m_services.notifications;
  face.opens = true;
  if (notifications == nullptr || notifications->doNotDisturb() || notifications->focus().find(kFocusId) == nullptr) {
    m_open = [this, panel = std::move(panel), page = std::move(page)] { m_hooks.panel(panel, page); };
    face.hoverTitle = i18n::tr(opens);
    return face;
  }
  m_open = [this, notifications] {
    if (!notifications->doNotDisturb()) { // one can have come on while the words were under the pointer
      (void)notifications->startFocus(kFocusId, std::time(nullptr) + kFocusMinutes * 60, "user");
    }
    m_hooks.changed();
  };
  face.hoverTitle = i18n::tr("live-pill.start-focus");
  if (face.tooltip.empty()) {
    face.tooltip = i18n::tr("live-pill.start-focus-tip", "minutes", std::to_string(kFocusMinutes));
  }
  return face;
}

LivePlaceFace LiveFaces::plainFocus() {
  if (auto on = focusOn(); on.has_value()) {
    return on->actionGlyph.empty() ? offerFocus(*std::move(on), "control-center", "detail-focus", "live-pill.show-focus")
                                   : *std::move(on);
  }
  return offerFocus(
      LivePlaceFace{
          .key = "focus",
          .glyph = "focus-2",
          .title = i18n::tr("live-pill.focus"),
          .subtitle = i18n::tr("live-pill.minutes", "minutes", std::to_string(kFocusMinutes)),
          .detail = i18n::tr("live-pill.focus-mutes"),
      },
      "control-center", "detail-focus", "live-pill.show-focus"
  );
}

void LiveFaces::openEvent(const std::string& url) {
  m_open = [this, url] {
    if (url.empty()) {
      m_hooks.panel("calendar", "");
    } else {
      (void)net::openInBrowser(url);
    }
  };
}

// The time of day, or the day when it was not today.
std::string LiveFaces::fileTime(std::int64_t unixTime) const {
  const bool today = formatLocalUnixTime(unixTime, "%F") == formatLocalUnixTime(std::time(nullptr), "%F");
  return today ? clock(unixTime) : formatLocalUnixTime(unixTime, "%a %e %b");
}

std::string LiveFaces::clock(std::int64_t unixTime) const {
  return formatLocalUnixTime(unixTime, localeSettings(m_config.config()).timeFormat);
}

std::optional<LivePlaceFace> LiveFaces::leftFace() {
  const bool watched = this->watched();
  const auto now = Time::now();
  if (m_copied) {
    m_leftKind = LeftFace::Code;
    return LivePlaceFace{.key = "code", .glyph = "check", .title = i18n::tr("live-pill.copied")};
  }
  const LeftBehind* left = m_services.left;
  std::optional<MprisPlayerInfo> player = m_options.song && m_services.mpris != nullptr ? m_services.mpris->activePlayer() : std::nullopt;
  if (player.has_value()
      && (player->title.empty() || (m_clockPlays && player->playbackStatus == PlaybackStatus::Playing))) {
    player.reset();
  }
  const bool playing = player.has_value() && player->playbackStatus == PlaybackStatus::Playing;
  std::optional<LivePlaceFace> weather = weatherFace();
  center_pick::Left facts{.playing = playing, .weather = weather.has_value()};
  if (left != nullptr) {
    if (player.has_value()) {
      facts.paused = left->songPaused();
    }
    if (m_options.codes && left->code().has_value() && !watched) {
      facts.code = left->code()->at;
    }
    if (m_options.downloads && left->download().has_value()) {
      facts.download = left->download()->at;
    }
    facts.file = m_options.files && left->file().has_value();
  }
  m_leftKind = center_pick::pickLeft(facts, now);
  switch (m_leftKind) {
  case LeftFace::Code:
    m_open = [this] {
      if (m_services.clipboard != nullptr && m_services.left->code().has_value()
          && m_services.clipboard->copySecretText(m_services.left->code()->code)) {
        m_copied = true;
        m_copiedEnd.start(kCopiedShown, [this] {
          m_copied = false;
          m_hooks.changed();
        });
        m_services.left->codeUsed();
      }
    };
    return LivePlaceFace{
        .key = "code",
        .glyph = "key",
        .title = left->code()->code,
        .detail = i18n::tr("live-pill.copy-code"),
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
        .detail = i18n::tr("live-pill.downloaded"),
        .hoverTitle = i18n::tr("live-pill.open"),
        .opens = true,
        .tooltip = watched ? std::string() : left->download()->path.filename().string(),
    };
  case LeftFace::Song:
    m_open = [this] { m_hooks.panel("control-center", "detail-media"); };
    m_act = [this, bus = player->busName] { (void)m_services.mpris->playPause(bus); };
    return LivePlaceFace{
        .key = "song",
        .glyph = "music",
        .title = watched ? i18n::tr("live-pill.song") : player->title,
        .detail = watched ? std::string() : joinedArtists(player->artists),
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
        .detail = i18n::tr("live-pill.last-opened", "time", fileTime(Time::to_time_t(left->file()->at))),
        .hoverTitle = i18n::tr("live-pill.open-again"),
        .opens = true,
        .tooltip = watched ? std::string() : left->file()->path.string(),
    };
  case LeftFace::Weather:
    m_open = [this] { m_hooks.panel("control-center", "weather"); };
    return weather;
  case LeftFace::None: break;
  }
  return std::nullopt;
}

std::optional<LivePlaceFace> LiveFaces::weatherFace() const {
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

std::optional<LivePlaceFace> LiveFaces::aheadFace() {
  static const std::vector<CalendarEvent> kNone;
  const CalendarService* calendar = m_services.calendar;
  const bool events = m_options.events && calendar != nullptr && calendar->enabled() && calendar->hasData();
  const WeatherService* weather = m_services.weather;
  const bool forecast = m_options.weather && weather != nullptr && weather->enabled() && weather->hasData();
  const auto hours = forecast ? std::span<const WeatherForecastHour>(weather->snapshot().forecastHours)
                              : std::span<const WeatherForecastHour>();
  const std::int32_t weatherNow = forecast ? weather->snapshot().current.weatherCode : 0;
  const auto pick = center_pick::pickAhead(
      false, events ? calendar->snapshot().events : kNone, weatherNow, hours, Time::now(), center_pick::dayEnd(Time::now())
  );
  m_aheadKind = pick.face;
  m_focusRuns = false;
  switch (pick.face) {
  case AheadFace::Event: {
    m_pressing = true;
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
    m_pressing = true;
    const WeatherForecastHour& hour = hours[pick.hour];
    m_open = [this] { m_hooks.panel("control-center", "weather"); };
    return LivePlaceFace{
        .key = "rain",
        .glyph = std::string(WeatherService::glyphForCode(hour.weatherCode, hour.isDay)),
        .title = WeatherService::shortDescriptionForCode(hour.weatherCode),
        .subtitle = formatIsoTime(hour.timeIso, localeSettings(m_config.config()).timeFormat.c_str()),
        .hoverTitle = i18n::tr("live-pill.show-weather"),
        .opens = true,
    };
  }
  default: break;
  }

  // Nothing runs and nothing is near. A timed Focus shows what is left of it; else the pill says how long the user is
  // busy, or how long it stays free or dry, and a press uses that time.
  if (auto on = focusOn(); on.has_value() && !on->actionGlyph.empty()) {
    m_focusRuns = true;
    return on;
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
    return offerFocus(
        LivePlaceFace{
            .key = "free",
            .glyph = "calendar-event",
            .title = i18n::tr("live-pill.free-till"),
            .subtitle = clock(Time::to_time_t(pick.event->start)),
        },
        "calendar", "", "live-pill.show-day"
    );
  case AheadFace::WeatherTill: {
    const bool wet = live_rest::wet(weatherNow);
    return offerFocus(
        LivePlaceFace{
            .key = "weather-till",
            .glyph = std::string(WeatherService::glyphForCode(weatherNow, weather->snapshot().current.isDay)),
            .title = wet ? i18n::tr("live-pill.till", "condition", WeatherService::shortDescriptionForCode(weatherNow))
                         : i18n::tr(weatherNow <= 1 ? "live-pill.clear-till" : "live-pill.dry-till"),
            .subtitle = formatIsoTime(hours[pick.hour].timeIso, localeSettings(m_config.config()).timeFormat.c_str()),
        },
        "control-center", "weather", "live-pill.show-weather"
    );
  }
  case AheadFace::Dry:
    return offerFocus(
        LivePlaceFace{
            .key = "dry",
            .glyph = std::string(WeatherService::glyphForCode(weatherNow, weather->snapshot().current.isDay)),
            .title = i18n::tr(live_rest::wet(weatherNow) ? "live-pill.wet-all-day" : "live-pill.dry"),
        },
        "control-center", "weather", "live-pill.show-weather"
    );
  default: return plainFocus();
  }
}
