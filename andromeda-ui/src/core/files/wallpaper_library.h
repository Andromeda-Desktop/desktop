#pragma once

#include "core/files/wallpaper_scanner.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The wallpapers every picker offers beside the folder the user chose: Andromeda's own, and the pictures added in a
// picker. The Wallpaper app, Settings and the lock screen editor list the same ones.
namespace wallpaper_library {

  // Installed by the andromeda-wallpapers package (pkg/wallpapers); ANDROMEDA_PACKAGED_WALLPAPERS_DIR names another folder.
  [[nodiscard]] std::filesystem::path packagedDirectory();

  // The wallpaper every install has. It lies among the program's other assets, so no folder lists it.
  [[nodiscard]] std::filesystem::path bundled();
  // It and the live wallpapers of our own, those that are there. Every picker lists them.
  [[nodiscard]] std::vector<std::filesystem::path> ours();
  [[nodiscard]] bool isOurs(const std::filesystem::path& path);
  // The still of a live wallpaper of our own: a program draws the rest (render/live/live_art.h).
  [[nodiscard]] bool isArt(const std::filesystem::path& path);
  // Such a wallpaper has a day and a night, and shows the one of the light or dark appearance. Any other path: itself.
  [[nodiscard]] std::string themed(const std::string& path, bool light);
  // The files a wallpaper can be: pictures, SVGs included.
  [[nodiscard]] bool isPicture(const std::filesystem::path& path);
  [[nodiscard]] std::vector<std::string> pictureExtensions();
  // An SVG with an animation in it. Reads the file.
  [[nodiscard]] bool mayMove(const std::filesystem::path& path);
  // Where added pictures are copied: $XDG_DATA_HOME/backgrounds, which GNOME uses for the same.
  [[nodiscard]] std::filesystem::path addedDirectory();
  [[nodiscard]] bool isAdded(const std::filesystem::path& path);
  // "Andromeda" for the bundled one, else the file name.
  [[nodiscard]] std::string displayName(const std::filesystem::path& path);

  struct Shelf {
    std::vector<WallpaperEntry> shipped;
    std::vector<WallpaperEntry> added;
    std::vector<WallpaperEntry> folder; // what the other two hold is left out
    // The files of all three: added ones, Andromeda's, the folder's.
    [[nodiscard]] std::vector<WallpaperEntry> pictures() const;
  };

  // Starts the scans whose folders changed. True when the shelf is complete now; else the scanner's onComplete follows.
  bool request(WallpaperScanner& scanner, const std::filesystem::path& folder, bool flatten);
  [[nodiscard]] bool pending(const WallpaperScanner& scanner, const std::filesystem::path& folder, bool flatten);
  // What is scanned so far.
  [[nodiscard]] Shelf shelf(const WallpaperScanner& scanner, const std::filesystem::path& folder, bool flatten);

  struct Added {
    std::vector<std::filesystem::path> files; // ready to set, in the order given
    std::vector<std::filesystem::path> failed;
  };
  using Accept = std::function<bool(const std::filesystem::path&)>;

  // Copies pictures into addedDirectory(), so a wallpaper stays when its original moves or its drive is unplugged. A
  // file that is there already, by place or by content, is not copied again; a taken name gets a number. A picture of
  // `folder`, the one the picker lists, stays where it is. `accept` says which files can be a wallpaper; by default,
  // pictures. Blocks: run it on a worker.
  [[nodiscard]] Added add(
      const std::vector<std::filesystem::path>& files, const std::filesystem::path& folder, const Accept& accept = {}
  );

} // namespace wallpaper_library
