#include "system/default_app_candidates.h"

#include "app_catalog/desktop_entry.h"
#include "util/string_utils.h"

#include <algorithm>

namespace default_apps {

  std::vector<const DesktopEntry*> candidatesForCategory(std::span<const DesktopEntry> entries, Category category) {
    const auto specs = categories();
    const auto it = std::ranges::find(specs, category, &CategorySpec::category);
    if (it == specs.end()) {
      return {};
    }
    std::vector<const DesktopEntry*> byMime;
    std::vector<const DesktopEntry*> byCategory;
    for (const DesktopEntry& entry : entries) {
      if (entry.exec.empty() && (category != Category::FileManager || !entry.dbusActivatable)) {
        continue;
      }
      if (!entry.mimeTypes.empty()) {
        if (std::ranges::contains(StringUtils::split(entry.mimeTypes, ';'), it->mimeType)) {
          byMime.push_back(&entry);
        }
      } else if (entry.categories.find(std::string(it->mainCategory)) != std::string::npos) {
        byCategory.push_back(&entry);
      }
    }
    return byMime.empty() ? byCategory : byMime;
  }

} // namespace default_apps
