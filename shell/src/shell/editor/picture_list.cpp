#include "shell/editor/picture_list.h"

#include "core/files/wallpaper_library.h"
#include "lockscreen/lock_wallpaper.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <system_error>

namespace editor {
  namespace {

    bool isPlayed(const std::filesystem::path& file) { return !lock_wallpaper::liveType(file.string()).empty(); }

  } // namespace

  bool isPictureFile(const std::filesystem::path& file, bool players) {
    return wallpaper_library::isPicture(file) || (players && isPlayed(file));
  }

  std::vector<PictureEntry> pictureList(const std::filesystem::path& directory, bool players) {
    std::vector<std::filesystem::path> files;
    // The chosen folder can be one that is listed already.
    std::vector<std::filesystem::path> listed;
    const auto addFrom = [&](const std::filesystem::path& folder) {
      if (folder.empty() || std::ranges::contains(listed, folder)) {
        return;
      }
      listed.push_back(folder);
      const auto first = static_cast<std::ptrdiff_t>(files.size());
      std::error_code error;
      for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        std::error_code typeError;
        if (!entry.path().filename().string().starts_with('.')
            && entry.is_regular_file(typeError)
            && isPictureFile(entry.path(), players)) {
          files.push_back(entry.path());
        }
      }
      std::sort(files.begin() + first, files.end());
    };
    addFrom(wallpaper_library::addedDirectory());
    std::ranges::copy(wallpaper_library::ours(), std::back_inserter(files));
    addFrom(wallpaper_library::packagedDirectory());
    addFrom(directory);

    std::vector<PictureEntry> list;
    for (const std::filesystem::path& file : files) {
      const bool played = isPlayed(file);
      list.push_back({
          .kind = played || wallpaper_library::isArt(file) || wallpaper_library::mayMove(file) ? PictureKind::Live
                                                                                             : PictureKind::Photo,
          .value = file.string(),
          .name = std::filesystem::path(wallpaper_library::displayName(file)).stem().string(),
          .image = played ? std::string{} : file.string(),
      });
    }
    std::ranges::stable_sort(list, {}, &PictureEntry::kind);
    // Rulebook night blue, indigo, teal, graphite, slate, rose, sand, black.
    constexpr std::array<const char*, 8> kColours{"#10182b", "#5147e5", "#1f6f78", "#2b2b30",
                                                  "#4a5568", "#c06c84", "#d8c3a5", "#000000"};
    for (const char* hex : kColours) {
      Color colour;
      (void)tryParseHexColor(hex, colour);
      list.push_back(
          {.kind = PictureKind::Colour, .value = std::string("color:") + hex, .name = hex, .colour = colour}
      );
    }
    return list;
  }

} // namespace editor
