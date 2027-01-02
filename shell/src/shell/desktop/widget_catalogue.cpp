#include "shell/desktop/widget_catalogue.h"

#include "i18n/i18n.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_looks.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/widget_layout.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <glib.h>
#include <span>
#include <utility>

namespace desktop_edit {
  namespace {

    using desktop_widgets::WidgetExtent;
    using desktop_widgets::WidgetSize;

    std::vector<CatalogueEntry> makeCatalogue() {
      return {
          {
              .type = "clock",
              .nameKey = "desktop-widgets.gallery.names.clock",
              .category = Category::Time,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.clock"},
              .previewSettings = {{"face", std::string("light")}, {"material", std::string("glass")}},
              // As large as its preview; without a size it would be the smallest there is.
              .newSettings = {{"size", 80.0}},
              .ownFootprint = true,
              .variants =
                  {{"desktop-widgets.gallery.variants.clock-bold", {{"face", std::string("bold")}}},
                   {"desktop-widgets.gallery.variants.clock-serif", {{"face", std::string("serif")}}},
                   {"desktop-widgets.gallery.variants.clock-stacked",
                    {{"face", std::string("bold")}, {"stacked", true}}},
                   {"desktop-widgets.gallery.variants.clock-devanagari", {{"face", std::string("devanagari")}}}},
          },
          {
              .type = "words",
              .nameKey = "desktop-widgets.gallery.names.words",
              .category = Category::Notes,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.words"},
              .previewSettings = {{"face", std::string("brush")}},
              .newSettings = {{"face", std::string("brush")}, {"size", 84.0}},
              .textKey = "editor.text.sample",
              .ownFootprint = true,
          },
          {
              .type = "weather",
              .nameKey = "desktop-widgets.gallery.names.weather",
              .category = Category::Weather,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.weather"},
              .previewSettings = {},
          },
          {
              .type = "media_player",
              .nameKey = "desktop-widgets.gallery.names.music",
              .category = Category::Music,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.music"},
              .previewSettings = {},
          },
          {
              .type = "calendar",
              .nameKey = "desktop-widgets.gallery.names.calendar",
              .category = Category::Time,
              .lock = OnLock::Private,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.calendar"},
              .previewSettings = {},
          },
          {
              .type = "todo",
              .nameKey = "desktop-widgets.gallery.names.todo",
              .category = Category::Notes,
              .lock = OnLock::Private,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.todo"},
              .previewSettings = {},
          },
          {
              .type = "month",
              .nameKey = "desktop-widgets.gallery.names.month",
              .category = Category::Time,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.month"},
              .previewSettings = {},
          },
          {
              .type = "nepali_calendar",
              .nameKey = "desktop-widgets.gallery.names.nepali-calendar",
              .category = Category::Time,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.nepali-calendar"},
              .previewSettings = {},
          },
          {
              .type = "countdown",
              .nameKey = "desktop-widgets.gallery.names.countdown",
              .category = Category::Time,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.countdown"},
              .previewSettings = {},
              .setup = true,
          },
          {
              .type = "world_clock",
              .nameKey = "desktop-widgets.gallery.names.world-clock",
              .category = Category::Time,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.world-clock"},
              .previewSettings = {},
          },
          {
              .type = "system",
              .nameKey = "desktop-widgets.gallery.names.system",
              .category = Category::Devices,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.system"},
              .previewSettings = {},
          },
          {
              .type = "phone",
              .nameKey = "desktop-widgets.gallery.names.phone",
              .category = Category::Devices,
              .lock = OnLock::Private,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.phone"},
              .previewSettings = {},
          },
          {
              .type = "battery",
              .nameKey = "desktop-widgets.gallery.names.battery",
              .category = Category::Devices,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.battery"},
              .previewSettings = {},
          },
          {
              .type = "focus",
              .nameKey = "desktop-widgets.gallery.names.focus",
              .category = Category::Time,
              .sizes = {WidgetSize::Small},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.focus"},
              .previewSettings = {{"minutes", std::int64_t{25}}},
          },
          {
              .type = "photo",
              .nameKey = "desktop-widgets.gallery.names.photo",
              .category = Category::Photos,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Large},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.photo"},
              .previewSettings = {{"shape", std::string("rounded")}},
              .variants =
                  {{"desktop-widgets.gallery.variants.photo-circle", {{"shape", std::string("circle")}}},
                   {"desktop-widgets.gallery.variants.photo-arch", {{"shape", std::string("arch")}}}},
          },
          {
              .type = "quick",
              .nameKey = "desktop-widgets.gallery.names.quick-buttons",
              .category = Category::Devices,
              .sizes = {WidgetSize::Mini},
              .defaultSize = WidgetSize::Mini,
              .searchWordKeys = {"desktop-widgets.gallery.words.quick-buttons"},
              .previewSettings = {},
              .variants =
                  {{"control-center.shortcuts.bluetooth", {{"action", std::string("bluetooth")}}},
                   {"control-center.shortcuts.nightlight", {{"action", std::string("nightlight")}}},
                   {"control-center.shortcuts.dark-mode.dark", {{"action", std::string("dark_mode")}}}},
          },
          {
              .type = "recent_files",
              .nameKey = "desktop-widgets.gallery.names.recent-files",
              .category = Category::Notes,
              .lock = OnLock::Private,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.recent-files"},
              .previewSettings = {},
          },
          {
              .type = "notes",
              .nameKey = "desktop-widgets.gallery.names.notes",
              .category = Category::Notes,
              .lock = OnLock::Private,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.notes"},
              .previewSettings = {},
          },
          {
              .type = "sysmon",
              .nameKey = "desktop-widgets.gallery.names.graph",
              .category = Category::Devices,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.graph"},
              .previewSettings = {{"stat", std::string("cpu_usage")}, {"display", std::string("graph")}},
              .symbol = "chart-line",
          },
          {
              .type = "volume",
              .nameKey = "desktop-widgets.gallery.names.volume",
              .category = Category::Devices,
              .sizes = {WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.volume"},
              .previewSettings = {},
              .variants =
                  {{"desktop-widgets.gallery.variants.microphone", {{"device", std::string("input")}}}},
          },
          {
              .type = "audio_visualizer",
              .nameKey = "desktop-widgets.gallery.names.visualizer",
              .category = Category::Music,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.visualizer"},
              .previewSettings = {},
              // White on the wallpaper itself, as the clock's digits.
              .newSettings =
                  {{"background", false}, {"color_1", std::string("#ffffff")}, {"color_2", std::string("#ffffff")}},
              .still = true,
              .variants = {{"desktop-widgets.gallery.variants.wave", {{"show_wave", true}}}},
          },
          {
              .type = "fancy_audio_visualizer",
              .nameKey = "desktop-widgets.gallery.names.round-visualizer",
              .category = Category::Music,
              .sizes = {WidgetSize::Small, WidgetSize::Large},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.round-visualizer"},
              .previewSettings = {},
              .still = true,
          },
          {
              .type = "label",
              .nameKey = "desktop-widgets.gallery.names.label",
              .category = Category::Notes,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Medium,
              .searchWordKeys = {"desktop-widgets.gallery.words.label"},
              .previewSettings = {},
              .setup = true,
          },
          {
              .type = "button",
              .nameKey = "desktop-widgets.gallery.names.button",
              .category = Category::Devices,
              .sizes = {WidgetSize::Mini, WidgetSize::Small, WidgetSize::Medium},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.button"},
              .previewSettings = {{"glyph", std::string("heart")}},
              .newSettings = {{"glyph", std::string("heart")}},
              .setup = true,
          },
          {
              .type = "sticker",
              .nameKey = "desktop-widgets.gallery.names.sticker",
              .category = Category::Photos,
              .lock = OnLock::Yes,
              .sizes = {WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large},
              .defaultSize = WidgetSize::Small,
              .searchWordKeys = {"desktop-widgets.gallery.words.sticker"},
              .previewSettings = {},
              // A cut-out picture lies on the wallpaper itself.
              .newSettings = {{"background", false}, {"behind", true}},
              .setup = true,
              .symbol = "sticker",
          },
      };
    }

    std::string entrySearchText(const CatalogueEntry& entry) {
      std::string text = i18n::tr(entry.nameKey);
      text.push_back(' ');
      text += i18n::tr(categoryNameKey(entry.category));
      for (const std::string_view key : entry.searchWordKeys) {
        text.push_back(' ');
        text += i18n::tr(key);
      }
      return foldQuery(text);
    }

    bool matchesAll(std::string_view haystack, const std::vector<std::string>& tokens) {
      return std::ranges::all_of(tokens, [&](const std::string& token) { return haystack.contains(token); });
    }

  } // namespace

  std::string_view categoryNameKey(Category category) noexcept {
    switch (category) {
    case Category::Time:
      return "desktop-widgets.gallery.categories.time";
    case Category::Weather:
      return "desktop-widgets.gallery.categories.weather";
    case Category::Music:
      return "desktop-widgets.gallery.categories.music";
    case Category::Photos:
      return "desktop-widgets.gallery.categories.photos";
    case Category::Devices:
      return "desktop-widgets.gallery.categories.devices";
    case Category::Notes:
      return "desktop-widgets.gallery.categories.notes";
    }
    return "desktop-widgets.gallery.categories.time";
  }

  const std::vector<CatalogueEntry>& catalogue() {
    static const std::vector<CatalogueEntry> kEntries = makeCatalogue();
    return kEntries;
  }

  const CatalogueEntry* entryOf(std::string_view type) {
    const auto& all = catalogue();
    const auto it = std::ranges::find(all, type, &CatalogueEntry::type);
    return it == all.end() ? nullptr : &*it;
  }

  std::string widgetName(std::string_view type) {
    const CatalogueEntry* entry = entryOf(type);
    return entry != nullptr ? i18n::tr(entry->nameKey) : desktop_settings::desktopWidgetTypeLabel(type);
  }

  bool hiddenOnLock(std::string_view type, const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    const CatalogueEntry* entry = entryOf(type);
    if (entry == nullptr || entry->lock != OnLock::Private) {
      return false;
    }
    const auto it = settings.find(std::string(kShowLocked));
    const bool* shown = it != settings.end() ? std::get_if<bool>(&it->second) : nullptr;
    return shown == nullptr || !*shown;
  }

  bool standsBehind(const GridWidgetState& widget) {
    if (desktop_clock::drawn(widget.type, widget.settings)) {
      return desktop_clock::settingsFrom(widget.type, widget.settings).behind;
    }
    if (widget.type != "sticker" && widget.type != "photo") {
      return false;
    }
    const auto it = widget.settings.find("behind");
    const bool* behind = it != widget.settings.end() ? std::get_if<bool>(&it->second) : nullptr;
    return behind != nullptr && *behind;
  }

  namespace {
    WidgetSize shapeFor(const CatalogueEntry* entry, const WidgetExtent& room) {
      static constexpr std::array kAll{WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large};
      return desktop_widgets::nearestSize(
          entry != nullptr ? std::span<const WidgetSize>(entry->sizes) : std::span<const WidgetSize>(kAll), room
      );
    }
  } // namespace

  WidgetSize shapeOf(const GridWidgetState& widget) {
    const auto* spot = std::get_if<FreeSpot>(&widget.spot);
    return shapeFor(entryOf(widget.type), spot != nullptr ? WidgetExtent{spot->width, spot->height} : WidgetExtent{});
  }

  float contentScaleOf(const GridWidgetState& widget, float uiScale) {
    const auto* spot = std::get_if<FreeSpot>(&widget.spot);
    if (spot == nullptr || !(spot->width > 0.0F)) {
      return uiScale;
    }
    const WidgetExtent named = desktop_widgets::extentOf(shapeOf(widget));
    return uiScale * std::min(spot->width / named.width, spot->height / named.height);
  }

  WidgetExtent fitShape(const GridWidgetState& widget, const WidgetExtent& room) {
    const CatalogueEntry* entry = entryOf(widget.type);
    // What draws no card fills any box.
    if (entry == nullptr || entry->ownFootprint || entry->still || !entry->symbol.empty()
        || !desktop_widgets::drawsCard(widget.type, widget.settings)) {
      return room;
    }
    const WidgetExtent design = desktop_widgets::extentOf(shapeFor(entry, room));
    const float scale = std::min(room.width / design.width, room.height / design.height);
    return {design.width * scale, design.height * scale};
  }

  std::string foldQuery(std::string_view text) {
    const std::string folded = StringUtils::foldForSearch(text);
    if (!g_utf8_validate(folded.data(), static_cast<gssize>(folded.size()), nullptr)) {
      return folded;
    }
    gchar* decomposed = g_utf8_normalize(folded.data(), static_cast<gssize>(folded.size()), G_NORMALIZE_NFD);
    if (decomposed == nullptr) {
      return folded;
    }
    std::string out;
    out.reserve(folded.size());
    for (const char* p = decomposed; *p != '\0'; p = g_utf8_next_char(p)) {
      const gunichar ch = g_utf8_get_char(p);
      if (g_unichar_type(ch) == G_UNICODE_NON_SPACING_MARK) {
        continue;
      }
      gchar buf[6];
      const gint len = g_unichar_to_utf8(ch, buf);
      out.append(buf, static_cast<std::size_t>(len));
    }
    g_free(decomposed);
    return out;
  }

  std::vector<const CatalogueEntry*> search(std::string_view text, const Availability& available) {
    const std::string folded = foldQuery(text);
    const std::vector<std::string> tokens = StringUtils::splitWhitespace(folded);
    std::vector<const CatalogueEntry*> out;
    for (const CatalogueEntry& entry : catalogue()) {
      if (available && !available(entry)) {
        continue;
      }
      if (tokens.empty() || matchesAll(entrySearchText(entry), tokens)) {
        out.push_back(&entry);
      }
    }
    return out;
  }

  std::vector<const CatalogueEntry*> filterByCategory(Category category, const Availability& available) {
    std::vector<const CatalogueEntry*> out;
    for (const CatalogueEntry& entry : catalogue()) {
      if (entry.category != category) {
        continue;
      }
      if (available && !available(entry)) {
        continue;
      }
      out.push_back(&entry);
    }
    return out;
  }

} // namespace desktop_edit
