// The wallpapers every picker shares: Andromeda's own, the added copies and the folder, each listed once.
#include "core/files/wallpaper_library.h"
#include "shell/editor/picture_list.h"
#include "tests/test_check.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unistd.h>

namespace {
  namespace fs = std::filesystem;
  namespace library = wallpaper_library;

  void write(const fs::path& path, const std::string& bytes) { std::ofstream(path) << bytes; }
  std::string read(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  bool lists(const std::vector<WallpaperEntry>& entries, const fs::path& path) {
    return std::ranges::count(entries, path, &WallpaperEntry::absPath) == 1;
  }

  library::Shelf scan(WallpaperScanner& scanner, const fs::path& folder) {
    if (!library::request(scanner, folder, false)) {
      runDeferredUntil([&] { return !library::pending(scanner, folder, false); }, std::chrono::seconds(20));
    }
    return library::shelf(scanner, folder, false);
  }
} // namespace

TEST_MAIN(wallpaper_library) {
  const fs::path root = fs::temp_directory_path() / std::format("andromeda-wallpaper-library-{}", ::getpid());
  const fs::path usb = root / "usb";
  const fs::path folder = root / "folder";
  fs::create_directories(usb / "again");
  fs::create_directories(folder / "sub");
  ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);

  write(usb / "sea.png", "sea");
  write(usb / "again" / "sea.png", "another sea");
  write(usb / ".hidden.png", "hidden");
  write(usb / "notes.txt", "text");
  fs::permissions(usb / "sea.png", fs::perms::owner_read);
  write(folder / "hill.png", "hill");

  // Copies; a taken name gets a number, the same picture is not kept twice, and what is no picture is refused.
  const auto added = library::add({usb / "sea.png", usb / "again" / "sea.png", usb / "sea.png", usb / "notes.txt",
                                   usb / "gone.png", usb / ".hidden.png"},
                                  {});
  const fs::path kept = library::addedDirectory();
  TEST_CHECK(kept == root / "data" / "backgrounds");
  TEST_CHECK((added.files
              == std::vector<fs::path>{kept / "sea.png", kept / "sea 2.png", kept / "sea.png", kept / "hidden.png"}));
  TEST_CHECK((added.failed == std::vector<fs::path>{usb / "notes.txt", usb / "gone.png"}));
  TEST_CHECK(read(kept / "sea.png") == "sea" && read(kept / "sea 2.png") == "another sea");
  TEST_CHECK((fs::status(kept / "sea.png").permissions() & fs::perms::owner_write) != fs::perms::none);
  TEST_CHECK(std::distance(fs::directory_iterator(kept), {}) == 3);
  // The original can go.
  fs::remove_all(usb);
  TEST_CHECK(fs::exists(kept / "sea.png"));
  TEST_CHECK(library::isAdded(kept / "sea.png") && !library::isAdded(folder / "hill.png"));

  // Andromeda's own needs no copy and has a name people know.
  const fs::path own = library::bundled();
  TEST_CHECK(fs::exists(own));
  TEST_CHECK(library::displayName(own) == "Andromeda");
  TEST_CHECK((library::add({own}, {}).files == std::vector<fs::path>{own}));
  // So does a live one of our own, which has a day and a night.
  const fs::path sakura = own.parent_path() / "live" / "sakura" / "day.jpg";
  const fs::path galaxy = own.parent_path() / "live" / "galaxy" / "still.jpg";
  TEST_CHECK((library::ours() == std::vector<fs::path>{own, sakura, galaxy}));
  // One without a night stays what it is.
  TEST_CHECK(library::displayName(galaxy) == "Galaxy" && library::isArt(galaxy));
  TEST_CHECK(library::themed(galaxy.string(), true) == galaxy.string());
  TEST_CHECK(library::displayName(sakura) == "Sakura" && library::mayMove(sakura) && library::isArt(sakura));
  TEST_CHECK(library::themed(sakura.string(), false) == (sakura.parent_path() / "night.jpg").string());
  TEST_CHECK(library::themed((sakura.parent_path() / "night.jpg").string(), true) == sakura.string());
  TEST_CHECK(library::themed(own.string(), false) == own.string());
  TEST_CHECK((library::add({sakura}, {}).files == std::vector<fs::path>{sakura}));
  // Also by another name of the assets' folder, but not a file of the user's that is called the same.
  fs::create_directory_symlink(own.parent_path(), root / "linked");
  TEST_CHECK(library::isArt(root / "linked" / "live" / "sakura" / "day.jpg"));
  fs::create_directories(root / "live" / "sakura");
  write(root / "live" / "sakura" / "day.jpg", "a picture");
  TEST_CHECK(!library::isArt(root / "live" / "sakura" / "day.jpg"));
  // A picture of the listed folder is set from there: a copy would show it twice.
  TEST_CHECK((library::add({folder / "hill.png"}, folder).files == std::vector<fs::path>{folder / "hill.png"}));

  WallpaperScanner scanner;
  const auto shelf = scan(scanner, folder);
  TEST_CHECK(lists(shelf.shipped, own) && lists(shelf.shipped, sakura));
  TEST_CHECK(shelf.added.size() == 3 && lists(shelf.added, kept / "sea 2.png"));
  TEST_CHECK(shelf.folder.size() == 2 && lists(shelf.folder, folder / "hill.png"));
  // The pickers mark what moves.
  write(folder / "waves.SVG", "<svg><g><animateTransform/></g></svg>");
  write(folder / "still.svg", "<svg/>");
  WallpaperScanner again;
  const auto moving = scan(again, folder).folder;
  TEST_CHECK(lists(moving, folder / "waves.SVG") && lists(moving, folder / "still.svg"));
  TEST_CHECK(std::ranges::count(moving, true, &WallpaperEntry::live) == 1);
  TEST_CHECK(library::mayMove(folder / "waves.SVG") && !library::mayMove(own));
  // Folders are no pictures.
  TEST_CHECK(lists(shelf.pictures(), folder / "hill.png") && !lists(shelf.pictures(), folder / "sub"));

  // The added ones as the chosen folder are listed once; a folder that is gone takes nothing else along.
  TEST_CHECK(scan(scanner, kept).folder.empty());
  TEST_CHECK(lists(scan(scanner, kept).pictures(), kept / "sea.png"));
  // Also when it is chosen by another name.
  fs::create_directory_symlink(kept, root / "kept-link");
  TEST_CHECK(scan(scanner, root / "kept-link").folder.empty());
  TEST_CHECK(lists(scan(scanner, root / "gone").pictures(), own));

  // The lock screen editor lists the same, by kind.
  write(folder / "waves.mp4", "video");
  using editor::PictureKind;
  const auto shows = [](const auto& items, const fs::path& path, PictureKind kind) {
    return std::ranges::count_if(items, [&](const editor::PictureEntry& entry) {
             return entry.value == path.string() && entry.kind == kind;
           }) == 1;
  };
  const auto lock = editor::pictureList(folder, true);
  TEST_CHECK(shows(lock, kept / "sea.png", PictureKind::Photo) && shows(lock, folder / "hill.png", PictureKind::Photo));
  TEST_CHECK(shows(lock, folder / "waves.mp4", PictureKind::Live) && shows(lock, folder / "waves.SVG", PictureKind::Live));
  // Photos, then what moves, then the colours.
  TEST_CHECK(std::ranges::is_sorted(lock, {}, &editor::PictureEntry::kind));
  TEST_CHECK(lock.back().kind == PictureKind::Colour && lock.back().value == "color:#000000");
  // The desktop plays no videos.
  const auto desktop = editor::pictureList(folder, false);
  TEST_CHECK(!shows(desktop, folder / "waves.mp4", PictureKind::Live) && desktop.size() + 1 == lock.size());

  fs::remove_all(root);
  return 0;
}
