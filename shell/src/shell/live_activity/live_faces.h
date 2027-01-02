#pragma once

#include "core/timer_manager.h"
#include "shell/live_activity/center_pick.h"
#include "shell/live_activity/live_place_view.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

class CalendarService;
class ClipboardService;
class ConfigService;
class LeftBehind;
class LiveActivities;
class MprisService;
class NotificationManager;
class WeatherService;

// What the live pills and places of every bar say while nothing the user started runs (center_pick.h ranks it), and what
// a press on it does. One per widget.
class LiveFaces {
public:
  // One switch per kind; a kind that is off makes room for the next one.
  struct Options {
    bool codes = true;
    bool downloads = true;
    bool song = true;
    bool files = true;
    bool events = true;
    bool weather = true;
  };

  struct Services {
    const LiveActivities* activities = nullptr;
    LeftBehind* left = nullptr;
    MprisService* mpris = nullptr;
    WeatherService* weather = nullptr;
    CalendarService* calendar = nullptr;
    NotificationManager* notifications = nullptr;
    ClipboardService* clipboard = nullptr;
  };

  struct Hooks {
    std::function<void()> changed; // ask again: a press changed something, or a minute passed
    std::function<void(std::string_view panel, std::string_view page)> panel;
  };

  struct Shown {
    LivePlaceFace face;
    std::function<void()> open;
    std::function<void()> act;
    bool pressing = false; // an event at hand, rain, a running Focus: it goes before what the user left
  };

  // For a place with two lines: the first takes the name with its value, the second the detail.
  [[nodiscard]] static Shown twoLines(Shown shown);

  LiveFaces(Services services, ConfigService& config, Options options, Hooks hooks);
  // Whether `changed` comes on each minute; on at first. A card that is not shown turns it off.
  void setMinutes(bool on);
  // A song that plays shows in the clock; only a paused one is left behind.
  void setClockPlays(bool on) noexcept { m_clockPlays = on; }

  // The most useful thing the user left; none when there is nothing.
  [[nodiscard]] std::optional<Shown> left();
  // What is ahead. There is always something: with nothing planned, a Focus one press away.
  [[nodiscard]] std::optional<Shown> ahead();
  // The more urgent of the two, for a bar with one pill (center_pick::leftFirst).
  [[nodiscard]] std::optional<Shown> both();
  // A login code or a finished download waits: worth a "+1" beside a running thing.
  [[nodiscard]] bool fresh();
  // The Focus that is on, or the offer of one.
  [[nodiscard]] Shown focus();

private:
  [[nodiscard]] std::optional<Shown> take(std::optional<LivePlaceFace> face);
  [[nodiscard]] std::optional<LivePlaceFace> leftFace();
  [[nodiscard]] std::optional<LivePlaceFace> aheadFace();
  // The Focus that is on: with an end it counts down and can be stopped; without one only its name.
  [[nodiscard]] std::optional<LivePlaceFace> focusOn();
  // A press on `face` starts a Focus, or opens `page` of `panel` (`opens` says so) while one is on.
  [[nodiscard]] LivePlaceFace offerFocus(LivePlaceFace face, std::string panel, std::string page, const char* opens);
  void openEvent(const std::string& url);
  // Someone else sees the screen: what a pill holds stays, its names do not.
  [[nodiscard]] bool watched() const;
  [[nodiscard]] LivePlaceFace plainFocus();
  [[nodiscard]] std::optional<LivePlaceFace> weatherFace() const;
  [[nodiscard]] std::string clock(std::int64_t unixTime) const;
  [[nodiscard]] std::string fileTime(std::int64_t unixTime) const;
  void waitForMinute();

  Services m_services;
  ConfigService& m_config;
  Options m_options;
  Hooks m_hooks;
  // What a press on the face being made and on its button do.
  std::function<void()> m_open;
  std::function<void()> m_act;
  center_pick::LeftFace m_leftKind = center_pick::LeftFace::None; // of the last left()
  center_pick::AheadFace m_aheadKind = center_pick::AheadFace::None;
  bool m_focusRuns = false; // the last ahead() is a Focus with an end
  bool m_pressing = false;
  bool m_clockPlays = false;
  bool m_copied = false; // the code was just copied: the check stays a moment
  Timer m_copiedEnd;
  Timer m_minute;
};
