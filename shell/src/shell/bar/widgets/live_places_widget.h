#pragma once

#include "shell/bar/widget.h"
#include "shell/live_activity/live_place_view.h"
#include "shell/live_activity/live_places.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CalendarService;
class ConfigService;
class LiveActivities;
class WeatherService;
struct LiveActivity;
struct wl_output;

// The equal, fixed places before the Windows taskbar's Start (bar_fixed_start.h says how many fit). At rest the first
// says the weather and the second the next event; a running thing takes a place and keeps it until it ends.
class LivePlacesWidget : public Widget {
public:
  LivePlacesWidget(
      const LiveActivities* activities, WeatherService* weather, CalendarService* calendar, ConfigService& config,
      wl_output* output
  );
  ~LivePlacesWidget() override;

  void create() override;
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  [[nodiscard]] bool wantsSecondTicks() const override { return m_timed; }

  // The bar sets the number of places from its width, before the layout.
  void setPlaces(int places);
  [[nodiscard]] int places() const noexcept { return static_cast<int>(m_views.size()); }
  // One line per place, "title|subtitle|button", or "-" for an empty one; then "+N" while things wait.
  [[nodiscard]] std::string describe() const;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  void layoutViews(Renderer& renderer);
  [[nodiscard]] std::optional<LivePlaceFace> restFace(std::size_t place) const;
  [[nodiscard]] std::optional<LivePlaceFace> weatherFace() const;
  [[nodiscard]] std::optional<LivePlaceFace> eventFace() const;
  [[nodiscard]] static LivePlaceFace liveFace(const LiveActivity& item);
  [[nodiscard]] const LiveActivity* itemAt(std::size_t place) const;
  void open(std::size_t place);
  void act(std::size_t place);

  const LiveActivities* m_activities = nullptr;
  WeatherService* m_weather = nullptr;
  CalendarService* m_calendar = nullptr;
  ConfigService& m_config;
  wl_output* m_output = nullptr;
  Node* m_row = nullptr;
  std::vector<std::unique_ptr<LivePlaceView>> m_views;
  std::vector<Node*> m_nodes;
  std::vector<std::optional<LivePlaceFace>> m_ended; // the last face of a thing that ended under the pointer
  LivePlaces m_places;
  bool m_timed = false;
};
