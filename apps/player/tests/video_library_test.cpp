#include "video_library.h"

#include <cstdlib>
#include <print>
#include <string>
#include <vector>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "video_library_test: {}", what);
      ++g_failures;
    }
  }

  std::string show(const std::vector<VideoGroup>& groups) {
    std::string out;
    for (const VideoGroup& group : groups) {
      out += "[" + group.title + ":";
      for (const VideoFile& video : group.videos) {
        out += " " + video.name;
      }
      out += "]";
    }
    return out;
  }
} // namespace

int main() {
  const std::filesystem::path root = "/v";
  const auto file = [&](const char* path, std::int64_t date) {
    const std::filesystem::path full = root / path;
    return VideoFile{.path = full, .name = full.stem().string(), .mtimeNs = date};
  };
  expect(VideoLibrary::group({}, root).empty(), "no videos, no groups");
  const auto groups = VideoLibrary::group(
      {file("old.mp4", 1), file("new.mp4", 9), file("Ferry (2019)/Ferry.mkv", 5), file("Trip/10 c.mp4", 2), file("Trip/2 b.mp4", 3),
       file("Trip/1 a.mp4", 1), file("Dark/S01/E02.mkv", 7), file("Dark/S01/E01.mkv", 6)},
      root
  );
  expect(show(groups) == "[: new Ferry old][Dark / S01: E01 E02][Trip: 1 a 2 b 10 c]",
         "videos alone first and by date, then folders by their newest video, in the order of the names");
  if (g_failures != 0) {
    std::println(stderr, "{}", show(groups));
  }

  const NameSearch search({{.name = "Björk live", .rest = ""}, {.name = "01 Valley", .rest = "Autumn trip"}, {.name = "Trip", .rest = ""}});
  expect(search.find("bjork") == std::vector<std::size_t>{0}, "accents do not count");
  expect(search.find("valley autumn") == std::vector<std::size_t>{1}, "a folder finds its videos");
  expect(search.find("trip") == (std::vector<std::size_t>{2, 1}), "a name counts more than a folder");
  expect(search.find("  ").empty() && search.find("zzz").empty(), "nothing finds nothing");
  return g_failures == 0 ? 0 : 1;
}
