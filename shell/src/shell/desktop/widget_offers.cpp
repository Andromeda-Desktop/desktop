#include "shell/desktop/widget_offers.h"

#include "i18n/i18n.h"

#include <array>
#include <optional>
#include <utility>

namespace desktop_edit {
  namespace {

    using desktop_widgets::WidgetSize;

    constexpr std::array kFilters = {
        GalleryFilter::ForYou, GalleryFilter::Time,    GalleryFilter::Weather, GalleryFilter::Music,
        GalleryFilter::Photos, GalleryFilter::Devices, GalleryFilter::Notes,   GalleryFilter::Plugins,
    };

    std::optional<Category> categoryOf(GalleryFilter filter) {
      switch (filter) {
      case GalleryFilter::ForYou:
      case GalleryFilter::Plugins:
        return std::nullopt;
      case GalleryFilter::Time:
        return Category::Time;
      case GalleryFilter::Weather:
        return Category::Weather;
      case GalleryFilter::Music:
        return Category::Music;
      case GalleryFilter::Photos:
        return Category::Photos;
      case GalleryFilter::Devices:
        return Category::Devices;
      case GalleryFilter::Notes:
        return Category::Notes;
      }
      return std::nullopt;
    }

    std::string_view sizeNameKey(WidgetSize size) {
      switch (size) {
      case WidgetSize::Mini:
        return "desktop-widgets.edit.size-mini";
      case WidgetSize::Small:
        break;
      case WidgetSize::Medium:
        return "desktop-widgets.edit.size-medium";
      case WidgetSize::Large:
        return "desktop-widgets.edit.size-large";
      }
      return "desktop-widgets.edit.size-small";
    }

    void addOffers(std::vector<Offer>& offers, const CatalogueEntry& entry, bool all) {
      const std::string name = i18n::tr(entry.nameKey);
      const auto offer = [&](std::string shown, WidgetSize size, const CatalogueVariant* variant) {
        offers.push_back(
            {.type = std::string(entry.type), .name = std::move(shown), .entry = &entry, .size = size,
             .variant = variant}
        );
      };
      // A clock is as large as its digits, and a symbol shows no size: theirs are no choice here.
      if (!all || entry.ownFootprint || !entry.symbol.empty() || entry.sizes.size() == 1) {
        offer(name, entry.defaultSize, nullptr);
      } else {
        for (const WidgetSize size : entry.sizes) {
          offer(
              i18n::tr("desktop-widgets.edit.sized", "name", name, "size", i18n::tr(sizeNameKey(size))), size, nullptr
          );
        }
      }
      if (all) {
        for (const CatalogueVariant& variant : entry.variants) {
          offer(i18n::tr(variant.nameKey), entry.defaultSize, &variant);
        }
      }
    }

  } // namespace

  std::string_view filterNameKey(GalleryFilter filter) noexcept {
    if (const auto category = categoryOf(filter)) {
      return categoryNameKey(*category);
    }
    return filter == GalleryFilter::Plugins ? "desktop-widgets.edit.plugins" : "desktop-widgets.edit.for-you";
  }

  std::string Offer::key() const {
    const auto at = variant != nullptr ? variant - entry->variants.data() + 1 : 0;
    return type + "#" + std::to_string(static_cast<int>(size)) + "#" + std::to_string(at);
  }

  std::unordered_map<std::string, WidgetSettingValue> Offer::previewSettings() const {
    if (entry == nullptr) {
      return {};
    }
    // An older widget has no sample look of its own: it shows as it would start.
    return offered(entry->still ? entry->newSettings : entry->previewSettings);
  }

  std::unordered_map<std::string, WidgetSettingValue> Offer::newSettings() const {
    return entry != nullptr ? offered(entry->newSettings) : std::unordered_map<std::string, WidgetSettingValue>{};
  }

  std::unordered_map<std::string, WidgetSettingValue>
  Offer::offered(std::unordered_map<std::string, WidgetSettingValue> settings) const {
    if (!entry->textKey.empty()) {
      settings.insert_or_assign("text", i18n::tr(entry->textKey));
    }
    if (variant != nullptr) {
      for (const auto& [setting, value] : variant->settings) {
        settings.insert_or_assign(setting, value);
      }
    }
    return settings;
  }

  std::vector<Offer> galleryOffers(
      GalleryFilter filter, std::string_view query, const Availability& available, std::span<const PluginKind> plugins
  ) {
    std::vector<Offer> offers;
    const std::optional<Category> category = categoryOf(filter);
    if (filter != GalleryFilter::Plugins) {
      const bool all = category.has_value() || !foldQuery(query).empty();
      for (const CatalogueEntry* entry : search(query, available)) {
        if (!category || entry->category == *category) {
          addOffers(offers, *entry, all);
        }
      }
    }
    if (category.has_value()) {
      return offers;
    }
    const std::string folded = foldQuery(query);
    for (const PluginKind& plugin : plugins) {
      if (foldQuery(plugin.name).contains(folded)) {
        offers.push_back({.type = plugin.type, .name = plugin.name});
      }
    }
    return offers;
  }

  std::vector<GalleryFilter> galleryFilters(const Availability& available, std::span<const PluginKind> plugins) {
    std::vector<GalleryFilter> filters;
    for (const GalleryFilter filter : kFilters) {
      if (filter == GalleryFilter::ForYou || !galleryOffers(filter, {}, available, plugins).empty()) {
        filters.push_back(filter);
      }
    }
    return filters;
  }

} // namespace desktop_edit
