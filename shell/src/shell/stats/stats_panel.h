#pragma once

#include "core/timer_manager.h"
#include "shell/live_activity/stats_symbol.h"
#include "shell/panel/panel.h"
#include "shell/stats/game_part.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Flex;
class Graph;
class Label;
class Node;
class SystemMonitorService;
struct SystemStats;

// The numbers behind the stats pill, under it: the processor, the graphics card and the memory, each with its last
// minutes as a line, the app that is busiest now, and the way to Activity. It reads fast only while it is open. With a
// game open the game's part stands above them, and each of them is one line without its history.
class StatsPanel final : public Panel {
public:
  struct Busiest {
    std::string name;
    double cpuPercent = 0.0;
  };
  struct Hooks {
    std::function<void(bool)> watchApps; // while the card is open
    std::function<std::optional<Busiest>()> busiest;
    std::function<void()> openActivity;
  };

  StatsPanel(SystemMonitorService* monitor, Hooks hooks, GamePart::Hooks game);
  ~StatsPanel() override;

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its rows
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;

  // "name|value|caption" of every row that shows, one to a line, for `msg stats-card`.
  [[nodiscard]] std::string describe() const;

private:
  struct Row {
    Flex* root = nullptr;
    Label* value = nullptr;
    Label* caption = nullptr;
    Graph* graph = nullptr;
    std::unique_ptr<StatsSymbol> symbol;
    std::string name;
  };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  [[nodiscard]] Row addRow(Flex& column, stats_pick::Metric metric, std::string name);
  void show(Row& row, const std::string& value, const std::string& caption, std::vector<float> line);
  void retain(bool on);
  void sync();

  SystemMonitorService* m_monitor = nullptr;
  Hooks m_hooks;
  GamePart m_game;
  Node* m_gameEnd = nullptr; // the line under the game's part
  Flex* m_column = nullptr;
  Row m_processor;
  Row m_graphics;
  Row m_memory;
  Flex* m_busyRow = nullptr;
  Label* m_busyName = nullptr;
  Label* m_busyValue = nullptr;
  bool m_retained = false;
  Timer m_tick;
};
