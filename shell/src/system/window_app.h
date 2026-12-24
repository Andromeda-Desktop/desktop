#pragma once

#include <string>

class IconResolver;

// The app behind a window, for a surface that lists windows or their apps.
namespace window_app {

  // The app's icon file, else a plain program icon; empty for a window without an app id.
  [[nodiscard]] std::string iconPath(const std::string& appId, IconResolver& icons, int sizePx);
  // The app's name, else its id.
  [[nodiscard]] std::string name(const std::string& appId);

} // namespace window_app
