#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class DirectoryWatcher;

struct DesktopAction {
  std::string id;
  std::string name;
  std::string exec;
  // Pre-lowercased for matching
  std::string nameLower;
  std::string execLower;
};

enum class DesktopEntryOrigin : std::uint8_t {
  Unknown,
  User,
  System,
  Flatpak,
  Snap,
  Nix,
  AppImage,
};

// `given`, a name some program gives an app, means the entry `id` (DesktopEntry::id, the file's name without ".desktop").
// Programs may write the whole file name, and an id can end in ".desktop" by itself ("org.telegram.desktop").
[[nodiscard]] inline bool namesDesktopEntry(std::string_view given, std::string_view id) {
  constexpr std::string_view kSuffix = ".desktop";
  return given == id
      || (given.size() == id.size() + kSuffix.size() && given.starts_with(id) && given.ends_with(kSuffix));
}

struct DesktopEntry {
  std::string id;
  std::string path;
  DesktopEntryOrigin origin = DesktopEntryOrigin::Unknown;
  std::string name;
  std::string genericName;
  std::string comment;
  std::string exec;
  std::string icon;
  std::string categories;
  std::string mimeTypes; // MimeType=, semicolon-separated
  std::string keywords;
  std::string startupWmClass;
  std::string workingDir;
  bool noDisplay = false;
  bool hidden = false;
  bool terminal = false;
  bool dbusActivatable = false;
  bool prefersFastGraphics = false; // PrefersNonDefaultGPU, or KDE's older X-KDE-RunOnDiscreteGpu

  // Pre-lowercased for matching
  std::string nameLower;
  std::vector<std::string> localizedNamesLower;
  std::string genericNameLower;
  std::string keywordsLower;
  std::string categoriesLower;
  std::string startupWmClassLower;
  std::string idLower;
  std::string execLower;

  // Desktop file actions (e.g. "New Window", "New Private Window")
  std::vector<DesktopAction> actions;
};

std::vector<DesktopEntry> scanDesktopEntries(std::string_view language = {});

// One .desktop file (an app shortcut on the desktop); empty when it does not parse as an application.
std::optional<DesktopEntry> loadDesktopFile(const std::filesystem::path& path, std::string_view language = {});

// The entries a menu lists (NoDisplay left out).
const std::vector<DesktopEntry>& desktopEntries();

// Every entry, NoDisplay included: for naming a window or notification by its app. Never list it.
const std::vector<DesktopEntry>& windowDesktopEntries();

// Shared snapshot of the current entry list, safe to call from non-main
// threads (e.g. plugin script workers). Does not trigger a refresh —
// freshness is owned by the main thread's reload path.
std::shared_ptr<const std::vector<DesktopEntry>> desktopEntriesSnapshot();

std::uint64_t desktopEntriesVersion();
void setDesktopEntryLanguage(std::string_view language);
// While it lives, the cache follows changes to its directories through `dirs` and rescans at once, so
// worker-thread desktopEntriesSnapshot() readers see a current list even when nothing calls desktopEntries().
// It primes the cache on construction.
class DesktopEntryWatch {
public:
  explicit DesktopEntryWatch(DirectoryWatcher& dirs);
  ~DesktopEntryWatch();

  DesktopEntryWatch(const DesktopEntryWatch&) = delete;
  DesktopEntryWatch& operator=(const DesktopEntryWatch&) = delete;
};

// Cheaply re-stat the resolved XDG application source directories and mark the
// cache dirty only if they changed. Catches Nix profile-generation symlink
// swaps that inotify cannot see (the watched store path is immutable).
void refreshDesktopEntriesIfSourcesChanged();
