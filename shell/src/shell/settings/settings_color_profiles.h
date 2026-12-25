#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace settings {

  // An ICC file that describes a screen.
  struct ColorProfileFile {
    std::string path;
    std::string name; // the description stored in it, or the file's own name

    bool operator==(const ColorProfileFile&) const = default;
  };

  // ~/.local/share/icc, where desktops keep the profiles a person adds.
  [[nodiscard]] std::filesystem::path ownColorProfiles();

  // What `path` says of itself when it is a profile a screen can use; nullopt for anything else.
  [[nodiscard]] std::optional<std::string> colorProfileName(const std::filesystem::path& path);

  // The screen profiles under `folders`, those of the first folder first, each folder by name. Working spaces such as
  // Adobe RGB, which describe no screen, are left out.
  [[nodiscard]] std::vector<ColorProfileFile> findColorProfiles(std::span<const std::filesystem::path> folders);
  // The person's own and the installed ones.
  [[nodiscard]] std::vector<ColorProfileFile> installedColorProfiles();

  enum class ColorProfileProblem : std::uint8_t { NotAProfile, NotSaved };
  // Copies `file` into `folder` and returns the copy; a file already there, or the same one again, is not copied twice.
  [[nodiscard]] std::expected<std::filesystem::path, ColorProfileProblem>
  addColorProfile(const std::filesystem::path& file, const std::filesystem::path& folder);

} // namespace settings
