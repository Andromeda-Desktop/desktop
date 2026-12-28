#include "system/app_open.h"

#include "compositors/compositor_platform.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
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

  std::optional<std::string> onlyNamed(const std::string& name) {
    const std::string wanted = lower(name);
    std::optional<std::string> found;
    for (const DesktopEntry& entry : windowDesktopEntries()) {
      if (entry.noDisplay || !app_identity::desktopEntryMatchesLower(entry, wanted)) {
        continue;
      }
      if (found.has_value() && *found != entry.id) {
        return std::nullopt;
      }
      found = entry.id;
    }
    return found;
  }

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

  bool action(const std::string& desktopId, const std::string& action, const std::vector<std::string>& arguments,
              const std::string& activationToken) {
    const auto entry = entryOf(desktopId);
    // The lookup also matches by name; an action must not reach another app.
    if (!entry.has_value() || entry->id != desktopId || !entry->dbusActivatable) {
      return false;
    }
    return desktop_entry_launch::launchAction(
        DesktopAction{.id = action}, entry->id, entry->workingDir, false,
        {.activationToken = activationToken,
         .dbusActivatable = true,
         .dbusAppId = entry->id,
         .actionArguments = arguments}
    );
  }

} // namespace app_open
