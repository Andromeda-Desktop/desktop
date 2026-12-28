#pragma once

#include "core/signal.h"
#include "shell/focus/shell_focus_model.h"
#include "ui/controls/focus_ring.h"
#include "wayland/layer_surface.h"

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

class InputArea;
class InputDispatcher;
class WaylandConnection;
struct KeyboardEvent;
struct wl_output;
struct wl_surface;

// A family of shell surfaces whose controls the keyboard can reach: the bar, the dock, the island's banner.
class ShellFocusSurfaces {
public:
  struct Row {
    wl_surface* surface = nullptr;
    InputDispatcher* dispatcher = nullptr; // of that surface
    std::size_t index = 0;                 // stays the same while the row is there
    std::vector<InputArea*> items;         // in the order the arrows take them
    bool vertical = false;
  };

  virtual ~ShellFocusSurfaces() = default;
  [[nodiscard]] virtual std::vector<Row> focusRows(wl_output* output) = 0;
  // Gives `surface` this keyboard mode; while it is not None the surface stays shown and above fullscreen windows. A
  // surface that is gone is ignored.
  virtual void holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) = 0;
};

// Keyboard reach (Super+F2): the one owner of where the keyboard is in the shell. shell_focus_model decides the moves;
// this puts the keyboard and the focus ring there. Closed, it does nothing.
class ShellFocus {
public:
  struct Hooks {
    std::function<bool()> locked;
    std::function<bool()> panelOpen;
    std::function<void()> closePanel;
    std::function<wl_output*()> output; // where the shortcut goes
  };

  ShellFocus(WaylandConnection& wayland, Hooks hooks);
  ~ShellFocus();
  ShellFocus(const ShellFocus&) = delete;
  ShellFocus& operator=(const ShellFocus&) = delete;

  // Rows are taken in Area order. Null: that area has none.
  void setSurfaces(shell_focus::Area area, ShellFocusSurfaces* surfaces);

  void shortcut();
  void panelOpened() { apply(shell_focus::Event::PanelOpened); }
  void panelClosed() { apply(shell_focus::Event::PanelClosed); }
  // A surface laid out again, came or went. Cheap while closed.
  void rowsChanged();

  [[nodiscard]] bool owns(const wl_surface* surface) const noexcept { return surface != nullptr && surface == m_surface; }
  void onKeyboardEvent(const KeyboardEvent& event);

private:
  struct Row {
    shell_focus::Area area;
    ShellFocusSurfaces::Row row;
  };

  void apply(shell_focus::Event event);
  void reconcile(const std::vector<Row>& rows);
  void select(InputArea* item, InputDispatcher* dispatcher);
  void syncRing();
  void act(shell_focus::ItemAction action);
  void keyboardFocusChanged(wl_surface* surface, bool entered);

  WaylandConnection& m_wayland;
  Hooks m_hooks;
  std::array<ShellFocusSurfaces*, 3> m_surfaces{};
  shell_focus::State m_state;
  wl_output* m_output = nullptr;
  // The surface holding the keyboard, and whose it is.
  wl_surface* m_surface = nullptr;
  ShellFocusSurfaces* m_holder = nullptr;
  // Exclusive takes the keyboard; on demand once the surface has it, so a click elsewhere takes it away.
  bool m_taking = false;
  bool m_vertical = false;
  bool m_rowsQueued = false;
  InputArea* m_item = nullptr;
  InputDispatcher* m_dispatcher = nullptr;
  bool m_madeFocusable = false;
  FocusRing m_ring;
  std::shared_ptr<int> m_itemWatch;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  Signal<wl_surface*, bool>::ScopedConnection m_focusConnection;
};
