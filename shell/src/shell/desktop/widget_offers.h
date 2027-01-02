#pragma once

#include "shell/desktop/widget_catalogue.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// What the gallery of widgets lists, in both editors.
namespace desktop_edit {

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

  private:
    // `settings` of the entry with its text and the variant's settings.
    [[nodiscard]] std::unordered_map<std::string, WidgetSettingValue>
    offered(std::unordered_map<std::string, WidgetSettingValue> settings) const;
  };

  [[nodiscard]] std::string_view filterNameKey(GalleryFilter filter) noexcept;
  // The catalogue's widgets and the plugins', narrowed by category and search text. "For you" has each widget once; a
  // category and a search have its other sizes and its variants too.
  [[nodiscard]] std::vector<Offer> galleryOffers(
      GalleryFilter filter, std::string_view query, const Availability& available, std::span<const PluginKind> plugins
  );
  // The categories that offer something.
  [[nodiscard]] std::vector<GalleryFilter>
  galleryFilters(const Availability& available, std::span<const PluginKind> plugins);

} // namespace desktop_edit
