#pragma once

#include <string>

class CompositorPlatform;

// Opens the app a notification or a player names, by its desktop id or, without one, its name.
namespace app_open {

  // Brings the app's last window forward; false when it has none.
  bool focusWindow(CompositorPlatform* platform, const std::string& app);
  // Starts the app from its desktop entry; false when it has none.
  bool launch(const std::string& app, const std::string& activationToken = {});
  // focusWindow, else launch.
  bool open(CompositorPlatform* platform, const std::string& app, const std::string& activationToken = {});

} // namespace app_open
