#pragma once

#include "compositors/screencopy_capture.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// What the user has selected on the capture overlay. transition() is pure: all coordinates are global and logical.
namespace capture_selection {

  // A pointer position, with its fraction: an area holds every logical pixel that a drag touches.
  struct Point {
    double x = 0.0;
    double y = 0.0;
    bool operator==(const Point&) const = default;
  };

  struct Screen {
    std::string output;
    LogicalRect logical;
  };
  struct Window {
    std::string identifier;
    // With the title bar.
    LogicalRect box;
  };
  struct Desktop {
    std::vector<Screen> screens;
    // Bottom first.
    std::vector<Window> windows;
  };

  // Text: the text in an area, which is taken as soon as it is drawn. Page: an area whose page is then scrolled.
  enum class Mode : std::uint8_t { Area, Window, Screen, Text, Page };
  // An area is selected, not a thing that is lit.
  [[nodiscard]] constexpr bool drawsArea(Mode mode) {
    return mode == Mode::Area || mode == Mode::Text || mode == Mode::Page;
  }

  // The eight handles of an area, clockwise from the top left corner.
  enum class Handle : std::uint8_t { TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left };

  // A press this close to a handle or an edge resizes. Inside a small area the reach shrinks, so it can still be moved.
  inline constexpr int kHandleReach = 12;
  // An area has at least this many logical pixels on each side.
  inline constexpr int kMinSide = 2;
  // In Mode::Text a press that moves no further than this is a click.
  inline constexpr int kClickReach = 4;

  struct Nothing {};
  struct Drawing {
    Point anchor;
    Point corner;
  };
  struct Placed {
    LogicalRect area;
  };
  struct Moving {
    LogicalRect origin;
    Point grab;
    LogicalRect area;
  };
  struct Resizing {
    LogicalRect origin;
    Handle handle;
    Point grab;
    LogicalRect area;
    // Where the grabbed corner or edge is now.
    Point dragged;
  };
  struct LitWindow {
    std::string identifier;
  };
  struct LitScreen {
    // Empty for every screen at once.
    std::optional<std::string> output;
  };
  using Selection = std::variant<Nothing, Drawing, Placed, Moving, Resizing, LitWindow, LitScreen>;

  struct State {
    Mode mode = Mode::Area;
    Selection selection;
  };

  struct Press {
    Point at;
  };
  // With or without a button.
  struct Motion {
    Point at;
  };
  // The button that pressed goes up.
  struct Release {
    Point at;
  };
  struct Escape {};
  // Enter, a double click or the Capture button.
  struct Take {};
  // Arrow keys: move the area, or with `resize` its right and bottom edges.
  struct Nudge {
    int dx = 0;
    int dy = 0;
    bool resize = false;
  };
  // Tab and arrow keys over windows or screens.
  struct Cycle {
    int step = 1;
  };
  struct SetMode {
    Mode mode;
  };
  // An area that is already known: the last one, or the whole desktop.
  struct Place {
    LogicalRect area;
  };
  struct LightAll {};
  using Event = std::variant<Press, Motion, Release, Escape, Take, Nudge, Cycle, SetMode, Place, LightAll>;

  // TakePoint: the text under the click.
  enum class Action : std::uint8_t { None, Take, TakePoint, Close };

  struct Transition {
    State state;
    Action action = Action::None;
  };

  [[nodiscard]] Transition transition(State state, const Event& event, const Desktop& desktop);

  // The box around every screen.
  [[nodiscard]] LogicalRect bounds(const Desktop& desktop);
  // The area that is drawn, placed or dragged.
  [[nodiscard]] std::optional<LogicalRect> areaOf(const Selection& selection);
  [[nodiscard]] bool dragging(const Selection& selection);
  // The corner or edge point that a drag moves, for the loupe.
  [[nodiscard]] std::optional<Point> draggedPoint(const Selection& selection);
  // The handle that a press at `at` takes hold of.
  [[nodiscard]] std::optional<Handle> handleAt(const LogicalRect& area, Point at);
  [[nodiscard]] bool contains(const LogicalRect& rect, Point at);
  [[nodiscard]] const Window* windowOf(const Desktop& desktop, const std::string& identifier);

  struct ScreenArea {
    std::string output;
    LogicalRect rect;
  };
  // The part of `area` on the screen that holds most of it: a page is scrolled and read on one screen. Nothing when
  // that part has less than kMinSide on a side.
  [[nodiscard]] std::optional<ScreenArea> onOneScreen(const Desktop& desktop, const LogicalRect& area);

} // namespace capture_selection
