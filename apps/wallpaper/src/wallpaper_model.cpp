#include "wallpaper_model.h"

#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <system_error>
#include <unordered_set>

namespace wallpaper_model {
  namespace {

    [[nodiscard]] std::filesystem::path canonicalDirectory(const std::filesystem::path& dir) {
      if (dir.empty()) {
        return {};
      }
      std::error_code ec;
      const auto canonical = std::filesystem::weakly_canonical(dir, ec);
      return ec ? dir.lexically_normal() : canonical;
    }

    [[nodiscard]] bool insideDirectory(const std::filesystem::path& file, const std::filesystem::path& directory) {
      const std::filesystem::path dir = canonicalDirectory(directory);
      if (dir.empty()) {
        return false;
      }
      std::error_code ec;
      const auto filePath = std::filesystem::weakly_canonical(file, ec);
      if (ec) {
        return false;
      }
      const auto rel = std::filesystem::relative(filePath.parent_path(), dir, ec);
      if (ec || rel.empty()) {
        return sameDirectory(filePath.parent_path(), dir);
      }
      return !rel.generic_string().starts_with("..");
    }

    [[nodiscard]] bool favoriteVisible(std::string_view favoritePath, const Browse& browse, bool flatten) {
      // The Favourites list shows the display's favourites whatever folder is open.
      const std::filesystem::path& active = browse.source == Source::Favorites ? browse.root : browse.folder;
      if (favoritePath.starts_with(wallpaper_wire::kColorPrefix)) {
        return sameDirectory(active, browse.root);
      }
      const std::filesystem::path file(FileUtils::normalizeWallpaperPath(favoritePath));
      if (sameDirectory(active, browse.root)) {
        return true;
      }
      if (!flatten) {
        return sameDirectory(file.parent_path(), active);
      }
      return insideDirectory(file, active);
    }

    [[nodiscard]] std::optional<std::filesystem::file_time_type> modifiedTime(const WallpaperEntry& entry) {
      if (entry.isDir || entry.absPath.string().starts_with(wallpaper_wire::kColorPrefix)) {
        return std::nullopt;
      }
      // Scanned entries carry the mtime of the directory walk; a favourite lacks it and stats here.
      if (entry.hasMtime) {
        return entry.mtime;
      }
      std::error_code ec;
      const auto mtime = std::filesystem::last_write_time(entry.absPath, ec);
      if (ec) {
        return std::nullopt;
      }
      return mtime;
    }

    // Hashing the path against a seed keeps the shuffled order until the seed changes, so a filter or a star rebuilds
    // the list without reordering it.
    [[nodiscard]] std::uint64_t randomOrderKey(const WallpaperEntry& entry, std::uint64_t seed) {
      std::uint64_t hash = std::filesystem::hash_value(entry.absPath) ^ seed;
      hash ^= hash >> 30U;
      hash *= 0xBF58476D1CE4E5B9ULL;
      hash ^= hash >> 27U;
      hash *= 0x94D049BB133111EBULL;
      return hash ^ (hash >> 31U);
    }

    [[nodiscard]] bool before(const WallpaperEntry& a, const WallpaperEntry& b, SortMode mode, std::uint64_t seed) {
      const auto byName = [&] { return StringUtils::naturalCaseInsensitiveCompare(a.name, b.name); };
      switch (mode) {
      case SortMode::NameDesc:
        return byName() > 0;
      case SortMode::DateAsc:
      case SortMode::DateDesc: {
        const bool ascending = mode == SortMode::DateAsc;
        const auto aTime = modifiedTime(a);
        const auto bTime = modifiedTime(b);
        if (aTime.has_value() && bTime.has_value()) {
          if (*aTime != *bTime) {
            return ascending ? *aTime < *bTime : *aTime > *bTime;
          }
        } else if (aTime.has_value() != bTime.has_value()) {
          return ascending ? !aTime.has_value() : aTime.has_value();
        }
        return byName() < 0;
      }
      case SortMode::Random: {
        const std::uint64_t aKey = randomOrderKey(a, seed);
        const std::uint64_t bKey = randomOrderKey(b, seed);
        if (aKey != bKey) {
          return aKey < bKey;
        }
        return byName() < 0;
      }
      case SortMode::NameAsc:
        break;
      }
      return byName() < 0;
    }

  } // namespace

  SortMode sortModeFromState(std::string_view value) {
    const auto it = std::ranges::find(wallpaper_wire::kSortModes, value);
    return it == wallpaper_wire::kSortModes.end()
        ? SortMode::NameAsc
        : static_cast<SortMode>(it - wallpaper_wire::kSortModes.begin());
  }

  std::string_view sortModeStateValue(SortMode mode) {
    return wallpaper_wire::kSortModes[static_cast<std::size_t>(mode)];
  }

  SortMode nextSortMode(SortMode mode) {
    return static_cast<SortMode>((static_cast<std::size_t>(mode) + 1) % wallpaper_wire::kSortModes.size());
  }

  const Selection& Choices::selection(std::string_view connector) const {
    if (connector == wallpaper_wire::kLockScreen && lock.has_value()) {
      return *lock;
    }
    const auto it = std::ranges::find(outputs, connector, &Selection::connector);
    return connector.empty() || it == outputs.end() ? all : *it;
  }

  std::filesystem::path Choices::folder(std::string_view connector) const {
    const Selection& chosen = selection(connector);
    return lightMode ? chosen.folderLight : chosen.folderDark;
  }

  const std::string& Choices::shown(std::string_view connector) const {
    const std::string& own = selection(connector).wallpaper;
    return own.empty() && connector == wallpaper_wire::kLockScreen ? all.wallpaper : own;
  }

  const Favorite* Choices::favorite(std::string_view path) const {
    const std::string normalized = FileUtils::normalizeWallpaperPath(path);
    const auto it = std::ranges::find(favorites, normalized, &Favorite::path);
    return it == favorites.end() ? nullptr : &*it;
  }

  bool samePicture(std::string_view a, std::string_view b) {
    return FileUtils::normalizeWallpaperPath(a) == FileUtils::normalizeWallpaperPath(b);
  }

  std::string displayName(std::string_view path) {
    if (path.starts_with(wallpaper_wire::kColorPrefix)) {
      return std::string(path.substr(wallpaper_wire::kColorPrefix.size()));
    }
    const std::filesystem::path filePath(path);
    if (!filePath.filename().empty()) {
      return wallpaper_library::displayName(filePath);
    }
    return std::string(path);
  }

  bool sameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) {
      return a.empty() && b.empty();
    }
    std::error_code ec;
    if (std::filesystem::equivalent(a, b, ec)) {
      return true;
    }
    return canonicalDirectory(a) == canonicalDirectory(b);
  }

  std::vector<WallpaperEntry>
  visibleEntries(const Choices& choices, const Browse& browse, const wallpaper_library::Shelf& shelf) {
    const std::string needle = StringUtils::toLower(browse.filter);
    const auto matches = [&needle](const std::string& name) {
      return needle.empty() || StringUtils::toLower(name).contains(needle);
    };
    const bool atRoot = sameDirectory(browse.folder, browse.root);
    std::vector<WallpaperEntry> entries;
    const auto sortFrom = [&](std::ptrdiff_t start) {
      std::sort(entries.begin() + start, entries.end(), [&](const WallpaperEntry& a, const WallpaperEntry& b) {
        return before(a, b, choices.sort, browse.randomSeed);
      });
    };

    std::unordered_set<std::string> pinned;
    if (browse.source == Source::All || browse.source == Source::Favorites) {
      for (const Favorite& favorite : choices.favorites) {
        const std::string name = displayName(favorite.path);
        if (!favoriteVisible(favorite.path, browse, choices.flatten) || !matches(name)
            || !pinned.insert(FileUtils::normalizeWallpaperPath(favorite.path)).second) {
          continue;
        }
        WallpaperEntry entry;
        entry.absPath = std::filesystem::path(favorite.path);
        entry.name = name;
        entries.push_back(std::move(entry));
      }
      sortFrom(0);
    }
    const auto append = [&](const std::vector<WallpaperEntry>& part, bool folders) {
      const auto start = std::ssize(entries);
      for (const WallpaperEntry& entry : part) {
        if (entry.isDir == folders && matches(entry.name)
            && (entry.isDir || !pinned.contains(FileUtils::normalizeWallpaperPath(entry.absPath.string())))) {
          entries.push_back(entry);
        }
      }
      sortFrom(start);
    };
    if (browse.source == Source::Added || (browse.source == Source::All && atRoot)) {
      append(shelf.added, false);
    }
    if (browse.source == Source::Andromeda || (browse.source == Source::All && atRoot)) {
      append(shelf.shipped, false);
    }
    if (browse.source == Source::All) {
      append(shelf.folder, true);
      append(shelf.folder, false);
    }
    return entries;
  }

} // namespace wallpaper_model
