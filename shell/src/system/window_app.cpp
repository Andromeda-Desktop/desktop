#include "system/window_app.h"

#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "app_catalog/internal_app_metadata.h"
#include "system/icon_resolver.h"
#include "ui/letter_icon.h"

namespace window_app {

  std::string iconPath(const std::string& appId, IconResolver& icons, int sizePx) {
    if (appId.empty()) {
      return {};
    }
    if (const auto internal = internal_apps::metadataForAppId(appId);
        internal.has_value() && !internal->iconPath.empty()) {
      return internal->iconPath;
    }
    const DesktopEntry entry = app_identity::resolveRunningDesktopEntry(appId, windowDesktopEntries());
    if (!entry.icon.empty()) {
      if (const std::string resolved = icons.resolve(entry.icon, sizePx); !resolved.empty()) {
        return resolved;
      }
    }
    if (const std::string resolved = icons.resolve(appId, sizePx); !resolved.empty()) {
      return resolved;
    }
    return letterIconPath(appId);
  }

  std::string letterIconPath(const std::string& appId) {
    return letter_icon::source(name(appId));
  }

  std::string name(const std::string& appId) {
    if (appId.empty()) {
      return {};
    }
    const DesktopEntry entry = app_identity::resolveRunningDesktopEntry(appId, windowDesktopEntries());
    return entry.name.empty() ? appId : entry.name;
  }

} // namespace window_app
