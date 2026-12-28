#pragma once

#include <string>
#include <string_view>

namespace andromeda {

  // `key` of the installed app whose windows carry `appId`: from the desktop entry of that name, else from the one that
  // names it in StartupWMClass, as a Flatpak's entry does. Empty without either.
  [[nodiscard]] std::string desktopEntryValue(std::string_view appId, std::string_view key);

} // namespace andromeda
