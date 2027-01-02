#pragma once

#include "config/widget_setting_value.h"
#include "widgets/placed_widgets.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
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

  // In logical px before the UI scale.
  struct WidgetExtent {
    float width = 0.0F;
    float height = 0.0F;

    bool operator==(const WidgetExtent&) const = default;
  };

  struct PlacedWidget {
    GridWidgetState widget;
    std::string screen;
    // In the output's logical px.
    WidgetBox box;
  };

  struct DropTarget {
    std::string screen;
    // In the output's logical px.
    WidgetBox box;
  };

  // The middle of a widget's box, in the screen's logical px.
  struct WidgetPlace {
    std::string id;
    float x = 0.0F;
    float y = 0.0F;

    bool operator==(const WidgetPlace&) const = default;
  };

  // The key of the screen a saved output name means, or nullopt.
  using ScreenResolver = std::function<std::optional<std::string>(std::string_view outputName)>;

  // What a widget that has a size of its own (a clock, a text) takes on `screen`; nullopt for every other one. `box` is
  // the widget's box before this layout, zero when it had no size: a widget saved before it had a size setting takes
  // one from it.
  using OwnSize =
      std::function<std::optional<WidgetExtent>(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box)>;
  // Gives a widget that has a size of its own the settings with which it fills `box`.
  using FitOwnSize = std::function<void(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box)>;
  // The largest size within `room` that has a shape `widget` can take; `room` itself when it takes any.
  using FitShape = std::function<WidgetExtent(const GridWidgetState& widget, const WidgetExtent& room)>;

  // The smallest side a widget can be given.
  inline constexpr float kLeastExtent = 40.0F;

  // The box of a named size.
  [[nodiscard]] WidgetExtent extentOf(WidgetSize size);
  // The size of `sizes` whose shape, and then whose area, is nearest; small when there is none.
  [[nodiscard]] WidgetSize nearestSize(std::span<const WidgetSize> sizes, const WidgetExtent& extent);

  // Holds every desktop widget and is the only code that changes a place. Widgets lie anywhere, over each other too; the
  // middle of each stays on its screen. A widget of an older form converts when its screen is there; without its screen
  // it is kept as it is.
  class WidgetLayout {
  public:
    // `schemaVersion` newer than this release's: the widgets show, and every edit is refused.
    void load(std::vector<GridWidgetState> widgets, std::int32_t schemaVersion);
    // An empty resolver matches the output name against the screen keys.
    void setScreens(std::vector<LayoutScreen> screens, ScreenResolver resolve = {});
    // Takes effect at the next layout.
    void setOwnSize(OwnSize size, FitOwnSize fit) {
      m_ownSize = std::move(size);
      m_fitOwnSize = std::move(fit);
    }
    void setFitShape(FitShape fit) { m_fitShape = std::move(fit); }

    [[nodiscard]] bool readOnly() const noexcept { return m_readOnly; }
    // The widgets to save, in saved order: a later one lies over an earlier one, and one moved or resized goes last.
    [[nodiscard]] const std::vector<GridWidgetState>& widgets() const noexcept { return m_widgets; }
    [[nodiscard]] std::vector<PlacedWidget> shown() const;
    [[nodiscard]] const std::vector<LayoutScreen>& screens() const noexcept { return m_screens; }
    [[nodiscard]] const LayoutScreen* screenFor(std::string_view outputName) const;
    // Its settings give its size (a clock, a text), not its saved box.
    [[nodiscard]] bool hasOwnSize(std::string_view id) const;

    [[nodiscard]] std::optional<DropTarget>
    previewMove(std::string_view id, std::string_view screen, float x, float y) const;
    [[nodiscard]] std::optional<DropTarget>
    previewAdd(const GridWidgetState& widget, std::string_view screen, WidgetExtent size, float x, float y) const;
    [[nodiscard]] std::optional<DropTarget> previewResize(std::string_view id, const WidgetBox& box) const;
    // The whole widget as resize() would leave it.
    [[nodiscard]] std::optional<PlacedWidget> resizedTo(std::string_view id, const WidgetBox& box) const;
    // Where a shown widget would lie with these settings.
    [[nodiscard]] std::optional<DropTarget>
    previewSettings(std::string_view id, const std::unordered_map<std::string, WidgetSettingValue>& settings) const;

    // (x, y) is the wanted box centre in the screen's logical px. False: nothing changed.
    bool move(std::string_view id, std::string_view screen, float x, float y);
    // `box` is on the widget's screen. A widget that has a size of its own keeps its shape, at the box's top left.
    bool resize(std::string_view id, const WidgetBox& box);
    // Moves shown widgets of `screen` at once; false when one is not there, or none moves.
    bool applyPlaces(std::string_view screen, std::span<const WidgetPlace> places);
    // False when the screen is unknown.
    bool add(GridWidgetState widget, std::string_view screen, WidgetExtent size, float x, float y);
    bool remove(std::string_view id);
    // Everything but the place; the widget keeps its middle.
    bool update(
        std::string_view id, std::string type, bool enabled,
        std::unordered_map<std::string, WidgetSettingValue> settings
    );

  private:
    struct Shown {
      std::string screen;
      WidgetBox box;
    };

    [[nodiscard]] GridWidgetState* find(std::string_view id);
    [[nodiscard]] const GridWidgetState* find(std::string_view id) const;
    [[nodiscard]] const LayoutScreen* screenOf(std::string_view key) const;
    // The shown widget, unless the layout is read-only.
    [[nodiscard]] const Shown* editable(std::string_view id) const;
    [[nodiscard]] std::string uniqueId(std::string_view wanted) const;
    // Gives `widget` its free spot on `screen` from any older form, and returns its box there.
    WidgetBox settle(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& before) const;
    // `size` as `widget` can have it on `screen`.
    [[nodiscard]] WidgetExtent
    sizeFor(const GridWidgetState& widget, const LayoutScreen& screen, const WidgetExtent& size) const;
    // `widget` resized to `box`.
    WidgetBox resized(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) const;
    void bringToFront(std::string_view id);
    void relayout();

    std::vector<GridWidgetState> m_widgets;
    std::vector<LayoutScreen> m_screens;
    ScreenResolver m_resolve;
    OwnSize m_ownSize;
    FitOwnSize m_fitOwnSize;
    FitShape m_fitShape;
    // By widget id, for the widgets whose screen is there.
    std::unordered_map<std::string, Shown> m_shown;
    bool m_readOnly = false;
  };

} // namespace desktop_widgets
