#include "system/cache_limits.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <array>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/stat.h>

namespace {
  namespace fs = std::filesystem;
  using namespace std::chrono_literals;

  void place(const fs::path& file, std::size_t bytes, std::chrono::sys_seconds lastUse) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << std::string(bytes, 'x');
    const timespec at{.tv_sec = lastUse.time_since_epoch().count(), .tv_nsec = 0};
    const std::array<timespec, 2> times{at, at};
    TEST_CHECK(::utimensat(AT_FDCWD, file.c_str(), times.data(), 0) == 0);
  }
} // namespace

TEST_MAIN(cache_limits) {
  using cache_limits::Entry;
  using Paths = std::vector<fs::path>;
  const std::chrono::sys_seconds now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());

  const std::vector<Entry> entries{
      {.path = "new", .bytes = 100, .lastUse = now - 2h},
      {.path = "old", .bytes = 100, .lastUse = now - 240h},
      {.path = "used", .bytes = 100, .lastUse = now - 10min},
      {.path = "middle", .bytes = 100, .lastUse = now - 48h},
  };
  TEST_CHECK(cache_limits::plan(entries, {.maxBytes = 400}, now).empty());
  TEST_CHECK((cache_limits::plan(entries, {.maxBytes = 250}, now) == Paths{"old", "middle"}));
  TEST_CHECK((cache_limits::plan(entries, {.maxBytes = 0}, now) == Paths{"old", "middle", "new"}));
  TEST_CHECK((cache_limits::plan(entries, {.maxAge = 168h}, now) == Paths{"old"}));
  TEST_CHECK((cache_limits::plan(entries, {.maxBytes = 150, .maxAge = 24h}, now) == Paths{"old", "middle", "new"}));
  TEST_CHECK((cache_limits::plan(entries, {.maxAge = 1s}, now) == Paths{"old", "middle", "new"}));

  char pattern[] = "/tmp/cache-limits-XXXXXX";
  TEST_CHECK(::mkdtemp(pattern) != nullptr);
  const fs::path root = pattern;
  const fs::path base = root / "cache";
  const fs::path folder = base / "andromeda" / "peaks";
  place(folder / "oldest", 600, now - 480h);
  place(folder / "sub" / "older", 600, now - 240h);
  place(folder / "kept", 600, now - 48h);
  place(folder / "fresh", 600, now);
  place(root / "outside" / "file", 600, now - 960h);
  fs::create_symlink(root / "outside" / "file", folder / "link");
  fs::create_directory_symlink(root / "outside", folder / "linked-folder");

  cache_limits::trim(base, "andromeda/peaks", {.maxBytes = 1300}, now);
  TEST_CHECK(!fs::exists(folder / "oldest") && !fs::exists(folder / "sub" / "older"));
  TEST_CHECK(fs::exists(folder / "kept") && fs::exists(folder / "fresh"));
  TEST_CHECK(fs::is_symlink(folder / "link") && fs::is_symlink(folder / "linked-folder"));
  TEST_CHECK(fs::exists(root / "outside" / "file"));

  // A limited folder that is itself a link, or lies behind one, is left alone, and a missing one is no error.
  fs::create_directory_symlink(root / "outside", base / "andromeda" / "gl-programs");
  cache_limits::trim(base, "andromeda/gl-programs", {.maxBytes = 0}, now);
  fs::create_directory_symlink(root, base / "andromeda" / "player");
  cache_limits::trim(base, "andromeda/player/outside", {.maxBytes = 0}, now);
  cache_limits::trim(base, "andromeda/fx-programs", {.maxBytes = 0}, now);
  TEST_CHECK(fs::exists(root / "outside" / "file"));

  fs::remove_all(root);
  return 0;
}
