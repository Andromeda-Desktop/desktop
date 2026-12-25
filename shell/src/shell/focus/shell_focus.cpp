#include "shell/focus/shell_focus.h"

#include "core/deferred_call.h"
#include "core/input/keybind_matcher.h"
#include "platform/input_events.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/button.h"
#include "wayland/popup_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <linux/input-event-codes.h>
#include <utility>
#include <variant>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  shell_focus::Key keyFor(const KeyboardEvent& event) {
    using shell_focus::Key;
    const auto is = [&event](KeybindAction action) {
      return KeybindMatcher::matches(action, event.sym, event.modifiers);
    };
    if (is(KeybindAction::TabPrevious)) {
      return Key::BackTab;
    }
    if (is(KeybindAction::TabNext)) {
      return Key::Tab;
    }
    if (is(KeybindAction::Cancel)) {
      return Key::Escape;
    }
    if (event.sym == XKB_KEY_Menu || (event.sym == XKB_KEY_F10 && event.modifiers == KeyMod::Shift)) {
      return Key::Menu;
    }
    if (is(KeybindAction::Validate) || (event.sym == XKB_KEY_space && event.modifiers == 0)) {
      return Key::Activate;
    }
    if (is(KeybindAction::Left)) {
      return Key::Left;
    }
    if (is(KeybindAction::Right)) {
      return Key::Right;
    }
    if (is(KeybindAction::Up)) {
      return Key::Up;
    }
    return is(KeybindAction::Down) ? Key::Down : Key::Other;
  }

  // The area a pointer press on `item` would reach with `button`: a binding can take it from the innermost one.
  InputArea* receiverOf(InputArea* item, std::uint32_t button) {
    for (Node* node = item; node != nullptr; node = node->parent()) {
      auto* area = dynamic_cast<InputArea*>(node);
      if (area != nullptr && area->enabled() && area->clickable() && area->acceptsButton(button)) {
        return area;
      }
    }
    return nullptr;
  }

  // One wheel notch over `item`, on it or the first area around it that takes it.
  void wheel(InputArea* item, float direction) {
    for (Node* node = item; node != nullptr; node = node->parent()) {
      auto* area = dynamic_cast<InputArea*>(node);
      if (area != nullptr && area->enabled()
          && area->dispatchAxis(
              area->width() * 0.5F, area->height() * 0.5F, WL_POINTER_AXIS_VERTICAL_SCROLL,
              WL_POINTER_AXIS_SOURCE_WHEEL, direction * 15.0, static_cast<std::int32_t>(direction),
              static_cast<std::int32_t>(direction * 120.0F), direction
          )) {
        return;
      }
    }
  }

} // namespace

ShellFocus::ShellFocus(WaylandConnection& wayland, Hooks hooks) : m_wayland(wayland), m_hooks(std::move(hooks)) {
  m_focusConnection = wayland.keyboardFocusChanged().connect([this](wl_surface* surface, bool entered) {
    keyboardFocusChanged(surface, entered);
  });
}

ShellFocus::~ShellFocus() = default;

void ShellFocus::setSurfaces(shell_focus::Area area, ShellFocusSurfaces* surfaces) {
  m_surfaces[static_cast<std::size_t>(area)] = surfaces;
}

void ShellFocus::shortcut() {
  if (m_hooks.locked()) {
    return;
  }
  // A panel holds the keyboard over everything, so it goes first.
  if (m_hooks.panelOpen()) {
    m_state = shell_focus::Closed{};
    reconcile({});
    m_hooks.closePanel();
  }
  if (!std::holds_alternative<shell_focus::Focused>(m_state)) {
    m_output = m_hooks.output();
  }
  apply(shell_focus::Event::Shortcut);
}

void ShellFocus::rowsChanged() {
  if (std::holds_alternative<shell_focus::Closed>(m_state) || m_rowsQueued) {
    return;
  }
  // Callers are in the middle of a layout or a teardown.
  m_rowsQueued = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_rowsQueued = false;
    apply(shell_focus::Event::RowsChanged);
  });
}

void ShellFocus::apply(shell_focus::Event event) {
  if (std::holds_alternative<shell_focus::Closed>(m_state) && event != shell_focus::Event::Shortcut) {
    return;
  }
  std::vector<Row> rows;
  std::vector<shell_focus::Group> groups;
  for (std::size_t area = 0; area < m_surfaces.size(); ++area) {
    if (m_surfaces[area] == nullptr) {
      continue;
    }
    for (auto& row : m_surfaces[area]->focusRows(m_output)) {
      if (row.items.empty()) {
        continue;
      }
      groups.push_back(
          {.area = static_cast<shell_focus::Area>(area), .index = row.index, .items = row.items.size()}
      );
      rows.push_back({static_cast<shell_focus::Area>(area), std::move(row)});
    }
  }
  // The focus stays on its control when others come or go before it on the row.
  if (auto* focused = std::get_if<shell_focus::Focused>(&m_state);
      focused != nullptr && event == shell_focus::Event::RowsChanged && m_item != nullptr) {
    for (const Row& row : rows) {
      const auto at = std::ranges::find(row.row.items, m_item);
      if (row.area == focused->spot.area && row.row.index == focused->spot.index && at != row.row.items.end()) {
        focused->spot.item = static_cast<std::size_t>(at - row.row.items.begin());
      }
    }
  }
  m_state = shell_focus::transition(m_state, event, groups);
  reconcile(rows);
}

void ShellFocus::reconcile(const std::vector<Row>& rows) {
  const ShellFocusSurfaces::Row* target = nullptr;
  std::size_t item = 0;
  ShellFocusSurfaces* holder = nullptr;
  if (const auto* focused = std::get_if<shell_focus::Focused>(&m_state)) {
    const auto& spot = focused->spot;
    const auto found = std::ranges::find_if(rows, [&spot](const Row& row) {
      return row.area == spot.area && row.row.index == spot.index;
    });
    if (found != rows.end()) {
      target = &found->row;
      item = spot.item;
      holder = m_surfaces[static_cast<std::size_t>(spot.area)];
    }
  }
  wl_surface* const surface = target != nullptr ? target->surface : nullptr;
  if (surface != m_surface) {
    wl_surface* const before = std::exchange(m_surface, surface);
    ShellFocusSurfaces* const beforeHolder = std::exchange(m_holder, holder);
    m_taking = surface != nullptr;
    // The new surface takes the keyboard before the old one lets go, so no window gets it in between.
    if (surface != nullptr) {
      holder->holdKeyboard(surface, LayerShellKeyboard::Exclusive);
    }
    if (before != nullptr) {
      beforeHolder->holdKeyboard(before, LayerShellKeyboard::None);
    }
  }
  m_vertical = target != nullptr && target->vertical;
  select(
      target != nullptr ? target->items[item] : nullptr, target != nullptr ? target->dispatcher : nullptr
  );
}

void ShellFocus::select(InputArea* item, InputDispatcher* dispatcher) {
  if (item == m_item) {
    syncRing();
    return;
  }
  if (m_item != nullptr) {
    m_ring.remove(*m_item);
    m_dispatcher->setKeyboardFocus(nullptr);
    if (m_madeFocusable) {
      m_item->setFocusable(false);
    }
    m_item->markPaintDirty();
  }
  m_ring = {};
  m_itemWatch.reset();
  m_item = item;
  m_dispatcher = dispatcher;
  if (item == nullptr) {
    return;
  }
  m_itemWatch = std::make_shared<int>(0);
  item->observeDestruction(m_itemWatch, [this](InputArea*) {
    // The ring went with it.
    m_item = nullptr;
    m_dispatcher = nullptr;
    m_ring = {};
    rowsChanged();
  });
  m_madeFocusable = !item->focusable();
  item->setFocusable(true);
  dispatcher->setKeyboardFocus(item);
  syncRing();
  item->markPaintDirty();
}

void ShellFocus::syncRing() {
  // A button draws its own.
  if (m_item == nullptr || dynamic_cast<Button*>(m_item->parent()) != nullptr) {
    return;
  }
  m_ring.sync(
      *m_item, FocusRing::wanted(m_item),
      {.width = m_item->width(), .height = m_item->height(), .radius = std::min(m_item->width(), m_item->height()) * 0.5F}
  );
}

void ShellFocus::act(shell_focus::ItemAction action) {
  // What a control does can rebuild its surface: nothing of it is touched afterwards.
  switch (action) {
  case shell_focus::ItemAction::Activate:
    if (InputArea* area = receiverOf(m_item, BTN_LEFT); area != nullptr) {
      (void)area->activate();
    }
    return;
  case shell_focus::ItemAction::Menu:
    if (InputArea* area = receiverOf(m_item, BTN_RIGHT); area != nullptr) {
      const float x = area->width() * 0.5F;
      const float y = area->height() * 0.5F;
      float sceneX = x;
      float sceneY = y;
      Node::mapToScene(area, x, y, sceneX, sceneY);
      const std::uint32_t serial = m_wayland.lastInputSerial();
      area->dispatchPress(x, y, BTN_RIGHT, true, sceneX, sceneY, serial);
      area->dispatchPress(x, y, BTN_RIGHT, false, sceneX, sceneY, serial);
    }
    return;
  case shell_focus::ItemAction::ScrollUp:
    wheel(m_item, -1.0F);
    return;
  case shell_focus::ItemAction::ScrollDown:
    wheel(m_item, 1.0F);
    return;
  }
}

void ShellFocus::onKeyboardEvent(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit) {
    return;
  }
  const shell_focus::Command command = shell_focus::commandFor(keyFor(event), m_vertical);
  if (const auto* move = std::get_if<shell_focus::Event>(&command)) {
    apply(*move);
  } else if (const auto* action = std::get_if<shell_focus::ItemAction>(&command); action != nullptr && m_item != nullptr) {
    act(*action);
  }
}

void ShellFocus::keyboardFocusChanged(wl_surface* surface, bool entered) {
  if (surface == nullptr || surface != m_surface) {
    return;
  }
  if (entered) {
    if (std::exchange(m_taking, false)) {
      m_holder->holdKeyboard(surface, LayerShellKeyboard::OnDemand);
    }
    return;
  }
  // The leave and the next surface's enter arrive together: look once both are in.
  DeferredCall::callLaterIfAlive(m_alive, [this, surface] {
    // A menu of ours takes the keyboard from its surface and gives it back.
    if (surface == m_surface && m_wayland.lastKeyboardSurface() != surface
        && dynamic_cast<PopupSurface*>(m_wayland.keyboardSurface()) == nullptr) {
      apply(shell_focus::Event::KeyboardLost);
    }
  });
}
