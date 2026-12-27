#pragma once

#include <optional>
#include <string>
#include <vector>

class CompositorPlatform;

// Opens the app a notification or a player names, by its desktop id or, without one, its name.
namespace app_open {

  // The desktop id of the one listed app whose id, window class or name is `name`; nothing when none or several are.
  std::optional<std::string> onlyNamed(const std::string& name);
  // Brings the app's last window forward; false when it has none.
  bool focusWindow(CompositorPlatform* platform, const std::string& app);
  // Starts the app from its desktop entry; false when it has none.
  bool launch(const std::string& app, const std::string& activationToken = {});
  // focusWindow, else launch.
  bool open(CompositorPlatform* platform, const std::string& app, const std::string& activationToken = {});
  // Runs an action of a D-Bus activatable app with its arguments; false when no such app is installed.
  bool action(const std::string& desktopId, const std::string& action, const std::vector<std::string>& arguments,
              const std::string& activationToken);

} // namespace app_open
