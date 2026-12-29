#pragma once

#include "shell/desktop_layer/edit/widget_catalogue.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
    float styleWidth = 0.0F;

    // The tokens at a ui scale.
    [[nodiscard]] static EditMetrics at(float scale);
  };

  enum class GalleryState : std::uint8_t { Open, Folded, Away };

  [[nodiscard]] constexpr GalleryState galleryState(bool dragging, bool folded) noexcept {
    if (dragging) {
      return GalleryState::Away;
    }
    return folded ? GalleryState::Folded : GalleryState::Open;
  }

  enum class Part : std::uint8_t {
    Widget,
    Close,
    Gallery,
    Search,
    Chip,
    HideGallery,
    Tile,
    ShowGallery,
    Bar,
    Undo,
    Tidy,
    Done,
    Popover,
    Size,
    Style,
    Panel,
  };

  struct ViewItem {
    Part part = Part::Widget;
    desktop_widgets::WidgetBox rect;
    // The widget of Widget, Close, Popover, Size, Style and Panel.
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
    GalleryState gallery = GalleryState::Open;
    // Measured width of the folded "Widgets" pill (icon + gap + label + padding).
    float pillWidth = 0.0F;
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

  [[nodiscard]] View buildView(const ViewInput& input, const EditMetrics& metrics);
  // The topmost item under the point; null on the bare desktop.
  [[nodiscard]] const ViewItem* hitTest(const View& view, float x, float y);

  struct FocusStop {
    Part part = Part::Widget;
    std::string id = {};
    int index = 0;

    bool operator==(const FocusStop&) const = default;
  };

  // The widgets in `widgetOrder`, then this screen's controls: sizes, settings, bar, search, categories, tiles.
  [[nodiscard]] std::vector<FocusStop> focusOrder(const View& view, std::span<const std::string> widgetOrder);
  [[nodiscard]] FocusStop
  nextStop(std::span<const FocusStop> order, const std::optional<FocusStop>& from, bool backwards);
  // From `scroll`, the scroll of a row `room` wide that shows the whole of its item `index`.
  [[nodiscard]] float
  scrollToShow(float scroll, float room, std::span<const float> widths, float gap, int index);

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
    desktop_widgets::WidgetSize size = desktop_widgets::WidgetSize::Small;
    // Of the entry's variants, or none.
    const CatalogueVariant* variant = nullptr;

    // One per offer: its preview goes by it.
    [[nodiscard]] std::string key() const;
    // What the preview shows, and what the widget starts with.
    [[nodiscard]] std::unordered_map<std::string, WidgetSettingValue> previewSettings() const;
    [[nodiscard]] std::unordered_map<std::string, WidgetSettingValue> newSettings() const;
  };

  [[nodiscard]] std::string_view filterNameKey(GalleryFilter filter) noexcept;
  // What the gallery shows: the catalogue's widgets and the plugins', narrowed by category and search text. "For you"
  // has each widget once; a category and a search have its other sizes and its variants too.
  [[nodiscard]] std::vector<Offer> galleryOffers(
      GalleryFilter filter, std::string_view query, const Availability& available, std::span<const PluginKind> plugins
  );
  // The categories that offer something.
  [[nodiscard]] std::vector<GalleryFilter>
  galleryFilters(const Availability& available, std::span<const PluginKind> plugins);

} // namespace desktop_edit
