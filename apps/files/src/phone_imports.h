#pragma once

#include <filesystem>
#include <set>
#include <string>

// What Import took from each paired phone, and where to: phone-imports.json, by the phone's id. Every window reads and
// adds to the same file.
namespace phone_imports {
  struct Log {
    std::set<std::string> photos;       // paths on the phone
    std::filesystem::path destination; // chosen in the Import bar; empty = the usual one
  };

  [[nodiscard]] Log load(const std::string& deviceId);
  // At once for each photo, so an import that ends half way takes none twice.
  void remember(const std::string& deviceId, const std::string& photo);
  void setDestination(const std::string& deviceId, const std::filesystem::path& folder);
} // namespace phone_imports
