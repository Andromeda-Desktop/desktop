#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct DesktopEntry;
namespace desktop_entry_launch {
  struct LaunchOptions;
}

namespace shell::dock {

  struct DockInstance;

  // File drops on the dock (FILES-UI-SPEC §20): a drop on an app opens the files with it, as on the macOS Dock.
  // The app item under a surface point (the launcher button is not an item).
  [[nodiscard]] std::optional<std::size_t> itemAt(const DockInstance& instance, float x, float y);
  // True when the surface point is over the Trash cell.
  [[nodiscard]] bool onTrash(const DockInstance& instance, float x, float y);
  // The Shelf must reject mixed drops as a unit. Apps can still open just the local files.
  [[nodiscard]] std::vector<std::filesystem::path> localPaths(const std::string& uriList, bool requireAll = false);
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
