#pragma once

#include <string>

namespace noctalia::launcher {

  struct DmenuSocketPathResult {
    std::string path;
    std::string error;
  };

  // `client` also finds a shell that still listens on the old socket name.
  [[nodiscard]] DmenuSocketPathResult resolveDmenuSocketPath(bool client = false);

} // namespace noctalia::launcher
