#pragma once

#include "core/timer_manager.h"
#include "shell/bar/widget.h"
#include "shell/live_activity/live_faces.h"
#include "shell/live_activity/live_place_view.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct LiveActivity;
struct wl_output;

// The live pills beside the center clock (center_pick.h ranks what they say): `live_left` before it holds what the user
// left, `live_ahead` after it what is ahead, and what the user left too where the bar has no `live_left`. Both keep the clock's width whatever they say, so nothing beside them moves.
class LivePillWidget : public Widget {
public:
  enum class Side : std::uint8_t { Left, Ahead };

  using Options = LiveFaces::Options;
  using Services = LiveFaces::Services;

  LivePillWidget(Side side, Services services, ConfigService& config, wl_output* output, Options options);
  ~LivePillWidget() override;

  void create() override;
  [[nodiscard]] bool isWholeIsland() const noexcept override { return true; }
  [[nodiscard]] bool noGapAroundMe() const noexcept override { return true; }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  // Nothing to say: the pill keeps its room, so the clock stays in the middle, and draws nothing.
  [[nodiscard]] bool vacant() const noexcept override;
  [[nodiscard]] const Node* panelSource(std::string_view panelId) const override;
  // The only live pill of its bar says what the user left as well, the most urgent of all.
  void setAlone(bool alone) noexcept { m_alone = alone; }
  [[nodiscard]] Side side() const noexcept { return m_side; }
  // The center island is open over the pill, which steps back until it closes.
  void setCovered(bool covered);
  // "title|value|button", or "-" while it says nothing.
  [[nodiscard]] std::string describe() const;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  [[nodiscard]] std::optional<LiveFaces::Shown> running();
  void count();
  void open();
  void act();

  Side m_side;
  const LiveActivities* m_activities = nullptr;
  wl_output* m_output = nullptr;
  LiveFaces m_faces;
  std::unique_ptr<LivePlaceView> m_view;
  // What a press on the pill and on its button do, for the face it shows.
  std::function<void()> m_open;
  std::function<void()> m_act;
  std::string m_running; // the key of the thing it shows, if one runs
  Timer m_second;        // a timer of the user counts down in it
  bool m_dot = false;
  bool m_alone = false;
  // As wide as its words, up to the clock's smallest width.
  [[nodiscard]] float width(Renderer& renderer);

  bool m_covered = false;
  float m_width = 0.0F;
};
