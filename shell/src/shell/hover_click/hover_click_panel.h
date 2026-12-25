#pragma once

#include "compositors/shell_wayland_connection.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <array>
#include <memory>

class Box;
class Button;
class CompositorPlatform;
class ConfigService;
class Renderer;

// The hover to click panel: Left, Right, Double, Drag and Pause at the right edge over everything, dragged up and down.
// The compositor owns the state; this shows it and sends what is chosen.
class HoverClickPanel {
public:
  HoverClickPanel(CompositorPlatform&, ShellWaylandConnection&, ConfigService&, RenderContext&);
  ~HoverClickPanel();

  // The compositor's state, the outputs or the configuration changed.
  void sync();
  bool pointer(const PointerEvent& event);

private:
  static constexpr std::size_t kItems = 5;

  void create(const WaylandOutput& output);
  void destroy();
  void close();
  void prepare();
  void build();
  void moveTo(int top);
  static void moveSynced(void* data, wl_callback* callback, std::uint32_t);
  [[nodiscard]] float scaleFor(const WaylandOutput& output) const;
  [[nodiscard]] const WaylandOutput* targetOutput() const;

  CompositorPlatform& m_platform;
  ShellWaylandConnection& m_wayland;
  ConfigService& m_config;
  RenderContext& m_context;
  std::unique_ptr<LayerSurface> m_surface;
  GlassSurface m_glass;
  AnimationManager m_motion;
  InputDispatcher m_input;
  std::unique_ptr<Node> m_root;
  Box* m_card = nullptr;
  Box* m_separator = nullptr;
  std::array<Button*, kItems> m_items{};
  wl_output* m_output = nullptr;
  float m_scale = 1.0F;
  float m_radius = 0.0F;
  int m_outputHeight = 0;
  int m_edge = 0, m_top = 0, m_range = 0;
  // Where the panel sits along the edge, 0 top to 1 bottom; kept while the shell runs.
  double m_position = 0.5;
  double m_pressY = 0.0;
  // Pointer events are local to where the compositor has the panel: m_shownTop until the sync after a move returns.
  int m_shownTop = 0, m_wantTop = 0;
  wl_callback* m_moveSync = nullptr;
  bool m_pressed = false, m_moved = false, m_closing = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
