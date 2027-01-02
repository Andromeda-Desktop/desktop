#pragma once

#include "widgets/widget_grid.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Where the controls of edit mode lie on one screen, what a point hits and what the keyboard walks. No Wayland, no I/O.
namespace desktop_edit {

  struct EditMetrics {
    float close = 0.0F;
    float closeRoundInset = 0.0F;
    float ringGap = 0.0F;
    float panelGap = 0.0F;
    float panelHeight = 0.0F;
    float buttonHeight = 0.0F;
    float segment = 0.0F;
    float edge = 0.0F;
    float searchWidth = 0.0F;
    float chipGap = 0.0F;
    float previewHeight = 0.0F;
    float previewGap = 0.0F;
    float captionGap = 0.0F;
    float captionHeight = 0.0F;
    float styleWidth = 0.0F;

    // The tokens at a ui scale.
    [[nodiscard]] static EditMetrics at(float scale);
  };

  enum class Part : std::uint8_t {
    Widget,
    Close,
    // At the bottom right corner: a drag sizes the widget.
    Handle,
    Gallery,
    Search,
    Chip,
    Tidy,
    Tile,
    Popover,
    Size,
    Style,
    Panel,
  };

  struct ViewItem {
    Part part = Part::Widget;
    desktop_widgets::WidgetBox rect;
    // The widget of Widget, Close, Handle, Popover, Size, Style and Panel.
    std::string id = {};
    // The chip, tile or size.
    int index = 0;
  };

  struct ViewWidget {
    std::string id;
    desktop_widgets::WidgetBox box;
    float radius = 0.0F;
  };

  struct WidgetPoint {
    float x = 0.0F;
    float y = 0.0F;

    bool operator==(const WidgetPoint&) const = default;
  };

  struct PopoverInput {
    std::string id;
    std::vector<desktop_widgets::WidgetSize> sizes;
    // The button to the widget's settings, after the sizes.
    bool style = false;
  };

  // The panel of a widget's settings.
  struct PanelInput {
    std::string id;
    // Of all it holds; it scrolls where the screen has less room.
    float height = 0.0F;
    // Where it is. It stays there until its widget grows under it and another place covers less of the widget.
    std::optional<WidgetPoint> at = std::nullopt;
    // The pointer holds one of its controls: it does not move, so that no slider goes away under the pointer.
    bool held = false;
  };

  // Where the editor's own tools are (editor::EditorChrome), empty while they are off the screen.
  struct ToolsInput {
    desktop_widgets::WidgetBox top;
    desktop_widgets::WidgetBox tray;
    desktop_widgets::WidgetBox card;
    // The gallery is open in the tray: its previews in `body`, its search, categories and Tidy Up in `row`.
    bool gallery = false;
    desktop_widgets::WidgetBox body;
    desktop_widgets::WidgetBox row;
  };

  struct ViewInput {
    float screenWidth = 0.0F;
    float screenHeight = 0.0F;
    // Where no bar or dock is, in the output's logical px.
    desktop_widgets::WidgetBox usable;
    std::vector<ViewWidget> widgets = {};
    std::optional<std::string> lifted = std::nullopt;
    // Where the dragged widget is on this screen now.
    std::optional<desktop_widgets::WidgetBox> held = std::nullopt;
    std::optional<PopoverInput> popover = std::nullopt;
    std::optional<PanelInput> panel = std::nullopt;
    std::vector<float> chipWidths = {};
    std::vector<float> tileWidths = {};
    float scroll = 0.0F;
    float chipScroll = 0.0F;
    ToolsInput tools = {};
    // Measured width of the Tidy Up button.
    float tidyWidth = 0.0F;
    // Panels and what is in them lie the other way round; the widgets stay where they are.
    bool rtl = false;
  };

  struct View {
    // Bottom to top.
    std::vector<ViewItem> items;
    // Tiles show and take the pointer inside this only, and chips inside `chips`.
    desktop_widgets::WidgetBox strip;
    desktop_widgets::WidgetBox chips;
    float scroll = 0.0F;
    float scrollMax = 0.0F;
    float chipScroll = 0.0F;
    float chipScrollMax = 0.0F;

    [[nodiscard]] bool overChips(float x, float y) const;
  };

  // Where the buttons of a widget lie, on a screen of this size: the one that removes it on its leading corner, the one
  // that sizes it at the bottom right. A round widget has no corners, so they move in to its rim.
  struct CornerRects {
    desktop_widgets::WidgetBox remove;
    desktop_widgets::WidgetBox resize;
  };
  [[nodiscard]] CornerRects cornerRects(
      const desktop_widgets::WidgetBox& widget, float radius, float screenWidth, float screenHeight, bool rtl,
      const EditMetrics& metrics
  );

  [[nodiscard]] View buildView(const ViewInput& input, const EditMetrics& metrics);
  // The topmost item under the point; null on the bare desktop.
  [[nodiscard]] const ViewItem* hitTest(const View& view, float x, float y);

  struct FocusStop {
    Part part = Part::Widget;
    std::string id = {};
    int index = 0;

    bool operator==(const FocusStop&) const = default;
  };

  // The widgets in `widgetOrder`, then this screen's controls: sizes, settings, search, categories, Tidy Up, tiles.
  [[nodiscard]] std::vector<FocusStop> focusOrder(const View& view, std::span<const std::string> widgetOrder);
  [[nodiscard]] FocusStop
  nextStop(std::span<const FocusStop> order, const std::optional<FocusStop>& from, bool backwards);
  // From `scroll`, the scroll of a row `room` wide that shows the whole of its item `index`.
  [[nodiscard]] float
  scrollToShow(float scroll, float room, std::span<const float> widths, float gap, int index);

} // namespace desktop_edit
