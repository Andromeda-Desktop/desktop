#include "core/files/wallpaper_library.h"

#include "core/files/directory_scanner.h"
#include "core/files/resource_paths.h"
#include "core/log.h"
#include "util/file_utils.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

  namespace fs = std::filesystem;

  constexpr Logger kLog("wallpaper-library");

  bool sameFolder(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return !a.empty() && !b.empty() && (a == b || fs::equivalent(a, b, ec));
  }

  bool sameContent(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::equivalent(a, b, ec)) {
      return true;
    }
    const auto size = fs::file_size(a, ec);
    if (ec || fs::file_size(b, ec) != size || ec) {
      return false;
    }
    std::ifstream first(a, std::ios::binary);
    std::ifstream second(b, std::ios::binary);
    std::vector<char> x(64UZ * 1024UZ);
    std::vector<char> y(x.size());
    while (first && second) {
      first.read(x.data(), static_cast<std::streamsize>(x.size()));
      second.read(y.data(), static_cast<std::streamsize>(y.size()));
      if (first.gcount() != second.gcount() || !std::equal(x.begin(), x.begin() + first.gcount(), y.begin())) {
        return false;
      }
    }
    return first.eof() && second.eof();
  }

  std::optional<fs::path> copyIn(const fs::path& file, const fs::path& directory) {
    std::error_code ec;
    for (const auto& there : fs::directory_iterator(directory, ec)) {
      std::error_code typeEc;
      if (!there.path().filename().string().starts_with('.') && there.is_regular_file(typeEc)
          && there.path().extension() == file.extension() && sameContent(there.path(), file)) {
        return there.path();
      }
    }
    // Hidden until it is whole: no picker lists half a picture.
    const fs::path part = directory / std::format(".adding-{}{}", ::getpid(), file.extension().string());
    if (!fs::copy_file(file, part, fs::copy_options::overwrite_existing, ec) || ec) {
      kLog.warn("cannot copy {}: {}", file.string(), ec.message());
      std::error_code ignored;
      fs::remove(part, ignored);
      return std::nullopt;
    }
    // A file from a camera or a disc can be read-only.
    fs::permissions(part, FileUtils::privateFileMode(), fs::perm_options::add, ec);
    // A name that starts with a dot would stay out of the pickers.
    std::string stem = file.stem().string();
    stem.erase(0, std::min(stem.find_first_not_of('.'), stem.size()));
    if (stem.empty()) {
      stem = "wallpaper";
    }
    fs::path target = directory / (stem + file.extension().string());
    // create_hard_link fails on a taken name, where a rename would replace that picture.
    for (int number = 2; number < 1000; ++number) {
      fs::create_hard_link(part, target, ec);
      if (ec != std::errc::file_exists) {
        break;
      }
      target = directory / std::format("{} {}{}", stem, number, file.extension().string());
    }
    if (ec && ec != std::errc::file_exists && !fs::exists(fs::symlink_status(target))) {
      // A file system without hard links.
      ec.clear();
      fs::rename(part, target, ec);
    }
    std::error_code ignored;
    fs::remove(part, ignored);
    if (ec) {
      kLog.warn("cannot keep {}: {}", target.string(), ec.message());
      return std::nullopt;
    }
    return target;
  }

  bool isSvg(const fs::path& path) {
    std::string extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return extension == ".svg";
  }

  std::vector<WallpaperEntry> filesOf(const WallpaperScanResult* scan) {
    std::vector<WallpaperEntry> files;
    if (scan != nullptr) {
      std::ranges::copy_if(scan->entries, std::back_inserter(files), [](const WallpaperEntry& e) { return !e.isDir; });
    }
    return files;
  }

} // namespace

namespace wallpaper_library {

  fs::path packagedDirectory() {
    const char* own = std::getenv("ANDROMEDA_PACKAGED_WALLPAPERS_DIR");
    return own != nullptr && own[0] != '\0' ? own : "/usr/share/backgrounds/andromeda";
  }

  fs::path bundled() { return paths::assetPath("andromeda-wallpaper.png"); }

  bool isArt(const fs::path& path) {
    const fs::path folder = path.parent_path().parent_path();
    if (folder.filename() != "live") {
      return false;
    }
    // The assets have more than one name where they are linked into another folder.
    static const fs::path ours = [] {
      std::error_code ec;
      return fs::weakly_canonical(paths::assetPath("live"), ec);
    }();
    std::error_code ec;
    return folder == ours || fs::weakly_canonical(folder, ec) == ours;
  }

  std::vector<fs::path> ours() {
    std::vector<fs::path> all{
        bundled(), paths::assetPath("live/sakura/day.jpg"), paths::assetPath("live/galaxy/still.jpg")
    };
    std::erase_if(all, [](const fs::path& path) {
      std::error_code ec;
      return !fs::exists(path, ec);
    });
    return all;
  }

  bool isOurs(const fs::path& path) { return path == bundled() || isArt(path); }

  std::string themed(const std::string& path, bool light) {
    const fs::path file(path);
    const bool both = file.filename() == "day.jpg" || file.filename() == "night.jpg";
    return both && isArt(file) ? (file.parent_path() / (light ? "day.jpg" : "night.jpg")).string() : path;
  }

  bool isPicture(const fs::path& path) { return DirectoryScanner::isImagePath(path) || isSvg(path); }

  std::vector<std::string> pictureExtensions() { return DirectoryScanner::imageExtensionFilter(true); }

  bool mayMove(const fs::path& path) {
    if (isArt(path)) {
      return true;
    }
    constexpr std::size_t kMost = 16UZ * 1024UZ * 1024UZ; // what live::readSvgFile takes
    std::error_code ec;
    if (!isSvg(path) || fs::file_size(path, ec) > kMost || ec) {
      return false;
    }
    std::ifstream file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    return text.contains("<animate");
  }

  fs::path addedDirectory() {
    if (const char* own = std::getenv("ANDROMEDA_DATA_HOME"); own != nullptr && own[0] != '\0') {
      return fs::path(own) / "backgrounds";
    }
    const std::string base = xdg::dataHome();
    return base.empty() ? fs::path{} : fs::path(base) / "backgrounds";
  }

  bool isAdded(const fs::path& path) {
    const fs::path directory = addedDirectory();
    return !directory.empty() && path.parent_path() == directory;
  }

  std::string displayName(const fs::path& path) {
    if (path == bundled()) {
      return "Andromeda";
    }
    // Its folder names it.
    std::string name = isArt(path) ? path.parent_path().filename().string() : path.filename().string();
    if (isArt(path)) {
      name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    return name;
  }

  std::vector<WallpaperEntry> Shelf::pictures() const {
    std::vector<WallpaperEntry> all = added;
    all.insert(all.end(), shipped.begin(), shipped.end());
    std::ranges::copy_if(folder, std::back_inserter(all), [](const WallpaperEntry& e) { return !e.isDir; });
    return all;
  }

  bool request(WallpaperScanner& scanner, const fs::path& folder, bool flatten) {
    const bool own = scanner.requestScan(packagedDirectory(), false);
    const bool added = scanner.requestScan(addedDirectory(), false);
    return scanner.requestScan(folder, flatten) && own && added;
  }

  bool pending(const WallpaperScanner& scanner, const fs::path& folder, bool flatten) {
    return scanner.scanning(packagedDirectory(), false) || scanner.scanning(addedDirectory(), false)
        || (!folder.empty() && scanner.scanning(folder, flatten));
  }

  Shelf shelf(const WallpaperScanner& scanner, const fs::path& folder, bool flatten) {
    Shelf shelf;
    std::error_code ec;
    for (const fs::path& own : ours()) {
      WallpaperEntry entry{.name = displayName(own), .absPath = own, .live = isArt(own)};
      entry.mtime = fs::last_write_time(own, ec);
      entry.hasMtime = !ec;
      shelf.shipped.push_back(std::move(entry));
    }
    std::ranges::move(filesOf(scanner.cached(packagedDirectory(), false)), std::back_inserter(shelf.shipped));
    shelf.added = filesOf(scanner.cached(addedDirectory(), false));
    const WallpaperScanResult* scan = scanner.cached(folder, flatten);
    if (scan == nullptr) {
      return shelf;
    }
    // By name, or by what the scans saw of the two: no file call on the UI thread.
    const auto isFolder = [&](const fs::path& own) {
      const WallpaperScanResult* other = scanner.cached(own, false);
      return folder == own
          || (other != nullptr && scan->stamp.directory && other->stamp.directory
              && other->stamp.device == scan->stamp.device && other->stamp.inode == scan->stamp.inode);
    };
    const fs::path added = addedDirectory();
    if (isFolder(packagedDirectory()) || isFolder(added)) {
      // Their files are on the shelf already; their folders are not.
      std::ranges::copy_if(scan->entries, std::back_inserter(shelf.folder), [&folder](const WallpaperEntry& e) {
        return e.isDir || e.absPath.parent_path() != folder;
      });
      return shelf;
    }
    std::ranges::copy_if(scan->entries, std::back_inserter(shelf.folder), [&added](const WallpaperEntry& e) {
      return e.absPath.parent_path() != added;
    });
    return shelf;
  }

  Added add(const std::vector<fs::path>& files, const fs::path& folder, const Accept& accept) {
    Added result;
    const fs::path directory = addedDirectory();
    std::error_code ec;
    if (!directory.empty()) {
      fs::create_directories(directory, ec);
    }
    for (const fs::path& file : files) {
      std::error_code typeEc;
      const bool usable = fs::is_regular_file(file, typeEc) && ::access(file.c_str(), R_OK) == 0
          && (accept ? accept(file) : isPicture(file));
      if (!usable || directory.empty()) {
        result.failed.push_back(file);
        continue;
      }
      if (isOurs(file)
          || sameFolder(file.parent_path(), packagedDirectory())
          || sameFolder(file.parent_path(), folder)) {
        result.files.push_back(file);
        continue;
      }
      if (auto copy = copyIn(file, directory)) {
        result.files.push_back(std::move(*copy));
      } else {
        result.failed.push_back(file);
      }
    }
    return result;
  }

} // namespace wallpaper_library
