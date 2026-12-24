#include "shell/focus/shell_focus_model.h"

#include <algorithm>

namespace shell_focus {

  namespace {

    auto rowOf(const Spot& spot, std::span<const Group> groups) {
      return std::ranges::find_if(groups, [&spot](const Group& group) {
        return group.area == spot.area && group.index == spot.index;
      });
    }

    State firstControl(std::span<const Group> groups) {
      if (groups.empty()) {
        return Closed{};
      }
      return Focused{{.area = groups.front().area, .index = groups.front().index, .item = 0}};
    }

    // `spot` on the rows as they are now; a row that is gone hands the keyboard back.
    State onRows(Spot spot, std::span<const Group> groups) {
      const auto row = rowOf(spot, groups);
      if (row == groups.end()) {
        return Closed{};
      }
      spot.item = std::min(spot.item, row->items - 1);
      return Focused{spot};
    }

    State alongRows(const Spot& spot, std::span<const Group> groups, bool forward) {
      const auto row = rowOf(spot, groups);
      if (row == groups.end()) {
        return firstControl(groups);
      }
      const auto at = static_cast<std::size_t>(row - groups.begin());
      const Group& next = groups[(at + (forward ? 1 : groups.size() - 1)) % groups.size()];
      return Focused{{.area = next.area, .index = next.index, .item = 0}};
    }

    State alongRow(Spot spot, std::span<const Group> groups, bool forward) {
      const auto row = rowOf(spot, groups);
      if (row == groups.end()) {
        return Closed{};
      }
      spot.item = (std::min(spot.item, row->items - 1) + (forward ? 1 : row->items - 1)) % row->items;
      return Focused{spot};
    }

    State fromFocused(const Spot& spot, Event event, std::span<const Group> groups) {
      switch (event) {
      case Event::Shortcut:
      case Event::Escape:
      case Event::KeyboardLost:
        return Closed{};
      case Event::NextGroup:
        return alongRows(spot, groups, true);
      case Event::PreviousGroup:
        return alongRows(spot, groups, false);
      case Event::NextItem:
        return alongRow(spot, groups, true);
      case Event::PreviousItem:
        return alongRow(spot, groups, false);
      case Event::PanelOpened:
        return Lent{spot};
      case Event::PanelClosed:
        return Focused{spot};
      case Event::RowsChanged:
        return onRows(spot, groups);
      }
      return Closed{};
    }

    State fromLent(const Spot& spot, Event event, std::span<const Group> groups) {
      switch (event) {
      case Event::Shortcut:
        return firstControl(groups);
      case Event::Escape:
        return Closed{};
      case Event::PanelClosed:
        return onRows(spot, groups);
      case Event::NextGroup:
      case Event::PreviousGroup:
      case Event::NextItem:
      case Event::PreviousItem:
      case Event::PanelOpened:
      case Event::KeyboardLost:
      case Event::RowsChanged:
        return Lent{spot};
      }
      return Closed{};
    }

  } // namespace

  State transition(const State& state, Event event, std::span<const Group> groups) {
    if (const auto* focused = std::get_if<Focused>(&state)) {
      return fromFocused(focused->spot, event, groups);
    }
    if (const auto* lent = std::get_if<Lent>(&state)) {
      return fromLent(lent->spot, event, groups);
    }
    return event == Event::Shortcut ? firstControl(groups) : State{Closed{}};
  }

  Command commandFor(Key key, bool vertical) {
    switch (key) {
    case Key::Tab:
      return Event::NextGroup;
    case Key::BackTab:
      return Event::PreviousGroup;
    case Key::Left:
      return vertical ? Command{ItemAction::ScrollDown} : Command{Event::PreviousItem};
    case Key::Right:
      return vertical ? Command{ItemAction::ScrollUp} : Command{Event::NextItem};
    case Key::Up:
      return vertical ? Command{Event::PreviousItem} : Command{ItemAction::ScrollUp};
    case Key::Down:
      return vertical ? Command{Event::NextItem} : Command{ItemAction::ScrollDown};
    case Key::Activate:
      return ItemAction::Activate;
    case Key::Menu:
      return ItemAction::Menu;
    case Key::Escape:
      return Event::Escape;
    case Key::Other:
      break;
    }
    return std::monostate{};
  }

} // namespace shell_focus
