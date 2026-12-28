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

  WallpaperScanResult scan;
  scan.entries = {
      entry("/pictures/a.png", false, 30), entry("/pictures/c.png", false, 10), entry("/pictures/b.png", false, 20),
      entry("/pictures/sub", true, 40),
  };
  model::Browse browse{.folder = "/pictures", .root = "/pictures"};

  // Favourites lead and are not listed twice; folders lead the rest.
  assert((names(model::visibleEntries(choices, browse, &scan))
          == std::vector<std::string>{"c.png", "z.png", "sub", "a.png", "b.png"}));

  choices.sort = model::SortMode::DateDesc;
  assert((names(model::visibleEntries(choices, browse, &scan))
          == std::vector<std::string>{"c.png", "z.png", "sub", "b.png", "a.png"}));

  choices.sort = model::SortMode::NameDesc;
  browse.filter = "B";
  assert((names(model::visibleEntries(choices, browse, &scan)) == std::vector<std::string>{"sub", "b.png"}));

  browse.filter.clear();
  browse.favoritesOnly = true;
  assert((names(model::visibleEntries(choices, browse, &scan)) == std::vector<std::string>{"z.png", "c.png"}));

  assert(model::nextSortMode(model::SortMode::Random) == model::SortMode::NameAsc);
  assert(model::sortModeFromState(model::sortModeStateValue(model::SortMode::DateAsc)) == model::SortMode::DateAsc);
  assert(model::displayName("color:#112233") == "#112233");
  return 0;
}
