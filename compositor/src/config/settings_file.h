#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <variant>

namespace andromeda {

  // A validated value ready to store, or std::monostate to remove the key.
  using ManagedSettingValue = std::variant<std::monostate, bool, int64_t, double, std::string>;

  // The file Andromeda writes these settings to: next to `configRoot`, or in the user's config dir when `configRoot`
  // is a system default. It is loaded after config.toml and its includes.
  [[nodiscard]] std::filesystem::path managedSettingsFile(const std::filesystem::path& configRoot);

  // True for a file in a config dir Andromeda or the system ships, which holds no choice of the user's.
  [[nodiscard]] bool shippedConfigFile(const std::filesystem::path& file);

} // namespace andromeda
