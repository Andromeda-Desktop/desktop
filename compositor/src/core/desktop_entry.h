#pragma once

#include <string>
#include <string_view>

namespace andromeda {

  // `key` from the desktop entry named `appId`, else from the one naming it in StartupWMClass; empty without either.
  [[nodiscard]] std::string desktopEntryValue(std::string_view appId, std::string_view key);

} // namespace andromeda
