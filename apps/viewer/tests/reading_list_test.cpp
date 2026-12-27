#include "reading_list.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
} // namespace

int main() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("reading-list-" + std::to_string(getpid()));
  fs::create_directories(dir / "folder.pdf");
  for (const char* name : {"a.pdf", "b.pdf", "c.pdf"}) {
    std::ofstream(dir / name) << "x";
  }
  const std::vector<ReadingEntry> remembered{{.key = "a", .path = dir / "a.pdf", .time = 10},
                                             {.key = "gone", .path = dir / "gone.pdf", .time = 99},
                                             {.key = "b", .path = dir / "b.pdf", .time = 30},
                                             {.key = "folder", .path = dir / "folder.pdf", .time = 98},
                                             {.key = "old", .path = {}, .time = 97},
                                             {.key = "c", .path = dir / "c.pdf", .time = 20}};
  std::vector<fs::path> paths;
  for (const ReadingEntry& entry : remembered) {
    paths.push_back(entry.path);
  }
  const auto gone = goneFiles(paths);
  check("a missing file and a folder are gone", gone.size() == 3 && gone.contains(dir / "gone.pdf") && gone.contains(dir / "folder.pdf"));
  const auto list = readingList(remembered, gone);
  check("the last one read first, without what is gone",
        list.size() == 3 && list[0].key == "b" && list[1].key == "c" && list[2].key == "a");
  fs::remove_all(dir);

  check("no line on the first page", ReadingEntry{.page = 0, .pages = 48}.progress() == 0.0F);
  check("no line for one page", ReadingEntry{.page = 0, .pages = 1}.progress() == 0.0F);
  check("half way", ReadingEntry{.page = 23, .pages = 48}.progress() == 0.5F);
  check("a document that lost pages", ReadingEntry{.page = 60, .pages = 48}.progress() == 1.0F);

  setenv("TZ", "Asia/Kathmandu", 1);
  tzset();
  std::tm at{.tm_min = 30, .tm_hour = 0, .tm_mday = 24, .tm_mon = 11, .tm_year = 126, .tm_isdst = -1};
  const std::time_t now = std::mktime(&at); // half past midnight
  check("a minute ago", readOn(now - 60, now) == ReadOn::Today);
  check("before midnight", readOn(now - 3600, now) == ReadOn::Yesterday);
  check("two days ago", readOn(now - 2 * 86400, now) == ReadOn::ThisWeek);
  check("the same weekday a week ago", readOn(now - 7 * 86400, now) == ReadOn::Earlier);
  check("a clock set back", readOn(now + 3600, now) == ReadOn::Today);

  const CoverGrid wide = CoverGrid::fit(876.0F, 500.0F, 114.0F, 201.0F, 40.0F, 40.0F);
  check("five columns and two rows, edge to edge",
        wide.columns == 5 && wide.rows == 2 && wide.step * 4.0F + 114.0F == 876.0F);
  const CoverGrid tiny = CoverGrid::fit(100.0F, 80.0F, 114.0F, 201.0F, 40.0F, 40.0F);
  check("always one", tiny.columns == 1 && tiny.rows == 1 && tiny.step == 0.0F);
  const CoverGrid huge = CoverGrid::fit(4000.0F, 3000.0F, 114.0F, 201.0F, 40.0F, 40.0F);
  check("never a wall", huge.columns == CoverGrid::kMostColumns && huge.rows == CoverGrid::kMostRows);
  return failures == 0 ? 0 : 1;
}
