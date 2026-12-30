#include "shell/focus/shell_focus_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <array>
#include <cstdio>
#include <vector>

// Keyboard reach: where every event takes the focus from every state, and what each key does on a row.
namespace {
  using namespace shell_focus;

  // Two bar islands and the dock.
  const std::vector<Group> kRows{
      {.area = Area::Bar, .index = 0, .items = 2},
      {.area = Area::Bar, .index = 2, .items = 3},
      {.area = Area::Dock, .index = 0, .items = 4},
  };

  Spot bar(std::size_t index, std::size_t item) { return {.area = Area::Bar, .index = index, .item = item}; }
  Spot dock(std::size_t item) { return {.area = Area::Dock, .index = 0, .item = item}; }
  Spot banner(std::size_t item) { return {.area = Area::Banner, .index = 0, .item = item}; }

  constexpr std::array kEvents{
      Event::Shortcut,     Event::NextGroup,   Event::PreviousGroup, Event::NextItem,     Event::PreviousItem,
      Event::Escape,       Event::PanelOpened, Event::PanelClosed,   Event::KeyboardLost, Event::RowsChanged,
  };

  struct Row {
    State from;
    std::array<State, kEvents.size()> to; // in the order of kEvents
  };

  void table() {
    const State closed = Closed{};
    const State first = Focused{bar(0, 0)};
    const std::array rows{
        Row{closed, {first, closed, closed, closed, closed, closed, closed, closed, closed, closed}},
        // The first island.
        Row{Focused{bar(0, 1)},
            {closed, Focused{bar(2, 0)}, Focused{dock(0)}, Focused{bar(0, 0)}, Focused{bar(0, 0)}, closed,
             Lent{bar(0, 1)}, Focused{bar(0, 1)}, closed, Focused{bar(0, 1)}}},
        // The last row wraps to the first.
        Row{Focused{dock(3)},
            {closed, Focused{bar(0, 0)}, Focused{bar(2, 0)}, Focused{dock(0)}, Focused{dock(2)}, closed, Lent{dock(3)},
             Focused{dock(3)}, closed, Focused{dock(3)}}},
        // The row went away (the banner left): Tab starts over, an arrow or a change gives the keyboard back.
        Row{Focused{banner(0)},
            {closed, first, first, closed, closed, closed, Lent{banner(0)}, Focused{banner(0)}, closed, closed}},
        // Controls left the row: the focus stays on the last one.
        Row{Focused{bar(2, 7)},
            {closed, Focused{dock(0)}, Focused{bar(0, 0)}, Focused{bar(2, 0)}, Focused{bar(2, 1)}, closed,
             Lent{bar(2, 7)}, Focused{bar(2, 7)}, closed, Focused{bar(2, 2)}}},
        // A panel has the keyboard: only its closing, the shortcut and Escape move the focus.
        Row{Lent{bar(2, 1)},
            {first, Lent{bar(2, 1)}, Lent{bar(2, 1)}, Lent{bar(2, 1)}, Lent{bar(2, 1)}, closed, Lent{bar(2, 1)},
             Focused{bar(2, 1)}, Lent{bar(2, 1)}, Lent{bar(2, 1)}}},
        // The widget the panel came from is gone when it closes.
        Row{Lent{banner(1)},
            {first, Lent{banner(1)}, Lent{banner(1)}, Lent{banner(1)}, Lent{banner(1)}, closed, Lent{banner(1)}, closed,
             Lent{banner(1)}, Lent{banner(1)}}},
    };
    for (std::size_t r = 0; r < rows.size(); ++r) {
      for (std::size_t e = 0; e < kEvents.size(); ++e) {
        if (transition(rows[r].from, kEvents[e], kRows) != rows[r].to[e]) {
          std::fprintf(stderr, "state %zu, event %zu\n", r, e);
          TEST_CHECK(false);
        }
      }
    }
    // With no control anywhere the shortcut takes nothing.
    TEST_CHECK((transition(closed, Event::Shortcut, {}) == closed));
    TEST_CHECK((transition(first, Event::NextGroup, {}) == closed));
    TEST_CHECK((transition(first, Event::RowsChanged, {}) == closed));
  }

  void keys() {
    for (const bool vertical : {false, true}) {
      TEST_CHECK((commandFor(Key::Tab, vertical) == Command{Event::NextGroup}));
      TEST_CHECK((commandFor(Key::BackTab, vertical) == Command{Event::PreviousGroup}));
      TEST_CHECK((commandFor(Key::Activate, vertical) == Command{ItemAction::Activate}));
      TEST_CHECK((commandFor(Key::Menu, vertical) == Command{ItemAction::Menu}));
      TEST_CHECK((commandFor(Key::Escape, vertical) == Command{Event::Escape}));
      TEST_CHECK((commandFor(Key::Other, vertical) == Command{}));
    }
    TEST_CHECK((commandFor(Key::Left, false) == Command{Event::PreviousItem}));
    TEST_CHECK((commandFor(Key::Right, false) == Command{Event::NextItem}));
    TEST_CHECK((commandFor(Key::Up, false) == Command{ItemAction::ScrollUp}));
    TEST_CHECK((commandFor(Key::Down, false) == Command{ItemAction::ScrollDown}));
    TEST_CHECK((commandFor(Key::Up, true) == Command{Event::PreviousItem}));
    TEST_CHECK((commandFor(Key::Down, true) == Command{Event::NextItem}));
    TEST_CHECK((commandFor(Key::Right, true) == Command{ItemAction::ScrollUp}));
    TEST_CHECK((commandFor(Key::Left, true) == Command{ItemAction::ScrollDown}));
  }
} // namespace

TEST_MAIN(shell_focus) {
  table();
  keys();
  return 0;
}
