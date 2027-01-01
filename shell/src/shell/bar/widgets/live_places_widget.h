#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "shell/bar/widget.h"
#include "shell/live_activity/live_faces.h"
#include "shell/live_activity/live_place_view.h"
#include "shell/live_activity/live_places.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct LiveActivity;
struct wl_output;

// The equal, fixed places of a full-width bar: before the Windows taskbar's Start (bar_fixed_start.h says how many fit),
// or as capsules before the status symbols of a macOS menu bar. At rest they say what the user left, the weather, the
// next event and a Focus (live_rest_plan.h); a running thing takes a place and keeps it until it ends.
class LivePlacesWidget : public Widget {
public:
  enum class Look : std::uint8_t { Places, Capsules };

  struct Options {
    bool atRest = true; // say something while nothing runs; without it the capsules come and go with what runs
  };

  LivePlacesWidget(Look look, LiveFaces::Services services, ConfigService& config, wl_output* output, Options options);
  ~LivePlacesWidget() override;

  void create() override;
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  [[nodiscard]] bool wantsSecondTicks() const override { return m_timed; }

  [[nodiscard]] const Node* panelSource(std::string_view panelId) const override;

  // The bar sets the number of places from its width, before the layout. `dot`: they have no room for words, so each is
  // a symbol that opens the card of everything live. True when it changed: lay the widget out.
  bool setPlaces(int places, bool dot = false);
  // The stats stand in the same lane.
  void setBesideStats(bool beside) noexcept { m_besideStats = beside; }
  [[nodiscard]] int places() const noexcept { return static_cast<int>(m_views.size()); }
  // One line per place, "title|subtitle|button", or "-" for an empty one; then "+N" while things wait.
  [[nodiscard]] std::string describe() const;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  void count();
  void layoutViews(Renderer& renderer);
  // Capsules hug their words up to the width of a place, and spring to a new width; the ones beside them glide along.
  void layoutCapsules(Renderer& renderer);
  // Places the capsules at their drawn widths and returns the width of the row.
  float placeCapsules();
  void dropCapsules(std::size_t count);
  void showRow();
  // The first place that is drawn: the ones before the running things, when the widget says nothing at rest.
  [[nodiscard]] std::size_t firstPlace() const;
  [[nodiscard]] float placeWidth() const noexcept;
  [[nodiscard]] float gap() const noexcept;
  [[nodiscard]] std::vector<LiveFaces::Shown> restFaces();
  [[nodiscard]] std::optional<LivePlaceFace> weatherFace() const;
  [[nodiscard]] std::optional<LivePlaceFace> eventFace() const;
  [[nodiscard]] LivePlaceFace liveFace(const LiveActivity& item) const;
  [[nodiscard]] const LiveActivity* itemAt(std::size_t place) const;
  void open(std::size_t place);
  void act(std::size_t place);
  [[nodiscard]] std::function<void()> restAction(std::size_t place, std::function<void()> LiveFaces::Shown::* action) const;

  Look m_look;
  Options m_options;
  const LiveActivities* m_activities = nullptr;
  WeatherService* m_weather = nullptr;
  CalendarService* m_calendar = nullptr;
  ConfigService& m_config;
  wl_output* m_output = nullptr;
  Node* m_row = nullptr;
  std::vector<std::unique_ptr<LivePlaceView>> m_views;
  std::vector<Node*> m_nodes;
  struct Capsule {
    float drawn = 0.0F;
    float goal = 0.0F;
    AnimationManager::Id id = 0;
  };
  std::vector<Capsule> m_capsules; // one for each view
  bool m_capsulesShown = false; // the first ones are there at once
  std::vector<std::optional<LivePlaceFace>> m_ended; // the last face of a thing that ended under the pointer
  std::vector<LiveFaces::Shown> m_rest; // what the places say while nothing runs in them
  LivePlaces m_places;
  LiveFaces m_faces;
  bool m_timed = false;
  Timer m_second; // a timer of the user counts down in a place
  bool m_dot = false;
  bool m_besideStats = false;
};
