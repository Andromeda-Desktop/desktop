// Model and table tests of the selection on the capture overlay.
//
// Model: seeded random layouts (several screens, gaps, negative places) and random events. After every event: a placed
// or dragged area has at least kMinSide logical pixels each way, stays in the box around the screens and touches one of
// them; a lit window or screen exists; only a finished selection is taken; Escape ends in nothing.
//
// Table: every state with every event.
#include "capture/capture_selection.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <print>
#include <random>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace capture_selection;

namespace {

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  constexpr std::array kStateNames{"nothing", "drawing", "placed", "moving", "resizing", "window", "screen"};
  static_assert(kStateNames.size() == std::variant_size_v<Selection>, "a new state needs a column in the table");

  const char* name(const Selection& selection) { return kStateNames[selection.index()]; }

  const char* name(Action action) {
    switch (action) {
    case Action::None:
      return "";
    case Action::Take:
      return "|take";
    case Action::TakePoint:
      return "|point";
    case Action::Close:
      return "|close";
    }
    return "|?";
  }

  // Two screens side by side, the second one higher and left of the origin, and two windows that overlap.
  Desktop sampleDesktop() {
    return {
        .screens =
            {{.output = "A", .logical = {.x = 0, .y = 0, .width = 1000, .height = 800}},
             {.output = "B", .logical = {.x = -600, .y = -200, .width = 600, .height = 400}}},
        .windows =
            {{.identifier = "under", .box = {.x = 100, .y = 100, .width = 400, .height = 300}},
             {.identifier = "over", .box = {.x = 300, .y = 200, .width = 400, .height = 300}}},
    };
  }

  constexpr LogicalRect kArea{.x = 100, .y = 100, .width = 200, .height = 100};

  State sample(std::size_t index) {
    switch (index) {
    case 0:
      return {.mode = Mode::Area, .selection = Nothing{}};
    case 1:
      return {.mode = Mode::Area, .selection = Drawing{.anchor = {10, 10}, .corner = {60, 40}}};
    case 2:
      return {.mode = Mode::Area, .selection = Placed{kArea}};
    case 3:
      return {.mode = Mode::Area, .selection = Moving{.origin = kArea, .grab = {150, 150}, .area = kArea}};
    case 4:
      return {
          .mode = Mode::Area,
          .selection = Resizing{
              .origin = kArea, .handle = Handle::BottomRight, .grab = {300, 200}, .area = kArea, .dragged = {300, 200}
          }
      };
    case 5:
      return {.mode = Mode::Window, .selection = LitWindow{.identifier = "under"}};
    default:
      return {.mode = Mode::Screen, .selection = LitScreen{.output = "A"}};
    }
  }

  struct Row {
    const char* event;
    Event sample;
    // Per state: the state after, with "|take" or "|close" for what the overlay does.
    std::array<const char*, std::variant_size_v<Selection>> cells;
  };

  void testTable() {
    const std::array table{
        Row{"press", Press{{150, 150}}, {"drawing", "drawing", "moving", "moving", "resizing", "window", "screen"}},
        Row{"press outside",
            Press{{700, 700}},
            {"drawing", "drawing", "drawing", "moving", "resizing", "nothing", "screen"}},
        Row{"motion", Motion{{700, 700}}, {"nothing", "drawing", "placed", "moving", "resizing", "nothing", "screen"}},
        Row{"release",
            Release{{160, 160}},
            {"nothing", "placed", "placed", "placed", "placed", "window|take", "screen|take"}},
        Row{"escape",
            Escape{},
            {"nothing|close", "nothing", "nothing|close", "nothing", "nothing", "nothing|close", "nothing|close"}},
        Row{"take", Take{}, {"nothing", "drawing", "placed|take", "moving", "resizing", "window|take", "screen|take"}},
        Row{"nudge", Nudge{.dx = 1}, {"nothing", "drawing", "placed", "moving", "resizing", "window", "screen"}},
        Row{"cycle", Cycle{1}, {"nothing", "drawing", "placed", "moving", "resizing", "window", "screen"}},
        Row{"mode area",
            SetMode{Mode::Area},
            {"nothing", "drawing", "placed", "moving", "resizing", "nothing", "nothing"}},
        Row{"mode window",
            SetMode{Mode::Window},
            {"nothing", "nothing", "nothing", "nothing", "nothing", "window", "nothing"}},
        Row{"mode page",
            SetMode{Mode::Page},
            {"nothing", "nothing", "nothing", "nothing", "nothing", "nothing", "nothing"}},
        Row{"place", Place{kArea}, {"placed", "drawing", "placed", "moving", "resizing", "window", "screen"}},
        Row{"all screens", LightAll{}, {"screen", "screen", "screen", "screen", "screen", "screen", "screen"}},
    };
    // One row for each event type; two for press and mode.
    static_assert(std::variant_size_v<Event> == 10, "a new event needs a row in the table");
    const Desktop desktop = sampleDesktop();
    std::set<std::size_t> events;
    for (const Row& row : table) {
      events.insert(row.sample.index());
      for (std::size_t s = 0; s < row.cells.size(); ++s) {
        g_where = std::string("table ") + kStateNames[s] + " x " + row.event;
        const State before = sample(s);
        check(before.selection.index() == s, "wrong sample state");
        const Transition after = transition(before, row.sample, desktop);
        const std::string got = std::string(name(after.state.selection)) + name(after.action);
        check(got == row.cells[s], std::string("expected ") + row.cells[s] + ", got " + got);
      }
    }
    g_where = "table";
    check(events.size() == std::variant_size_v<Event>, "an event has no row");
  }

  void testCases() {
    const Desktop desktop = sampleDesktop();
    const auto run = [&](State state, const std::vector<Event>& events) {
      Transition step{.state = std::move(state)};
      for (const Event& event : events) {
        step = transition(step.state, event, desktop);
      }
      return step;
    };
    const auto area = [](const State& state) { return areaOf(state.selection).value_or(LogicalRect{}); };
    const auto same = [](const LogicalRect& a, const LogicalRect& b) {
      return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    };
    const State empty{};

    g_where = "a click and a drag of one pixel select nothing";
    for (const Point to : {Point{50, 50}, Point{51, 51}, Point{51, 90}, Point{90, 50}}) {
      const Transition step = run(empty, {Press{{50, 50}}, Motion{to}, Release{to}});
      check(std::holds_alternative<Nothing>(step.state.selection), "something is selected");
    }

    g_where = "drawn up and to the left";
    Transition step = run(empty, {Press{{300, 200}}, Release{{100, 100}}});
    check(same(area(step.state), kArea), "wrong area");

    g_where = "dragged past the desktop";
    step = run(empty, {Press{{900, 700}}, Release{{5000, 5000}}});
    check(same(area(step.state), {.x = 900, .y = 700, .width = 100, .height = 100}), "not clamped");

    g_where = "across the screens to negative places";
    step = run(empty, {Press{{100, 100}}, Release{{-100, -50}}});
    check(same(area(step.state), {.x = -100, .y = -50, .width = 200, .height = 150}), "wrong area");

    g_where = "in the part of the box without a screen";
    step = run(empty, {Press{{-500, 500}}, Release{{-400, 600}}});
    check(std::holds_alternative<Nothing>(step.state.selection), "an area that shows nothing");

    g_where = "moved past the edge keeps its size";
    step = run(sample(2), {Press{{150, 150}}, Release{{5000, 150}}});
    check(same(area(step.state), {.x = 800, .y = 100, .width = 200, .height = 100}), "wrong area");

    g_where = "resized through the fixed edge";
    step = run(sample(2), {Press{{300, 200}}, Release{{40, 50}}});
    check(same(area(step.state), {.x = 40, .y = 50, .width = 60, .height = 50}), "not flipped");

    g_where = "resized onto the fixed edge";
    step = run(sample(2), {Press{{300, 150}}, Release{{100, 150}}});
    check(area(step.state).width == kMinSide && area(step.state).height == 100, "no minimum width");

    g_where = "a small area can still be moved";
    step = run(empty, {Press{{10, 10}}, Release{{30, 30}}, Press{{20, 20}}});
    check(std::holds_alternative<Moving>(step.state.selection), "its middle resizes");

    g_where = "the topmost window under the pointer";
    const State window{.mode = Mode::Window, .selection = Nothing{}};
    const auto lit = [](const State& state) {
      const auto* w = std::get_if<LitWindow>(&state.selection);
      return w != nullptr ? w->identifier : std::string();
    };
    check(lit(run(window, {Motion{{350, 250}}}).state) == "over", "not the top one");
    check(lit(run(window, {Motion{{150, 150}}}).state) == "under", "a covered window cannot be picked");

    g_where = "tab goes through the windows from the top";
    step = run(window, {Cycle{1}});
    check(lit(step.state) == "over", "wrong first");
    step = run(step.state, {Cycle{1}});
    check(lit(step.state) == "under", "wrong second");
    check(lit(run(step.state, {Cycle{1}}).state) == "over", "does not wrap");
    check(lit(run(window, {Cycle{-1}}).state) == "under", "wrong last");

    g_where = "arrows go through the screens from the left";
    const State screen{.mode = Mode::Screen, .selection = Nothing{}};
    const auto output = [](const State& state) {
      const auto* s = std::get_if<LitScreen>(&state.selection);
      return s != nullptr ? s->output.value_or("all") : std::string();
    };
    step = run(screen, {Cycle{1}});
    check(output(step.state) == "B", "wrong first");
    check(output(run(step.state, {Cycle{1}}).state) == "A", "wrong second");

    g_where = "all screens stay chosen under the pointer";
    step = run(empty, {LightAll{}, Motion{{10, 10}}, Press{{10, 10}}, Release{{10, 10}}});
    check(output(step.state) == "all" && step.action == Action::Take, "not all screens");
    check(std::holds_alternative<Nothing>(run(step.state, {SetMode{Mode::Screen}}).state.selection),
          "screen mode does not leave all screens");

    const State text{.mode = Mode::Text, .selection = Nothing{}};
    g_where = "a frame around text is taken when it is let go";
    step = run(text, {Press{{100, 100}}, Motion{{200, 150}}, Release{{300, 200}}});
    check(step.action == Action::Take && same(area(step.state), kArea), "not taken");

    g_where = "a click takes the text under it, also with a shaking hand";
    for (const Point to : {Point{100, 100}, Point{104, 97}}) {
      step = run(text, {Press{{100, 100}}, Motion{to}, Release{to}});
      check(step.action == Action::TakePoint && std::holds_alternative<Nothing>(step.state.selection), "no click");
    }

    g_where = "a line without height frames no text";
    step = run(text, {Press{{100, 100}}, Release{{300, 100}}});
    check(step.action == Action::None && std::holds_alternative<Nothing>(step.state.selection), "something is taken");

    g_where = "a frame placed with the keyboard waits for Enter";
    step = run(text, {Place{kArea}, Press{{150, 150}}, Release{{160, 160}}});
    check(step.action == Action::None && std::holds_alternative<Placed>(step.state.selection), "taken by a move");
    check(run(step.state, {Take{}}).action == Action::Take, "Enter takes nothing");

    g_where = "the whole desktop";
    step = run(empty, {Place{bounds(desktop)}});
    check(same(area(step.state), {.x = -600, .y = -200, .width = 1600, .height = 1000}), "wrong area");

    g_where = "a page's area is drawn and waits for Capture";
    const State page{.mode = Mode::Page, .selection = Nothing{}};
    step = run(page, {Press{{100, 100}}, Release{{300, 200}}});
    check(step.action == Action::None && same(area(step.state), kArea), "not placed");
    check(run(step.state, {Take{}}).action == Action::Take, "Capture takes nothing");

    g_where = "a page is cut to the screen that holds most of it";
    const auto on = [&](const LogicalRect& rect) { return onOneScreen(desktop, rect); };
    auto cut = on({.x = -100, .y = -50, .width = 300, .height = 150});
    check(cut && cut->output == "A" && same(cut->rect, {.x = 0, .y = 0, .width = 200, .height = 100}), "not A's part");
    cut = on({.x = -300, .y = -50, .width = 400, .height = 150});
    check(
        cut && cut->output == "B" && same(cut->rect, {.x = -300, .y = -50, .width = 300, .height = 150}), "not B's part"
    );
    check(!on({.x = -500, .y = 500, .width = 100, .height = 100}), "a part of no screen");
    check(!on({.x = 999, .y = 100, .width = 50, .height = 50}), "a part too narrow to scroll");
  }

  void testEdges() {
    // The pointer stops 1/256 short of the right and bottom ends.
    constexpr double kShort = 1.0 / 256.0;
    const LogicalRect whole{.x = -1920, .y = -100, .width = 1280, .height = 800};
    const Desktop one{.screens = {{.output = "A", .logical = whole}}, .windows = {}};
    const std::array<Point, 4> corners{
        Point{-1920.0, -100.0}, Point{-640.0 - kShort, -100.0}, Point{-640.0 - kShort, 700.0 - kShort},
        Point{-1920.0, 700.0 - kShort}
    };
    const auto run = [](const Desktop& desktop, State state, const std::vector<Event>& events) {
      for (const Event& event : events) {
        state = transition(std::move(state), event, desktop).state;
      }
      return state;
    };
    const auto is = [](const State& state, const LogicalRect& want, const std::string& what) {
      const LogicalRect got = areaOf(state.selection).value_or(LogicalRect{});
      check(got.x == want.x && got.y == want.y && got.width == want.width && got.height == want.height,
            std::format("{}: {},{} {}x{}", what, got.x, got.y, got.width, got.height));
    };

    g_where = "a drag from a corner to the opposite one takes the whole screen";
    for (std::size_t i = 0; i < corners.size(); ++i) {
      const Point from = corners[i];
      const Point to = corners[(i + 2) % corners.size()];
      is(run(one, {}, {Press{from}, Motion{to}, Release{to}}), whole, "drawn from corner " + std::to_string(i));
    }

    g_where = "two handles dragged to opposite corners take the whole screen";
    // The handles of an area at -1720,100 400x200, each taken 5 pixels outside it.
    const State placed{.mode = Mode::Area, .selection = Placed{{.x = -1720, .y = 100, .width = 400, .height = 200}}};
    const std::array<Point, 4> outside{
        Point{-1725.0, 95.0}, Point{-1315.0, 95.0}, Point{-1315.0, 305.0}, Point{-1725.0, 305.0}
    };
    for (std::size_t i = 0; i < corners.size(); ++i) {
      const std::size_t across = (i + 2) % corners.size();
      const State first = run(one, placed, {Press{outside[i]}, Release{corners[i]}});
      const LogicalRect now = areaOf(first.selection).value_or(LogicalRect{});
      const Point second{
          across == 1 || across == 2 ? now.x + now.width + 5.0 : now.x - 5.0,
          across >= 2 ? now.y + now.height + 5.0 : now.y - 5.0
      };
      is(run(one, first, {Press{second}, Release{corners[across]}}), whole, "from corner " + std::to_string(i));
    }

    g_where = "the end of a lower screen beside a higher one stops the pointer too";
    const Desktop steps{
        .screens =
            {{.output = "A", .logical = {.x = 0, .y = 0, .width = 1000, .height = 600}},
             {.output = "B", .logical = {.x = 1000, .y = 0, .width = 1000, .height = 900}}},
        .windows = {},
    };
    const State low{.mode = Mode::Area, .selection = Placed{{.x = 100, .y = 100, .width = 200, .height = 200}}};
    is(run(steps, low, {Press{{200.0, 305.0}}, Release{{200.0, 600.0 - kShort}}}),
       {.x = 100, .y = 100, .width = 200, .height = 500}, "the bottom edge");
    is(run(steps, low, {Press{{305.0, 200.0}}, Release{{1000.0 - kShort, 200.0}}}),
       {.x = 100, .y = 100, .width = 895, .height = 200}, "an edge between two screens stops nothing");

    g_where = "every pixel that the drag touches is taken";
    is(run(one, {}, {Press{{-1000.5, 10.5}}, Release{{-990.25, 30.75}}}),
       {.x = -1001, .y = 10, .width = 11, .height = 21}, "down and right");
    is(run(one, {}, {Press{{-990.25, 30.75}}, Release{{-1000.5, 10.5}}}),
       {.x = -1001, .y = 10, .width = 11, .height = 21}, "up and left");
    const State boxed{.mode = Mode::Area, .selection = Placed{{.x = -1500, .y = 100, .width = 100, .height = 100}}};
    is(run(one, boxed, {Press{{-1400.0, 200.0}}, Release{{-1390.5, 210.5}}}),
       {.x = -1500, .y = 100, .width = 110, .height = 111}, "a far corner");
    is(run(one, boxed, {Press{{-1500.0, 100.0}}, Release{{-1510.5, 90.5}}}),
       {.x = -1511, .y = 90, .width = 111, .height = 110}, "a near corner");
    const State still = run(one, boxed, {Press{{-1397.0, 203.0}}, Release{{-1397.0, 203.0}}});
    is(still, {.x = -1500, .y = 100, .width = 100, .height = 100}, "a click on a handle");

    g_where = "a click that shakes across pixel edges selects nothing";
    const State shaken = run(one, {}, {Press{{-999.25, 49.75}}, Release{{-998.75, 50.25}}});
    check(std::holds_alternative<Nothing>(shaken.selection), "something is selected");
  }

  class Dice {
  public:
    explicit Dice(unsigned seed) : m_rng(seed) {}
    int range(int low, int high) { return std::uniform_int_distribution<int>(low, high)(m_rng); }

    Desktop desktop() {
      Desktop out;
      int x = range(-3000, 500);
      const int screens = range(1, 3);
      for (int i = 0; i < screens; ++i) {
        const LogicalRect logical{.x = x, .y = range(-800, 800), .width = range(300, 2000), .height = range(300, 1600)};
        out.screens.push_back({.output = std::to_string(i), .logical = logical});
        x += logical.width + (range(0, 3) == 0 ? range(1, 200) : 0);
      }
      const int windows = range(0, 3);
      const LogicalRect box = bounds(out);
      for (int i = 0; i < windows; ++i) {
        out.windows.push_back(
            {.identifier = "w" + std::to_string(i),
             .box = {.x = range(box.x - 100, box.x + box.width), .y = range(box.y - 100, box.y + box.height),
                     .width = range(20, 900), .height = range(20, 900)}}
        );
      }
      return out;
    }

    // Mostly near the desktop, sometimes far outside it or on the last area's edge.
    Point point(const Desktop& desktop, const Selection& selection) {
      const LogicalRect box = bounds(desktop);
      // Whole or with a fraction, as a pointer is.
      const auto fraction = [this] { return range(0, 1) == 0 ? 0.0 : range(1, 255) / 256.0; };
      if (const auto area = areaOf(selection); area && range(0, 1) == 0) {
        return {area->x + (range(0, 2) * area->width / 2) + range(-14, 14) + fraction(),
                area->y + (range(0, 2) * area->height / 2) + range(-14, 14) + fraction()};
      }
      const int slack = range(0, 9) == 0 ? 5000 : 20;
      return {range(box.x - slack, box.x + box.width + slack) + fraction(),
              range(box.y - slack, box.y + box.height + slack) + fraction()};
    }

    Event event(const Desktop& desktop, const Selection& selection) {
      switch (range(0, 13)) {
      case 0:
      case 1:
        return Press{point(desktop, selection)};
      case 2:
      case 3:
        return Motion{point(desktop, selection)};
      case 4:
      case 5:
        return Release{point(desktop, selection)};
      case 6:
        return Escape{};
      case 7:
        return Take{};
      case 8:
        return Nudge{.dx = range(-20, 20), .dy = range(-20, 20), .resize = range(0, 1) == 0};
      case 9:
        return Cycle{range(0, 1) == 0 ? -1 : 1};
      case 10:
        return SetMode{static_cast<Mode>(range(0, 4))};
      case 11: {
        const Point a = point(desktop, selection);
        return Place{
            {.x = static_cast<int>(a.x), .y = static_cast<int>(a.y), .width = range(0, 900), .height = range(0, 900)}
        };
      }
      case 12:
        return LightAll{};
      default:
        return Motion{point(desktop, selection)};
      }
    }

  private:
    std::mt19937 m_rng;
  };

  void testModel() {
    std::set<std::size_t> states;
    std::set<Action> actions;
    for (unsigned seed = 1; seed <= 4000 && g_failures == 0; ++seed) {
      Dice dice(seed);
      const Desktop desktop = dice.desktop();
      const LogicalRect box = bounds(desktop);
      State state;
      for (int step = 0; step < 200 && g_failures == 0; ++step) {
        g_where = "model seed " + std::to_string(seed) + " step " + std::to_string(step);
        const Event event = dice.event(desktop, state.selection);
        const Selection before = state.selection;
        Transition after = transition(std::move(state), event, desktop);
        state = std::move(after.state);
        states.insert(state.selection.index());
        actions.insert(after.action);

        if (std::holds_alternative<Escape>(event)) {
          check(std::holds_alternative<Nothing>(state.selection), "escape left a selection");
          check((after.action == Action::Close) == !dragging(before), "escape ends a drag first, then closes");
        } else {
          check(after.action != Action::Close, "closed without an escape");
        }
        if (after.action == Action::Take) {
          check(!dragging(state.selection) && !std::holds_alternative<Nothing>(state.selection), "took nothing");
        }
        if (after.action == Action::TakePoint) {
          check(state.mode == Mode::Text && std::holds_alternative<Release>(event)
                    && std::holds_alternative<Drawing>(before) && std::holds_alternative<Nothing>(state.selection),
                "a click that is none");
        }
        if (state.mode == Mode::Text && std::holds_alternative<Release>(event)
            && std::holds_alternative<Drawing>(before)) {
          check(after.action != Action::None || std::holds_alternative<Nothing>(state.selection), "a frame is left over");
        }
        const bool areaState = std::holds_alternative<Placed>(state.selection) || dragging(state.selection);
        check(!areaState || drawsArea(state.mode), "an area outside area mode");
        check(!std::holds_alternative<LitWindow>(state.selection) || state.mode == Mode::Window, "a window elsewhere");
        check(!std::holds_alternative<LitScreen>(state.selection) || state.mode == Mode::Screen, "a screen elsewhere");
        if (const auto area = areaOf(state.selection)) {
          check(area->x >= box.x && area->y >= box.y && area->x + area->width <= box.x + box.width
                    && area->y + area->height <= box.y + box.height,
                "the area leaves the desktop");
          if (!std::holds_alternative<Drawing>(state.selection)) {
            check(area->width >= kMinSide && area->height >= kMinSide, "the area is empty");
            check(std::ranges::any_of(desktop.screens,
                                      [&](const Screen& s) {
                                        return area->x < s.logical.x + s.logical.width
                                            && s.logical.x < area->x + area->width
                                            && area->y < s.logical.y + s.logical.height
                                            && s.logical.y < area->y + area->height;
                                      }),
                  "the area shows no screen");
          }
          if (const auto page = onOneScreen(desktop, *area)) {
            const auto screen = std::ranges::find(desktop.screens, page->output, &Screen::output);
            const LogicalRect& r = page->rect;
            const auto within = [&r](const LogicalRect& box) {
              return r.x >= box.x
                  && r.y >= box.y
                  && r.x + r.width <= box.x + box.width
                  && r.y + r.height <= box.y + box.height;
            };
            check(screen != desktop.screens.end() && within(screen->logical) && within(*area), "a page off its screen");
            check(r.width >= kMinSide && r.height >= kMinSide, "an empty page");
          }
        }
        if (const auto* window = std::get_if<LitWindow>(&state.selection)) {
          check(windowOf(desktop, window->identifier) != nullptr, "an unknown window");
        }
        if (const auto* screen = std::get_if<LitScreen>(&state.selection); screen != nullptr && screen->output) {
          check(std::ranges::any_of(desktop.screens, [&](const Screen& s) { return s.output == *screen->output; }),
                "an unknown screen");
        }
      }
    }
    if (g_failures == 0) {
      g_where = "model coverage";
      check(states.size() == std::variant_size_v<Selection>, "a state was never reached");
      check(actions.size() == 4, "an action never happened");
    }
  }

} // namespace

int main() {
  testTable();
  testCases();
  testEdges();
  testModel();
  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}
