#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>

// Where the keyboard is while it is in the shell (rulebook 11): which row of controls, and which of them.
namespace shell_focus {

  enum class Area : std::uint8_t { Bar, Dock, Banner };

  // One row of controls as it is now: a bar island, the dock, the shown banner. Rows are listed in Tab order.
  struct Group {
    Area area = Area::Bar;
    std::size_t index = 0; // among the rows of its area; stays the same while the row is there
    std::size_t items = 0; // never 0
    bool operator==(const Group&) const = default;
  };

  struct Spot {
    Area area = Area::Bar;
    std::size_t index = 0;
    std::size_t item = 0;
    bool operator==(const Spot&) const = default;
  };

  struct Closed {
    bool operator==(const Closed&) const = default;
  };
  struct Focused {
    Spot spot;
    bool operator==(const Focused&) const = default;
  };
  // A panel opened while the shell had the keyboard holds it now; it comes back to `spot` when the panel closes.
  struct Lent {
    Spot spot;
    bool operator==(const Lent&) const = default;
  };
  using State = std::variant<Closed, Focused, Lent>;

  enum class Event : std::uint8_t {
    Shortcut,
    NextGroup,
    PreviousGroup,
    NextItem,
    PreviousItem,
    Escape,
    PanelOpened,
    PanelClosed,
    KeyboardLost,
    RowsChanged,
  };

  [[nodiscard]] State transition(const State& state, Event event, std::span<const Group> groups);

  enum class Key : std::uint8_t { Tab, BackTab, Left, Right, Up, Down, Activate, Menu, Escape, Other };

  // Done to the control the focus is on.
  enum class ItemAction : std::uint8_t { Activate, Menu, ScrollUp, ScrollDown };

  using Command = std::variant<std::monostate, Event, ItemAction>;

  // The arrows along a row move on it; the two across it do what the wheel does on the control.
  [[nodiscard]] Command commandFor(Key key, bool vertical);

} // namespace shell_focus
