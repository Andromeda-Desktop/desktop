#include "shell/editor/widget_style.h"

#include "core/files/directory_scanner.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "notes/store.h"
#include "shell/desktop/cards/world_clock_model.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_looks.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "tokens/desktop_clock.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

namespace desktop_edit {
  namespace {

    using settings::WidgetControlKind;
    using settings::WidgetSettingSelectOption;
    using settings::WidgetSettingSpec;

    // Lighter digits are hard to see on a wallpaper.
    constexpr int kThinnestWeight = 100;

    WidgetSettingSpec
    makeSpec(std::string_view key, std::string_view labelKey, WidgetControlKind control, WidgetSettingValue shown) {
      WidgetSettingSpec spec;
      spec.schema.key = key;
      spec.schema.type = settings::schemaTypeForControl(control);
      spec.schema.defaultValue = std::move(shown);
      spec.control = control;
      spec.labelKey = labelKey;
      return spec;
    }

    WidgetSettingSpec rangeSpec(
        std::string_view key, std::string_view labelKey, WidgetControlKind control, WidgetSettingValue shown,
        double least, double most, double step
    ) {
      WidgetSettingSpec spec = makeSpec(key, labelKey, control, std::move(shown));
      spec.schema.minValue = least;
      spec.schema.maxValue = most;
      spec.schema.step = step;
      return spec;
    }

    std::vector<WidgetSettingSpec> clockSpecs(const WidgetSettings& saved) {
      const desktop_clock::Settings clock = desktop_clock::settingsFrom(saved);
      const desktop_clock::Face& face = desktop_clock::faceById(clock.face);
      std::vector<WidgetSettingSpec> specs;

      specs.push_back(rangeSpec(
          "size", "desktop-widgets.style.size", WidgetControlKind::Double, static_cast<double>(clock.size),
          Tokens::componentDesktopClockSizeMin, Tokens::componentDesktopClockSizeMax, 4.0
      ));

      WidgetSettingSpec faces =
          makeSpec("face", "desktop-widgets.style.face", WidgetControlKind::Select, std::string(face.id));
      for (const desktop_clock::Face& each : desktop_clock::faces()) {
        faces.options.push_back({std::string(each.id), "desktop-widgets.style.faces." + std::string(each.id)});
      }
      specs.push_back(std::move(faces));

      // A clock without a weight or width of its own shows its face's.
      if (face.weightMax > face.weightMin) {
        specs.push_back(rangeSpec(
            "weight", "desktop-widgets.style.weight", WidgetControlKind::Int, std::int64_t{face.weight},
            std::max(face.weightMin, kThinnestWeight), face.weightMax, 10.0
        ));
      }
      if (face.widthMax > face.widthMin) {
        specs.push_back(rangeSpec(
            "width", "desktop-widgets.style.width", WidgetControlKind::Int, std::int64_t{face.width}, face.widthMin,
            face.widthMax, 1.0
        ));
      }

      WidgetSettingSpec material =
          makeSpec("material", "desktop-widgets.style.material", WidgetControlKind::Select, std::string("glass"));
      material.segmented = true;
      material.options = {
          {"glass", "desktop-widgets.style.materials.glass"},
          {"solid", "desktop-widgets.style.materials.solid"},
          {"tint", "desktop-widgets.style.materials.tint"},
      };
      specs.push_back(std::move(material));
      if (clock.material == desktop_clock::Material::Glass) {
        specs.push_back(rangeSpec(
            "frost", "desktop-widgets.style.frost", WidgetControlKind::Int, std::int64_t{clock.frost}, 0.0, 100.0, 5.0
        ));
      }

      specs.push_back(makeSpec("behind", "desktop-widgets.style.depth", WidgetControlKind::Bool, true));
      specs.push_back(makeSpec("stacked", "desktop-widgets.style.stacked", WidgetControlKind::Bool, false));
      specs.push_back(makeSpec("date", "desktop-widgets.style.date", WidgetControlKind::Bool, true));
      return specs;
    }

    std::vector<WidgetSettingSpec> photoSpecs(const WidgetSettings& saved, std::vector<WidgetSettingSpec> all) {
      const auto show = saved.find("show");
      const auto* value = show != saved.end() ? std::get_if<std::string>(&show->second) : nullptr;
      // An album and a photo a day come from a folder.
      const bool folder = value != nullptr && *value != "one";
      std::erase_if(all, [](const WidgetSettingSpec& spec) { return spec.schema.key == "crop"; });
      for (WidgetSettingSpec& spec : all) {
        if (spec.schema.key == "path") {
          spec.control = folder ? WidgetControlKind::Folder : WidgetControlKind::File;
          spec.labelKey = folder ? "desktop-widgets.style.photo-folder" : "desktop-widgets.style.photo-file";
          spec.extensions = DirectoryScanner::imageExtensionFilter(true);
        }
      }
      return all;
    }

    std::vector<WidgetSettingSpec> quickSpecs(const Config& config) {
      WidgetSettingSpec action =
          makeSpec("action", "desktop-widgets.editor.settings.action", WidgetControlKind::Select, std::string("wifi"));
      action.literalLabels = true;
      for (const ShortcutRegistry::CatalogEntry& entry : ShortcutRegistry::catalog()) {
        if (ShortcutRegistry::isAvailable(entry.type, config)) {
          action.options.push_back({entry.type, entry.literalLabel ? entry.labelKey : i18n::tr(entry.labelKey)});
        }
      }
      return {std::move(action)};
    }

    // Read from the time zone database, so only as the panel opens.
    std::vector<WidgetSettingSpec> zoneSpecs(std::vector<WidgetSettingSpec> specs) {
      for (WidgetSettingSpec& spec : specs) {
        spec.control = WidgetControlKind::Select;
        spec.literalLabels = true;
        spec.options.push_back({"", i18n::tr("desktop-widgets.cards.world.here")});
        for (const desktop_cards::ZoneChoice& choice : desktop_cards::zoneChoices()) {
          spec.options.push_back({choice.zone, choice.label});
        }
      }
      return specs;
    }

    std::vector<WidgetSettingSpec> only(std::vector<WidgetSettingSpec> specs, std::string_view key) {
      std::erase_if(specs, [key](const WidgetSettingSpec& spec) { return spec.schema.key != key; });
      return specs;
    }

  } // namespace

  std::vector<WidgetSettingSpec>
  styleSpecs(std::string_view type, const WidgetSettings& settings, const Config& config) {
    if (type == "clock" && desktop_clock::drawsClock(settings)) {
      return clockSpecs(settings);
    }
    constexpr std::array<std::string_view, 7> kNothingToSet{"weather", "calendar", "battery", "system",
                                                            "month",   "phone",    "recent_files"};
    if (std::ranges::contains(kNothingToSet, type)) {
      return {};
    }
    if (type == "quick") {
      return quickSpecs(config);
    }
    std::vector<WidgetSettingSpec> specs = desktop_settings::desktopWidgetSettingSpecs(type);
    if (type == "photo") {
      return photoSpecs(settings, std::move(specs));
    }
    if (type == "notes") {
      for (WidgetSettingSpec& spec : specs) {
        if (spec.schema.key == "path") {
          spec.control = WidgetControlKind::File;
          spec.labelKey = "desktop-widgets.style.note-file";
          spec.extensions = {".md"};
          // Browsing starts in the Notes folder; the slash says that it is no note itself.
          spec.schema.defaultValue = desk::notes::defaultNotesFolder().string() + "/";
        }
      }
      return specs;
    }
    if (type == "todo") {
      // The name it has while none is set.
      specs.front().schema.defaultValue = i18n::tr("desktop-widgets.gallery.names.todo");
      return specs;
    }
    if (type == "focus" || type == "countdown" || type == "nepali_calendar") {
      return specs;
    }
    if (type == "world_clock") {
      return zoneSpecs(std::move(specs));
    }
    if (type == "media_player") {
      return only(std::move(specs), "hide_when_no_media");
    }
    if (desktop_widgets::drawsCard(type, settings)
        && std::ranges::any_of(specs, [type](const WidgetSettingSpec& spec) {
             return desktop_widgets::isOlderLook(type, spec.schema.key);
           })) {
      // The card has the look of the others: only what it shows and does is left to set.
      std::erase_if(specs, [type](const WidgetSettingSpec& spec) {
        return desktop_widgets::isOlderLook(type, spec.schema.key);
      });
      return specs;
    }
    std::vector<WidgetSettingSpec> background = desktop_settings::commonDesktopWidgetSettingSpecs(type);
    for (WidgetSettingSpec& spec : background) {
      // The rows have no heading over them, and the widget has a colour and an opacity of its own.
      if (spec.schema.key.starts_with("background_")) {
        spec.labelKey = "desktop-widgets.style." + StringUtils::snakeToKebab(spec.schema.key);
      }
    }
    std::ranges::move(background, std::back_inserter(specs));
    return specs;
  }

  std::vector<WidgetSettingSpec> styleSpecs(const GridWidgetState& widget, const Config& config) {
    std::vector<WidgetSettingSpec> specs = styleSpecs(widget.type, widget.settings, config);
    if (widget.type == "world_clock" && shapeOf(widget) == desktop_widgets::WidgetSize::Small) {
      // One dial has one place.
      return only(std::move(specs), "zone");
    }
    return specs;
  }

  std::vector<WidgetSettingSpec> lockStyleSpecs(const GridWidgetState& widget, const Config& config) {
    std::vector<WidgetSettingSpec> specs = styleSpecs(widget, config);
    if (const CatalogueEntry* entry = entryOf(widget.type); entry != nullptr && entry->lock == OnLock::Private) {
      WidgetSettingSpec shown =
          makeSpec(kShowLocked, "desktop-widgets.style.show-locked", WidgetControlKind::Bool, false);
      shown.note = i18n::tr("desktop-widgets.style.show-locked-note");
      specs.insert(specs.begin(), std::move(shown));
    }
    return specs;
  }

  WidgetSettings
  withSetting(std::string_view type, WidgetSettings settings, const std::string& key, WidgetSettingValue value) {
    if ((type == "clock" || type == "words") && key == "face") {
      // The faces differ by weight and width: a new one shows as it was drawn.
      settings.erase("weight");
      settings.erase("width");
    }
    settings.insert_or_assign(key, std::move(value));
    return settings;
  }

} // namespace desktop_edit
