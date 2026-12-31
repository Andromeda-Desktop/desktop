#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "shell/live_activity/stats_symbol.h"
#include "shell/stats/game_part.h"
#include "wayland/layer_surface.h"

#include <array>
#include <functional>
#include <memory>
#include <string>

class CompositorPlatform;
class ConfigService;
class Flex;
class Label;
class Node;
class RenderContext;
class SystemMonitorService;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

// The view around a fullscreen game (Super+G, design "Around the game", picked by the user on 2026-12-25): the game's
// picture becomes smaller and stays live, and its tools stand on the four sides of it. A press on the picture, Escape
// or Super+G again goes back. The game itself keeps its size and is told nothing.
class GameView {
public:
  struct Services {
    WaylandConnection* wayland = nullptr;
    RenderContext* renderContext = nullptr;
    ConfigService* config = nullptr;
    CompositorPlatform* platform = nullptr;
    SystemMonitorService* monitor = nullptr;
  };

  void initialize(Services services, GamePart::Hooks hooks);
  // True when it opened: the game with the focus is fullscreen.
  bool show();
  void hide();
  // From a control of its own, which is still at work.
  void closeSoon() { later(&GameView::hide); }
  [[nodiscard]] bool isActive() const noexcept { return m_surface != nullptr; }
  // The games changed: it closes with its game, or when the game leaves fullscreen.
  void onGamesChanged();
  void onOutputChange();
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool onKeyboardEvent(const KeyboardEvent& event);
  [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
  // The rows of `msg stats-card`, with "view|open|" before them; empty while it is closed.
  [[nodiscard]] std::string describe() const;

private:
  // A part of the computer: its symbol, its name and one value.
  struct Reading {
    Flex* row = nullptr;
    Label* value = nullptr;
    std::unique_ptr<StatsSymbol> symbol;
  };
  struct Area {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  void prepareFrame(bool needsUpdate, bool needsLayout);
  void build(float width, float height);
  void place();
  void sync();
  void retain(bool on);
  void later(void (GameView::*what)());

  Services m_services;
  std::unique_ptr<GamePart> m_part;
  std::string m_gameId;
  wl_output* m_output = nullptr;
  std::unique_ptr<LayerSurface> m_surface;
  AnimationManager m_animations;
  InputDispatcher m_input;
  std::unique_ptr<Node> m_root;
  Area m_game;
  float m_side = 0.0F;   // the width of the columns beside the game
  float m_margin = 0.0F; // from the edge of the screen, and from the game
  Flex* m_title = nullptr;
  Flex* m_leave = nullptr;
  Flex* m_left = nullptr;
  Flex* m_sound = nullptr;
  Flex* m_own = nullptr;
  Flex* m_limit = nullptr;
  Flex* m_tools = nullptr;
  std::array<Reading, 3> m_readings; // graphics, processor, memory
  bool m_retained = false;
  bool m_dirty = false; // something changed its size
  Timer m_tick;
  std::shared_ptr<int> m_aliveToken = std::make_shared<int>(0);
};
