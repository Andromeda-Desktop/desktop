#pragma once

#include "core/timer_manager.h"
#include "shell/bar/widget.h"
#include "shell/live_activity/center_pick.h"
#include "shell/live_activity/live_place_view.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class CalendarService;
class ClipboardService;
class ConfigService;
class LeftBehind;
class LiveActivities;
class MprisService;
class NotificationManager;
class WeatherService;
struct LiveActivity;
struct wl_output;

// The two pills beside the center clock (center_pick.h ranks what they say): `live_left` before it holds what the user
// left, `live_ahead` after it what is ahead. Both keep the clock's width whatever they say, so nothing beside them moves.
class LivePillWidget : public Widget {
public:
  enum class Side : std::uint8_t { Left, Ahead };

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

  LivePillWidget(Side side, Services services, ConfigService& config, wl_output* output, Options options);
  ~LivePillWidget() override;

  void create() override;
  [[nodiscard]] bool isWholeIsland() const noexcept override { return true; }
  [[nodiscard]] bool noGapAroundMe() const noexcept override { return true; }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  // Nothing to say: the pill keeps its room, so the clock stays in the middle, and draws nothing.
  [[nodiscard]] bool vacant() const noexcept override;
  // The center island is open over the pill, which steps back until it closes.
  void setCovered(bool covered);
  // "title|value|button", or "-" while it says nothing.
  [[nodiscard]] std::string describe() const;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  [[nodiscard]] std::optional<LivePlaceFace> leftFace();
  [[nodiscard]] std::optional<LivePlaceFace> aheadFace();
  [[nodiscard]] std::optional<LivePlaceFace> weatherFace() const;
  // The Focus that is on: with an end it counts down and can be stopped; without one only its name.
  [[nodiscard]] std::optional<LivePlaceFace> focusFace();
  // Someone else sees the screen: what a pill holds stays, its names do not.
  [[nodiscard]] bool watched() const;
  [[nodiscard]] std::string clock(std::int64_t unixTime) const;
  void open();
  void act();
  void waitForMinute();

  Side m_side;
  Services m_services;
  ConfigService& m_config;
  wl_output* m_output = nullptr;
  Options m_options;
  std::unique_ptr<LivePlaceView> m_view;
  // What a press on the pill and on its button do, for the face it shows.
  std::function<void()> m_open;
  std::function<void()> m_act;
  std::string m_songKey; // the player and track the pause time belongs to
  std::optional<center_pick::Clock::time_point> m_paused;
  bool m_covered = false;
  bool m_copied = false; // the code was just copied: the check stays a moment
  Timer m_copiedEnd;
  Timer m_minute;
};
