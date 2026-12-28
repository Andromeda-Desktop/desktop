#pragma once

#include "core/timer_manager.h"
#include "shell/bar/widget.h"
#include "shell/live_activity/stats_pick.h"
#include "shell/live_activity/stats_symbol.h"

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace compositors::andromeda {
  class AndromedaGames;
}
class Box;
class CompositorPlatform;
class ConfigService;
class ContextMenuPopup;
class InputArea;
class Label;
class RenderContext;
class SystemMonitorService;
class UPowerService;
struct wl_output;

// The computer's numbers, always in the bar: up to three values the user picks and orders (stats_pick.h). A press opens
// the card behind them, a right-click picks what shows. While a game is open it shows the values picked for games. The place is as wide as its values usually are, so it stays
// still while they change. It reads seldom, and not at all under a fullscreen window.
class StatsWidget : public Widget {
public:
  // Pill: an island of its own. Capsule: a smaller one with a soft fill in a menu bar. Place: a cell of the taskbar.
  enum class Form : std::uint8_t { Pill, Capsule, Place };

  struct Options {
    std::vector<std::string> show{"cpu", "memory", "cpu_temperature"};
    std::vector<std::string> showInGame{"frame_rate", "gpu_temperature"};
  };

  struct Services {
    SystemMonitorService* monitor = nullptr;
    const UPowerService* upower = nullptr;
    ConfigService& config;
    CompositorPlatform& platform;
    RenderContext* renderContext = nullptr;
    compositors::andromeda::AndromedaGames* games = nullptr;
  };

  StatsWidget(Form form, Services services, wl_output* output, std::string barPosition, Options options);
  ~StatsWidget() override;

  void create() override;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event) override;
  [[nodiscard]] bool isWholeIsland() const noexcept override { return m_form == Form::Pill; }
  [[nodiscard]] bool noGapAroundMe() const noexcept override { return m_form != Form::Capsule; }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  // This computer reads nothing of what the user picked.
  [[nodiscard]] bool vacant() const noexcept override { return m_covered || m_shown.empty(); }
  [[nodiscard]] const Node* panelSource(std::string_view panelId) const override;

  // On the taskbar the bar says from its width whether the first place left of Start is for the stats.
  // True when it changed: lay the widget out.
  [[nodiscard]] bool takePlace(bool taken) { return std::exchange(m_placed, taken) != taken; }
  // The center island is open over the pill, which steps back until it closes.
  void setCovered(bool covered);
  // A fullscreen window hides the bar: nothing is read until it is gone.
  void setPaused(bool paused);
  // "12%|24G|54°", or "-".
  [[nodiscard]] std::string describe() const;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  // One value: its symbol, a word where two values have the same symbol, the digits and their small sign.
  struct Slot {
    Node* root = nullptr;
    std::unique_ptr<StatsSymbol> symbol;
    Node* symbolNode = nullptr;
    std::optional<stats_pick::Metric> metric;
    Label* word = nullptr;
    Label* digits = nullptr;
    Label* sign = nullptr;
    bool hot = false;
  };

  void read();
  // The other set of values, when a game opens or closes: the old ones fade out and the new ones in.
  void followGame();
  void useSet(bool game);
  [[nodiscard]] bool gameOpen() const;
  // Lays the parts of a value out from the slot's start and returns its width.
  float arrange(Renderer& renderer, Slot& slot, const std::string& text);
  void retain(bool on);
  void look(); // after each reading
  void place(Renderer& renderer);
  void setHovered(bool hovered);
  void openMenu();
  void pick(stats_pick::Metric metric);
  [[nodiscard]] float round() const noexcept;

  Form m_form;
  Services m_services;
  wl_output* m_output = nullptr;
  std::string m_barPosition;
  Options m_options;
  bool m_game = false;    // the set for games shows
  int m_listener = 0;
  bool m_watching = false; // the frame rate
  std::vector<stats_pick::Metric> m_metrics;
  std::vector<stats_pick::Metric> m_shown;  // the ones this computer can read
  std::vector<std::string> m_usual;         // of each shown one, its widest usual value
  std::vector<std::string> m_texts;
  std::vector<bool> m_hot;                  // whether each shown one is in the warning colour
  InputArea* m_area = nullptr;
  Box* m_plate = nullptr;
  Box* m_wash = nullptr;
  std::array<Slot, stats_pick::kMost> m_slots{};
  std::unique_ptr<ContextMenuPopup> m_menu;
  Timer m_tick;
  std::chrono::steady_clock::time_point m_sampledAt{};
  bool m_sampled = false; // the processor's share is known
  std::size_t m_values = 0; // how many the bar has room for
  std::vector<std::string> m_measured; // the usual values that m_usualWidth stands for
  std::vector<stats_pick::Metric> m_measuredFor;
  float m_usualWidth = 0.0F;
  float m_height = 0.0F;
  float m_room = 0.0F;     // the bar's width
  float m_washShown = 0.0F;
  float m_valuesShown = 1.0F;
  bool m_retained = false;
  bool m_paused = false;
  bool m_covered = false;
  bool m_placed = true;
};
