#pragma once

#include "config/widget_setting_value.h"
#include "widgets/placed_widgets.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace desktop_widgets {

  struct LayoutScreen {
    std::string key;
    // Logical size of the whole output.
    float width = 0.0F;
    float height = 0.0F;
    // The usable area's top-left corner on the output; `grid` is relative to it.
    float usableX = 0.0F;
    float usableY = 0.0F;
    GridSpec grid;
  };

  struct PlacedWidget {
    GridWidgetState widget;
    std::string screen;
    GridSpan size;
    // In the output's logical px.
    WidgetBox box;
  };

  struct DropTarget {
    std::string screen;
    GridSpan size;
    GridPlace place;
    // In the output's logical px.
    WidgetBox box;
  };

  // The key of the screen a saved output name means, or nullopt.
  using ScreenResolver = std::function<std::optional<std::string>(std::string_view outputName)>;

  // The span of a widget that lies on the grid by its own footprint (a clock) on `screen`; nullopt for a named size.
  // `box` is the widget's box before this layout (the old free box, zero when unsized, or its place's box): a widget
  // saved before it had a size of its own takes one from it into its settings.
  using FootprintResolver =
      std::function<std::optional<GridSpan>(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box)>;

  // The size whose box on this grid is nearest to a free-position box; small when the box is unsized.
  [[nodiscard]] WidgetSize nearestSize(const GridSpec& grid, float boxWidth, float boxHeight);

  // Holds every desktop widget and is the only code that changes a place. A widget converts from its old free
  // position when its screen is there; without its screen it is kept as it is.
  class WidgetLayout {
  public:
    // `schemaVersion` newer than this release's: the widgets show, and every edit is refused.
    void load(std::vector<GridWidgetState> widgets, std::int32_t schemaVersion);
    // An empty resolver matches the output name against the screen keys.
    void setScreens(std::vector<LayoutScreen> screens, ScreenResolver resolve = {});
    // Takes effect at the next layout; without one every span stays as it was saved.
    void setFootprint(FootprintResolver footprint) { m_footprint = std::move(footprint); }

    [[nodiscard]] bool readOnly() const noexcept { return m_readOnly; }
    // The widgets to save, in saved order.
    [[nodiscard]] const std::vector<GridWidgetState>& widgets() const noexcept { return m_widgets; }
    [[nodiscard]] std::vector<PlacedWidget> shown() const;
    [[nodiscard]] const std::vector<LayoutScreen>& screens() const noexcept { return m_screens; }
    [[nodiscard]] const LayoutScreen* screenFor(std::string_view outputName) const;

    [[nodiscard]] std::optional<DropTarget>
    previewMove(std::string_view id, std::string_view screen, float x, float y) const;
    [[nodiscard]] std::optional<DropTarget>
    previewAdd(const GridWidgetState& widget, std::string_view screen, GridSpan size, float x, float y) const;
    [[nodiscard]] std::optional<DropTarget> previewResize(std::string_view id, GridSpan size) const;
    // Where a shown widget would lie with these settings; nullopt when its footprint would have no room.
    [[nodiscard]] std::optional<DropTarget>
    previewSettings(std::string_view id, const std::unordered_map<std::string, WidgetSettingValue>& settings) const;

    // (x, y) is the wanted box centre in the screen's logical px. False: nothing changed.
    bool move(std::string_view id, std::string_view screen, float x, float y);
    bool resize(std::string_view id, GridSpan size);
    // Moves shown widgets of `screen` atomically without changing sizes; false if any would overlap or leave the grid.
    bool applyPlaces(std::string_view screen, std::span<const GridItem> places);
    // False when the screen is unknown or has no free place of this size. A widget with a footprint takes that.
    bool add(GridWidgetState widget, std::string_view screen, GridSpan size, float x, float y);
    bool remove(std::string_view id);
    // Everything but the place; a changed footprint keeps the widget as near as there is room.
    bool update(
        std::string_view id, std::string type, bool enabled,
        std::unordered_map<std::string, WidgetSettingValue> settings
    );

  private:
    [[nodiscard]] GridWidgetState* find(std::string_view id);
    [[nodiscard]] const GridWidgetState* find(std::string_view id) const;
    [[nodiscard]] DropTarget makeDropTarget(const LayoutScreen& screen, GridSpan size, GridPlace place) const;
    [[nodiscard]] std::string uniqueId(std::string_view wanted) const;
    // `size`, or the widget's own footprint on `screen`, no larger than its grid.
    [[nodiscard]] GridSpan
    spanOn(GridWidgetState& widget, const LayoutScreen& screen, GridSpan size, const WidgetBox& box) const;
    // The shown widgets of one screen as the grid sees them.
    [[nodiscard]] std::vector<GridItem> shownItems(const std::string& screen) const;
    void relayout();
    void layoutScreen(const LayoutScreen& screen, const std::vector<GridWidgetState*>& members);

    std::vector<GridWidgetState> m_widgets;
    std::vector<LayoutScreen> m_screens;
    ScreenResolver m_resolve;
    FootprintResolver m_footprint;
    // Widget id to screen key, for the widgets that have a free place now.
    std::unordered_map<std::string, std::string> m_shown;
    bool m_readOnly = false;
  };

} // namespace desktop_widgets
