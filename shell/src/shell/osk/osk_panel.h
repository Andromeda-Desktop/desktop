#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "shell/osk/osk_keymap.h"
#include "shell/osk/osk_model.h"
#include "shell/osk/osk_spot.h"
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
// to the app in front through a virtual keyboard. Both are dragged by their handle. Windows make room for Deck where it
// rests; Pocket floats over them.
class OskPanel {
public:
  // What the bars keep free at each edge of an output.
  struct BarRoom {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
  };
  struct Host {
    // The output with the focused window.
    std::function<wl_output*()> output;
    // Deck covers the dock's place: true hides the dock, false brings it back.
    std::function<void(bool)> dockHidden;
    // The dock's room at the bottom of an output: Pocket starts above it.
    std::function<int(wl_output*)> dockRoom;
    // Where the dock stands on an output, nullopt without one.
    std::function<std::optional<InputRect>(wl_output*)> dockPlace;
    std::function<BarRoom(wl_output*)> barRoom;
    std::function<std::vector<std::string>()> layouts;
    std::function<void()> emoji;
    // Its surface came or goes: an open panel must not take a tap on it for a tap outside.
    std::function<void(wl_surface*, bool shown)> surface;
    // rectOn() has another answer: it came, went, rests elsewhere or is of another size.
    std::function<void()> moved;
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
  // The focused field's text-input-v3 content_purpose, nullopt once none has the caret: it picks the page, and one that
  // opened by itself closes a moment after the last field.
  void onTextField(std::optional<std::uint32_t> purpose);
  void onConfigReload();
  void onThemeChanged();
  void onOutputChange();
  // The dock came, or is of another size: it may lie under Deck now.
  void onDockChanged();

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
  // Where the case sits in its surface, and how large it draws. The surface has room for every page of the design; a
  // smaller one sits at its bottom, in the middle, so the keys below stay where they are.
  struct Geometry {
    float scale = 1.0F;
    std::int32_t caseW = 0;
    std::int32_t caseH = 0;
    std::int32_t surfaceW = 0;
    std::int32_t roomH = 0;
    [[nodiscard]] InputRect box() const;
  };

  // Pocket: windows keep their places under it.
  [[nodiscard]] bool floating() const noexcept;
  // Deck on a compositor from before windows made room around it: it stays at the bottom, on an exclusive zone.
  [[nodiscard]] bool fixed() const;
  [[nodiscard]] Geometry geometry(wl_output* output) const;
  void applyConfig();
  void refreshLayouts();
  void show();
  void destroyWindow();
  // Shows an open keyboard on a new surface. One that a tap opened still closes with the field.
  void rebuild();
  // Glass and keys come and go as one, moved by the compositor; without it the keys move by themselves.
  void enter(bool fresh);
  void leave();
  void prepareFrame(Window& window);
  void place(Window& window);
  using Position = std::pair<std::int32_t, std::int32_t>;
  // The middle of the case's bottom edge nearest to `foot` with all of the case on the output of `window`.
  [[nodiscard]] Position within(const Window& window, Position foot) const;
  // Where Pocket's case stands now.
  [[nodiscard]] Position footOf(const Window& window) const;
  void moveTo(Position foot);
  // Where Deck's letters may stand on the output of `window`. A pad keeps the middle of their bottom edge.
  [[nodiscard]] OskField field(const Window& window) const;
  [[nodiscard]] Position footAt(const Window& window, const OskSpot& spot) const;
  // `foot` where the drag ends for it: Deck is pulled to an edge close by.
  [[nodiscard]] Position pulled(const Window& window, Position foot) const;
  // The case rests: the windows and the dock follow it.
  void rest();
  // The dock is hidden while Deck lies on its place.
  void syncDock();
  // Two taps on the handle bring the keyboard back to where it starts.
  void tapHandle();
  // Names the case to the compositor where it changed; nullopt: there is no keyboard.
  void announce(const std::optional<InputRect>& box);
  void sendAnnounced();
  static void moveSynced(void* data, wl_callback* callback, std::uint32_t serial);
  void sendKey(const OskKeyEvent& event);
  void scheduleTick();
  // From the surface to the board at scale 1.
  [[nodiscard]] std::pair<float, float> onBoard(double x, double y) const;
  bool press(OskModel::Contact contact, double x, double y);
  void move(OskModel::Contact contact, double x, double y);
  void release(OskModel::Contact contact);
  void cancel(OskModel::Contact contact);
  // `lifted`: the finger went up by itself; without a move that is a tap.
  void endDrag(OskModel::Contact contact, bool lifted);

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
  std::uint64_t m_exits = 0;
  bool m_open = false;
  bool m_private = false;
  bool m_dockHidden = false;
  bool m_openedByTap = false;
  Timer m_closeTimer;
  Timer m_tickTimer;
  // The middle of the bottom edge of the case on the output: every page keeps it. Pocket's once the user dragged it,
  // Deck's while a drag goes on; between drags Deck stands on its spot.
  std::optional<Position> m_foot;
  OskSpot m_spot;
  bool m_spotLoaded = false;
  // A drag that holds still counts as at rest before the finger lifts.
  Timer m_restTimer;
  std::optional<Position> m_restingAt;
  // The dock's place while it is hidden, when the dock cannot say.
  std::optional<InputRect> m_dockPlace;
  Timer m_dockTimer;
  std::chrono::steady_clock::time_point m_handleTapped{};
  // The case the compositor was told of, in surface coordinates.
  std::optional<InputRect> m_announced;
  struct Drag {
    OskModel::Contact contact = 0;
    // The point of the surface the finger holds.
    double x = 0.0;
    double y = 0.0;
    // Where the surface was for the events that arrive now, and where the finger wants it.
    Position seen;
    Position wanted;
    // The finger went somewhere: it is no tap.
    bool moved = false;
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
