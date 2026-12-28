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

        t.push_back(makeSection("shell", &Config::shell, shellSchema()));

        // [wallpaper] also carries app-managed state (the selected wallpapers), which
        // ConfigService reads separately — those keys are not settings.
        SectionSpec wallpaper = makeSection("wallpaper", &Config::wallpaper, wallpaperSchema());
        wallpaper.allowUnknownPaths = {
            "wallpaper.default", "wallpaper.last", "wallpaper.monitors", "wallpaper.favorite"
        };
        t.push_back(std::move(wallpaper));

        // A root feature's row stands after the section it names, or leads the list when it names none: rows are loaded,
        // warned about and exported in order.
        std::ptrdiff_t leading = 0;
        std::vector<const FeatureSettings*> waiting;
        for (const FeatureSettings* feature : featureSettings()) {
          if (!feature->rootRow) {
            continue;
          }
          if (feature->after.empty()) {
            t.insert(t.begin() + leading++, *feature->rootRow);
          } else {
            waiting.push_back(feature);
          }
        }
        // A row may follow the row of a feature listed later, so each pass places those whose row is there.
        while (!waiting.empty()) {
          std::vector<const FeatureSettings*> blocked;
          for (const FeatureSettings* feature : waiting) {
            const auto previous = std::ranges::find(t, feature->after, &SectionSpec::name);
            if (previous == t.end()) {
              blocked.push_back(feature);
              continue;
            }
            t.insert(std::next(previous), *feature->rootRow);
          }
          if (blocked.size() == waiting.size()) {
            throw std::logic_error(
                std::format("no section {} for [{}] to follow", blocked.front()->after, blocked.front()->rootRow->name)
            );
          }
          waiting = std::move(blocked);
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
    static constexpr std::array<std::string_view, 5> kKeys = {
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
