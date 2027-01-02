#pragma once

#include <string>

class IconResolver;

// The app behind a window, for a surface that lists windows or their apps.
namespace window_app {

  // The app's icon file, else its letter icon (ui/letter_icon.h); empty for a window without an app id.
  [[nodiscard]] std::string iconPath(const std::string& appId, IconResolver& icons, int sizePx);
  // The letter icon alone, for a surface that looks the app's own icon up by itself.
  [[nodiscard]] std::string letterIconPath(const std::string& appId);
  // The app's name, else its id.
  [[nodiscard]] std::string name(const std::string& appId);

} // namespace window_app
