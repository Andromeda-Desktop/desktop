#pragma once

#include "layout/layout.h"
#include "settings/identity.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace andromeda {

  // Own the monitor identity while its Output is absent. Temporary refuge workspaces retain explicit names, while
  // anonymous ones use their current numeric position. Layout rules and returning windows retain the original home.
  struct DisplacedWorkspace {
    std::string outputName;
    std::string outputMake;
    std::string outputModel;
    std::string outputSerial;
    std::string workspaceName;
    size_t workspaceIndex = 0;
    bool workspaceNamed = false;
    uint64_t configGeneration = 0;
    std::optional<LayoutMode> layoutModeOverride;

    [[nodiscard]] OutputIdentity identity() const {
      return {
          .connector = outputName,
          .make = outputMake,
          .model = outputModel,
          .serial = outputSerial,
      };
    }
  };

} // namespace andromeda
