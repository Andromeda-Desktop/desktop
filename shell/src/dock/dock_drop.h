#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

struct DesktopEntry;
namespace desktop_entry_launch {
  struct LaunchOptions;
}

namespace shell::dock {

  // File drops on the dock (FILES-UI-SPEC §20): a drop on an app opens the files with it, as on the macOS Dock.
  // True when the app's Exec takes files or URIs (%f %F %u %U).
  [[nodiscard]] bool takesFiles(const DesktopEntry& entry);
  // The Exec lines that open a dropped text/uri-list (Desktop Entry spec): %F/%U get every item, %f/%u one item per
  // line; %f/%F take local files only. Empty when nothing fits. The lines still go through desktop_entry_launch.
  [[nodiscard]] std::vector<std::string> execLines(const std::string& exec, const std::string& uriList);

  // Launches the resolved Exec lines in order. Only the first accepted launch may carry activation.
  [[nodiscard]] std::size_t launchDropExecs(
      const DesktopEntry& entry, std::span<const std::string> lines, desktop_entry_launch::LaunchOptions options
  );

} // namespace shell::dock
