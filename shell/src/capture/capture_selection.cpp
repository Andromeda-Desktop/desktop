#include "capture/capture_selection.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <tuple>
#include <utility>

namespace capture_selection {
  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    bool overlapsAScreen(const LogicalRect& rect, const Desktop& desktop) {
      return std::ranges::any_of(desktop.screens, [&](const Screen& screen) {
        const LogicalRect& s = screen.logical;
        return rect.x < s.x + s.width
            && s.x < rect.x + rect.width
            && rect.y < s.y + s.height
            && s.y < rect.y + rect.height;
      });
    }

    bool placeable(const LogicalRect& rect, const Desktop& desktop) {
      return rect.width >= kMinSide && rect.height >= kMinSide && overlapsAScreen(rect, desktop);
    }

    double within(double value, int from, int length) {
      return std::clamp(value, static_cast<double>(from), static_cast<double>(from + length));
    }

    Point clamped(Point at, const LogicalRect& box) {
      return {.x = within(at.x, box.x, box.width), .y = within(at.y, box.y, box.height)};
    }

    // The first pixel and the number of pixels that a drag from `a` to `b` touches along one axis; a press alone, none.
    std::pair<int, int> span(double a, double b) {
      const int low = static_cast<int>(std::floor(std::min(a, b)));
      return {low, a == b ? 0 : static_cast<int>(std::ceil(std::max(a, b))) - low};
    }

    LogicalRect between(Point a, Point b) {
      const auto [x, width] = span(a.x, b.x);
      const auto [y, height] = span(a.y, b.y);
      return {.x = x, .y = y, .width = width, .height = height};
    }

    const Screen* screenAt(const Desktop& desktop, Point at) {
      const auto found = std::ranges::find_if(desktop.screens, [&](const Screen& s) { return contains(s.logical, at); });
      return found == desktop.screens.end() ? nullptr : &*found;
    }

    // Where the screens end against the pointer, along x (or y): it can go no further there.
    std::optional<int> stop(Point at, bool alongX, const Desktop& desktop) {
      const Screen* screen = screenAt(desktop, at);
      if (screen == nullptr) {
        return std::nullopt;
      }
      const double value = alongX ? at.x : at.y;
      const int low = alongX ? screen->logical.x : screen->logical.y;
      const int high = low + (alongX ? screen->logical.width : screen->logical.height);
      const auto open = [&](int beyond) {
        return screenAt(desktop, alongX ? Point{static_cast<double>(beyond), at.y}
                                        : Point{at.x, static_cast<double>(beyond)}) != nullptr;
      };
      if (value < low + 1.0 && !open(low - 1)) {
        return low;
      }
      if (value > high - 1.0 && !open(high)) {
        return high;
      }
      return std::nullopt;
    }

    // `rect` at its size, shifted so that it stays in `box`.
    LogicalRect inside(LogicalRect rect, const LogicalRect& box) {
      rect.width = std::min(rect.width, box.width);
      rect.height = std::min(rect.height, box.height);
      rect.x = std::clamp(rect.x, box.x, box.x + box.width - rect.width);
      rect.y = std::clamp(rect.y, box.y, box.y + box.height - rect.height);
      return rect;
    }

    bool movesLeft(Handle h) { return h == Handle::TopLeft || h == Handle::Left || h == Handle::BottomLeft; }
    bool movesRight(Handle h) { return h == Handle::TopRight || h == Handle::Right || h == Handle::BottomRight; }
    bool movesTop(Handle h) { return h == Handle::TopLeft || h == Handle::Top || h == Handle::TopRight; }
    bool movesBottom(Handle h) { return h == Handle::BottomLeft || h == Handle::Bottom || h == Handle::BottomRight; }

    // One side of a resized area from its fixed and its dragged edge: at least kMinSide, inside [from, from + length].
    std::pair<int, int> side(int fixed, double dragged, int from, int length) {
      const int edge = static_cast<int>(dragged < fixed ? std::floor(dragged) : std::ceil(dragged));
      int low = std::min(fixed, edge);
      const int size = std::max(std::abs(edge - fixed), kMinSide);
      low = std::clamp(low, from, std::max(from, from + length - size));
      return {low, size};
    }

    // The dragged edge follows the pointer at the distance it was taken at; a pointer that is stopped by the end of the
    // screens takes the edge there.
    Resizing resized(Resizing drag, Point at, const Desktop& desktop) {
      const LogicalRect box = bounds(desktop);
      const LogicalRect& o = drag.origin;
      const int left = o.x;
      const int right = o.x + o.width;
      const int top = o.y;
      const int bottom = o.y + o.height;
      LogicalRect area = o;
      Point dragged = at;
      if (movesLeft(drag.handle) || movesRight(drag.handle)) {
        const bool fromLeft = movesLeft(drag.handle);
        dragged.x = within((fromLeft ? left : right) + (at.x - drag.grab.x), box.x, box.width);
        if (const auto end = stop(at, true, desktop); end && at.x != drag.grab.x) {
          dragged.x = *end;
        }
        std::tie(area.x, area.width) = side(fromLeft ? right : left, dragged.x, box.x, box.width);
      }
      if (movesTop(drag.handle) || movesBottom(drag.handle)) {
        const bool fromTop = movesTop(drag.handle);
        dragged.y = within((fromTop ? top : bottom) + (at.y - drag.grab.y), box.y, box.height);
        if (const auto end = stop(at, false, desktop); end && at.y != drag.grab.y) {
          dragged.y = *end;
        }
        std::tie(area.y, area.height) = side(fromTop ? bottom : top, dragged.y, box.y, box.height);
      }
      drag.area = area;
      drag.dragged = {.x = within(dragged.x, area.x, area.width), .y = within(dragged.y, area.y, area.height)};
      return drag;
    }

    // What the pointer at `at` lights in window or screen mode.
    Selection lit(Mode mode, Point at, const Desktop& desktop) {
      if (mode == Mode::Screen) {
        const Screen* screen = screenAt(desktop, at);
        return screen != nullptr ? Selection{LitScreen{.output = screen->output}} : Selection{Nothing{}};
      }
      for (auto it = desktop.windows.rbegin(); it != desktop.windows.rend(); ++it) {
        if (contains(it->box, at) && screenAt(desktop, at) != nullptr) {
          return LitWindow{.identifier = it->identifier};
        }
      }
      return Nothing{};
    }

    bool allScreens(const Selection& selection) {
      const auto* screen = std::get_if<LitScreen>(&selection);
      return screen != nullptr && !screen->output;
    }

    int wrapped(int index, int count) { return ((index % count) + count) % count; }

    // Tab and arrows: the next window from the top of the stack down, or the next screen from left to right.
    Selection cycled(const Selection& selection, Mode mode, int step, const Desktop& desktop) {
      if (mode == Mode::Window) {
        const int count = static_cast<int>(desktop.windows.size());
        if (count == 0) {
          return Nothing{};
        }
        int at = step > 0 ? -1 : count;
        if (const auto* window = std::get_if<LitWindow>(&selection)) {
          for (int i = 0; i < count; ++i) {
            if (desktop.windows[static_cast<std::size_t>(count - 1 - i)].identifier == window->identifier) {
              at = i;
            }
          }
        }
        return LitWindow{
            .identifier = desktop.windows[static_cast<std::size_t>(count - 1 - wrapped(at + step, count))].identifier
        };
      }
      std::vector<const Screen*> order;
      order.reserve(desktop.screens.size());
      for (const Screen& screen : desktop.screens) {
        order.push_back(&screen);
      }
      std::ranges::sort(order, {}, [](const Screen* s) { return std::pair{s->logical.x, s->logical.y}; });
      const int count = static_cast<int>(order.size());
      if (count == 0) {
        return Nothing{};
      }
      int at = step > 0 ? -1 : count;
      if (const auto* screen = std::get_if<LitScreen>(&selection)) {
        for (int i = 0; i < count; ++i) {
          if (screen->output == order[static_cast<std::size_t>(i)]->output) {
            at = i;
          }
        }
      }
      return LitScreen{.output = order[static_cast<std::size_t>(wrapped(at + step, count))]->output};
    }

    Selection pressed(const Selection& selection, Point at, const Desktop& desktop) {
      const Point point = clamped(at, bounds(desktop));
      if (const auto* placed = std::get_if<Placed>(&selection)) {
        if (const auto handle = handleAt(placed->area, at)) {
          // No motion yet: the drag starts at the edge as it is.
          return resized({.origin = placed->area, .handle = *handle, .grab = at, .area = placed->area, .dragged = at},
                         at, desktop);
        }
        if (contains(placed->area, at)) {
          return Moving{.origin = placed->area, .grab = at, .area = placed->area};
        }
      }
      return Drawing{.anchor = point, .corner = point};
    }

    Selection moved(const Selection& selection, Point at, const Desktop& desktop) {
      const LogicalRect box = bounds(desktop);
      return std::visit(
          Overload{
              [&](const Drawing& d) -> Selection { return Drawing{.anchor = d.anchor, .corner = clamped(at, box)}; },
              [&](const Moving& m) -> Selection {
                LogicalRect area = m.origin;
                area.x += static_cast<int>(std::lround(at.x - m.grab.x));
                area.y += static_cast<int>(std::lround(at.y - m.grab.y));
                area = inside(area, box);
                Moving next = m;
                if (overlapsAScreen(area, desktop)) {
                  next.area = area;
                }
                return next;
              },
              [&](const Resizing& r) -> Selection {
                Resizing next = resized(r, at, desktop);
                if (!overlapsAScreen(next.area, desktop)) {
                  next.area = r.area;
                }
                return next;
              },
              [&](const auto& other) -> Selection { return other; },
          },
          selection
      );
    }

    Selection released(const Selection& selection, const Desktop& desktop) {
      if (const auto* drawing = std::get_if<Drawing>(&selection)) {
        const LogicalRect area = between(drawing->anchor, drawing->corner);
        // A pointer that went a pixel or less picked nothing, whatever pixel edges it crossed.
        const bool went = std::abs(drawing->corner.x - drawing->anchor.x) > 1.0
            && std::abs(drawing->corner.y - drawing->anchor.y) > 1.0;
        return went && placeable(area, desktop) ? Selection{Placed{area}} : Selection{Nothing{}};
      }
      if (const auto* moving = std::get_if<Moving>(&selection)) {
        return Placed{moving->area};
      }
      if (const auto* resizing = std::get_if<Resizing>(&selection)) {
        return Placed{resizing->area};
      }
      return selection;
    }

    Selection nudged(const Placed& placed, const Nudge& nudge, const Desktop& desktop) {
      const LogicalRect box = bounds(desktop);
      LogicalRect area = placed.area;
      if (nudge.resize) {
        const int maxWidth = box.x + box.width - area.x;
        const int maxHeight = box.y + box.height - area.y;
        area.width = std::clamp(area.width + nudge.dx, kMinSide, std::max(kMinSide, maxWidth));
        area.height = std::clamp(area.height + nudge.dy, kMinSide, std::max(kMinSide, maxHeight));
      } else {
        area.x += nudge.dx;
        area.y += nudge.dy;
        area = inside(area, box);
      }
      return overlapsAScreen(area, desktop) ? Selection{Placed{area}} : Selection{placed};
    }

  } // namespace

  bool contains(const LogicalRect& rect, Point at) {
    return at.x >= rect.x && at.y >= rect.y && at.x < rect.x + rect.width && at.y < rect.y + rect.height;
  }

  LogicalRect bounds(const Desktop& desktop) {
    if (desktop.screens.empty()) {
      return {};
    }
    const LogicalRect& first = desktop.screens.front().logical;
    int left = first.x;
    int top = first.y;
    int right = first.x + first.width;
    int bottom = first.y + first.height;
    for (const Screen& screen : desktop.screens) {
      left = std::min(left, screen.logical.x);
      top = std::min(top, screen.logical.y);
      right = std::max(right, screen.logical.x + screen.logical.width);
      bottom = std::max(bottom, screen.logical.y + screen.logical.height);
    }
    return {.x = left, .y = top, .width = right - left, .height = bottom - top};
  }

  std::optional<LogicalRect> areaOf(const Selection& selection) {
    return std::visit(
        Overload{
            [](const Drawing& d) -> std::optional<LogicalRect> { return between(d.anchor, d.corner); },
            [](const Placed& p) -> std::optional<LogicalRect> { return p.area; },
            [](const Moving& m) -> std::optional<LogicalRect> { return m.area; },
            [](const Resizing& r) -> std::optional<LogicalRect> { return r.area; },
            [](const auto&) -> std::optional<LogicalRect> { return std::nullopt; },
        },
        selection
    );
  }

  bool dragging(const Selection& selection) {
    return std::holds_alternative<Drawing>(selection)
        || std::holds_alternative<Moving>(selection)
        || std::holds_alternative<Resizing>(selection);
  }

  std::optional<Point> draggedPoint(const Selection& selection) {
    if (const auto* drawing = std::get_if<Drawing>(&selection)) {
      return drawing->corner;
    }
    if (const auto* resizing = std::get_if<Resizing>(&selection)) {
      return resizing->dragged;
    }
    return std::nullopt;
  }

  std::optional<Handle> handleAt(const LogicalRect& area, Point at) {
    // Within kHandleReach outside an edge, and within a quarter of the side inside it.
    const auto reach = [](double value, int low, int high) -> std::pair<bool, bool> {
      const int in = std::min(kHandleReach, (high - low) / 4);
      return {value >= low - kHandleReach && value <= low + in, value >= high - in && value <= high + kHandleReach};
    };
    const auto [left, right] = reach(at.x, area.x, area.x + area.width);
    const auto [top, bottom] = reach(at.y, area.y, area.y + area.height);
    const bool alongX = at.x >= area.x - kHandleReach && at.x <= area.x + area.width + kHandleReach;
    const bool alongY = at.y >= area.y - kHandleReach && at.y <= area.y + area.height + kHandleReach;
    if (top && left) {
      return Handle::TopLeft;
    }
    if (top && right) {
      return Handle::TopRight;
    }
    if (bottom && right) {
      return Handle::BottomRight;
    }
    if (bottom && left) {
      return Handle::BottomLeft;
    }
    if (top && alongX) {
      return Handle::Top;
    }
    if (bottom && alongX) {
      return Handle::Bottom;
    }
    if (left && alongY) {
      return Handle::Left;
    }
    if (right && alongY) {
      return Handle::Right;
    }
    return std::nullopt;
  }

  const Window* windowOf(const Desktop& desktop, const std::string& identifier) {
    const auto found = std::ranges::find(desktop.windows, identifier, &Window::identifier);
    return found == desktop.windows.end() ? nullptr : &*found;
  }

  std::optional<ScreenArea> onOneScreen(const Desktop& desktop, const LogicalRect& area) {
    std::optional<ScreenArea> most;
    long long held = 0;
    for (const Screen& screen : desktop.screens) {
      const LogicalRect& s = screen.logical;
      const int left = std::max(area.x, s.x);
      const int top = std::max(area.y, s.y);
      const LogicalRect part{
          .x = left,
          .y = top,
          .width = std::max(0, std::min(area.x + area.width, s.x + s.width) - left),
          .height = std::max(0, std::min(area.y + area.height, s.y + s.height) - top),
      };
      if (const long long pixels = static_cast<long long>(part.width) * part.height; pixels > held) {
        held = pixels;
        most = ScreenArea{.output = screen.output, .rect = part};
      }
    }
    if (most && (most->rect.width < kMinSide || most->rect.height < kMinSide)) {
      return std::nullopt;
    }
    return most;
  }

  Transition transition(State state, const Event& event, const Desktop& desktop) {
    Action action = Action::None;
    Selection& selection = state.selection;
    const bool area = drawsArea(state.mode);
    std::visit(
        Overload{
            [&](const Press& e) {
              if (dragging(selection)) {
                return;
              }
              if (area) {
                selection = pressed(selection, e.at, desktop);
              } else if (!allScreens(selection)) {
                selection = lit(state.mode, e.at, desktop);
              }
            },
            [&](const Motion& e) {
              if (area) {
                selection = moved(selection, e.at, desktop);
              } else if (!allScreens(selection)) {
                selection = lit(state.mode, e.at, desktop);
              }
            },
            [&](const Release& e) {
              if (area) {
                selection = moved(selection, e.at, desktop);
                const auto* drawing = std::get_if<Drawing>(&selection);
                const bool framesText = state.mode == Mode::Text && drawing != nullptr;
                if (framesText) {
                  const LogicalRect frame = between(drawing->anchor, drawing->corner);
                  if (frame.width <= kClickReach && frame.height <= kClickReach) {
                    action = Action::TakePoint;
                    selection = Nothing{};
                    return;
                  }
                }
                selection = released(selection, desktop);
                if (framesText && std::holds_alternative<Placed>(selection)) {
                  action = Action::Take;
                }
              } else if (!std::holds_alternative<Nothing>(selection)) {
                action = Action::Take;
              }
            },
            [&](const Escape&) {
              action = dragging(selection) ? Action::None : Action::Close;
              selection = Nothing{};
            },
            [&](const Take&) {
              if (!dragging(selection) && !std::holds_alternative<Nothing>(selection)) {
                action = Action::Take;
              }
            },
            [&](const Nudge& e) {
              if (const auto* placed = std::get_if<Placed>(&selection)) {
                selection = nudged(*placed, e, desktop);
              }
            },
            [&](const Cycle& e) {
              if (!area) {
                selection = cycled(selection, state.mode, e.step, desktop);
              }
            },
            [&](const SetMode& e) {
              if (e.mode != state.mode || allScreens(selection)) {
                selection = Nothing{};
                state.mode = e.mode;
              }
            },
            [&](const Place& e) {
              if (!area || dragging(selection)) {
                return;
              }
              const LogicalRect box = bounds(desktop);
              const int left = std::max(e.area.x, box.x);
              const int top = std::max(e.area.y, box.y);
              const LogicalRect clipped{
                  .x = left,
                  .y = top,
                  .width = std::min(e.area.x + e.area.width, box.x + box.width) - left,
                  .height = std::min(e.area.y + e.area.height, box.y + box.height) - top,
              };
              if (placeable(clipped, desktop)) {
                selection = Placed{clipped};
              }
            },
            [&](const LightAll&) {
              state.mode = Mode::Screen;
              selection = LitScreen{.output = std::nullopt};
            },
        },
        event
    );
    return {.state = std::move(state), .action = action};
  }

} // namespace capture_selection
