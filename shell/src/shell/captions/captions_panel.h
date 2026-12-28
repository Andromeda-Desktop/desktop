#pragma once

#include "compositors/shell_wayland_connection.h"
#include "config/accessibility_settings.h"
#include "config/config_types.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "speech/live_captions.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

class Box;
class Button;
class CompositorPlatform;
class ConfigService;
class Glyph;
class Label;
class RenderContext;

// The live captions panel: the rolling text at the bottom centre over everything, with a header under the pointer.
// Dragged anywhere, kept per output. It never takes the keyboard.
class CaptionsPanel {
public:
  struct Hooks {
    // A dock keeps room at the bottom edge of this output.
    std::function<bool(wl_output*)> dockReserves;
    // The name of the language the captions listen for.
    std::function<std::string()> language;
    std::function<void(CaptionsSource)> setSource;
    std::function<void(CaptionsSize)> setSize;
    std::function<void()> close;
  };

  CaptionsPanel(
      CompositorPlatform& platform, ShellWaylandConnection& wayland, ConfigService& config, RenderContext& context,
      LiveCaptions& captions, Hooks hooks
  );
  ~CaptionsPanel();
  CaptionsPanel(const CaptionsPanel&) = delete;
  CaptionsPanel& operator=(const CaptionsPanel&) = delete;

  // The captions, the outputs, the dock or the configuration changed.
  void sync();
  bool pointer(const PointerEvent& event);

private:
  static constexpr std::size_t kMaxLines = 3;

  // What a new surface is needed for when it changes.
  struct Shape {
    float scale = 1.0F;
    CaptionsSize size = CaptionsSize::Medium;
    int outputWidth = 0;
    int outputHeight = 0;
    bool dock = false;
    float radius = 0.0F;
    bool operator==(const Shape&) const = default;
  };
  struct Metrics {
    float width, height, padX, padY, header, button, font, line;
    std::size_t lines;
  };

  [[nodiscard]] static Metrics metrics(const Shape& shape);
  [[nodiscard]] Shape shapeFor(const WaylandOutput& output) const;
  [[nodiscard]] const WaylandOutput* targetOutput() const;
  [[nodiscard]] float measure(std::string_view text) const;
  void create(const WaylandOutput& output, const Shape& shape);
  void destroy();
  void close();
  void build();
  void prepare();
  void showInCaptures(bool shown);
  void fade(bool faded);
  void moveTo(int left, int bottom);
  void savePlace();
  [[nodiscard]] std::string storedPlaces() const;
  static void moveSynced(void* data, wl_callback* callback, std::uint32_t);

  CompositorPlatform& m_platform;
  ShellWaylandConnection& m_wayland;
  ConfigService& m_config;
  RenderContext& m_context;
  LiveCaptions& m_captions;
  Hooks m_hooks;
  std::unique_ptr<LayerSurface> m_surface;
  GlassSurface m_glass;
  AnimationManager m_motion;
  InputDispatcher m_input;
  std::unique_ptr<Node> m_root;
  Box* m_card = nullptr;
  Glyph* m_glyph = nullptr;
  Label* m_language = nullptr;
  Button* m_source = nullptr;
  Button* m_smaller = nullptr;
  Button* m_larger = nullptr;
  Button* m_close = nullptr;
  struct Row {
    Label* final = nullptr;
    Label* running = nullptr;
  };
  std::array<Row, kMaxLines> m_rows{};
  wl_output* m_output = nullptr;
  std::string m_outputName;
  Shape m_shape;
  // Margins from the left and bottom edges: where the panel is, where the compositor shows it, where the drag wants it.
  int m_left = 0, m_bottom = 0, m_shownLeft = 0, m_shownBottom = 0, m_wantLeft = 0, m_wantBottom = 0;
  double m_pressX = 0.0;
  double m_pressY = 0.0;
  wl_callback* m_moveSync = nullptr;
  bool m_hovered = false, m_pressed = false, m_moved = false, m_faded = false, m_closing = false;
  bool m_inCaptures = true;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
