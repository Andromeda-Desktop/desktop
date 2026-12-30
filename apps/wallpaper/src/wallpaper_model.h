#pragma once

#include "core/files/wallpaper_library.h"
#include "core/files/wallpaper_scanner.h"
#include "dbus/shell1/wallpaper_wire.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the shell says about the wallpapers, and what the picker lists from it and a folder scan. No window, no bus.
namespace wallpaper_model {

  enum class SortMode : std::uint8_t {
    NameAsc,
    NameDesc,
    DateAsc,
    DateDesc,
    Random,
  };

  [[nodiscard]] SortMode sortModeFromState(std::string_view value);
  [[nodiscard]] std::string_view sortModeStateValue(SortMode mode);
  [[nodiscard]] SortMode nextSortMode(SortMode mode);

  struct Selection {
    std::string connector; // empty: All Displays; wallpaper_wire::kLockScreen: the lock screen
    std::string label;
    std::string wallpaper; // the lock screen's is empty while it shows the desktop's
    std::string folderLight;
    std::string folderDark;
    std::string fillColor;
  };

  struct Favorite {
    std::string path; // expanded and normalized
    std::string theme; // "light", "dark" or ""
  };

  struct Choices {
    std::vector<Selection> outputs;
    Selection all;
    std::optional<Selection> lock; // not from a shell older than version 2
    std::string fillMode;
    std::vector<Favorite> favorites;
    bool lightMode = false;
    SortMode sort = SortMode::NameAsc;
    bool flatten = false;

    // The lock screen's, a display's, or All Displays for an empty or unknown connector.
    [[nodiscard]] const Selection& selection(std::string_view connector) const;
    [[nodiscard]] std::filesystem::path folder(std::string_view connector) const;
    // The picture that selection shows, also where the lock screen follows the desktop.
    [[nodiscard]] const std::string& shown(std::string_view connector) const;
    [[nodiscard]] const Favorite* favorite(std::string_view path) const;
  };

  [[nodiscard]] bool samePicture(std::string_view a, std::string_view b);
  [[nodiscard]] std::string displayName(std::string_view path);
  [[nodiscard]] bool sameDirectory(const std::filesystem::path& a, const std::filesystem::path& b);

  // Which wallpapers the grid lists.
  enum class Source : std::uint8_t { All, Andromeda, Added, Favorites };

  struct Browse {
    std::filesystem::path folder; // the folder on screen
    std::filesystem::path root;   // the display's folder
    Source source = Source::All;
    std::string filter;
    std::uint64_t randomSeed = 0;
  };

  // All: favourites, added pictures, Andromeda's own, then the folder's folders and pictures, each part in the chosen
  // order. An open subfolder lists only what is in it.
  [[nodiscard]] std::vector<WallpaperEntry>
  visibleEntries(const Choices& choices, const Browse& browse, const wallpaper_library::Shelf& shelf);

} // namespace wallpaper_model
