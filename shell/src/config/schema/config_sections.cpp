#include "config/schema/config_sections.h"

#include "config/feature_settings.h"
#include "config/schema/config_schema.h"
#include "config/schema/engine.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace andromeda::config::schema {
  namespace {

    const std::vector<SectionSpec>& sectionTable() {
      static const std::vector<SectionSpec> table = [] {
        std::vector<SectionSpec> t;

        t.push_back(makeSection("shell", &Config::shell, shellSchema()));

        // Rows are loaded, warned about and exported in order.
        std::ptrdiff_t before = 0;
        for (const FeatureSettings* feature : featureSettings()) {
          if (!feature->rootRow) {
            continue;
          }
          if (feature->rootPlace == RootPlace::BeforeStore) {
            t.insert(t.begin() + before++, *feature->rootRow);
          } else {
            t.push_back(*feature->rootRow);
          }
        }

        return t;
      }();
      return table;
    }

  } // namespace

  std::span<const SectionSpec> sections() { return sectionTable(); }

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
