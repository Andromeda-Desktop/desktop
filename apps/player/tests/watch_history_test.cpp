#include "watch_history.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "watch_history_test: {}", what);
      ++g_failures;
    }
  }

  std::string names(const std::vector<WatchCard>& cards) {
    std::string out;
    for (const WatchCard& card : cards) {
      out += fs::path(card.path).stem().string() + (card.next ? "+" : "") + " ";
    }
    return out;
  }
} // namespace

int main() {
  const fs::path root = fs::temp_directory_path() / ("watch-history-" + std::to_string(getpid()));
  const fs::path videos = root / "Videos";
  const auto touch = [](const fs::path& file) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "x";
    return file.string();
  };
  const std::string film = touch(videos / "The last ferry.mkv");
  const std::string clip1 = touch(videos / "IMG_1.mp4");
  touch(videos / "IMG_2.mp4");
  const std::string one = touch(videos / "Trip" / "01 Valley.mp4");
  const std::string two = touch(videos / "Trip" / "02 Lake.mp4");
  const std::string ten = touch(videos / "Trip" / "10 Canyon.mp4");
  const std::string making = touch(videos / "Plain" / "Making of.mp4");
  touch(videos / "Plain" / "Trailer.mp4");
  const std::vector<fs::path> plain{videos};
  const auto length = [](const fs::path&) { return 300.0; };
  const auto cards = [&](const WatchHistory& history) { return watchCards(history.entries(), plain, length); };

  WatchHistory history;
  history.note({.path = film, .position = 1800, .length = 6000, .at = 10});
  history.note({.path = one, .position = 60, .length = 200, .at = 20});
  expect(names(cards(history)) == "01 Valley The last ferry ", "the one watched last comes first");
  expect(cards(history)[0].folder == "Trip" && cards(history)[1].folder.empty(), "a folder of no one series has no name on the card");
  history.note({.path = film, .position = 1900, .length = 6000, .at = 30});
  expect(history.entries().size() == 2 && names(cards(history)) == "The last ferry 01 Valley ", "a video has one entry, its newest");

  history.note({.path = one, .position = 200, .length = 200, .at = 40, .done = true});
  auto now = cards(history);
  expect(names(now) == "02 Lake+ The last ferry ", "after a seen video comes the next one of its folder");
  expect(now[0].length == 300.0 && now[0].position == 0.0, "the next one has its length");
  history.note({.path = two, .position = 200, .length = 200, .at = 50, .done = true});
  expect(names(cards(history)) == "10 Canyon+ The last ferry ", "10 comes after 02, and a folder has one next video");
  history.note({.path = ten, .position = 30, .length = 300, .at = 60});
  expect(names(cards(history)) == "10 Canyon The last ferry ", "a next video that was begun is a begun video");
  history.note({.path = ten, .position = 300, .length = 300, .at = 70, .done = true});
  expect(names(cards(history)) == "The last ferry ", "nothing follows the last one");
  history.note({.path = clip1, .position = 9, .length = 9, .at = 80, .done = true});
  history.note({.path = making, .position = 9, .length = 9, .at = 81, .done = true});
  expect(names(cards(history)) == "The last ferry ", "no next video among clips, nor in a folder without numbers");

  const WatchHistory kept = WatchHistory::parse(nlohmann::json::parse(history.json().dump()));
  expect(kept.entries() == history.entries(), "the history reads back as it was written");
  expect(WatchHistory::parse(nlohmann::json::parse(R"([{"path":"/a","pos":3},{"pos":1},"x",{"path":"b"},{"path":"/c","pos":"y"}])")).entries().size() == 1,
         "damaged entries are left out");

  history.hide(film);
  expect(cards(history).empty() && history.find(film)->position == 1900, "a hidden film keeps its place");
  history.note({.path = film, .position = 1950, .length = 6000, .at = 90});
  expect(names(cards(history)) == "The last ferry ", "watched again it is back");
  history.forget(ten);
  expect(names(cards(history)) == "The last ferry 10 Canyon+ ", "the next video is offered again");
  history.hide(ten);
  expect(names(cards(history)) == "The last ferry ", "a next video can be hidden too");

  fs::remove(film);
  expect(cards(history).empty() && history.find(film) != nullptr, "a file that is gone has no card, and its entry waits for the drive");
  touch(film);
  expect(names(cards(history)) == "The last ferry ", "the card is back with the file");

  WatchHistory many;
  for (int i = 0; i < 400; ++i) {
    many.note({.path = "/v" + std::to_string(i), .position = 20, .length = 100, .at = i});
  }
  expect(many.entries().size() == WatchHistory::kMost && many.entries().front().path == "/v399", "the oldest entries go");
  WatchHistory newer = WatchHistory::parse(nlohmann::json::parse(
      R"([{"path":"/a","pos":3,"at":2,"chapter":"two"},{"url":"https://example.org/v","at":1}])"));
  newer.note({.path = "/a", .position = 9, .length = 100, .at = 5});
  const nlohmann::json written = newer.json();
  expect(written.size() == 2 && written[0].value("chapter", "") == "two" && written[0].value("pos", 0.0) == 9.0
             && written[1].value("url", "") == "https://example.org/v",
         "what a newer version wrote about videos stays through a save");

  nlohmann::json over = nlohmann::json::array();
  for (std::size_t i = 0; i <= WatchHistory::kMost; ++i) {
    over.push_back({{"path", "/o" + std::to_string(i)}, {"at", i}});
  }
  expect(WatchHistory::parse(over).find("/o0") == nullptr && WatchHistory::parse(over).entries().size() == WatchHistory::kMost,
         "of a longer list the one watched longest ago goes, wherever it stands");

  expect(WatchHistory::tail(60) == 15.0 && WatchHistory::tail(7200) == 180.0 && std::abs(WatchHistory::tail(2700) - 81.0) < 0.01,
         "credits of a long film count as its end");

  fs::remove_all(root);
  return g_failures == 0 ? 0 : 1;
}
