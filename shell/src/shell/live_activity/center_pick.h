#pragma once

#include "calendar/calendar_types.h"
#include "shell/live_activity/live_rest_faces.h"
#include "system/weather_service.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// What the live pills beside the center clock say (rulebook 08). With the stats before the clock there is one, after it,
// for both what the user left and what is ahead (leftFirst). A user can put a second one before the clock: then that one
// is what the user left and the one after it what is ahead. Each always shows its single most useful thing; what the
// user started beats what is only planned.
namespace center_pick {

  using Clock = std::chrono::system_clock;

  // --- what the user left

  inline constexpr std::chrono::minutes kCodeLife{2};
  inline constexpr std::chrono::minutes kDownloadLife{5};
  // A paused song stays that long: the pill is where it is resumed.
  inline constexpr std::chrono::minutes kPausedLife{5};

  struct Left {
    std::optional<Clock::time_point> code;     // a login code arrived then and was not copied yet
    std::optional<Clock::time_point> download; // the newest finished download, not opened yet
    bool playing = false;
    std::optional<Clock::time_point> paused; // when the song stopped
    bool file = false;                       // there is a last file
    bool weather = false;
  };
  enum class LeftFace : std::uint8_t { None, Code, Download, Song, File, Weather };

  [[nodiscard]] inline LeftFace pickLeft(const Left& left, Clock::time_point now) {
    const auto within = [now](const std::optional<Clock::time_point>& at, std::chrono::minutes life) {
      return at.has_value() && now - *at < life;
    };
    if (within(left.code, kCodeLife)) {
      return LeftFace::Code;
    }
    if (within(left.download, kDownloadLife)) {
      return LeftFace::Download;
    }
    if (left.playing || within(left.paused, kPausedLife)) {
      return LeftFace::Song;
    }
    return left.file ? LeftFace::File : left.weather ? LeftFace::Weather : LeftFace::None;
  }

  // --- what is ahead

  inline constexpr std::chrono::minutes kEventLead{60};
  inline constexpr std::chrono::minutes kEventTail{10};
  inline constexpr std::size_t kRainHours = 2;

  enum class AheadFace : std::uint8_t { None, Running, Event, Rain, Busy, FreeTill, WeatherTill, Dry, Focus };

  struct Ahead {
    AheadFace face = AheadFace::None;
    const CalendarEvent* event = nullptr; // Event, Busy (the one that began last), FreeTill
    Clock::time_point till{};             // Busy
    std::size_t hour = 0;                 // Rain, WeatherTill: the forecast hour of the change
  };

  // The timed event that starts within the lead or began within the tail; the one that starts first.
  [[nodiscard]] inline const CalendarEvent* eventAtHand(const std::vector<CalendarEvent>& events, Clock::time_point now) {
    const CalendarEvent* pick = nullptr;
    for (const CalendarEvent& event : events) {
      if (event.allDay || event.declined || event.end <= now || event.start > now + kEventLead
          || event.start + kEventTail <= now) {
        continue;
      }
      if (pick == nullptr || event.start < pick->start) {
        pick = &event;
      }
    }
    return pick;
  }

  // The midnight that ends the local day of `now`.
  [[nodiscard]] inline Clock::time_point dayEnd(Clock::time_point now) {
    const std::time_t at = Clock::to_time_t(now);
    std::tm local{};
    localtime_r(&at, &local);
    local.tm_hour = 0;
    local.tm_min = 0;
    local.tm_sec = 0;
    ++local.tm_mday;
    local.tm_isdst = -1;
    return Clock::from_time_t(std::mktime(&local));
  }

  // The next timed event that starts later on the local day `dayEnd` closes.
  [[nodiscard]] inline const CalendarEvent* laterToday(
      const std::vector<CalendarEvent>& events, Clock::time_point now, Clock::time_point dayEnd
  ) {
    const CalendarEvent* pick = nullptr;
    for (const CalendarEvent& event : events) {
      if (event.allDay || event.declined || event.start <= now || event.start >= dayEnd) {
        continue;
      }
      if (pick == nullptr || event.start < pick->start) {
        pick = &event;
      }
    }
    return pick;
  }

  // An event as long as a day is a trip or a holiday kept as a timed one: nobody sits in it.
  [[nodiscard]] inline bool meeting(const CalendarEvent& event) {
    return !event.allDay && !event.declined && event.end - event.start < std::chrono::hours(24);
  }

  // The meeting going on now and when the user is free of it: one that begins before the last ends keeps them.
  [[nodiscard]] inline std::optional<Ahead> busy(const std::vector<CalendarEvent>& events, Clock::time_point now) {
    Ahead pick{.face = AheadFace::Busy, .till = now};
    for (const CalendarEvent& event : events) {
      if (meeting(event) && event.start <= now && event.end > now
          && (pick.event == nullptr || event.start > pick.event->start)) {
        pick.event = &event;
      }
    }
    if (pick.event == nullptr) {
      return std::nullopt;
    }
    for (bool longer = true; std::exchange(longer, false);) {
      for (const CalendarEvent& event : events) {
        if (meeting(event) && event.start <= pick.till && event.end > pick.till) {
          pick.till = event.end;
          longer = true;
        }
      }
    }
    return pick;
  }

  // `running`: something the user started runs. `events`: none when no calendar is connected. `forecast` starts at the
  // current hour and is empty when no weather is known; `weatherNow` is its current code.
  [[nodiscard]] inline Ahead pickAhead(
      bool running, const std::vector<CalendarEvent>& events, std::int32_t weatherNow,
      std::span<const WeatherForecastHour> forecast, Clock::time_point now, Clock::time_point dayEnd
  ) {
    if (running) {
      return {.face = AheadFace::Running};
    }
    if (const CalendarEvent* event = eventAtHand(events, now); event != nullptr) {
      return {.face = AheadFace::Event, .event = event};
    }
    const auto change = forecast.empty() ? std::nullopt : live_rest::nextChange(weatherNow, forecast);
    if (change.has_value() && *change <= kRainHours && live_rest::wet(forecast[*change].weatherCode)) {
      return {.face = AheadFace::Rain, .hour = *change};
    }
    if (const auto meeting = busy(events, now); meeting.has_value()) {
      return *meeting;
    }
    if (const CalendarEvent* event = laterToday(events, now, dayEnd); event != nullptr) {
      return {.face = AheadFace::FreeTill, .event = event};
    }
    if (change.has_value()) {
      return {.face = AheadFace::WeatherTill, .hour = *change};
    }
    if (!forecast.empty()) {
      return {.face = AheadFace::Dry};
    }
    return {.face = AheadFace::Focus};
  }

  // One pill for both (user, 2026-12-25: "the most urgent one showing"): whether what the user left goes before what is
  // ahead. A login code, an event at hand or the Focus that runs, a finished download or the song, rain on the way, a
  // meeting that goes on, the last file. The offer of a Focus and the weather show only when there is not even a file.
  [[nodiscard]] inline bool leftFirst(LeftFace left, AheadFace ahead, bool focusRuns) {
    switch (left) {
    case LeftFace::Code: return true;
    case LeftFace::Download:
    case LeftFace::Song: return ahead != AheadFace::Event && !focusRuns;
    case LeftFace::File:
      return ahead != AheadFace::Event && !focusRuns && ahead != AheadFace::Rain && ahead != AheadFace::Busy;
    case LeftFace::Weather:
    case LeftFace::None: break;
    }
    return false;
  }

  // The idle words of the pill ahead change at most this often: they are for a glance, not for watching.
  inline constexpr std::chrono::minutes kIdleHold{5};

} // namespace center_pick
