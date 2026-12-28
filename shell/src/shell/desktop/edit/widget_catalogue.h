#pragma once

#include "config/widget_setting_value.h"
#include "shell/desktop/widget_grid.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace desktop_edit {

  enum class Category : std::uint8_t { Time, Weather, Music, Photos, Devices, Notes };

  struct CatalogueEntry {
    std::string_view type;
    std::string_view nameKey;
    Category category = Category::Time;
    std::vector<desktop_widgets::WidgetSize> sizes;
    desktop_widgets::WidgetSize defaultSize = desktop_widgets::WidgetSize::Small;
    std::vector<std::string_view> searchWordKeys;
    std::unordered_map<std::string, WidgetSettingValue> previewSettings;
    // What a widget added from the gallery starts with, where that is not its type's own default.
    std::unordered_map<std::string, WidgetSettingValue> newSettings = {};
    bool ownFootprint = false;
    // Shows nothing of its own before it is set up: its settings open as it is added.
    bool setup = false;
    // A widget without a card whose preview says what it is: one that needs sound or a picture shows neither here.
    bool still = false;
    // Its tile where no preview is drawn.
    std::string_view symbol = "apps";
  };

  using Availability = std::function<bool(const CatalogueEntry&)>;

  [[nodiscard]] std::string_view categoryNameKey(Category category) noexcept;
  [[nodiscard]] const std::vector<CatalogueEntry>& catalogue();
  // Folds case and removes combining diacritics for matching translated names and words.
  [[nodiscard]] std::string foldQuery(std::string_view text);
  [[nodiscard]] std::vector<const CatalogueEntry*> search(std::string_view text, const Availability& available = {});
  [[nodiscard]] std::vector<const CatalogueEntry*>
  filterByCategory(Category category, const Availability& available = {});

} // namespace desktop_edit
