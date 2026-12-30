#pragma once

#include <cstddef>
#include <filesystem>
#include <set>
#include <string>

// What Import took from each paired phone, and where to: phone-imports.json, by the phone's id. Every window reads and
// adds to the same file.
namespace phone_imports {
  // Photos per phone, the newest kept: more than a phone holds, so none that is still on one is taken twice.
  inline constexpr std::size_t kMostImported = 100'000;

  struct Log {
    std::set<std::string> photos;       // paths on the phone
    std::filesystem::path destination; // chosen in the Import bar; empty = the usual one
  };

  [[nodiscard]] Log load(const std::string& deviceId);
  // At once for each photo, so an import that ends half way takes none twice.
  void remember(const std::string& deviceId, const std::string& photo);
  void setDestination(const std::string& deviceId, const std::filesystem::path& folder);
} // namespace phone_imports
