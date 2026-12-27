#pragma once

#include "shell/live_activity/live_faces.h"
#include "shell/live_activity/live_place_view.h"
#include "shell/panel/panel.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class CompositorPlatform;
class ConfigService;

// Everything live in one card: what runs, one row each with all its buttons, then what the user left and what is ahead,
// as the bar shows them. It opens from a place that says "+1" and from the keyboard, in every layout: the bar has room
// for a few of these things and one button each, the card for all of them.
class LivePanel final : public Panel {
public:
  LivePanel(LiveFaces::Services services, ConfigService& config, CompositorPlatform& platform);
  ~LivePanel() override;

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  // Up and Down move between the rows; Tab, Enter and Space are the focused control's own.
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  [[nodiscard]] InputArea* initialFocusArea() const override;
  [[nodiscard]] InputArea* takePendingFocusArea() override { return std::exchange(m_pendingFocus, nullptr); }

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its rows
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;
  [[nodiscard]] bool centersWithCenterLane() const override { return true; }

  // One line per row, "title|subtitle|second button|button", for tests.
  [[nodiscard]] std::string describe() const;

private:
  struct Row {
    LivePlaceFace face;
    std::function<void()> open;
    std::function<void()> act;
    std::function<void()> second;
  };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  void count();
  [[nodiscard]] std::vector<Row> rows();
  void press(std::size_t row, std::function<void()> Row::* what);
  [[nodiscard]] float rowsHeight() const;

  const LiveActivities* m_activities = nullptr;
  CompositorPlatform& m_platform;
  LiveFaces m_faces;
  Node* m_column = nullptr;
  std::vector<std::unique_ptr<LivePlaceView>> m_views;
  std::vector<Node*> m_nodes;
  std::vector<Row> m_rows;
  std::size_t m_running = 0; // the rows before the gap
  InputArea* m_pendingFocus = nullptr;
  Timer m_second; // a call, a recording or a timer counts
};
