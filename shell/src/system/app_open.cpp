#include "system/app_open.h"

#include "compositors/compositor_platform.h"
#include "system/app_identity.h"
#include "system/desktop_entry.h"
#include "system/desktop_entry_launch.h"

#include <algorithm>
#include <cctype>
#include <optional>

namespace app_open {

  namespace {

    std::string lower(std::string value) {
      std::ranges::transform(value, value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return value;
    }

    std::optional<DesktopEntry> entryOf(const std::string& app) {
      return app.empty() ? std::nullopt : app_identity::findDesktopEntry(app, windowDesktopEntries());
    }

  } // namespace

  bool focusWindow(CompositorPlatform* platform, const std::string& app) {
    if (platform == nullptr || app.empty()) {
      return false;
    }
    const auto entry = entryOf(app);
    const std::string id = lower(entry.has_value() ? entry->id : app);
    const std::string wmClass = lower(entry.has_value() && !entry->startupWmClass.empty() ? entry->startupWmClass : id);
    const auto windows = platform->windowsForApp(id, wmClass);
    if (windows.empty()) {
      return false;
    }
    platform->activateToplevelInfo(windows.back());
    return true;
  }

  bool launch(const std::string& app, const std::string& activationToken) {
    const auto entry = entryOf(app);
    return entry.has_value()
        && desktop_entry_launch::launchEntry(
            *entry,
            {.activationToken = activationToken, .dbusActivatable = entry->dbusActivatable, .dbusAppId = entry->id}
        );
  }

  bool open(CompositorPlatform* platform, const std::string& app, const std::string& activationToken) {
    return focusWindow(platform, app) || launch(app, activationToken);
  }

} // namespace app_open
