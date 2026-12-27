#include "folder_queue.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(const char* what, const std::vector<std::string>& got, const std::vector<std::string>& want) {
    std::string names;
    std::vector<std::string> shown;
    for (const auto& path : got) {
      shown.push_back(fs::path(path).filename().string());
      names += shown.back() + "; ";
    }
    if (shown != want) {
      std::fprintf(stderr, "%s: got %s\n", what, names.c_str());
      ++failures;
    }
  }
} // namespace

int main() {
  const fs::path dir = fs::temp_directory_path() / ("folder-queue-" + std::to_string(getpid()));
  fs::create_directories(dir / "Extras.mkv"); // a folder, whatever its name says
  for (const char* name : {"Part 10.mkv", "Part 2.MKV", "Part 1.mkv", "Part 3.mp4", ".Part 4.mkv", "Part 2.srt", "Song.mp3"}) {
    std::ofstream(dir / name) << "x";
  }
  mkfifo((dir / "Part 5.mkv").c_str(), 0600);

  const FolderQueue middle = FolderQueue::around(dir / "Part 2.MKV");
  expect("before the second part", middle.before, {"Part 1.mkv"});
  expect("after the second part", middle.after, {"Part 3.mp4", "Part 10.mkv"});
  const FolderQueue last = FolderQueue::around(dir / "Part 10.mkv");
  expect("before the last part", last.before, {"Part 1.mkv", "Part 2.MKV", "Part 3.mp4"});
  expect("after the last part", last.after, {});
  if (!FolderQueue::around(dir / "Song.mp3").empty() || !FolderQueue::around("Part 1.mkv").empty()
      || !FolderQueue::around(dir / "gone" / "Part 1.mkv").empty() || !FolderQueue::around("https://example.org/a.mkv").empty()) {
    std::fprintf(stderr, "only a local video has a folder queue\n");
    ++failures;
  }

  const fs::path many = dir / "many";
  fs::create_directories(many);
  for (int i = 0; i < 500; ++i) {
    std::ofstream(many / ("Clip " + std::to_string(i) + ".mp4")) << "x";
  }
  const FolderQueue cut = FolderQueue::around(many / "Clip 250.mp4");
  if (cut.before.size() != FolderQueue::kMostBefore || cut.after.size() != FolderQueue::kMostAfter
      || !cut.before.back().ends_with("Clip 249.mp4") || !cut.after.front().ends_with("Clip 251.mp4")) {
    std::fprintf(stderr, "a large folder keeps the videos around the opened one\n");
    ++failures;
  }
  fs::remove_all(dir);
  return failures == 0 ? 0 : 1;
}
