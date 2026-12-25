#pragma once

#include "shell/desktop/edit/widget_catalogue.h"
#include "shell/desktop/widget_grid.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
    float button = 0.0F;
    float buttonWide = 0.0F;
    float segment = 0.0F;
    float edge = 0.0F;
    float gallerySide = 0.0F;
    float galleryWidth = 0.0F;
    float galleryHeight = 0.0F;
    float galleryPadding = 0.0F;
    float searchWidth = 0.0F;
    float chipsLeft = 0.0F;
    float chipGap = 0.0F;
    float previewTop = 0.0F;
    float previewHeight = 0.0F;
    float previewGap = 0.0F;
    float captionTop = 0.0F;
    float captionHeight = 0.0F;

    // The tokens at a ui scale.
    [[nodiscard]] static EditMetrics at(float scale);
  };

  enum class Part : std::uint8_t { Widget, Close, Gallery, Search, Chip, Tile, Bar, Undo, Tidy, Done, Popover, Size };

  struct ViewItem {
    Part part = Part::Widget;
    desktop_widgets::WidgetBox rect;
    // The widget of Widget, Close, Popover and Size.
    std::string id = {};
    // The chip, tile or size.
    int index = 0;
  };

  struct ViewWidget {
    std::string id;
    desktop_widgets::WidgetBox box;
    float radius = 0.0F;
  };

  struct PopoverInput {
    std::string id;
    std::vector<desktop_widgets::WidgetSize> sizes;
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
    std::vector<float> chipWidths = {};
    std::vector<float> tileWidths = {};
    float scroll = 0.0F;
  };

  struct View {
    // Bottom to top.
    std::vector<ViewItem> items;
    // Tiles show and take the pointer inside this only.
    desktop_widgets::WidgetBox strip;
    float scroll = 0.0F;
    float scrollMax = 0.0F;
  };

  [[nodiscard]] View buildView(const ViewInput& input, const EditMetrics& metrics);
  // The topmost item under the point; null on the bare desktop.
  [[nodiscard]] const ViewItem* hitTest(const View& view, float x, float y);

  struct FocusStop {
    Part part = Part::Widget;
    std::string id = {};
    int index = 0;

    bool operator==(const FocusStop&) const = default;
  };

  // The widgets in `widgetOrder`, then this screen's controls: sizes, bar, search, categories, tiles.
  [[nodiscard]] std::vector<FocusStop> focusOrder(const View& view, std::span<const std::string> widgetOrder);
  [[nodiscard]] FocusStop
  nextStop(std::span<const FocusStop> order, const std::optional<FocusStop>& from, bool backwards);
  // The scroll that shows the whole tile.
  [[nodiscard]] float scrollToTile(const View& view, std::span<const float> tileWidths, float gap, int index);

  enum class GalleryFilter : std::uint8_t { ForYou, Time, Weather, Music, Photos, Devices, Notes, Plugins };

  struct PluginKind {
    std::string type;
    std::string name;
  };

  struct Offer {
    std::string type;
    std::string name;
    // Null for a plugin's widget.
    const CatalogueEntry* entry = nullptr;
  };

  [[nodiscard]] std::string_view filterNameKey(GalleryFilter filter) noexcept;
  // What the gallery shows: the catalogue's widgets and the plugins', narrowed by category and search text.
  [[nodiscard]] std::vector<Offer> galleryOffers(
      GalleryFilter filter, std::string_view query, const Availability& available, std::span<const PluginKind> plugins
  );
  // The categories that offer something.
  [[nodiscard]] std::vector<GalleryFilter>
  galleryFilters(const Availability& available, std::span<const PluginKind> plugins);

} // namespace desktop_edit
