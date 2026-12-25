#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "shell/osk/osk_keymap.h"
#include "shell/osk/osk_model.h"
#include "shell/osk/osk_view.h"
#include "wayland/layer_surface.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class RenderContext;
class ShellWaylandConnection;
class VirtualKeyboardService;
struct PointerEvent;
struct TouchEvent;
struct wl_callback;
struct wl_output;
struct wl_surface;

// The on-screen keyboard over the desktop: a layer surface that never takes the keyboard focus, so what it types goes
// to the app in front through a virtual keyboard. Deck keeps its place free of windows; Pocket floats and is dragged.
class OskPanel {
public:
  struct Host {
    // The output with the focused window.
    std::function<wl_output*()> output;
    // Deck covers the dock's place: true hides the dock, false brings it back.
    std::function<void(bool)> dockHidden;
    // The dock's room at the bottom of an output: Pocket starts above it.
    std::function<int(wl_output*)> dockRoom;
    std::function<std::vector<std::string>()> layouts;
    std::function<void()> emoji;
    // Its surface came or goes: an open panel must not take a tap on it for a tap outside.
    std::function<void(wl_surface*, bool shown)> surface;
  };

  OskPanel() = default;
  ~OskPanel();
  OskPanel(const OskPanel&) = delete;
  OskPanel& operator=(const OskPanel&) = delete;

  void initialize(
      ShellWaylandConnection& wayland, ConfigService& config, RenderContext& renderContext,
      VirtualKeyboardService& virtualKeyboard, Host host
  );
  // False: the setting is off, or the compositor has no virtual keyboard.
  bool setOpen(bool open);
  bool toggle() { return setOpen(!m_open); }
  [[nodiscard]] bool open() const noexcept { return m_open; }
  [[nodiscard]] wl_surface* wlSurface() const;
  // The keyboard's place on an output, in its coordinates; empty when it is not there.
  [[nodiscard]] std::optional<InputRect> rectOn(wl_output* output) const;
  // The focused field holds a password: its keys do not light up.
  void setPrivate(bool secret);
  // A finger tapped a text field: it opens, where the setting says so.
  void onTextFieldTapped();
  // One that opened by itself closes by itself, once no text field has the caret for a moment.
  void onTextField(bool active);
  void onConfigReload();
  void onThemeChanged();
  void onOutputChange();

  bool onPointerEvent(const PointerEvent& event);
  // True on Down: the finger is on the keyboard.
  bool onTouchEvent(const TouchEvent& event);

private:
  struct Window {
    std::unique_ptr<LayerSurface> surface;
    wl_output* output = nullptr;
    AnimationManager animations;
    Node root;
    OskView view;
  };
  // Where the case sits in its surface, and how large it draws.
  struct Geometry {
    float scale = 1.0F;
    std::int32_t caseW = 0;
    std::int32_t caseH = 0;
  };

  [[nodiscard]] bool floating() const noexcept;
  [[nodiscard]] Geometry geometry(wl_output* output) const;
  void applyConfig();
  void refreshLayouts();
  void show();
  void destroyWindow();
  void prepareFrame(Window& window);
  void place(Window& window);
  using Position = std::pair<std::int32_t, std::int32_t>;
  // On the output of `window`, all of it visible.
  [[nodiscard]] Position within(const Window& window, Position position) const;
  void moveTo(Position position);
  static void moveSynced(void* data, wl_callback* callback, std::uint32_t serial);
  void sendKey(const OskKeyEvent& event);
  void scheduleTick();
  // From the surface to the board at scale 1.
  [[nodiscard]] std::pair<float, float> onBoard(double x, double y) const;
  bool press(OskModel::Contact contact, double x, double y);
  void move(OskModel::Contact contact, double x, double y);
  void release(OskModel::Contact contact);

  ShellWaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  VirtualKeyboardService* m_virtualKeyboard = nullptr;
  Host m_host;
  OskKeymap m_keymap;
  OskModel m_model{m_keymap};
  std::unique_ptr<Window> m_window;
  // The seat's own keymap and what is loaded now. Typing here makes the virtual keyboard's keymap the seat's, so the
  // names say which one the seat shows.
  std::string m_seatKeymap;
  std::vector<std::string> m_extraLayouts;
  std::size_t m_keymapLoads = 0;
  bool m_open = false;
  bool m_private = false;
  bool m_dockHidden = false;
  bool m_openedByTap = false;
  Timer m_closeTimer;
  Timer m_tickTimer;
  // Pocket's place on the output, once the user dragged it.
  std::optional<Position> m_position;
  struct Drag {
    OskModel::Contact contact = 0;
    // The point of the surface the finger holds.
    double x = 0.0;
    double y = 0.0;
    // Where the surface was for the events that arrive now, and where the finger wants it.
    Position seen;
    Position wanted;
    // A finger's coordinates follow the surface as it moves; a pressed mouse keeps those of the press.
    void settle(Position position) {
      if (contact != OskModel::kMouse) {
        seen = position;
      }
    }
  };
  std::optional<Drag> m_drag;
  // Fences a move: an event from before the compositor moved the surface has the coordinates of its old place.
  wl_callback* m_moveSync = nullptr;
  std::shared_ptr<void> m_alive = std::make_shared<int>(0);
};
