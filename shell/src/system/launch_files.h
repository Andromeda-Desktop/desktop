#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Reads the program files of an app into memory before it needs them. The files an app maps are noted a few seconds
// after a launch ($XDG_CACHE_HOME/andromeda/launch-files/<desktop id>) and read the next time the user is about to open
// it: a browser maps several hundred MB, which its start otherwise reads page by page.
namespace launch_files {

  // The user points at the app (the selected launcher result, the dock item under the pointer). Reads after a short
  // rest, so a pointer or a selection that passes over an app reads nothing; the latest call wins. "" = none.
  void expect(const std::string& appId);

  // The app is launched now: reads its files at once and notes them again once it runs.
  void launched(const std::string& appId);

  // The files that `mapsText` (/proc/<pid>/maps) names and an app reads at its start: under `home` only programs and
  // libraries, elsewhere data files too; never a deleted file, a device or a runtime file.
  [[nodiscard]] std::vector<std::string> startFiles(std::string_view mapsText, std::string_view home);

  // Whether cgroup directory `name` is a service the shell started for `appId` (app-<escaped id>@<uuid>.service).
  [[nodiscard]] bool isServiceOf(std::string_view name, std::string_view appId);

} // namespace launch_files
