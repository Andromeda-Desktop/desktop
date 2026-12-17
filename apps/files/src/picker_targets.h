#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace pickerTargets {
  // An ordered SaveFiles plan: choose distinct presently unused names without creating anything.
  // The requesting app still owns the later write, so the result is not a filesystem reservation.
  [[nodiscard]] std::optional<std::vector<std::filesystem::path>>
  forBatch(const std::filesystem::path& folder, std::span<const std::filesystem::path> names);
} // namespace pickerTargets
