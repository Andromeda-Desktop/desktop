#pragma once

#include "config/config_types.h"
#include "shell/desktop/widget_grid.h"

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
    WidgetSize size = WidgetSize::Small;
    // In the output's logical px.
    WidgetBox box;
  };

  // The key of the screen a saved output name means, or nullopt.
  using ScreenResolver = std::function<std::optional<std::string>(std::string_view outputName)>;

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

    [[nodiscard]] bool readOnly() const noexcept { return m_readOnly; }
    // The widgets to save, in saved order.
    [[nodiscard]] const std::vector<GridWidgetState>& widgets() const noexcept { return m_widgets; }
    [[nodiscard]] std::vector<PlacedWidget> shown() const;
    [[nodiscard]] const LayoutScreen* screenFor(std::string_view outputName) const;

    // (x, y) is the wanted box centre in the screen's logical px. False: nothing changed.
    bool move(std::string_view id, std::string_view screen, float x, float y);
    bool resize(std::string_view id, WidgetSize size);
    // False when the screen is unknown or has no free place of this size.
    bool add(GridWidgetState widget, std::string_view screen, WidgetSize size, float x, float y);
    bool remove(std::string_view id);
    // Everything but the place.
    bool update(
        std::string_view id, std::string type, bool enabled,
        std::unordered_map<std::string, WidgetSettingValue> settings
    );

  private:
    [[nodiscard]] GridWidgetState* find(std::string_view id);
    [[nodiscard]] std::string uniqueId(std::string_view wanted) const;
    // The shown widgets of one screen as the grid sees them.
    [[nodiscard]] std::vector<GridItem> shownItems(const std::string& screen) const;
    void relayout();
    void layoutScreen(const LayoutScreen& screen, const std::vector<GridWidgetState*>& members);

    std::vector<GridWidgetState> m_widgets;
    std::vector<LayoutScreen> m_screens;
    ScreenResolver m_resolve;
    // Widget id to screen key, for the widgets that have a free place now.
    std::unordered_map<std::string, std::string> m_shown;
    bool m_readOnly = false;
  };

} // namespace desktop_widgets
