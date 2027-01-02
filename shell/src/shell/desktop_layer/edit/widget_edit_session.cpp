#include "shell/desktop_layer/edit/widget_edit_session.h"

#include "widgets/widget_guides.h"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <span>
#include <utility>

namespace desktop_edit {
  namespace {

    using desktop_widgets::DropTarget;
    using desktop_widgets::GridItem;
    using desktop_widgets::GridSpan;
    using desktop_widgets::Guided;
    using desktop_widgets::GuideField;
    using desktop_widgets::guideMove;
    using desktop_widgets::guideSize;
    using desktop_widgets::LayoutScreen;
    using desktop_widgets::PlacedWidget;
    using desktop_widgets::WidgetBox;
    using desktop_widgets::WidgetLayout;
    using desktop_widgets::WidgetPlace;

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    template <class T, class... Ts>
    concept AnyOf = (std::same_as<T, Ts> || ...);

    using Effects = std::vector<Effect>;

    const PlacedWidget* findShown(const std::vector<PlacedWidget>& shown, std::string_view id) {
      const auto it = std::ranges::find_if(shown, [id](const PlacedWidget& p) { return p.widget.id == id; });
      return it == shown.end() ? nullptr : &*it;
    }

    const GridWidgetState* findSaved(const WidgetLayout& layout, std::string_view id) {
      const auto it = std::ranges::find(layout.widgets(), id, &GridWidgetState::id);
      return it == layout.widgets().end() ? nullptr : &*it;
    }

    const LayoutScreen* findScreen(const WidgetLayout& layout, std::string_view key) {
      const auto it = std::ranges::find(layout.screens(), key, &LayoutScreen::key);
      return it == layout.screens().end() ? nullptr : &*it;
    }

    std::optional<DropPlace> toDropPlace(const std::optional<DropTarget>& target) {
      if (!target) {
        return std::nullopt;
      }
      return DropPlace{.screen = target->screen, .box = target->box};
    }

    Point middleOf(const WidgetBox& box) { return {box.x + box.width * 0.5F, box.y + box.height * 0.5F}; }

    Point cornerOf(const WidgetBox& box) { return {box.x + box.width, box.y + box.height}; }

    WidgetBox boxAbout(const Point& middle, float width, float height) {
      return {middle.x - width * 0.5F, middle.y - height * 0.5F, width, height};
    }

    // Under half a pixel is no change.
    bool sameBox(const WidgetBox& a, const WidgetBox& b) {
      const auto near = [](float x, float y) { return std::abs(x - y) < 0.5F; };
      return near(a.x, b.x) && near(a.y, b.y) && near(a.width, b.width) && near(a.height, b.height);
    }

    // The boxes of the other widgets that show on `screen`.
    std::vector<WidgetBox> othersOn(const WidgetLayout& layout, std::string_view screen, std::string_view id) {
      std::vector<WidgetBox> boxes;
      for (const PlacedWidget& placed : layout.shown()) {
        if (placed.screen == screen && placed.widget.id != id && placed.widget.enabled) {
          boxes.push_back(placed.box);
        }
      }
      return boxes;
    }

    GuideField fieldOf(const LayoutScreen& screen, std::span<const WidgetBox> others, bool loose) {
      return {
          .width = screen.width,
          .height = screen.height,
          .margin = desktop_widgets::kGuideMargin * screen.grid.scale,
          .reach = loose ? 0.0F : desktop_widgets::kGuideReach * screen.grid.scale,
          .others = others,
      };
    }

    // Where a box dropped about `middle` goes. `preview` gives its box about any middle.
    template <typename Preview>
    std::optional<DropPlace> guidedDrop(
        const WidgetLayout& layout, const LayoutScreen& screen, std::string_view id, const Point& middle, bool loose,
        Preview&& preview
    ) {
      auto drop = toDropPlace(preview(middle));
      if (!drop || loose) {
        return drop;
      }
      const std::vector<WidgetBox> others = othersOn(layout, screen.key, id);
      const Guided guided = guideMove(drop->box, fieldOf(screen, others, loose));
      if (!guided.x && !guided.y) {
        return drop;
      }
      drop = toDropPlace(preview(middleOf(guided.box)));
      if (drop) {
        drop->guideX = guided.x;
        drop->guideY = guided.y;
      }
      return drop;
    }

    // The widget of `drag` with its bottom right corner at `corner`.
    std::optional<DropPlace> sizedDrop(
        const WidgetLayout& layout, const LayoutScreen& screen, const DragSize& drag, const Point& corner, bool loose
    ) {
      const WidgetBox& from = drag.originBox;
      const std::vector<WidgetBox> others = othersOn(layout, screen.key, drag.id);
      const Guided guided = guideSize(
          {from.x, from.y, std::max(1.0F, corner.x - from.x), std::max(1.0F, corner.y - from.y)},
          fieldOf(screen, others, loose)
      );
      auto drop = toDropPlace(layout.previewResize(drag.id, guided.box));
      if (!drop || loose) {
        return drop;
      }
      // A widget that keeps its shape may not reach the line.
      const Point reached = cornerOf(drop->box);
      if (guided.x && std::abs(reached.x - *guided.x) < 0.5F) {
        drop->guideX = guided.x;
      }
      if (guided.y && std::abs(reached.y - *guided.y) < 0.5F) {
        drop->guideY = guided.y;
      }
      return drop;
    }

    void keepStep(std::vector<Step>& steps, const State& state, const WidgetLayout& layout) {
      if (steps.size() >= kMaxUndo) {
        steps.erase(steps.begin());
      }
      steps.push_back({.widgets = layout.widgets(), .pictures = state.pictures});
    }

    void pushUndo(State& state, const WidgetLayout& layout) {
      keepStep(state.undo, state, layout);
      state.redo.clear();
    }

    // The saved widget that is moved or sized; none while a new one is brought in.
    std::optional<std::string> heldBy(const Dragging& dragging) {
      return std::visit(
          Overload{
              [](const AnyOf<DragExisting, DragSize> auto& held) { return std::optional(held.id); },
              [](const DragNew&) { return std::optional<std::string>{}; },
          },
          dragging.source
      );
    }

    void cancelDrag(const Dragging& dragging, Effects& effects) {
      if (const auto held = heldBy(dragging)) {
        effects.emplace_back(ReturnLive{*held});
      } else {
        effects.emplace_back(CancelPreview{});
      }
    }

    PanelKind panelOf(const Choosing&) { return PanelKind::Popover; }
    PanelKind panelOf(const Cropping&) { return PanelKind::Crop; }
    PanelKind panelOf(const Styling&) { return PanelKind::Style; }

    // A run of changes still open is saved with its panel's close.
    void closePanel(const AnyOf<Choosing, Cropping, Styling> auto& panel, Effects& effects) {
      effects.emplace_back(ClosePanel{panelOf(panel), panel.id});
      if constexpr (std::same_as<std::remove_cvref_t<decltype(panel)>, Styling>) {
        if (panel.run) {
          effects.emplace_back(Save{});
        }
      }
    }

    void leaveActive(State& state, Effects& effects) {
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting&) {
                state.mode = Closed{};
                effects.emplace_back(End{});
              },
              [&](const Dragging& dragging) {
                cancelDrag(dragging, effects);
                state.mode = Closed{};
                effects.emplace_back(End{});
              },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                closePanel(panel, effects);
                state.mode = Closed{};
                effects.emplace_back(End{});
              },
          },
          current
      );
    }

    Point stepped(const Point& from, Direction direction, float by) {
      switch (direction) {
      case Direction::Left:
        return {from.x - by, from.y};
      case Direction::Right:
        return {from.x + by, from.y};
      case Direction::Up:
        return {from.x, from.y - by};
      case Direction::Down:
        return {from.x, from.y + by};
      }
      std::unreachable();
    }

    // The widgets of `screen` as the grid sees them: each at its own size, at the step nearest to where it lies.
    std::vector<GridItem> gridItems(const std::vector<PlacedWidget>& shown, const LayoutScreen& screen) {
      std::vector<GridItem> items;
      const float scale = screen.grid.scale;
      for (const PlacedWidget& placed : shown) {
        if (placed.screen != screen.key || !placed.widget.enabled) {
          continue;
        }
        const GridSpan size = GridSpan::freely(placed.box.width / scale, placed.box.height / scale);
        const Point middle = middleOf(placed.box);
        const auto place =
            desktop_widgets::placeAt(screen.grid, middle.x - screen.usableX, middle.y - screen.usableY, size);
        // One larger than the grid stays where it is.
        if (place) {
          items.push_back({placed.widget.id, size, *place});
        }
      }
      return items;
    }

    void on(State& state, const WidgetLayout& layout, const Enter& event, Effects& effects) {
      std::visit(
          Overload{
              [&](const Closed&) {
                state.mode = Resting{};
                state.pictures = event.pictures;
                if (layout.readOnly()) {
                  effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
                }
              },
              [](const AnyOf<Resting, Dragging, Choosing, Cropping, Styling> auto&) {},
          },
          state.mode
      );
    }

    void on(State& state, const WidgetLayout&, const Done&, Effects& effects) { leaveActive(state, effects); }

    void on(State& state, const WidgetLayout&, const ScreenLocked&, Effects& effects) { leaveActive(state, effects); }

    void on(State& state, const WidgetLayout&, const Escape&, Effects& effects) {
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting&) {
                state.mode = Closed{};
                effects.emplace_back(End{});
              },
              [&](const Dragging& dragging) {
                cancelDrag(dragging, effects);
                state.mode = Resting{heldBy(dragging)};
              },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                closePanel(panel, effects);
                state.mode = Resting{panel.id};
              },
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const Select& event, Effects& effects) {
      const auto shown = layout.shown();
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting& resting) {
                if (!event.id || findShown(shown, *event.id) != nullptr) {
                  state.mode = Resting{event.id};
                } else {
                  state.mode = resting;
                }
              },
              [&](const Choosing& choosing) {
                if (!event.id || findShown(shown, *event.id) != nullptr) {
                  effects.emplace_back(ClosePanel{PanelKind::Popover, choosing.id});
                  state.mode = Resting{event.id};
                }
              },
              [](const AnyOf<Closed, Dragging, Cropping, Styling> auto&) {},
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const Tab& event, Effects&) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      const auto shown = layout.shown();
      if (shown.empty()) {
        state.mode = Resting{};
        return;
      }
      const auto& selected = std::get<Resting>(state.mode).selected;
      std::size_t next = event.backwards ? shown.size() - 1 : 0;
      if (selected) {
        const auto it = std::ranges::find_if(shown, [&](const PlacedWidget& p) { return p.widget.id == *selected; });
        if (it != shown.end()) {
          const auto index = static_cast<std::size_t>(it - shown.begin());
          next = event.backwards ? (index == 0 ? shown.size() - 1 : index - 1) : (index + 1) % shown.size();
        }
      }
      state.mode = Resting{shown[next].widget.id};
    }

    void on(State& state, const WidgetLayout& layout, const ArrowMove& event, Effects& effects) {
      const auto* resting = std::get_if<Resting>(&state.mode);
      if (resting == nullptr || !resting->selected) {
        return;
      }
      const auto shown = layout.shown();
      const PlacedWidget* placed = findShown(shown, *resting->selected);
      if (placed == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const LayoutScreen* screen = findScreen(layout, placed->screen);
      if (screen == nullptr) {
        return;
      }
      const Point to = stepped(
          middleOf(placed->box), event.direction, (event.far ? kFarStep : kArrowStep) * screen->grid.scale
      );
      const auto drop = layout.previewMove(placed->widget.id, screen->key, to.x, to.y);
      if (!drop || sameBox(drop->box, placed->box)) {
        return;
      }
      const Point middle = middleOf(drop->box);
      pushUndo(state, layout);
      effects.emplace_back(ApplyPlaces{screen->key, {WidgetPlace{placed->widget.id, middle.x, middle.y}}});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const BeginDragExisting& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      const auto shown = layout.shown();
      const PlacedWidget* placed = findShown(shown, event.id);
      if (placed == nullptr || findScreen(layout, event.screen) == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const Point middle = middleOf(placed->box);
      state.mode = Dragging{
          .source = DragExisting{event.id, placed->screen, placed->box},
          .grab = {event.x - middle.x, event.y - middle.y},
          .pointerScreen = event.screen,
          .pointer = {event.x, event.y},
          .drop = toDropPlace(layout.previewMove(event.id, event.screen, middle.x, middle.y)),
      };
    }

    void on(State& state, const WidgetLayout& layout, const BeginDragSize& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      const auto shown = layout.shown();
      const PlacedWidget* placed = findShown(shown, event.id);
      if (placed == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const Point corner = cornerOf(placed->box);
      state.mode = Dragging{
          .source = DragSize{event.id, placed->screen, placed->box},
          .grab = {event.x - corner.x, event.y - corner.y},
          .pointerScreen = placed->screen,
          .pointer = {event.x, event.y},
          .drop = DropPlace{.screen = placed->screen, .box = placed->box},
      };
    }

    void on(State& state, const WidgetLayout& layout, const BeginDragNew& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      if (findScreen(layout, event.screen) == nullptr) {
        return;
      }
      const auto drop = toDropPlace(layout.previewAdd(event.widget, event.screen, event.size, event.x, event.y));
      state.mode = Dragging{
          .source = DragNew{event.widget, event.size},
          .grab = {0.0F, 0.0F},
          .pointerScreen = event.screen,
          .pointer = {event.x, event.y},
          .drop = drop,
      };
    }

    void on(State& state, const WidgetLayout& layout, const DragMove& event, Effects& effects) {
      auto* dragging = std::get_if<Dragging>(&state.mode);
      if (dragging == nullptr) {
        return;
      }
      dragging->pointerScreen = event.screen;
      dragging->pointer = {event.x, event.y};
      const LayoutScreen* screen = findScreen(layout, event.screen);
      if (screen == nullptr) {
        dragging->drop.reset();
        return;
      }
      const Point held{event.x - dragging->grab.x, event.y - dragging->grab.y};
      // What is dragged shows where it would be let go.
      const auto live = [&](const std::optional<std::string>& id) {
        const Point middle = dragging->drop ? middleOf(dragging->drop->box) : held;
        effects.emplace_back(MoveLive{id, event.screen, middle.x, middle.y});
      };
      std::visit(
          Overload{
              [&](const DragExisting& existing) {
                dragging->drop =
                    guidedDrop(layout, *screen, existing.id, held, event.loose, [&](const Point& middle) {
                      return layout.previewMove(existing.id, event.screen, middle.x, middle.y);
                    });
                live(existing.id);
              },
              [&](const DragNew& added) {
                dragging->drop = guidedDrop(layout, *screen, {}, held, event.loose, [&](const Point& middle) {
                  return layout.previewAdd(added.templateWidget, event.screen, added.size, middle.x, middle.y);
                });
                live(std::nullopt);
              },
              [&](const DragSize& sized) {
                // Off its own screen the corner stays where it was.
                if (event.screen != sized.originScreen) {
                  return;
                }
                if (auto drop = sizedDrop(layout, *screen, sized, held, event.loose)) {
                  dragging->drop = std::move(drop);
                  effects.emplace_back(SizeLive{sized.id, dragging->drop->box});
                }
              },
          },
          dragging->source
      );
    }

    void on(State& state, const WidgetLayout& layout, const DragEnd&, Effects& effects) {
      auto* dragging = std::get_if<Dragging>(&state.mode);
      if (dragging == nullptr) {
        return;
      }
      const Dragging finished = *dragging;
      if (layout.readOnly()) {
        cancelDrag(finished, effects);
        state.mode = Resting{};
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      std::visit(
          Overload{
              [&](const DragExisting& existing) {
                const bool unchanged = !finished.drop
                    || (finished.drop->screen == existing.originScreen
                        && sameBox(finished.drop->box, existing.originBox));
                if (unchanged) {
                  effects.emplace_back(ReturnLive{existing.id});
                  state.mode = Resting{existing.id};
                  return;
                }
                const Point target = middleOf(finished.drop->box);
                pushUndo(state, layout);
                effects.emplace_back(MoveWidget{existing.id, finished.drop->screen, target.x, target.y});
                effects.emplace_back(Save{});
                state.mode = Resting{existing.id};
              },
              [&](const DragNew& added) {
                if (!finished.drop) {
                  effects.emplace_back(CancelPreview{});
                  state.mode = Resting{};
                  return;
                }
                const Point target = middleOf(finished.drop->box);
                pushUndo(state, layout);
                effects.emplace_back(
                    AddWidget{added.templateWidget, finished.drop->screen, added.size, target.x, target.y}
                );
                effects.emplace_back(Save{});
                state.mode = Resting{};
              },
              [&](const DragSize& sized) {
                state.mode = Resting{sized.id};
                if (!finished.drop || sameBox(finished.drop->box, sized.originBox)) {
                  effects.emplace_back(ReturnLive{sized.id});
                  return;
                }
                pushUndo(state, layout);
                effects.emplace_back(ResizeWidget{sized.id, finished.drop->box});
                effects.emplace_back(Save{});
              },
          },
          finished.source
      );
    }

    void on(State& state, const WidgetLayout&, const DragCancel&, Effects& effects) {
      const auto* dragging = std::get_if<Dragging>(&state.mode);
      if (dragging == nullptr) {
        return;
      }
      const Dragging cancelled = *dragging;
      cancelDrag(cancelled, effects);
      state.mode = Resting{heldBy(cancelled)};
    }

    void on(State& state, const WidgetLayout& layout, const OpenPopover& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (findShown(layout.shown(), event.id) == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      state.mode = Choosing{event.id};
      effects.emplace_back(OpenPanel{PanelKind::Popover, event.id});
    }

    void openTypedPanel(
        State& state, const WidgetLayout& layout, const std::string& id, std::optional<std::string_view> requiredType,
        PanelKind kind, Effects& effects
    ) {
      const auto open = [&](std::optional<std::string> closingPopover) {
        const auto shown = layout.shown();
        const PlacedWidget* placed = findShown(shown, id);
        if (placed == nullptr || (requiredType && placed->widget.type != *requiredType)) {
          return;
        }
        if (layout.readOnly()) {
          effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
          return;
        }
        if (closingPopover) {
          effects.emplace_back(ClosePanel{PanelKind::Popover, *closingPopover});
        }
        if (kind == PanelKind::Crop) {
          state.mode = Cropping{id};
        } else {
          state.mode = Styling{id};
        }
        effects.emplace_back(OpenPanel{kind, id});
      };
      const Mode current = state.mode;
      std::visit(
          Overload{
              [&](const Resting&) { open(std::nullopt); },
              [&](const Choosing& choosing) { open(choosing.id); },
              [](const AnyOf<Closed, Dragging, Cropping, Styling> auto&) {},
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const OpenCrop& event, Effects& effects) {
      openTypedPanel(state, layout, event.id, "photo", PanelKind::Crop, effects);
    }

    void on(State& state, const WidgetLayout& layout, const OpenStyle& event, Effects& effects) {
      openTypedPanel(state, layout, event.id, std::nullopt, PanelKind::Style, effects);
    }

    void on(State& state, const WidgetLayout& layout, const Resize& event, Effects& effects) {
      const bool allowed = std::visit(
          Overload{
              [](const Resting&) { return true; },
              [&](const Choosing& choosing) { return choosing.id == event.id; },
              [](const AnyOf<Closed, Dragging, Cropping, Styling> auto&) { return false; },
          },
          state.mode
      );
      if (!allowed) {
        return;
      }
      const auto shown = layout.shown();
      const PlacedWidget* placed = findShown(shown, event.id);
      if (placed == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const LayoutScreen* screen = findScreen(layout, placed->screen);
      if (screen == nullptr) {
        return;
      }
      const float scale = screen->grid.scale;
      const WidgetBox box = boxAbout(middleOf(placed->box), event.size.width * scale, event.size.height * scale);
      const auto preview = layout.previewResize(event.id, box);
      if (!preview || sameBox(preview->box, placed->box)) {
        return;
      }
      pushUndo(state, layout);
      effects.emplace_back(ResizeWidget{event.id, box});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const Remove& event, Effects& effects) {
      const bool allowed = std::visit(
          Overload{
              [](const AnyOf<Resting, Choosing> auto&) { return true; },
              [](const AnyOf<Closed, Dragging, Cropping, Styling> auto&) { return false; },
          },
          state.mode
      );
      if (!allowed) {
        return;
      }
      if (findSaved(layout, event.id) == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      pushUndo(state, layout);
      if (const auto* choosing = std::get_if<Choosing>(&state.mode); choosing != nullptr && choosing->id == event.id) {
        effects.emplace_back(ClosePanel{PanelKind::Popover, choosing->id});
        state.mode = Resting{};
      } else if (
          const auto* resting = std::get_if<Resting>(&state.mode); resting != nullptr && resting->selected == event.id
      ) {
        state.mode = Resting{};
      }
      effects.emplace_back(RemoveWidget{event.id});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const CommitSettings& event, Effects& effects) {
      const Mode current = state.mode;
      const auto commit = [&](std::optional<PanelKind> closingKind) {
        if (layout.readOnly()) {
          if (closingKind) {
            effects.emplace_back(ClosePanel{*closingKind, event.id});
            state.mode = Resting{event.id};
          }
          effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
          return;
        }
        const GridWidgetState* saved = findSaved(layout, event.id);
        if (closingKind) {
          effects.emplace_back(ClosePanel{*closingKind, event.id});
          state.mode = Resting{saved != nullptr ? std::optional(event.id) : std::nullopt};
        }
        if (saved == nullptr || saved->settings == event.settings) {
          if (const auto* styling = std::get_if<Styling>(&current); styling != nullptr && styling->run) {
            effects.emplace_back(Save{});
          }
          return;
        }
        pushUndo(state, layout);
        effects.emplace_back(UpdateWidget{event.id, saved->type, saved->enabled, event.settings});
        effects.emplace_back(Save{});
      };
      std::visit(
          Overload{
              [&](const Choosing& choosing) {
                if (choosing.id == event.id) {
                  commit(std::nullopt);
                }
              },
              [&](const Cropping& cropping) {
                if (cropping.id == event.id) {
                  commit(PanelKind::Crop);
                }
              },
              [&](const Styling& styling) {
                if (styling.id == event.id) {
                  commit(PanelKind::Style);
                }
              },
              [](const AnyOf<Closed, Resting, Dragging> auto&) {},
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const AdjustSettings& event, Effects& effects) {
      auto* styling = std::get_if<Styling>(&state.mode);
      if (styling == nullptr || styling->id != event.id) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const GridWidgetState* saved = findSaved(layout, event.id);
      if (saved == nullptr) {
        return;
      }
      bool unsaved = styling->run.has_value();
      if (saved->settings != event.settings) {
        if (styling->run != event.key) {
          pushUndo(state, layout);
        }
        effects.emplace_back(UpdateWidget{event.id, saved->type, saved->enabled, event.settings});
        unsaved = true;
      }
      if (!unsaved) {
        return;
      }
      if (event.last) {
        styling->run.reset();
        effects.emplace_back(Save{});
      } else {
        styling->run = event.key;
      }
    }

    void on(State& state, const WidgetLayout& layout, const Dress& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const GridWidgetState* saved = findSaved(layout, event.id);
      if (saved == nullptr || saved->settings == event.settings) {
        return;
      }
      const bool goesOn = event.joins || (!event.run.empty() && state.run == event.run);
      if (!goesOn) {
        pushUndo(state, layout);
      }
      effects.emplace_back(UpdateWidget{event.id, saved->type, saved->enabled, event.settings});
      if (event.run.empty()) {
        effects.emplace_back(Save{});
      } else {
        state.run = event.run;
      }
    }

    // Every event but Dress ends a run (transition()).
    void on(State&, const WidgetLayout&, const Settled&, Effects&) {}

    void on(State& state, const WidgetLayout& layout, const Hang& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode) || state.pictures == event.pictures) {
        return;
      }
      pushUndo(state, layout);
      state.pictures = event.pictures;
      effects.emplace_back(HangPictures{state.pictures});
    }

    void on(State& state, const WidgetLayout& layout, const Wear& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      if (state.pictures == event.pictures && layout.widgets() == event.widgets) {
        return;
      }
      pushUndo(state, layout);
      state.mode = Resting{};
      if (state.pictures != event.pictures) {
        state.pictures = event.pictures;
        effects.emplace_back(HangPictures{state.pictures});
      }
      effects.emplace_back(RestoreLayout{event.widgets, kDesktopWidgetsSchemaVersion});
      effects.emplace_back(Save{});
    }

    // One step back or on: the newest of `from`, with what is there now kept in `to`.
    void walk(
        State& state, const WidgetLayout& layout, std::vector<Step> State::* from, std::vector<Step> State::* to,
        Effects& effects
    ) {
      const auto* resting = std::get_if<Resting>(&state.mode);
      const auto* styling = std::get_if<Styling>(&state.mode);
      if (resting == nullptr && styling == nullptr) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      if ((state.*from).empty()) {
        return;
      }
      Step step = std::move((state.*from).back());
      (state.*from).pop_back();
      keepStep(state.*to, state, layout);
      const std::optional<std::string> selected = resting != nullptr ? resting->selected : std::optional(styling->id);
      const bool kept = selected && std::ranges::contains(step.widgets, *selected, &GridWidgetState::id);
      if (styling != nullptr && kept) {
        state.mode = Styling{*selected};
      } else {
        if (styling != nullptr) {
          effects.emplace_back(ClosePanel{PanelKind::Style, *selected});
        }
        state.mode = Resting{kept ? selected : std::nullopt};
      }
      if (step.pictures != state.pictures) {
        state.pictures = std::move(step.pictures);
        effects.emplace_back(HangPictures{state.pictures});
      }
      effects.emplace_back(RestoreLayout{std::move(step.widgets), kDesktopWidgetsSchemaVersion});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const Undo&, Effects& effects) {
      walk(state, layout, &State::undo, &State::redo, effects);
    }

    void on(State& state, const WidgetLayout& layout, const Redo&, Effects& effects) {
      walk(state, layout, &State::redo, &State::undo, effects);
    }

    void on(State& state, const WidgetLayout& layout, const TidyUp& event, Effects& effects) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (layout.readOnly()) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
        return;
      }
      const LayoutScreen* screen = findScreen(layout, event.screen);
      if (screen == nullptr) {
        return;
      }
      const auto shown = layout.shown();
      const std::vector<GridItem> items = gridItems(shown, *screen);
      std::vector<WidgetPlace> places;
      bool changed = false;
      for (const GridItem& item :
           tidyUp(items, *screen, event.luma, event.subject ? &*event.subject : nullptr)) {
        WidgetBox box = desktop_widgets::boxOf(screen->grid, item.place, item.size);
        box.x += screen->usableX;
        box.y += screen->usableY;
        const Point to = middleOf(box);
        const Point from = middleOf(findShown(shown, item.id)->box);
        changed = changed || std::abs(to.x - from.x) >= 0.5F || std::abs(to.y - from.y) >= 0.5F;
        places.push_back({item.id, to.x, to.y});
      }
      if (!changed) {
        return;
      }
      pushUndo(state, layout);
      effects.emplace_back(ApplyPlaces{screen->key, std::move(places)});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const WidgetRemovedByPlugin& event, Effects& effects) {
      if (std::holds_alternative<Closed>(state.mode)) {
        return;
      }
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting& resting) {
                if (resting.selected == event.id) {
                  state.mode = Resting{};
                }
              },
              [&](const Dragging& dragging) {
                if (heldBy(dragging) == event.id) {
                  effects.emplace_back(CancelPreview{});
                  state.mode = Resting{};
                }
              },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                if (panel.id == event.id) {
                  effects.emplace_back(ClosePanel{panelOf(panel), panel.id});
                  state.mode = Resting{};
                }
              },
          },
          current
      );
      if (layout.readOnly() || findSaved(layout, event.id) == nullptr) {
        return;
      }
      for (std::vector<Step>* steps : {&state.undo, &state.redo}) {
        for (Step& step : *steps) {
          std::erase_if(step.widgets, [&](const GridWidgetState& w) { return w.id == event.id; });
        }
      }
      effects.emplace_back(RemoveWidget{event.id});
      effects.emplace_back(Save{});
    }

    void on(State& state, const WidgetLayout& layout, const ConfigReload& event, Effects& effects) {
      if (std::holds_alternative<Closed>(state.mode)) {
        return;
      }
      const bool nowReadOnly = event.schemaVersion > kDesktopWidgetsSchemaVersion;
      if (event.widgets == layout.widgets() && nowReadOnly == layout.readOnly()) {
        return;
      }
      std::optional<std::string> selected;
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting& resting) {
                if (resting.selected && std::ranges::contains(event.widgets, *resting.selected, &GridWidgetState::id)) {
                  selected = resting.selected;
                }
              },
              [&](const Dragging&) { effects.emplace_back(CancelPreview{}); },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                effects.emplace_back(ClosePanel{panelOf(panel), panel.id});
              },
          },
          current
      );
      state.undo.clear();
      state.redo.clear();
      state.mode = Resting{selected};
      effects.emplace_back(RestoreLayout{event.widgets, event.schemaVersion});
      if (nowReadOnly) {
        effects.emplace_back(Notice{NoticeKind::ReadOnly, {}});
      }
    }

    void on(State& state, const WidgetLayout&, const SaveFailed& event, Effects& effects) {
      if (std::holds_alternative<Closed>(state.mode)) {
        return;
      }
      effects.emplace_back(Notice{NoticeKind::SaveFailed, event.reason});
    }

    void on(State& state, const WidgetLayout& layout, const ScreenRemoved& event, Effects& effects) {
      if (std::holds_alternative<Closed>(state.mode)) {
        return;
      }
      const auto shown = layout.shown();
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting& resting) {
                if (resting.selected) {
                  const PlacedWidget* placed = findShown(shown, *resting.selected);
                  if (placed == nullptr || placed->screen == event.screen) {
                    state.mode = Resting{};
                  }
                }
              },
              [&](const Dragging& dragging) {
                std::visit(
                    Overload{
                        [&](const AnyOf<DragExisting, DragSize> auto& held) {
                          if (held.originScreen == event.screen) {
                            effects.emplace_back(CancelPreview{});
                            state.mode = Resting{};
                          } else if (dragging.pointerScreen == event.screen) {
                            effects.emplace_back(ReturnLive{held.id});
                            state.mode = Resting{held.id};
                          }
                        },
                        [&](const DragNew&) {
                          if (dragging.pointerScreen == event.screen) {
                            effects.emplace_back(CancelPreview{});
                            state.mode = Resting{};
                          }
                        },
                    },
                    dragging.source
                );
              },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                const PlacedWidget* placed = findShown(shown, panel.id);
                if (placed == nullptr || placed->screen == event.screen) {
                  closePanel(panel, effects);
                  state.mode = Resting{};
                }
              },
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const ScreensChanged&, Effects& effects) {
      if (std::holds_alternative<Closed>(state.mode)) {
        return;
      }
      const auto shown = layout.shown();
      const Mode current = state.mode;
      std::visit(
          Overload{
              [](const Closed&) {},
              [&](const Resting& resting) {
                if (resting.selected && findShown(shown, *resting.selected) == nullptr) {
                  state.mode = Resting{};
                }
              },
              [&](const Dragging& dragging) {
                std::visit(
                    Overload{
                        [&](const AnyOf<DragExisting, DragSize> auto& held) {
                          if (findShown(shown, held.id) != nullptr) {
                            effects.emplace_back(ReturnLive{held.id});
                            state.mode = Resting{held.id};
                          } else {
                            effects.emplace_back(CancelPreview{});
                            state.mode = Resting{};
                          }
                        },
                        [&](const DragNew&) {
                          effects.emplace_back(CancelPreview{});
                          state.mode = Resting{};
                        },
                    },
                    dragging.source
                );
              },
              [&](const AnyOf<Choosing, Cropping, Styling> auto& panel) {
                if (findShown(shown, panel.id) == nullptr) {
                  closePanel(panel, effects);
                  state.mode = Resting{};
                }
              },
          },
          current
      );
    }

    void on(State& state, const WidgetLayout& layout, const WidgetAdded& event, Effects&) {
      if (!std::holds_alternative<Resting>(state.mode)) {
        return;
      }
      if (findShown(layout.shown(), event.id) != nullptr) {
        state.mode = Resting{event.id};
      }
    }

  } // namespace

  Transition transition(State state, const WidgetLayout& layout, const Event& event) {
    Effects effects;
    if (state.run && !std::holds_alternative<Dress>(event)) {
      state.run.reset();
      effects.emplace_back(Save{});
    }
    std::visit([&](const auto& e) { on(state, layout, e, effects); }, event);
    return {.state = std::move(state), .effects = std::move(effects)};
  }

} // namespace desktop_edit
