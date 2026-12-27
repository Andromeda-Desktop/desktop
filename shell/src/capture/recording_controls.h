#pragma once

#include "capture/recording_state.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct PointerEvent;
class Box;
class Button;
class CompositorPlatform;
class ConfigService;
class Flex;
class Label;
class Node;
class RenderContext;
class WaylandConnection;
struct WaylandOutput;

// The glass pill under what is recorded: time, pause, microphone, computer's sound, drawing, Stop, and the red line
// around an area or a window. Never in the video: they stand off it, or are not shown.
class RecordingControls {
public:
  struct Actions {
    std::function<void()> togglePause;
    std::function<void()> toggleMicrophone;
    std::function<void()> toggleComputer;
    std::function<void()> toggleDrawing;
    std::function<void()> stop;
    std::function<void()> onVisibilityChanged;
  };
  struct View {
    // What is recorded; nothing takes the controls away.
    std::optional<recording::Source> source;
    // Counts from here while it records; `recorded` is shown while it is paused.
    std::optional<std::chrono::steady_clock::time_point> since;
    std::chrono::nanoseconds recorded{};
    recording::Sound sound;
    bool canDraw = true;
    bool drawing = false;
    bool operator==(const View&) const = default;
  };

  ~RecordingControls();

  void initialize(
      WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config,
      RenderContext* renderContext, Actions actions
  );
  void update(const View& view);
  // A screen came, went or changed, or the recorded window moved.
  void onPlacesChanged();
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool visible() const noexcept { return m_bar.surface != nullptr; }

private:
  // Destroyed in reverse order: the scene before the animations (~Node cancels its animations), the surface last.
  struct Piece {
    std::unique_ptr<LayerSurface> surface;
    GlassSurface glass;
    AnimationManager animations;
    std::unique_ptr<Node> root;
    LogicalRect place;
    wl_output* output = nullptr;
  };
  struct Placement {
    const WaylandOutput* output = nullptr;
    LogicalRect bar;
    // The line around what is recorded; only what lies on the screen of the bar.
    std::optional<LogicalRect> edge;
    float edgeRadius = 0.0F;
  };

  [[nodiscard]] std::optional<Placement> place() const;
  void show(Piece& piece, const char* name, const WaylandOutput& output, const LogicalRect& place, bool clickThrough);
  void hide(Piece& piece);
  void prepareBar();
  void prepareEdge();
  void buildBar();
  void sync();
  void tick();
  void notifyVisibility();
  [[nodiscard]] float uiScale() const;
  [[nodiscard]] float barWidth() const;

  WaylandConnection* m_wayland = nullptr;
  const CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  Actions m_actions;
  View m_view;
  float m_edgeRadius = 0.0F;
  Piece m_edge;
  Piece m_bar;
  bool m_barShown = false;
  InputDispatcher m_inputDispatcher;
  Signal<>::ScopedConnection m_glassConn;
  Timer m_clock;
  Flex* m_row = nullptr;
  Box* m_dot = nullptr;
  Label* m_time = nullptr;
  Button* m_pause = nullptr;
  Button* m_microphone = nullptr;
  Button* m_computer = nullptr;
  Button* m_pencil = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
