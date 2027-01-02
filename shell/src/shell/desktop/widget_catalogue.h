#pragma once

#include "config/widget_setting_value.h"
#include "shell/desktop/widget_layout.h"
#include "widgets/placed_widgets.h"
#include "widgets/widget_grid.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace desktop_edit {

  enum class Category : std::uint8_t { Time, Weather, Music, Photos, Devices, Notes };

  // Whether the lock screen offers it. Private: it can show what is the user's own to read. No: a press on it changes
  // something, or the lock has no source for it.
  enum class OnLock : std::uint8_t { Yes, Private, No };

  // The same widget with settings that change what it is, offered on its own beside the plain one.
  struct CatalogueVariant {
    std::string_view nameKey;
    std::unordered_map<std::string, WidgetSettingValue> settings;
  };

  struct CatalogueEntry {
    std::string_view type;
    std::string_view nameKey;
    Category category = Category::Time;
    OnLock lock = OnLock::No;
    std::vector<desktop_widgets::WidgetSize> sizes;
    desktop_widgets::WidgetSize defaultSize = desktop_widgets::WidgetSize::Small;
    std::vector<std::string_view> searchWordKeys;
    std::unordered_map<std::string, WidgetSettingValue> previewSettings;
    // What a widget added from the gallery starts with, where that is not its type's own default.
    std::unordered_map<std::string, WidgetSettingValue> newSettings = {};
    // Its "text" setting in both, read in the user's language by Offer: the catalogue is made before the language is.
    std::string_view textKey = {};
    bool ownFootprint = false;
    // Shows nothing of its own before it is set up: its settings open as it is added.
    bool setup = false;
    // A widget without a card whose preview says what it is: one that needs sound or a picture shows neither here.
    bool still = false;
    // Offered in the widget's category and in a search, after its sizes.
    std::vector<CatalogueVariant> variants = {};
    // Its tile where no preview is drawn; empty where one is.
    std::string_view symbol = {};
  };

  using Availability = std::function<bool(const CatalogueEntry&)>;

  [[nodiscard]] std::string_view categoryNameKey(Category category) noexcept;
  [[nodiscard]] const std::vector<CatalogueEntry>& catalogue();
  // Null for a type without an entry: a plugin's, or one that is no longer offered.
  [[nodiscard]] const CatalogueEntry* entryOf(std::string_view type);
  // As the user reads it, also for a type without an entry.
  [[nodiscard]] std::string widgetName(std::string_view type);
  // The setting with which the user lets a private widget show what it knows on a locked screen; off without it.
  inline constexpr std::string_view kShowLocked = "show_locked";
  // Whether a lock screen shows only the name of a widget with these settings.
  [[nodiscard]] bool
  hiddenOnLock(std::string_view type, const std::unordered_map<std::string, WidgetSettingValue>& settings);
  // Whether what is in front in the wallpaper stands in front of `widget` too: a clock, a text, a sticker or a photo with
  // its depth on.
  [[nodiscard]] bool standsBehind(const GridWidgetState& widget);
  // The design that fills the saved box of `widget` best, of those its type has.
  [[nodiscard]] desktop_widgets::WidgetSize shapeOf(const GridWidgetState& widget);
  // A larger box shows larger content: the scale at which the design of its shape fills the saved box of `widget`, and
  // `uiScale` for one that has a size of its own.
  [[nodiscard]] float contentScaleOf(const GridWidgetState& widget, float uiScale);
  // A card takes any size in the shape of one of its designs (WidgetLayout::setFitShape).
  [[nodiscard]] desktop_widgets::WidgetExtent
  fitShape(const GridWidgetState& widget, const desktop_widgets::WidgetExtent& room);
  // Folds case and removes combining diacritics for matching translated names and words.
  [[nodiscard]] std::string foldQuery(std::string_view text);
  [[nodiscard]] std::vector<const CatalogueEntry*> search(std::string_view text, const Availability& available = {});
  [[nodiscard]] std::vector<const CatalogueEntry*>
  filterByCategory(Category category, const Availability& available = {});

} // namespace desktop_edit
