#pragma once

#include <cstdlib>
#include <filesystem>
#include <system_error>

// Where the greeter's saved state and the shell's hand-off to the apply helper live; the shell, greeter mode and the
// helper share these. The greeter package upgrade moves the old directory's files and leaves a link there; while it is
// still a real directory, an older greeter package owns the login screen and knows only the old names.
namespace greeter_state {

  inline constexpr const char* kDirectory = "/var/lib/andromeda-greeter";
  inline constexpr const char* kOldDirectory = "/var/lib/noctalia-greeter";

  [[nodiscard]] inline bool olderPackage() {
    std::error_code ec;
    return std::filesystem::is_directory(std::filesystem::symlink_status(kOldDirectory, ec));
  }

  [[nodiscard]] inline const char* directory() { return olderPackage() ? kOldDirectory : kDirectory; }

  // The directory the user chose instead, or null. The old variable name still counts.
  [[nodiscard]] inline const char* directoryOverride() {
    const char* dir = std::getenv("ANDROMEDA_GREETER_STATE_DIR");
    if (dir == nullptr) {
      dir = std::getenv("NOCTALIA_GREETER_STATE_DIR");
    }
    return dir != nullptr && dir[0] != '\0' ? dir : nullptr;
  }

  // In the user's runtime directory. The helper accepts both.
  inline constexpr const char* kStagingName = "andromeda-greeter-sync";
  inline constexpr const char* kOldStagingName = "noctalia-greeter-sync";

  [[nodiscard]] inline const char* stagingName() { return olderPackage() ? kOldStagingName : kStagingName; }

} // namespace greeter_state
