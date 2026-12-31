#include "shell/desktop_layer/edit/widget_edit_session.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace desktop_edit;
using desktop_widgets::GridItem;
using desktop_widgets::GridPlace;
using desktop_widgets::GridSpan;
using desktop_widgets::LayoutScreen;
using desktop_widgets::PlacedWidget;
using desktop_widgets::WidgetBox;
using desktop_widgets::WidgetLayout;
using desktop_widgets::WidgetSize;

namespace {

  template <class... F> struct Overload : F... {
    using F::operator()...;
  };

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 30) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  const char* modeName(const Mode& mode) {
    return std::visit(
        Overload{
            [](const Closed&) { return "Closed"; },
            [](const Resting&) { return "Resting"; },
            [](const Dragging&) { return "Dragging"; },
            [](const Choosing&) { return "Choosing"; },
            [](const Cropping&) { return "Cropping"; },
            [](const Styling&) { return "Styling"; },
        },
        mode
    );
  }

  const char* eventName(const Event& event) {
    return std::visit(
        Overload{
            [](const Enter&) { return "Enter"; },
            [](const Done&) { return "Done"; },
            [](const Escape&) { return "Escape"; },
            [](const ScreenLocked&) { return "ScreenLocked"; },
            [](const Select&) { return "Select"; },
            [](const Tab&) { return "Tab"; },
            [](const ArrowMove&) { return "ArrowMove"; },
            [](const BeginDragExisting&) { return "BeginDragExisting"; },
            [](const BeginDragNew&) { return "BeginDragNew"; },
            [](const DragMove&) { return "DragMove"; },
            [](const DragEnd&) { return "DragEnd"; },
            [](const DragCancel&) { return "DragCancel"; },
            [](const OpenPopover&) { return "OpenPopover"; },
            [](const OpenCrop&) { return "OpenCrop"; },
            [](const OpenStyle&) { return "OpenStyle"; },
            [](const Resize&) { return "Resize"; },
            [](const Remove&) { return "Remove"; },
            [](const CommitSettings&) { return "CommitSettings"; },
            [](const AdjustSettings&) { return "AdjustSettings"; },
            [](const Dress&) { return "Dress"; },
            [](const Settled&) { return "Settled"; },
            [](const Hang&) { return "Hang"; },
            [](const Undo&) { return "Undo"; },
            [](const Redo&) { return "Redo"; },
            [](const TidyUp&) { return "TidyUp"; },
            [](const WidgetRemovedByPlugin&) { return "WidgetRemovedByPlugin"; },
            [](const ConfigReload&) { return "ConfigReload"; },
            [](const SaveFailed&) { return "SaveFailed"; },
            [](const ScreenRemoved&) { return "ScreenRemoved"; },
            [](const ScreensChanged&) { return "ScreensChanged"; },
            [](const WidgetAdded&) { return "WidgetAdded"; },
        },
        event
    );
  }

  const char* effectName(const Effect& effect) {
    return std::visit(
        Overload{
            [](const MoveWidget&) { return "MoveWidget"; },
            [](const ResizeWidget&) { return "ResizeWidget"; },
            [](const AddWidget&) { return "AddWidget"; },
            [](const RemoveWidget&) { return "RemoveWidget"; },
            [](const UpdateWidget&) { return "UpdateWidget"; },
            [](const ApplyPlaces&) { return "ApplyPlaces"; },
            [](const RestoreLayout&) { return "RestoreLayout"; },
            [](const HangPictures&) { return "HangPictures"; },
            [](const MoveLive&) { return "MoveLive"; },
            [](const ReturnLive&) { return "ReturnLive"; },
            [](const CancelPreview&) { return "CancelPreview"; },
            [](const OpenPanel&) { return "OpenPanel"; },
            [](const ClosePanel&) { return "ClosePanel"; },
            [](const Save&) { return "Save"; },
            [](const Notice&) { return "Notice"; },
            [](const End&) { return "End"; },
        },
        effect
    );
  }

  std::string effectNames(const std::vector<Effect>& effects) {
    std::string out;
    for (const Effect& effect : effects) {
      if (!out.empty()) {
        out += ',';
      }
      out += effectName(effect);
    }
    return out;
  }

  LayoutScreen makeScreen(const std::string& key, float width, float height, float scale = 1.0F, float bar = 32.0F) {
    return {key, width, height, 0.0F, bar, desktop_widgets::gridFor(width, height - bar, 24.0F * scale, scale)};
  }

  GridWidgetState makeWidget(
      const std::string& id, const std::string& type, const std::string& output, GridSpan size, GridPlace place,
      std::unordered_map<std::string, WidgetSettingValue> settings = {}
  ) {
    GridWidgetState widget;
    widget.id = id;
    widget.type = type;
    widget.outputName = output;
    widget.settings = std::move(settings);
    widget.spot = GridSpot{size, place};
    return widget;
  }

  Point centreOf(const WidgetLayout& layout, std::string_view id) {
    for (const PlacedWidget& placed : layout.shown()) {
      if (placed.widget.id == id) {
        return {placed.box.x + placed.box.width * 0.5F, placed.box.y + placed.box.height * 0.5F};
      }
    }
    return {};
  }

  Point cellCentre(const LayoutScreen& screen, GridPlace place, GridSpan size) {
    const WidgetBox box = desktop_widgets::boxOf(screen.grid, place, size);
    return {screen.usableX + box.x + box.width * 0.5F, screen.usableY + box.y + box.height * 0.5F};
  }

  bool sameShown(const std::vector<PlacedWidget>& a, const std::vector<PlacedWidget>& b) {
    return std::ranges::equal(a, b, [](const PlacedWidget& x, const PlacedWidget& y) {
      return x.widget == y.widget
          && x.screen == y.screen
          && x.size == y.size
          && x.box.x == y.box.x
          && x.box.y == y.box.y
          && x.box.width == y.box.width
          && x.box.height == y.box.height;
    });
  }

  bool overlaps(const WidgetBox& a, const WidgetBox& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  // Applies effects to `layout` exactly as the shell owner does.
  struct ApplyResult {
    bool saved = false;
    bool ended = false;
    std::optional<NoticeKind> notice;
    std::optional<std::string> addedId;
    Pictures pictures = {};
  };

  ApplyResult applyEffects(WidgetLayout& layout, const std::vector<Effect>& effects) {
    ApplyResult result;
    for (const Effect& effect : effects) {
      std::visit(
          Overload{
              [&](const MoveWidget& e) {
                const bool ok = layout.move(e.id, e.screen, e.x, e.y);
                check(ok, "MoveWidget failed for " + e.id);
              },
              [&](const ResizeWidget& e) {
                const bool ok = layout.resize(e.id, e.size);
                check(ok, "ResizeWidget failed for " + e.id);
              },
              [&](const AddWidget& e) {
                const bool ok = layout.add(e.widget, e.screen, e.size, e.x, e.y);
                check(ok, "AddWidget failed for " + e.widget.type);
                if (ok && !layout.widgets().empty()) {
                  result.addedId = layout.widgets().back().id;
                }
              },
              [&](const RemoveWidget& e) {
                const bool ok = layout.remove(e.id);
                check(ok, "RemoveWidget failed for " + e.id);
              },
              [&](const UpdateWidget& e) {
                const bool ok = layout.update(e.id, e.type, e.enabled, e.settings);
                check(ok, "UpdateWidget failed for " + e.id);
              },
              [&](const ApplyPlaces& e) {
                const bool ok = layout.applyPlaces(e.screen, e.places);
                check(ok, "ApplyPlaces failed for " + e.screen);
              },
              [&](const HangPictures& e) { result.pictures = e.pictures; },
              [&](const RestoreLayout& e) { layout.load(e.widgets, e.schemaVersion); },
              [](const MoveLive&) {},
              [](const ReturnLive&) {},
              [](const CancelPreview&) {},
              [](const OpenPanel&) {},
              [](const ClosePanel&) {},
              [&](const Save&) { result.saved = true; },
              [&](const Notice& e) { result.notice = e.kind; },
              [&](const End&) { result.ended = true; },
          },
          effect
      );
    }
    return result;
  }

  void checkLayoutInvariants(const WidgetLayout& layout, const std::vector<LayoutScreen>& screens) {
    std::set<std::string> ids;
    for (const GridWidgetState& widget : layout.widgets()) {
      check(!widget.id.empty(), "empty widget id");
      check(ids.insert(widget.id).second, "duplicate widget id: " + widget.id);
    }
    const std::vector<PlacedWidget> shown = layout.shown();
    for (std::size_t i = 0; i < shown.size(); ++i) {
      const auto screen = std::ranges::find(screens, shown[i].screen, &LayoutScreen::key);
      check(screen != screens.end(), "shown on unknown screen: " + shown[i].screen);
      if (screen == screens.end()) {
        continue;
      }
      const WidgetBox& box = shown[i].box;
      const float right = screen->usableX
          + screen->grid.originX
          + static_cast<float>(screen->grid.columns * 176 - 16) * screen->grid.scale;
      const float bottom = screen->usableY
          + screen->grid.originY
          + static_cast<float>(screen->grid.rows * 176 - 16) * screen->grid.scale;
      check(box.x >= screen->usableX + screen->grid.originX - 0.5F, "widget left of grid");
      check(box.y >= screen->usableY + screen->grid.originY - 0.5F, "widget top above grid");
      check(box.x + box.width <= right + 0.5F, "widget right past grid");
      check(box.y + box.height <= bottom + 0.5F, "widget bottom past grid");
      for (std::size_t j = i + 1; j < shown.size(); ++j) {
        if (shown[i].screen == shown[j].screen) {
          check(!overlaps(shown[i].box, shown[j].box), "overlap: " + shown[i].widget.id + " & " + shown[j].widget.id);
        }
      }
    }
  }

  void checkSavedMatchesShown(const WidgetLayout& layout, const std::vector<LayoutScreen>& screens) {
    WidgetLayout reloaded;
    reloaded.setScreens(screens);
    reloaded.load(layout.widgets(), kDesktopWidgetsSchemaVersion);
    check(sameShown(reloaded.shown(), layout.shown()), "saved form does not reload to the same shown layout");
  }

  LumaGrid busyLeftLuma() {
    LumaGrid luma{.columns = 8, .rows = 4, .cells = {}};
    luma.cells.resize(32, 80);
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        luma.cells[static_cast<std::size_t>(r * 8 + c)] = ((r + c) % 2 == 0) ? 0 : 255;
      }
    }
    return luma;
  }

  // ---- table test ------------------------------------------------------------------------------------------------

  constexpr std::size_t kModes = 6;
  static_assert(std::variant_size_v<Mode> == kModes, "a new mode needs a column in the table");

  const LayoutScreen kTableScreen = makeScreen("DP-1", 1440.0F, 900.0F);
  const LayoutScreen kTableScreen2 = makeScreen("HDMI-1", 1440.0F, 900.0F, 1.5F);

  WidgetLayout makeTableLayout() {
    WidgetLayout layout;
    layout.setScreens({kTableScreen, kTableScreen2});
    layout.load(
        {
            makeWidget("photo-1", "photo", "DP-1", WidgetSize::Small, {0, 0, 0}),
            makeWidget("clock-1", "clock", "DP-1", WidgetSize::Small, {2, 0, 0}),
            makeWidget("weather-1", "weather", "DP-1", WidgetSize::Small, {4, 0, 0}),
        },
        kDesktopWidgetsSchemaVersion
    );
    return layout;
  }

  Mode sampleMode(std::size_t index, const WidgetLayout& layout) {
    const Point origin = cellCentre(kTableScreen, {0, 0, 0}, WidgetSize::Small);
    const Point dest = cellCentre(kTableScreen, {1, 1, 0}, WidgetSize::Small);
    switch (index) {
    case 0:
      return Closed{};
    case 1:
      return Resting{.selected = "photo-1"};
    case 2:
      return Dragging{
          .source = DragExisting{"photo-1", "DP-1", {0, 0, 0}, WidgetSize::Small},
          .grab = {0.0F, 0.0F},
          .pointerScreen = "DP-1",
          .pointer = dest,
          .drop =
              layout.previewMove("photo-1", "DP-1", dest.x, dest.y).transform([](const desktop_widgets::DropTarget& t) {
                return DropPlace{t.screen, t.size, t.place, t.box};
              }),
      };
    case 3:
      return Choosing{.id = "photo-1"};
    case 4:
      return Cropping{.id = "photo-1"};
    default: {
      (void)origin;
      return Styling{.id = "clock-1"};
    }
    }
  }

  Event sampleEvent(std::type_identity<Enter>) { return Enter{}; }
  Event sampleEvent(std::type_identity<Done>) { return Done{}; }
  Event sampleEvent(std::type_identity<Escape>) { return Escape{}; }
  Event sampleEvent(std::type_identity<ScreenLocked>) { return ScreenLocked{}; }
  Event sampleEvent(std::type_identity<Select>) { return Select{"weather-1"}; }
  Event sampleEvent(std::type_identity<Tab>) { return Tab{false}; }
  Event sampleEvent(std::type_identity<ArrowMove>) { return ArrowMove{Direction::Down}; }
  Event sampleEvent(std::type_identity<BeginDragExisting>) {
    const Point p = cellCentre(kTableScreen, {0, 0, 0}, WidgetSize::Small);
    return BeginDragExisting{"photo-1", "DP-1", p.x, p.y};
  }
  Event sampleEvent(std::type_identity<BeginDragNew>) {
    const Point p = cellCentre(kTableScreen, {0, 2, 0}, WidgetSize::Small);
    return BeginDragNew{
        makeWidget("", "weather", "DP-1", WidgetSize::Small, {0, 2, 0}), WidgetSize::Small, "DP-1", p.x, p.y
    };
  }
  Event sampleEvent(std::type_identity<DragMove>) {
    const Point p = cellCentre(kTableScreen, {2, 2, 0}, WidgetSize::Small);
    return DragMove{"DP-1", p.x, p.y};
  }
  Event sampleEvent(std::type_identity<DragEnd>) { return DragEnd{}; }
  Event sampleEvent(std::type_identity<DragCancel>) { return DragCancel{}; }
  Event sampleEvent(std::type_identity<OpenPopover>) { return OpenPopover{"photo-1"}; }
  Event sampleEvent(std::type_identity<OpenCrop>) { return OpenCrop{"photo-1"}; }
  Event sampleEvent(std::type_identity<OpenStyle>) { return OpenStyle{"clock-1"}; }
  Event sampleEvent(std::type_identity<Resize>) { return Resize{"photo-1", WidgetSize::Medium}; }
  Event sampleEvent(std::type_identity<Remove>) { return Remove{"photo-1"}; }
  Event sampleEvent(std::type_identity<CommitSettings>) {
    return CommitSettings{"photo-1", {{"shape", std::string("arch")}}};
  }
  Event sampleEvent(std::type_identity<AdjustSettings>) {
    return AdjustSettings{"clock-1", {{"face", std::string("serif")}}, "face", true};
  }
  Event sampleEvent(std::type_identity<Dress>) { return Dress{"clock-1", {{"face", std::string("serif")}}}; }
  Event sampleEvent(std::type_identity<Settled>) { return Settled{}; }
  Event sampleEvent(std::type_identity<Hang>) { return Hang{{{"DP-1", "/lake.png"}}}; }
  Event sampleEvent(std::type_identity<Undo>) { return Undo{}; }
  Event sampleEvent(std::type_identity<Redo>) { return Redo{}; }
  Event sampleEvent(std::type_identity<TidyUp>) { return TidyUp{"DP-1", busyLeftLuma(), std::nullopt}; }
  Event sampleEvent(std::type_identity<WidgetRemovedByPlugin>) { return WidgetRemovedByPlugin{"photo-1"}; }
  Event sampleEvent(std::type_identity<ConfigReload>) {
    return ConfigReload{
        {makeWidget("weather-1", "weather", "DP-1", WidgetSize::Small, {4, 0, 0})}, kDesktopWidgetsSchemaVersion
    };
  }
  Event sampleEvent(std::type_identity<SaveFailed>) { return SaveFailed{"disk full"}; }
  Event sampleEvent(std::type_identity<ScreenRemoved>) { return ScreenRemoved{"DP-1"}; }
  Event sampleEvent(std::type_identity<ScreensChanged>) { return ScreensChanged{}; }
  Event sampleEvent(std::type_identity<WidgetAdded>) { return WidgetAdded{"photo-1"}; }

  template <std::size_t... I> std::vector<Event> sampleEvents(std::index_sequence<I...>) {
    return {sampleEvent(std::type_identity<std::variant_alternative_t<I, Event>>{})...};
  }

  std::vector<Event> allSampleEvents() { return sampleEvents(std::make_index_sequence<std::variant_size_v<Event>>{}); }

  struct Row {
    const char* event;
    // Columns: Closed, Resting, Dragging, Choosing, Cropping, Styling.
    std::array<const char*, kModes> cells;
  };

  constexpr auto kTable = std::to_array<Row>({
      {"Enter", {"Resting|", "-", "-", "-", "-", "-"}},
      {"Done",
       {"-", "Closed|End", "Closed|ReturnLive,End", "Closed|ClosePanel,End", "Closed|ClosePanel,End",
        "Closed|ClosePanel,End"}},
      {"Escape",
       {"-", "Closed|End", "Resting|ReturnLive", "Resting|ClosePanel", "Resting|ClosePanel", "Resting|ClosePanel"}},
      {"ScreenLocked",
       {"-", "Closed|End", "Closed|ReturnLive,End", "Closed|ClosePanel,End", "Closed|ClosePanel,End",
        "Closed|ClosePanel,End"}},
      {"Select", {"-", "Resting|", "-", "Resting|ClosePanel", "-", "-"}},
      {"Tab", {"-", "Resting|", "-", "-", "-", "-"}},
      {"ArrowMove", {"-", "Resting|ApplyPlaces,Save", "-", "-", "-", "-"}},
      {"BeginDragExisting", {"-", "Dragging|", "-", "-", "-", "-"}},
      {"BeginDragNew", {"-", "Dragging|", "-", "-", "-", "-"}},
      {"DragMove", {"-", "-", "Dragging|MoveLive", "-", "-", "-"}},
      {"DragEnd", {"-", "-", "Resting|MoveWidget,Save", "-", "-", "-"}},
      {"DragCancel", {"-", "-", "Resting|ReturnLive", "-", "-", "-"}},
      {"OpenPopover", {"-", "Choosing|OpenPanel", "-", "-", "-", "-"}},
      {"OpenCrop", {"-", "Cropping|OpenPanel", "-", "Cropping|ClosePanel,OpenPanel", "-", "-"}},
      {"OpenStyle", {"-", "Styling|OpenPanel", "-", "Styling|ClosePanel,OpenPanel", "-", "-"}},
      {"Resize", {"-", "Resting|ResizeWidget,Save", "-", "Choosing|ResizeWidget,Save", "-", "-"}},
      {"Remove", {"-", "Resting|RemoveWidget,Save", "-", "Resting|ClosePanel,RemoveWidget,Save", "-", "-"}},
      {"CommitSettings", {"-", "-", "-", "Choosing|UpdateWidget,Save", "Resting|ClosePanel,UpdateWidget,Save", "-"}},
      {"AdjustSettings", {"-", "-", "-", "-", "-", "Styling|UpdateWidget,Save"}},
      {"Dress", {"-", "Resting|UpdateWidget,Save", "-", "-", "-", "-"}},
      {"Settled", {"-", "Resting|", "-", "-", "-", "-"}},
      {"Hang", {"-", "Resting|HangPictures", "-", "-", "-", "-"}},
      {"Undo", {"-", "Resting|RestoreLayout,Save", "-", "-", "-", "Styling|RestoreLayout,Save"}},
      {"Redo", {"-", "Resting|RestoreLayout,Save", "-", "-", "-", "Styling|RestoreLayout,Save"}},
      {"TidyUp", {"-", "Resting|ApplyPlaces,Save", "-", "-", "-", "-"}},
      {"WidgetRemovedByPlugin",
       {"-", "Resting|RemoveWidget,Save", "Resting|CancelPreview,RemoveWidget,Save",
        "Resting|ClosePanel,RemoveWidget,Save", "Resting|ClosePanel,RemoveWidget,Save", "Styling|RemoveWidget,Save"}},
      {"ConfigReload",
       {"-", "Resting|RestoreLayout", "Resting|CancelPreview,RestoreLayout", "Resting|ClosePanel,RestoreLayout",
        "Resting|ClosePanel,RestoreLayout", "Resting|ClosePanel,RestoreLayout"}},
      {"SaveFailed",
       {"-", "Resting|Notice", "Dragging|Notice", "Choosing|Notice", "Cropping|Notice", "Styling|Notice"}},
      {"ScreenRemoved",
       {"-", "Resting|", "Resting|CancelPreview", "Resting|ClosePanel", "Resting|ClosePanel", "Resting|ClosePanel"}},
      {"ScreensChanged", {"-", "Resting|", "Resting|ReturnLive", "Choosing|", "Cropping|", "Styling|"}},
      {"WidgetAdded", {"-", "Resting|", "-", "-", "-", "-"}},
  });
  static_assert(kTable.size() == std::variant_size_v<Event>, "a new event needs a row in the table");

  void testTable() {
    const WidgetLayout layout = makeTableLayout();
    const SavedWidgets undoSeed = {
        makeWidget("photo-1", "photo", "DP-1", WidgetSize::Small, {0, 1, 0}),
        makeWidget("clock-1", "clock", "DP-1", WidgetSize::Small, {2, 0, 0}),
        makeWidget("weather-1", "weather", "DP-1", WidgetSize::Small, {4, 0, 0}),
    };
    const std::vector<Event> events = allSampleEvents();
    for (std::size_t e = 0; e < events.size(); ++e) {
      check(
          std::string(kTable[e].event) == eventName(events[e]),
          "row order mismatch: " + std::string(eventName(events[e]))
      );
      for (std::size_t m = 0; m < kModes; ++m) {
        State before{.mode = sampleMode(m, layout), .undo = {{undoSeed}}, .redo = {{undoSeed}}};
        if (m == 0) {
          before.undo.clear();
        }
        g_where = std::string("table ") + modeName(before.mode) + " x " + eventName(events[e]);
        const char* expected = kTable[e].cells[m];
        const Transition after = transition(before, layout, events[e]);
        if (std::string(expected) == "-") {
          check(
              after.state == before && after.effects.empty(),
              "expected no-op, got " + std::string(modeName(after.state.mode)) + "|" + effectNames(after.effects)
          );
        } else {
          const std::string got = std::string(modeName(after.state.mode)) + "|" + effectNames(after.effects);
          check(got == expected, "expected " + std::string(expected) + ", got " + got);
        }
      }
    }
  }

  // ---- targeted edge cases ---------------------------------------------------------------------------------------

  void testUndoCapAndWallpaperChange() {
    g_where = "undo cap 50";
    const LayoutScreen screen = makeScreen("DP-1", 1440.0F, 900.0F);
    WidgetLayout layout;
    layout.setScreens({screen});
    layout.load({makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion);
    State state;
    state = transition(state, layout, Enter{}).state;

    std::vector<SavedWidgets> history;
    history.push_back(layout.widgets());
    for (int i = 0; i < 60; ++i) {
      const Direction dir = (i % 2 == 0) ? Direction::Right : Direction::Left;
      Transition step = transition(state, layout, Select{"w1"});
      state = std::move(step.state);
      step = transition(state, layout, ArrowMove{dir});
      state = std::move(step.state);
      const ApplyResult applied = applyEffects(layout, step.effects);
      check(applied.saved, "arrow move must save");
      check(state.undo.size() <= kMaxUndo, "undo exceeded cap");
      history.push_back(layout.widgets());
    }
    check(state.undo.size() == kMaxUndo, "undo stack should be capped at 50");
    for (int i = 0; i < 50; ++i) {
      Transition step = transition(state, layout, Undo{});
      state = std::move(step.state);
      const ApplyResult applied = applyEffects(layout, step.effects);
      check(applied.saved, "undo must save");
      check(layout.widgets() == history[history.size() - 2 - static_cast<std::size_t>(i)], "undo mismatch");
    }
    check(state.undo.empty(), "undo should be empty after 50 undos");
    const Transition extra = transition(state, layout, Undo{});
    check(extra.effects.empty() && extra.state == state, "51st undo must be a no-op");

    g_where = "tidy undo after wallpaper change";
    const SavedWidgets beforeTidy = layout.widgets();
    Transition tidy = transition(state, layout, TidyUp{"DP-1", busyLeftLuma(), std::nullopt});
    state = std::move(tidy.state);
    applyEffects(layout, tidy.effects);
    const SavedWidgets afterTidy = layout.widgets();
    check(afterTidy != beforeTidy, "tidy should move widget off busy left half");
    // Wallpaper changes while editing before Undo (caller now holds a different LumaGrid).
    Transition undoTidy = transition(state, layout, Undo{});
    state = std::move(undoTidy.state);
    applyEffects(layout, undoTidy.effects);
    check(layout.widgets() == beforeTidy, "undo after tidy must restore pre-tidy layout");
  }

  // A slider's run of changes shows at once, is one undo step, and is saved when it ends.
  void testStylePanel() {
    g_where = "style panel";
    const auto size = [](double value) { return std::unordered_map<std::string, WidgetSettingValue>{{"size", value}}; };
    const auto sizeOf = [](const WidgetLayout& layout) {
      const auto it = std::ranges::find(layout.widgets(), std::string("clock-1"), &GridWidgetState::id);
      const auto setting = it->settings.find("size");
      return setting == it->settings.end() ? 0.0 : std::get<double>(setting->second);
    };
    WidgetLayout layout = makeTableLayout();
    State state{.mode = Resting{}, .undo = {}};
    ApplyResult applied;
    const auto send = [&](const Event& event) {
      Transition step = transition(state, layout, event);
      applied = applyEffects(layout, step.effects);
      state = std::move(step.state);
    };

    send(OpenStyle{"weather-1"});
    check(std::holds_alternative<Styling>(state.mode), "any widget can have the panel");
    send(Escape{});

    send(OpenStyle{"clock-1"});
    send(AdjustSettings{"clock-1", size(80.0), "size", false});
    check(!applied.saved && sizeOf(layout) == 80.0, "a moving slider shows its value without a save");
    send(AdjustSettings{"clock-1", size(90.0), "size", false});
    send(AdjustSettings{"clock-1", size(90.0), "size", true});
    check(applied.saved && sizeOf(layout) == 90.0, "the end of the run saves");
    check(state.undo.size() == 1, "one run is one undo step");
    send(AdjustSettings{"clock-1", size(90.0), "size", true});
    check(!applied.saved && state.undo.size() == 1, "an end without a change does nothing");
    send(AdjustSettings{"clock-1", size(100.0), "size", true});
    check(state.undo.size() == 2, "the next run is a step of its own");
    send(AdjustSettings{"weather-1", size(100.0), "size", true});
    check(state.undo.size() == 2, "only the panel's widget changes");

    send(Undo{});
    check(applied.saved && sizeOf(layout) == 90.0, "undo gives the last run back");
    check(std::holds_alternative<Styling>(state.mode), "undo keeps the panel open");
    send(Undo{});
    check(sizeOf(layout) == 0.0, "undo gives the size before the panel back");

    send(AdjustSettings{"clock-1", size(120.0), "size", false});
    send(Escape{});
    check(applied.saved && state.mode == Mode{Resting{"clock-1"}}, "closing the panel in a run saves it");

    // Undo past the moment the widget was added takes its panel with it.
    state = State{
        .mode = Styling{"clock-1"},
        .undo = {{.widgets = {makeWidget("photo-1", "photo", "DP-1", WidgetSize::Small, {0, 0, 0})}}},
    };
    const Transition gone = transition(state, layout, Undo{});
    check(gone.state.mode == Mode{Resting{}}, "undoing the add closes the panel");
    check(
        effectNames(gone.effects) == "ClosePanel,RestoreLayout,Save", "undoing the add: " + effectNames(gone.effects)
    );
  }

  // The editor's own tools: settings with no panel open, and pictures, back and on again.
  void testToolsWalkBackAndOn() {
    g_where = "tools";
    const auto size = [](double value) { return std::unordered_map<std::string, WidgetSettingValue>{{"size", value}}; };
    WidgetLayout layout = makeTableLayout();
    const auto settings = [&layout] {
      return std::ranges::find(layout.widgets(), std::string("clock-1"), &GridWidgetState::id)->settings;
    };
    const Pictures first{{"DP-1", "/a.png"}, {"DP-2", "/a.png"}};
    const Pictures second{{"DP-1", "/b.png"}, {"DP-2", "/a.png"}};
    State state;
    ApplyResult applied;
    const auto send = [&](const Event& event) {
      Transition step = transition(state, layout, event);
      applied = applyEffects(layout, step.effects);
      state = std::move(step.state);
    };
    send(Enter{first});
    const auto start = settings();

    send(Dress{"clock-1", size(80.0), "size"});
    check(!applied.saved && settings() == size(80.0), "a held slider shows its value without a save");
    send(Dress{"clock-1", size(90.0), "size"});
    check(state.undo.size() == 1, "one run is one step");
    send(Settled{});
    check(applied.saved && settings() == size(90.0), "let go, it is saved");
    send(Settled{});
    check(!applied.saved, "nothing is held");
    send(Dress{"clock-1", size(100.0)});
    check(applied.saved && state.undo.size() == 2, "a press is a step of its own");
    send(Dress{"clock-1", size(100.0)});
    check(!applied.saved && state.undo.size() == 2, "the same again is no step");

    send(Hang{second});
    check(applied.pictures == second && state.undo.size() == 3, "a picture is a step like the others");
    send(Hang{second});
    check(applied.pictures.empty() && state.undo.size() == 3, "the same picture is no step");
    check(state.redo.empty(), "nothing to do again yet");

    send(Undo{});
    check(applied.pictures == first && settings() == size(100.0), "undo brings the picture back alone");
    send(Undo{});
    check(applied.pictures.empty() && settings() == size(90.0), "undo leaves the picture that stays");
    send(Redo{});
    check(settings() == size(100.0), "redo goes on again");
    send(Redo{});
    check(applied.pictures == second && state.redo.empty(), "redo ends where undo began");
    send(Redo{});
    check(!applied.saved, "there is nothing after that");
    send(Undo{});
    send(Dress{"clock-1", size(110.0)});
    check(state.redo.empty(), "a new step ends what could be done again");
    while (!state.undo.empty()) {
      send(Undo{});
    }
    check(settings() == start && state.pictures == first, "back to the start");

    // What belongs to the step before goes with it, and the run it starts too.
    send(Dress{"clock-1", size(60.0)});
    const std::size_t steps = state.undo.size();
    send(Dress{"clock-1", size(61.0), "words", true});
    send(Dress{"clock-1", size(62.0), "words"});
    send(Settled{});
    check(applied.saved && state.undo.size() == steps, "a part of the last step is none of its own");
    send(Undo{});
    check(settings() == start, "both go at once");

    // A slider still held as the editor closes keeps what it shows.
    send(Dress{"clock-1", size(70.0), "size"});
    send(Done{});
    check(applied.saved && applied.ended && settings() == size(70.0), "closing ends the run");
  }

  void testReadOnlyAndErrors() {
    g_where = "read-only layout";
    const LayoutScreen screen = makeScreen("DP-1", 1440.0F, 900.0F);
    WidgetLayout layout;
    layout.setScreens({screen});
    layout.load({makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion + 1);
    const SavedWidgets initial = layout.widgets();
    Transition enter = transition(State{}, layout, Enter{});
    check(std::holds_alternative<Resting>(enter.state.mode), "read-only enter should still open session");
    check(effectNames(enter.effects) == "Notice", "read-only enter must emit notice");
    check(std::get<Notice>(enter.effects[0]).kind == NoticeKind::ReadOnly, "notice must be ReadOnly");

    const Point p = cellCentre(screen, {0, 0, 0}, WidgetSize::Small);
    for (const Event& ev : std::vector<Event>{
             ArrowMove{Direction::Right},
             BeginDragExisting{"w1", "DP-1", p.x, p.y},
             BeginDragNew{
                 makeWidget("", "photo", "DP-1", WidgetSize::Small, {1, 0, 0}), WidgetSize::Small, "DP-1", p.x, p.y
             },
             OpenPopover{"w1"},
             OpenCrop{"w1"},
             Resize{"w1", WidgetSize::Medium},
             Remove{"w1"},
             TidyUp{"DP-1", busyLeftLuma(), std::nullopt},
             Undo{},
         }) {
      Transition step = transition(enter.state, layout, ev);
      check(step.state == enter.state, "read-only mutated state on " + std::string(eventName(ev)));
      check(
          !std::ranges::any_of(step.effects, [](const Effect& e) { return std::holds_alternative<Save>(e); }),
          "read-only saved on " + std::string(eventName(ev))
      );
    }
    check(layout.widgets() == initial, "read-only layout changed");

    g_where = "save failure keeps layout in memory";
    WidgetLayout writable;
    writable.setScreens({screen});
    writable.load({makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion);
    State state = transition(State{}, writable, Enter{}).state;
    state = transition(state, writable, Select{"w1"}).state;
    Transition moved = transition(state, writable, ArrowMove{Direction::Right});
    state = std::move(moved.state);
    applyEffects(writable, moved.effects);
    const SavedWidgets afterMove = writable.widgets();
    Transition failed = transition(state, writable, SaveFailed{"no space"});
    check(failed.state == state, "save failure must keep state");
    check(
        effectNames(failed.effects) == "Notice" && std::get<Notice>(failed.effects[0]).kind == NoticeKind::SaveFailed,
        "save failure must emit SaveFailed notice"
    );
    check(writable.widgets() == afterMove, "save failure must keep layout in memory");
  }

  void testTwoScreensDragAndUnplug() {
    g_where = "two screens different scale";
    const LayoutScreen a = makeScreen("DP-1", 1440.0F, 900.0F, 1.0F);
    const LayoutScreen b = makeScreen("HDMI-1", 1920.0F, 1080.0F, 1.5F);
    WidgetLayout layout;
    layout.setScreens({a, b});
    layout.load({makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion);
    const SavedWidgets start = layout.widgets();

    State state = transition(State{}, layout, Enter{}).state;
    const Point grab = cellCentre(a, {0, 0, 0}, WidgetSize::Small);
    state = transition(state, layout, BeginDragExisting{"w1", "DP-1", grab.x, grab.y}).state;
    check(std::holds_alternative<Dragging>(state.mode), "must start dragging");

    // Drag across to screen B (scale 1.5).
    const Point dropB = cellCentre(b, {1, 0, 0}, WidgetSize::Small);
    Transition moved = transition(state, layout, DragMove{"HDMI-1", dropB.x, dropB.y});
    state = std::move(moved.state);
    const auto* dragging = std::get_if<Dragging>(&state.mode);
    check(
        dragging != nullptr && dragging->drop.has_value() && dragging->drop->screen == "HDMI-1",
        "drop preview must switch to target screen"
    );

    // Unplug target screen mid-drag: drag cancelled, original untouched.
    Transition unplugged = transition(state, layout, ScreenRemoved{"HDMI-1"});
    state = std::move(unplugged.state);
    check(std::holds_alternative<Resting>(state.mode), "unplug mid-drag must cancel drag");
    check(layout.widgets() == start, "unplug mid-drag must not change layout");
    check(state.undo.empty(), "unplug mid-drag must not push undo");

    // Drag across to screen B and drop cleanly.
    state = transition(state, layout, BeginDragExisting{"w1", "DP-1", grab.x, grab.y}).state;
    state = transition(state, layout, DragMove{"HDMI-1", dropB.x, dropB.y}).state;
    Transition dropped = transition(state, layout, DragEnd{});
    state = std::move(dropped.state);
    const ApplyResult res = applyEffects(layout, dropped.effects);
    check(res.saved, "cross-screen drop must save");
    check(layout.shown().size() == 1 && layout.shown()[0].screen == "HDMI-1", "widget must move to HDMI-1");
    checkSavedMatchesShown(layout, {a, b});

    // Undo restores screen DP-1.
    Transition undone = transition(state, layout, Undo{});
    state = std::move(undone.state);
    applyEffects(layout, undone.effects);
    check(layout.widgets() == start, "undo cross-screen move must equal start");

    // Drag to a full screen B returns softly with no save.
    WidgetLayout full;
    const LayoutScreen tiny = makeScreen("TINY", 220.0F, 220.0F, 1.0F);
    full.setScreens({a, tiny});
    full.load(
        {
            makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0}),
            makeWidget("blocker", "battery", "TINY", WidgetSize::Small, {0, 0, 0}),
        },
        kDesktopWidgetsSchemaVersion
    );
    const SavedWidgets beforeFull = full.widgets();
    State fs = transition(State{}, full, Enter{}).state;
    fs = transition(fs, full, BeginDragExisting{"w1", "DP-1", grab.x, grab.y}).state;
    fs = transition(fs, full, DragMove{"TINY", 100.0F, 100.0F}).state;
    check(!std::get<Dragging>(fs.mode).drop.has_value(), "full target screen must have no drop place");
    Transition back = transition(fs, full, DragEnd{});
    check(effectNames(back.effects) == "ReturnLive", "dropping with no free place must return widget softly");
    check(full.widgets() == beforeFull && back.state.undo.empty(), "failed drop must change nothing");
  }

  void testPluginRemovalAndLateEvents() {
    g_where = "plugin removal and late events";
    const LayoutScreen screen = makeScreen("DP-1", 1440.0F, 900.0F);
    WidgetLayout layout;
    layout.setScreens({screen});
    layout.load(
        {
            makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0}),
            makeWidget("plug", "author/demo:card", "DP-1", WidgetSize::Small, {2, 0, 0}),
        },
        kDesktopWidgetsSchemaVersion
    );
    State state = transition(State{}, layout, Enter{}).state;
    state = transition(state, layout, Select{"w1"}).state;
    Transition step = transition(state, layout, ArrowMove{Direction::Right});
    state = std::move(step.state);
    applyEffects(layout, step.effects);

    state = transition(state, layout, OpenPopover{"plug"}).state;
    Transition removed = transition(state, layout, WidgetRemovedByPlugin{"plug"});
    state = std::move(removed.state);
    applyEffects(layout, removed.effects);
    check(std::holds_alternative<Resting>(state.mode), "plugin removal must close popover");
    check(layout.widgets().size() == 1 && layout.widgets()[0].id == "w1", "plugin widget must be gone");

    // Late events for removed id do nothing.
    const SavedWidgets snap = layout.widgets();
    const State stateSnap = state;
    const Point p = cellCentre(screen, {2, 0, 0}, WidgetSize::Small);
    for (const Event& late : std::vector<Event>{
             Select{"plug"},
             BeginDragExisting{"plug", "DP-1", p.x, p.y},
             OpenPopover{"plug"},
             OpenCrop{"plug"},
             OpenStyle{"plug"},
             Resize{"plug", WidgetSize::Medium},
             Remove{"plug"},
             CommitSettings{"plug", {{"k", std::string("v")}}},
             WidgetRemovedByPlugin{"plug"},
         }) {
      Transition t = transition(state, layout, late);
      check(
          t.state == stateSnap && t.effects.empty(), "late event for removed id acted: " + std::string(eventName(late))
      );
    }
    check(layout.widgets() == snap, "late event mutated layout");

    // Undo moves w1 back without resurrecting the removed plugin widget.
    Transition undone = transition(state, layout, Undo{});
    state = std::move(undone.state);
    applyEffects(layout, undone.effects);
    check(layout.widgets().size() == 1 && layout.widgets()[0].id == "w1", "undo must not resurrect plugin widget");
    check(std::get<GridSpot>(layout.widgets()[0].spot).place == GridPlace{0, 0, 0}, "undo must still restore w1");
  }

  void testKeyboardAndMiniStep() {
    g_where = "keyboard navigation and mini stepping";
    const LayoutScreen screen = makeScreen("DP-1", 1440.0F, 900.0F);
    WidgetLayout layout;
    layout.setScreens({screen});
    layout.load(
        {
            makeWidget("m1", "quick_buttons", "DP-1", WidgetSize::Mini, {0, 0, 0}),
            makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {1, 0, 0}),
        },
        kDesktopWidgetsSchemaVersion
    );
    State state = transition(State{}, layout, Enter{}).state;
    state = transition(state, layout, Tab{false}).state;
    check(std::get<Resting>(state.mode).selected == std::optional<std::string>("m1"), "tab picks first");
    state = transition(state, layout, Tab{false}).state;
    check(std::get<Resting>(state.mode).selected == std::optional<std::string>("w1"), "tab walks next");
    state = transition(state, layout, Tab{true}).state;
    check(std::get<Resting>(state.mode).selected == std::optional<std::string>("m1"), "shift-tab walks back");

    // Mini steps across quarters within cell (0,0), then into cell (1,0) if free.
    Transition r = transition(state, layout, ArrowMove{Direction::Right});
    state = std::move(r.state);
    applyEffects(layout, r.effects);
    check(std::get<GridSpot>(layout.widgets()[0].spot).place == GridPlace{0, 0, 1}, "mini right quarter 0 -> 1");
    Transition d = transition(state, layout, ArrowMove{Direction::Down});
    state = std::move(d.state);
    applyEffects(layout, d.effects);
    check(std::get<GridSpot>(layout.widgets()[0].spot).place == GridPlace{0, 0, 3}, "mini down quarter 1 -> 3");
    // Quarter 3 stepping right passes occupied cell (1,0) and lands at (2,0) quarter 2.
    Transition passSmall = transition(state, layout, ArrowMove{Direction::Right});
    state = std::move(passSmall.state);
    applyEffects(layout, passSmall.effects);
    check(
        std::get<GridSpot>(layout.widgets()[0].spot).place == GridPlace{2, 0, 2},
        "mini right quarter 3 passes small at (1,0) to (2,0,2)"
    );

    // Widget between two others passes neighbour to first free place in that direction.
    g_where = "arrow move passes neighbours";
    const LayoutScreen rowScreen = makeScreen("ROW", 900.0F, 400.0F, 1.0F);
    WidgetLayout row;
    row.setScreens({rowScreen});
    row.load(
        {
            makeWidget("a", "weather", "ROW", WidgetSize::Small, {0, 0, 0}),
            makeWidget("b", "photo", "ROW", WidgetSize::Small, {1, 0, 0}),
            makeWidget("c", "calendar", "ROW", WidgetSize::Small, {2, 0, 0}),
        },
        kDesktopWidgetsSchemaVersion
    );
    State rs = transition(State{}, row, Enter{}).state;
    rs = transition(rs, row, Select{"b"}).state;
    Transition rightOverC = transition(rs, row, ArrowMove{Direction::Right});
    rs = std::move(rightOverC.state);
    applyEffects(row, rightOverC.effects);
    check(
        std::get<GridSpot>(row.widgets()[1].spot).place == GridPlace{3, 0, 0},
        "middle widget passes right neighbour to (3,0)"
    );
    Transition leftOverC = transition(rs, row, ArrowMove{Direction::Left});
    rs = std::move(leftOverC.state);
    applyEffects(row, leftOverC.effects);
    check(
        std::get<GridSpot>(row.widgets()[1].spot).place == GridPlace{1, 0, 0},
        "widget passes left neighbour back to (1,0)"
    );
    // At (1,0) with a at (0,0) and no free cell left of a, nothing happens.
    Transition edgeLeft = transition(rs, row, ArrowMove{Direction::Left});
    check(edgeLeft.effects.empty() && edgeLeft.state == rs, "blocked up to left edge must do nothing");

    // Directly at the left edge: nothing happens.
    rs = transition(rs, row, Select{"a"}).state;
    Transition atLeftEdge = transition(rs, row, ArrowMove{Direction::Left});
    check(atLeftEdge.effects.empty() && atLeftEdge.state == rs, "left edge must do nothing");

    // Full row: nothing happens either direction.
    g_where = "arrow move on full row";
    const int cols = rowScreen.grid.columns;
    std::vector<GridWidgetState> fullRowWidgets;
    for (int col = 0; col < cols; ++col) {
      fullRowWidgets.push_back(makeWidget("f" + std::to_string(col), "weather", "ROW", WidgetSize::Small, {col, 0, 0}));
    }
    WidgetLayout fullRow;
    fullRow.setScreens({rowScreen});
    fullRow.load(fullRowWidgets, kDesktopWidgetsSchemaVersion);
    State frs = transition(State{}, fullRow, Enter{}).state;
    frs = transition(frs, fullRow, Select{"f1"}).state;
    Transition frRight = transition(frs, fullRow, ArrowMove{Direction::Right});
    Transition frLeft = transition(frs, fullRow, ArrowMove{Direction::Left});
    check(frRight.effects.empty() && frRight.state == frs, "full row right must do nothing");
    check(frLeft.effects.empty() && frLeft.state == frs, "full row left must do nothing");

    // Right edge: nothing happens.
    frs = transition(frs, fullRow, Select{"f" + std::to_string(cols - 1)}).state;
    Transition atRightEdge = transition(frs, fullRow, ArrowMove{Direction::Right});
    check(atRightEdge.effects.empty() && atRightEdge.state == frs, "right edge must do nothing");

    // Mini passing a mini.
    g_where = "mini passing mini";
    WidgetLayout minis;
    minis.setScreens({rowScreen});
    minis.load(
        {
            makeWidget("m1", "quick_buttons", "ROW", WidgetSize::Mini, {0, 0, 0}),
            makeWidget("m2", "quick_buttons", "ROW", WidgetSize::Mini, {0, 0, 1}),
        },
        kDesktopWidgetsSchemaVersion
    );
    State ms = transition(State{}, minis, Enter{}).state;
    ms = transition(ms, minis, Select{"m1"}).state;
    Transition miniJump = transition(ms, minis, ArrowMove{Direction::Right});
    ms = std::move(miniJump.state);
    applyEffects(minis, miniJump.effects);
    check(
        std::get<GridSpot>(minis.widgets()[0].spot).place == GridPlace{1, 0, 0},
        "mini at (0,0,0) passes mini at (0,0,1) to (1,0,0)"
    );
    // Mini at left edge (0,0,0) cannot move left.
    minis.load(
        {
            makeWidget("m1", "quick_buttons", "ROW", WidgetSize::Mini, {0, 0, 0}),
            makeWidget("m2", "quick_buttons", "ROW", WidgetSize::Mini, {0, 0, 1}),
        },
        kDesktopWidgetsSchemaVersion
    );
    ms = transition(State{}, minis, Enter{}).state;
    ms = transition(ms, minis, Select{"m1"}).state;
    Transition miniLeftEdge = transition(ms, minis, ArrowMove{Direction::Left});
    check(miniLeftEdge.effects.empty() && miniLeftEdge.state == ms, "mini at left edge must do nothing");
  }

  void testBeginDragNewSelectsAddedWidget() {
    g_where = "BeginDragNew followed by DragEnd selects added widget";
    const LayoutScreen screen = makeScreen("DP-1", 1440.0F, 900.0F);
    WidgetLayout layout;
    layout.setScreens({screen});
    layout.load({makeWidget("w1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion);

    State state = transition(State{}, layout, Enter{}).state;
    const Point p = cellCentre(screen, {2, 1, 0}, WidgetSize::Small);
    state = transition(
                state, layout,
                BeginDragNew{
                    makeWidget("", "photo", "DP-1", WidgetSize::Small, {0, 0, 0}), WidgetSize::Small, "DP-1", p.x, p.y
                }
    )
                .state;
    Transition dropped = transition(state, layout, DragEnd{});
    state = std::move(dropped.state);
    const ApplyResult applied = applyEffects(layout, dropped.effects);
    check(applied.saved && applied.addedId.has_value(), "DragEnd for DragNew must add and save");
    if (applied.addedId) {
      Transition added = transition(state, layout, WidgetAdded{*applied.addedId});
      state = std::move(added.state);
      check(added.effects.empty(), "WidgetAdded must emit no effects");
      check(
          std::holds_alternative<Resting>(state.mode) && std::get<Resting>(state.mode).selected == applied.addedId,
          "added widget must be selected after WidgetAdded"
      );
    }

    // Unknown id does nothing.
    const State beforeUnknown = state;
    Transition unknown = transition(state, layout, WidgetAdded{"does-not-exist"});
    check(unknown.state == beforeUnknown && unknown.effects.empty(), "unknown WidgetAdded must do nothing");

    // Undo removes the added widget and clears selection.
    Transition undone = transition(state, layout, Undo{});
    state = std::move(undone.state);
    applyEffects(layout, undone.effects);
    check(
        std::holds_alternative<Resting>(state.mode) && !std::get<Resting>(state.mode).selected.has_value(),
        "undo after add clears selection"
    );

    // Dropping a new widget on a full screen selects nothing.
    const LayoutScreen tiny = makeScreen("TINY", 220.0F, 220.0F, 1.0F);
    WidgetLayout full;
    full.setScreens({tiny});
    full.load({makeWidget("b", "battery", "TINY", WidgetSize::Small, {0, 0, 0})}, kDesktopWidgetsSchemaVersion);
    State fs = transition(State{}, full, Enter{}).state;
    fs =
        transition(
            fs, full,
            BeginDragNew{
                makeWidget("", "photo", "TINY", WidgetSize::Small, {0, 0, 0}), WidgetSize::Small, "TINY", 100.0F, 100.0F
            }
        )
            .state;
    Transition cancelled = transition(fs, full, DragEnd{});
    const ApplyResult fullApplied = applyEffects(full, cancelled.effects);
    check(!fullApplied.saved && !fullApplied.addedId.has_value(), "full screen add must cancel");
    check(
        std::holds_alternative<Resting>(cancelled.state.mode)
            && !std::get<Resting>(cancelled.state.mode).selected.has_value(),
        "cancelled DragNew must leave nothing selected"
    );
  }

  // ---- 3000 random runs ------------------------------------------------------------------------------------------

  void runModelSeed(unsigned seed) {
    g_where = "seed " + std::to_string(seed);
    std::mt19937 rng(seed);
    auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    auto chance = [&](int pct) { return pick(100) < pct; };

    std::vector<LayoutScreen> screens = {
        makeScreen("DP-1", 1280.0F, 720.0F, chance(50) ? 1.0F : 1.25F),
        makeScreen("HDMI-1", 1920.0F, 1080.0F, chance(50) ? 1.5F : 2.0F),
    };
    const std::array<std::string, 5> types{"weather", "calendar", "photo", "clock", "battery"};
    std::vector<GridWidgetState> startWidgets = {
        makeWidget("a", "weather", "DP-1", WidgetSize::Small, {0, 0, 0}),
        makeWidget("b", "photo", "DP-1", WidgetSize::Small, {1, 0, 0}),
        makeWidget("c", "clock", "HDMI-1", WidgetSize::Medium, {0, 0, 0}),
        makeWidget("d", "battery", "HDMI-1", WidgetSize::Mini, {2, 0, 0}),
        makeWidget("e", "author/plug:x", "DP-1", WidgetSize::Small, {2, 0, 0}),
    };

    WidgetLayout layout;
    layout.setScreens(screens);
    layout.load(startWidgets, kDesktopWidgetsSchemaVersion);
    SavedWidgets baseline = layout.widgets();
    std::set<std::string> removedIds;
    std::vector<LayoutScreen> activeScreens = screens;
    bool unplugState = false;
    bool undoInvalidatedByExternal = false;

    State state = transition(State{}, layout, Enter{}).state;
    const int steps = 40;
    for (int s = 0; s < steps && g_failures == 0; ++s) {
      g_where = "seed " + std::to_string(seed) + " step " + std::to_string(s) + " mode " + modeName(state.mode);
      const SavedWidgets widgetsBefore = layout.widgets();
      const State stateBefore = state;

      const auto randomShownId = [&]() -> std::optional<std::string> {
        const auto shown = layout.shown();
        if (shown.empty()) {
          return std::nullopt;
        }
        return shown[static_cast<std::size_t>(pick(static_cast<int>(shown.size())))].widget.id;
      };
      const auto randomScreen = [&]() -> const LayoutScreen& {
        return activeScreens.empty()
            ? screens[0]
            : activeScreens[static_cast<std::size_t>(pick(static_cast<int>(activeScreens.size())))];
      };
      const auto randomPoint = [&](const LayoutScreen& scr) -> Point {
        return {
            static_cast<float>(pick(static_cast<int>(scr.width))),
            static_cast<float>(pick(static_cast<int>(scr.height))),
        };
      };

      Event event = Tab{false};
      bool expectNoOpRemoved = false;
      bool expectCancelledDrag = false;
      bool isExternalReload = false;
      const int roll = pick(100);

      if (roll < 6 && !removedIds.empty()) {
        const auto it = std::next(removedIds.begin(), pick(static_cast<int>(removedIds.size())));
        const std::string gone = *it;
        expectNoOpRemoved = true;
        switch (pick(6)) {
        case 0:
          event = Select{gone};
          break;
        case 1:
          event = OpenPopover{gone};
          break;
        case 2:
          event = Resize{gone, WidgetSize::Medium};
          break;
        case 3:
          event = Remove{gone};
          break;
        case 4:
          event = WidgetRemovedByPlugin{gone};
          break;
        default:
          event = BeginDragExisting{gone, randomScreen().key, 100.0F, 100.0F};
          break;
        }
      } else if (roll < 12) {
        event = Select{chance(25) ? std::nullopt : randomShownId()};
      } else if (roll < 17) {
        event = Tab{chance(50)};
      } else if (roll < 25) {
        event = ArrowMove{static_cast<Direction>(pick(4))};
      } else if (roll < 34) {
        if (const auto id = randomShownId()) {
          const LayoutScreen& scr = randomScreen();
          const Point p = randomPoint(scr);
          event = BeginDragExisting{*id, scr.key, p.x, p.y};
        }
      } else if (roll < 41) {
        const LayoutScreen& scr = randomScreen();
        const Point p = randomPoint(scr);
        const std::string& type = types[static_cast<std::size_t>(pick(static_cast<int>(types.size())))];
        const WidgetSize size = static_cast<WidgetSize>(pick(4));
        event = BeginDragNew{makeWidget("", type, scr.key, size, {0, 0, 0}), size, scr.key, p.x, p.y};
      } else if (roll < 52) {
        const LayoutScreen& scr = randomScreen();
        const Point p = randomPoint(scr);
        event = DragMove{scr.key, p.x, p.y};
      } else if (roll < 59) {
        event = DragEnd{};
      } else if (roll < 64) {
        expectCancelledDrag = std::holds_alternative<Dragging>(state.mode);
        event = chance(50) ? Event{DragCancel{}} : Event{Escape{}};
      } else if (roll < 69) {
        if (const auto id = randomShownId()) {
          event = OpenPopover{*id};
        }
      } else if (roll < 73) {
        if (const auto id = randomShownId()) {
          event = chance(50) ? Event{OpenCrop{*id}} : Event{OpenStyle{*id}};
        }
      } else if (roll < 78) {
        if (const auto id = randomShownId()) {
          event = Resize{*id, static_cast<WidgetSize>(pick(4))};
        }
      } else if (roll < 82) {
        if (const auto id = randomShownId()) {
          event = Remove{*id};
        }
      } else if (roll < 86) {
        if (const auto id = randomShownId()) {
          event = CommitSettings{*id, {{"variant", std::int64_t{pick(3)}}}};
        }
        if (const auto* styling = std::get_if<Styling>(&state.mode); styling != nullptr && chance(70)) {
          event = AdjustSettings{
              styling->id, {{"variant", std::int64_t{pick(5)}}}, chance(80) ? "variant" : "other", chance(40)
          };
        }
      } else if (roll < 89) {
        event = Undo{};
      } else if (roll < 92) {
        const LayoutScreen& scr = randomScreen();
        SubjectMask mask{.width = 8, .height = 4, .alpha = std::vector<std::uint8_t>(32, 0)};
        if (chance(50)) {
          for (int i = 0; i < 16; ++i) {
            mask.alpha[static_cast<std::size_t>(i)] = 255;
          }
        }
        event = TidyUp{scr.key, busyLeftLuma(), chance(50) ? std::optional(mask) : std::nullopt};
      } else if (roll < 94) {
        // Plugin removal.
        if (const auto id = randomShownId()) {
          if (!layout.readOnly()) {
            removedIds.insert(*id);
            undoInvalidatedByExternal = true;
          }
          event = WidgetRemovedByPlugin{*id};
        }
      } else if (roll < 96) {
        // Unplug or replug HDMI-1 (or scale change).
        if (!unplugState) {
          unplugState = true;
          activeScreens = {screens[0]};
          event = ScreenRemoved{"HDMI-1"};
        } else {
          unplugState = false;
          screens[1] = makeScreen("HDMI-1", 1920.0F, 1080.0F, chance(50) ? 1.25F : 1.75F);
          activeScreens = screens;
          layout.setScreens(activeScreens);
          event = ScreensChanged{};
        }
      } else if (roll < 98) {
        // Config reload (sometimes echo of current, sometimes external).
        if (chance(40)) {
          event = ConfigReload{layout.widgets(), kDesktopWidgetsSchemaVersion};
        } else {
          isExternalReload = true;
          SavedWidgets fresh = {makeWidget("r1", "weather", "DP-1", WidgetSize::Small, {0, 0, 0})};
          const std::int32_t ver = chance(15) ? kDesktopWidgetsSchemaVersion + 1 : kDesktopWidgetsSchemaVersion;
          removedIds.clear();
          event = ConfigReload{fresh, ver};
        }
      } else if (roll < 99) {
        event = SaveFailed{"io error"};
      } else {
        event = chance(50) ? Event{ScreenLocked{}} : Event{Done{}};
      }

      const Transition after = transition(state, layout, event);
      const ApplyResult applied = applyEffects(layout, after.effects);
      if (std::holds_alternative<ScreenRemoved>(event)) {
        layout.setScreens(activeScreens);
      }
      if (applied.addedId) {
        // WidgetLayout::uniqueId may reuse the lowest free auto-id after removal.
        removedIds.erase(*applied.addedId);
      }
      state = after.state;
      if (applied.addedId) {
        Transition added = transition(state, layout, WidgetAdded{*applied.addedId});
        check(added.effects.empty(), "WidgetAdded must emit no effects");
        state = std::move(added.state);
        if (std::holds_alternative<Resting>(state.mode)) {
          check(
              std::get<Resting>(state.mode).selected == applied.addedId, "added widget must be selected after DragEnd"
          );
        }
      }

      if (expectNoOpRemoved) {
        check(
            layout.widgets() == widgetsBefore && state == stateBefore && !applied.saved,
            "late event for removed id must do nothing: " + std::string(eventName(event))
        );
      }
      if (expectCancelledDrag) {
        check(
            layout.widgets() == widgetsBefore && !applied.saved && state.undo == stateBefore.undo,
            "cancelled drag changed layout or undo"
        );
      }
      check(state.undo.size() <= kMaxUndo, "undo stack exceeded cap");
      checkLayoutInvariants(layout, activeScreens);
      if (applied.saved) {
        checkSavedMatchesShown(layout, activeScreens);
      }
      if (isExternalReload) {
        baseline = layout.widgets();
        undoInvalidatedByExternal = false;
      }
      if (applied.ended) {
        check(std::holds_alternative<Closed>(state.mode), "End must leave mode Closed");
        // Re-enter to continue exercising the remaining steps of this seed.
        state = transition(state, layout, Enter{}).state;
      }
    }

    // If no external mutation replaced history or exceeded the cap, undoing to the start equals the start.
    if (!unplugState && !undoInvalidatedByExternal && !layout.readOnly() && state.undo.size() < kMaxUndo) {
      if (std::holds_alternative<Dragging>(state.mode)) {
        state = transition(state, layout, DragCancel{}).state;
      } else if (
          std::holds_alternative<Choosing>(state.mode)
          || std::holds_alternative<Cropping>(state.mode)
          || std::holds_alternative<Styling>(state.mode)
      ) {
        state = transition(state, layout, Escape{}).state;
      }
      while (!state.undo.empty()) {
        Transition u = transition(state, layout, Undo{});
        state = std::move(u.state);
        const ApplyResult r = applyEffects(layout, u.effects);
        check(r.saved, "undo must save");
        checkLayoutInvariants(layout, activeScreens);
        checkSavedMatchesShown(layout, activeScreens);
      }
      if (!removedIds.empty()) {
        std::erase_if(baseline, [&](const GridWidgetState& w) { return removedIds.contains(w.id); });
      }
      if (layout.widgets() != baseline) {
        std::println(
            stderr, "seed {} diff: got {} widgets, baseline {} widgets", seed, layout.widgets().size(), baseline.size()
        );
        for (const auto& w : layout.widgets()) {
          const auto* sp = std::get_if<GridSpot>(&w.spot);
          std::println(
              stderr, "  got id={} out={} place=({},{},{}) home={} settings={}", w.id, w.outputName,
              sp ? sp->place.column : -1, sp ? sp->place.row : -1, sp ? sp->place.quarter : -1, sp && sp->home ? 1 : 0,
              w.settings.size()
          );
        }
        for (const auto& w : baseline) {
          const auto* sp = std::get_if<GridSpot>(&w.spot);
          std::println(
              stderr, "  exp id={} out={} place=({},{},{}) home={} settings={}", w.id, w.outputName,
              sp ? sp->place.column : -1, sp ? sp->place.row : -1, sp ? sp->place.quarter : -1, sp && sp->home ? 1 : 0,
              w.settings.size()
          );
        }
        check(false, "undo to start did not equal start");
      }
    }
  }

  void testModelRuns() {
    for (unsigned seed = 1; seed <= 3000 && g_failures == 0; ++seed) {
      runModelSeed(seed);
    }
  }

} // namespace

TEST_MAIN(widget_edit_session) {
  testTable();
  testUndoCapAndWallpaperChange();
  testStylePanel();
  testToolsWalkBackAndOn();
  testReadOnlyAndErrors();
  testTwoScreensDragAndUnplug();
  testPluginRemovalAndLateEvents();
  testKeyboardAndMiniStep();
  testBeginDragNewSelectsAddedWidget();
  testModelRuns();
  if (g_failures != 0) {
    std::println(stderr, "widget_edit_session_test: {} failure(s)", g_failures);
    return 1;
  }
  std::println("widget_edit_session_test: ok (3000 runs)");
  return 0;
}
