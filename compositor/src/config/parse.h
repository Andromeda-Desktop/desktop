#pragma once

#include "config/config.h"
#include "protocols/toml.h"

#include <cstdint>
#include <filesystem>

namespace andromeda {

  enum class ConfigParseOutcome : uint8_t {
    Loaded,
    Missing,
    // Errors were reported. Startup falls back to defaults; a reload keeps the previous configuration.
    Failed,
  };

  // Merge `rootPath` with its includes, lay `setupLayer` (setup_layer.h; may be empty or missing), the settings file
  // and the store's runtime overrides over the result, and read every table into `out`. A null `rootPath` reads the
  // overrides alone. `out` and `effective` (the merged document) are left alone unless the result is Loaded. The caller
  // has already found the file and reset the store for this load.
  [[nodiscard]] ConfigParseOutcome parseConfig(
      Config& out, toml::table& effective, const std::filesystem::path* rootPath,
      const std::filesystem::path& setupLayer
  );

} // namespace andromeda
