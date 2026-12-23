#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace hook_env {

  // An event variable under its old name too: users' hooks still read NOCTALIA_*.
  [[nodiscard]] inline std::optional<std::pair<std::string, std::string>>
  legacy(std::string_view key, std::string_view value) {
    constexpr std::string_view kPrefix = "ANDROMEDA_";
    if (!key.starts_with(kPrefix)) {
      return std::nullopt;
    }
    std::string name = "NOCTALIA_" + std::string(key.substr(kPrefix.size()));
    if (name == "NOCTALIA_POWER_PROFILE_ORIGIN" && value == "andromeda") {
      value = "noctalia";
    }
    return std::pair{std::move(name), std::string(value)};
  }

} // namespace hook_env
