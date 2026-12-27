#include "config/schema/config_sections.h"

#include "config/feature_settings.h"
#include "config/schema/config_schema.h"
#include "config/schema/engine.h"

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>
#include <utility>

namespace andromeda::config::schema {
  namespace {

    const std::vector<SectionSpec>& sectionTable() {
      static const std::vector<SectionSpec> table = [] {
        std::vector<SectionSpec> t;

        t.push_back(makeSection("storage", &Config::storage, storageSchema()));
        t.push_back(makeSection("shell", &Config::shell, shellSchema()));
        t.push_back(makeSection("accessibility", &Config::accessibility, accessibilitySchema()));

        // [wallpaper] also carries app-managed state (the selected wallpapers), which
        // ConfigService reads separately — those keys are not settings.
        SectionSpec wallpaper = makeSection("wallpaper", &Config::wallpaper, wallpaperSchema());
        wallpaper.allowUnknownPaths = {
            "wallpaper.default", "wallpaper.last", "wallpaper.monitors", "wallpaper.favorite"
        };
        t.push_back(std::move(wallpaper));

        t.push_back(makeSection("theme", &Config::theme, themeSchema()));
        t.push_back(makeSection("lockscreen", &Config::lockscreen, lockscreenSchema()));
        t.push_back(makeSection("osd", &Config::osd, osdSchema()));
        t.push_back(makeSection("system", &Config::system, systemSchema()));
        t.push_back(makeSection("weather", &Config::weather, weatherSchema()));
        t.push_back(makeSection("calendar", &Config::calendar, calendarSchema()));
        t.push_back(makeSection("notes", &Config::notes, notesSchema()));
        t.push_back(makeSection("audio", &Config::audio, audioSchema()));
        t.push_back(makeSection("brightness", &Config::brightness, brightnessSchema()));
        t.push_back(makeSection("battery", &Config::battery, batterySchema()));
        t.push_back(makeSection("bluetooth", &Config::bluetooth, bluetoothSchema()));
        t.push_back(makeSection("nightlight", &Config::nightlight, nightlightSchema()));
        t.push_back(makeSection("location", &Config::location, locationSchema()));
        t.push_back(makeSection("desktop_icons", &Config::desktopIcons, desktopIconsSchema()));
        t.push_back(makeSection("hot_corners", &Config::hotCorners, hotCornersSchema()));
        t.push_back(makeSection("on_screen_keyboard", &Config::onScreenKeyboard, onScreenKeyboardSchema()));
        t.push_back(makeSection("control_center", &Config::controlCenter, controlCenterSchema()));
        t.push_back(makeSection("plugins", &Config::plugins, pluginsSchema()));
        t.push_back(makeSection("hooks", &Config::hooks, hooksSchema()));

        // A root feature's row stands after the section it names, or leads the list when it names none: rows are loaded,
        // warned about and exported in order.
        std::ptrdiff_t leading = 0;
        for (const FeatureSettings* feature : featureSettings()) {
          if (!feature->rootRow) {
            continue;
          }
          if (feature->after.empty()) {
            t.insert(t.begin() + leading++, *feature->rootRow);
            continue;
          }
          const auto previous = std::ranges::find(t, feature->after, &SectionSpec::name);
          if (previous == t.end()) {
            throw std::logic_error(
                std::format("no section {} for [{}] to follow", feature->after, feature->rootRow->name)
            );
          }
          t.insert(std::next(previous), *feature->rootRow);
        }

        return t;
      }();
      return table;
    }

  } // namespace

  std::span<const SectionSpec> sections() { return sectionTable(); }

  std::span<const SectionSpec> leadingSections() {
    static const auto count = std::ranges::count_if(featureSettings(), [](const FeatureSettings* feature) {
      return feature->rootRow && feature->after.empty();
    });
    return sections().first(static_cast<std::size_t>(count));
  }

  const SectionSpec* findSection(std::string_view name) {
    const std::vector<SectionSpec>& table = sectionTable();
    const auto it = std::ranges::find(table, name, &SectionSpec::name);
    return it == table.end() ? nullptr : &*it;
  }

  std::span<const std::string_view> customRootKeys() {
    static constexpr std::array<std::string_view, 9> kKeys = {
        "widget",
        "desktop_widgets",
        "lockscreen_widgets",
        "plugin_settings",
        "include",
        "config_version",
        // Retired [config] (template palette custom_colors), [backdrop] and [keybinds] sections: read and dropped so
        // old configs load without a warning.
        "config",
        "backdrop",
        "keybinds",
    };
    return kKeys;
  }

  bool isKnownRootKey(std::string_view name) {
    return findSection(name) != nullptr || std::ranges::find(customRootKeys(), name) != customRootKeys().end();
  }

} // namespace andromeda::config::schema
