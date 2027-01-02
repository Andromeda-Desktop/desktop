#pragma once

#include "core/timer_manager.h"
#include "shell/panel/panel.h"
#include "shell/stats/game_part.h"
#include "system/icon_resolver.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class Box;
class Flex;
class Graph;
class Label;
class Node;
class PowerProfilesService;
class Segmented;
class SystemMonitorService;
struct SystemStats;

// The card under the stats pill: how warm the processor is and how busy the last minute was, the processor, the graphics
// card and the memory, the power mode, the apps that use the most, and the way to Activity. It reads fast only while it
// is open. With a game open the game's part stands above the three.
class StatsPanel final : public Panel {
public:
  struct App {
    std::string name;
    std::string icon;
    bool isApp = false; // a background program is none
    double cpuPercent = 0.0;
    std::uint64_t memoryBytes = 0;
  };
  struct Hooks {
    std::function<void(bool)> watchApps;            // while the card is open
    std::function<std::vector<App>()> busiest;      // the most memory first, three at most
    std::function<PowerProfilesService*()> profiles; // none: no power modes
    std::function<std::optional<double>()> batteryDraw; // watts, only on battery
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

  // "name|value|caption" of everything that shows, one to a line, for `msg stats-card`.
  [[nodiscard]] std::string describe() const;

private:
  static constexpr std::size_t kApps = 3;

  // One of the three small pieces: a part of the computer and how much of it is in use.
  struct Piece {
    Flex* root = nullptr;
    Label* value = nullptr;
    Flex* level = nullptr;
    Box* fill = nullptr;
    std::string name;
  };
  struct AppRow {
    Flex* root = nullptr;
    Node* iconRoom = nullptr;
    Node* icon = nullptr;
    std::string iconPath;
    Label* name = nullptr;
    Label* cpu = nullptr;
    Label* memory = nullptr;
  };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  [[nodiscard]] std::unique_ptr<Flex> createHead(float width);
  [[nodiscard]] std::unique_ptr<Flex> createPieces();
  [[nodiscard]] std::unique_ptr<Flex> createPower();
  [[nodiscard]] std::unique_ptr<Flex> createApps();
  void syncHead(const SystemStats& now);
  void syncPieces(const SystemStats& now);
  void syncPower();
  void syncApps();
  void setText(Label* label, const std::string& text);
  void setShown(Node* node, bool shown);
  void retain(bool on);
  void sync();

  SystemMonitorService* m_monitor = nullptr;
  Hooks m_hooks;
  GamePart m_game;
  IconResolver m_icons;
  Node* m_gameEnd = nullptr; // the line under the game's part
  Flex* m_column = nullptr;
  Flex* m_head = nullptr;
  Label* m_large = nullptr;
  Label* m_word = nullptr;
  Label* m_draw = nullptr;
  Graph* m_history = nullptr;
  Flex* m_pieces = nullptr;
  Piece m_processor;
  Piece m_graphics;
  Piece m_memory;
  std::size_t m_pieceCount = 0;
  bool m_hasGraphics = false; // it was read once: asleep it keeps its place
  Flex* m_power = nullptr;
  Label* m_powerWhy = nullptr;
  Segmented* m_mode = nullptr;
  std::vector<std::string> m_modes;
  bool m_syncing = false; // the control takes what it shows and sets nothing
  Flex* m_appList = nullptr;
  std::array<AppRow, kApps> m_apps{};
  bool m_retained = false;
  Timer m_tick;
};
