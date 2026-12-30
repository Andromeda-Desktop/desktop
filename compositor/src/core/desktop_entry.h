#pragma once

#include <string>
#include <string_view>

namespace andromeda {

  // `key` from the desktop entry named `appId`; empty without one.
  [[nodiscard]] std::string namedDesktopEntryValue(std::string_view appId, std::string_view key);

  // The same, else from the entry naming `appId` in StartupWMClass. Reads every installed entry after a change to
  // them, so it stays off the compositor's main thread.
  [[nodiscard]] std::string desktopEntryValue(std::string_view appId, std::string_view key);

} // namespace andromeda
