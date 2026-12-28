#pragma once

#include "util/bounded_cache.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// One concrete icon-theme directory to search, with the metadata needed for
// size-aware selection. size == 0 means the nominal size is unknown.
struct IconSearchDir {
  std::string path;
  int size = 0;
  bool scalable = false;
  std::string theme;
  int minSize = 0;
  int maxSize = 0;
};

struct IconDirIndex;

struct IconThemePlan;

struct IconThemeWatchPaths {
  std::vector<std::string> baseDirs;
  std::vector<std::string> themeRoots;
  std::vector<std::string> iconDirs;
  std::vector<std::string> settingsFiles;
};

struct ResolvedIcon {
  std::string path;
  bool symbolic = false;

  bool operator==(const ResolvedIcon&) const = default;
};

class IconResolver {
public:
  IconResolver();
  explicit IconResolver(bool cacheMissing);

  // targetSize is the intended on-screen pixel size. The first theme in
  // inheritance order that has the icon wins. When > 0, a vector (SVG) icon is
  // preferred within that theme and, among its bitmaps, the smallest size that is
  // still >= targetSize wins (falling back to the largest available) so we
  // downscale gently instead of crushing a 1024px PNG. targetSize == 0 keeps the
  // legacy "prefer scalable, then largest" behavior for callers that have no size.
  const std::string& resolve(const std::string& iconName, int targetSize = 0);
  [[nodiscard]] ResolvedIcon resolveSymbolicPreferred(const std::string& iconName, int targetSize = 0);
  // Select status SVG artwork by logical size within the normal winner's theme.
  // Returns empty when normal lookup selects application artwork or a bitmap.
  std::string resolveStatusVector(const std::string& iconName, int targetSize);
  void invalidateMissingCache();
  // Adds a lookup another resolver made (e.g. on a worker) for the same theme generation; a stale one is dropped.
  void prime(const std::string& iconName, int targetSize, std::string path, std::uint64_t generation);

  static bool checkThemeChanged();
  static bool checkThemePlanChanged();
  static void invalidateThemeContent();
  static IconThemeWatchPaths themeWatchPaths();
  // The files that name the theme; reads no theme.
  static std::vector<std::string> themeSettingsFiles();
  // Whether a lookup or a check has read the theme yet.
  static bool themeLoaded();
  static std::uint64_t themeGeneration();
  static std::string activeThemeName();
  // Roots of the active theme and its parents when it sets FollowsColorScheme; empty otherwise.
  static std::vector<std::string> colorSchemeThemeRoots();

private:
  void rebuild();
  void ensureFresh();
  std::string findIcon(const std::string& name, int targetSize) const;
  const IconDirIndex& dirIndex(std::size_t searchDir) const;
  bool dirHasIcon(std::size_t searchDir, const std::string& name, std::string_view extension) const;

  // Above what one opening of a launcher with 300 apps asks for, at several sizes; only an idle name leaves.
  static constexpr std::size_t kMaxLookups = 2048;

  // By name and size; an empty path is a remembered miss. A key with the symbolic suffix holds the answer of
  // resolveSymbolicPreferred().
  BoundedCache<std::string, ResolvedIcon> m_cache{
      "icons.names", {.entries = kMaxLookups},
      [](const ResolvedIcon& icon) { return sizeof(ResolvedIcon) + icon.path.capacity(); }
  };
  // This resolver's references to the shared indexes, parallel to m_plan->searchDirs; empty until its first search.
  mutable std::vector<std::shared_ptr<const IconDirIndex>> m_dirIndexes;
  std::shared_ptr<const IconThemePlan> m_plan; // one copy for all resolvers of a generation
  std::string m_empty;
  std::uint64_t m_generation = 0;
  bool m_cacheMissing = false;
};
