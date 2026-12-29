#pragma once

#include <filesystem>
#include <optional>
#include <string>

struct DesktopEntry;

// A .desktop file starts whatever its writer put in it, under any name and icon. One that did not come with an installed
// app (a download, an unpacked archive, a stick) starts only after the user agreed to that very content.
namespace desktop_file_consent {

  // What stands for the file's content; nullopt when it cannot be read or is too large for an app's entry.
  [[nodiscard]] std::optional<std::string> contentKey(const std::filesystem::path& file);

  // True for a link to an installed app's entry, a file that starts exactly what the installed app of the same file name
  // starts, and a file whose content was allowed. The executable bit does not count: an archive keeps it.
  [[nodiscard]] bool allowed(const std::filesystem::path& file);

  void allow(const std::string& contentKey);

} // namespace desktop_file_consent
