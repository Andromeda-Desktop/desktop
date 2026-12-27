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
  expect(VideoLibrary::group({}, {.root = root, .home = {}, .named = {}}).empty(), "no videos, no groups");
  const auto groups = VideoLibrary::group(
      {file("old.mp4", 1), file("new.mp4", 9), file("Ferry (2019)/Ferry.mkv", 5), file("Trip/10 c.mp4", 2), file("Trip/2 b.mp4", 3),
       file("Trip/1 a.mp4", 1), file("Dark/S01/E02.mkv", 7), file("Dark/S01/E01.mkv", 6)},
      {.root = root, .home = {}, .named = {}}
  );
  expect(show(groups) == "[: new Ferry old][Dark / S01: E01 E02][Trip: 1 a 2 b 10 c]",
         "videos alone first and by date, then folders by their newest video, in the order of the names");
  if (g_failures != 0) {
    std::println(stderr, "{}", show(groups));
  }

  // Found elsewhere: the home folder is as loose as Videos, Downloads and a drive have their names.
  const auto elsewhere = [](const char* path, std::int64_t date) {
    return VideoFile{.path = path, .name = std::filesystem::path(path).stem().string(), .mtimeNs = date};
  };
  const auto all = VideoLibrary::group(
      {elsewhere("/h/Videos/Trip/a.mp4", 1), elsewhere("/h/Videos/Trip/b.mp4", 1), elsewhere("/h/x.mp4", 20), elsewhere("/h/y.mp4", 19),
       elsewhere("/h/Down/a.mp4", 8), elsewhere("/h/Down/b.mp4", 8), elsewhere("/h/Down/Dark/S01/1.mkv", 7), elsewhere("/h/Down/Dark/S01/2.mkv", 7),
       elsewhere("/h/Down/Ferry/1.mkv", 6), elsewhere("/h/Down/Ferry/2.mkv", 6), elsewhere("/mnt/Disk/1.mkv", 5), elsewhere("/mnt/Disk/2.mkv", 5),
       elsewhere("/mnt/Disk/Films/Old/1.mkv", 4), elsewhere("/mnt/Disk/Films/Old/2.mkv", 4), elsewhere("/h/Work/Tour/1.mkv", 3),
       elsewhere("/h/Work/Tour/2.mkv", 3)},
      {.root = "/h/Videos", .home = "/h", .named = {"/h/Down", "/mnt/Disk"}}
  );
  expect(show(all) == "[: x y][Down: a b][Dark / S01: 1 2][Ferry: 1 2][Disk: 1 2][Films / Old: 1 2][Work / Tour: 1 2][Trip: a b]",
         "a title begins below Downloads or the drive");
  if (g_failures != 0) {
    std::println(stderr, "{}", show(all));
  }

  const NameSearch search({{.name = "Björk live", .rest = ""}, {.name = "01 Valley", .rest = "Autumn trip"}, {.name = "Trip", .rest = ""}});
  expect(search.find("bjork") == std::vector<std::size_t>{0}, "accents do not count");
  expect(search.find("valley autumn") == std::vector<std::size_t>{1}, "a folder finds its videos");
  expect(search.find("trip") == (std::vector<std::size_t>{2, 1}), "a name counts more than a folder");
  expect(search.find("  ").empty() && search.find("zzz").empty(), "nothing finds nothing");
  return g_failures == 0 ? 0 : 1;
}
