#include "wallpaper_model.h"

#include <cassert>
#include <chrono>
#include <string>
#include <vector>

namespace model = wallpaper_model;

namespace {

  WallpaperEntry entry(const std::string& path, bool isDir, int age) {
    WallpaperEntry made;
    made.absPath = path;
    made.name = made.absPath.filename().string();
    made.isDir = isDir;
    made.hasMtime = true;
    made.mtime = std::filesystem::file_time_type{} - std::chrono::seconds(age);
    return made;
  }

  std::vector<std::string> names(const std::vector<WallpaperEntry>& entries) {
    std::vector<std::string> result;
    for (const auto& item : entries) {
      result.push_back(item.name);
    }
    return result;
  }

} // namespace

int main() {
  model::Choices choices;
  choices.all = {"", "", "/pictures/b.png", "/pictures", "/night", ""};
  choices.outputs = {{"DP-1", "DP-1", "/night/n.png", "/day", "/night", ""}};
  choices.favorites = {{"/pictures/c.png", "dark"}, {"/elsewhere/z.png", ""}};

  // A display's own answer, else All Displays; the folder follows Light or Dark.
  assert(choices.selection("DP-1").wallpaper == "/night/n.png");
  assert(choices.selection("HDMI-A-1").wallpaper == "/pictures/b.png");
  assert(choices.folder("") == "/night");
  choices.lightMode = true;
  assert(choices.folder("") == "/pictures");
  assert(choices.favorite("/pictures/c.png")->theme == "dark");
  assert(choices.favorite("/pictures/a.png") == nullptr);

  wallpaper_library::Shelf shelf;
  shelf.folder = {
      entry("/pictures/a.png", false, 30), entry("/pictures/c.png", false, 10), entry("/pictures/b.png", false, 20),
      entry("/pictures/sub", true, 40),
  };
  model::Browse browse{.folder = "/pictures", .root = "/pictures"};

  // Favourites lead and are not listed twice; folders lead the rest.
  assert((names(model::visibleEntries(choices, browse, shelf))
          == std::vector<std::string>{"c.png", "z.png", "sub", "a.png", "b.png"}));

  choices.sort = model::SortMode::DateDesc;
  assert((names(model::visibleEntries(choices, browse, shelf))
          == std::vector<std::string>{"c.png", "z.png", "sub", "b.png", "a.png"}));

  choices.sort = model::SortMode::NameDesc;
  browse.filter = "B";
  assert((names(model::visibleEntries(choices, browse, shelf)) == std::vector<std::string>{"sub", "b.png"}));

  browse.filter.clear();
  browse.source = model::Source::Favorites;
  assert((names(model::visibleEntries(choices, browse, shelf)) == std::vector<std::string>{"z.png", "c.png"}));

  // Added pictures and Andromeda's own come before the folder, and each has a list of its own.
  shelf.added = {entry("/added/mine.png", false, 1)};
  shelf.shipped = {entry("/shipped/own.png", false, 99)};
  choices.sort = model::SortMode::NameAsc;
  browse.source = model::Source::All;
  assert((names(model::visibleEntries(choices, browse, shelf))
          == std::vector<std::string>{"c.png", "z.png", "mine.png", "own.png", "sub", "a.png", "b.png"}));
  browse.source = model::Source::Andromeda;
  assert((names(model::visibleEntries(choices, browse, shelf)) == std::vector<std::string>{"own.png"}));
  browse.source = model::Source::Added;
  assert((names(model::visibleEntries(choices, browse, shelf)) == std::vector<std::string>{"mine.png"}));
  // An open subfolder lists only its own.
  browse.source = model::Source::All;
  browse.folder = "/pictures/sub";
  shelf.folder = {entry("/pictures/sub/d.png", false, 5)};
  assert((names(model::visibleEntries(choices, browse, shelf)) == std::vector<std::string>{"d.png"}));

  // The lock screen has a folder and a picture of its own; without one it shows the desktop's.
  assert(choices.selection(wallpaper_wire::kLockScreen).wallpaper == choices.all.wallpaper);
  choices.lock = model::Selection{wallpaper_wire::kLockScreen, "", "", "/lock", "/lock", ""};
  assert(choices.folder(wallpaper_wire::kLockScreen) == "/lock");
  assert(choices.selection(wallpaper_wire::kLockScreen).wallpaper.empty());
  assert(choices.shown(wallpaper_wire::kLockScreen) == choices.all.wallpaper);
  choices.lock->wallpaper = "/lock/l.png";
  assert(choices.shown(wallpaper_wire::kLockScreen) == "/lock/l.png");

  assert(model::nextSortMode(model::SortMode::Random) == model::SortMode::NameAsc);
  assert(model::sortModeFromState(model::sortModeStateValue(model::SortMode::DateAsc)) == model::SortMode::DateAsc);
  assert(model::displayName("color:#112233") == "#112233");
  return 0;
}
