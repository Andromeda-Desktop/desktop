#include "folder_sizes.h"
#include "tests/test_main.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;
  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++g_failures;
    }
  }
  void fill(const fs::path& file, std::size_t bytes) { std::ofstream(file) << std::string(bytes, 'x'); }
} // namespace

TEST_MAIN(folder_sizes) {
  using namespace std::chrono_literals;
  char dir[] = "/tmp/folder-sizes-XXXXXX";
  const fs::path root = ::mkdtemp(dir);
  fs::create_directories(root / "a/b/c");
  fill(root / "one", 100);
  fill(root / "a/two", 20);
  fill(root / "a/b/c/.three", 3);
  const std::atomic<bool> go{false};
  expect(FolderSizes::count(root, go, 10s) == 123, "files at every depth count, hidden ones too");
  fs::create_hard_link(root / "one", root / "a/again");
  expect(FolderSizes::count(root, go, 10s) == 123, "a file with two links counts once");
  fs::create_symlink("/usr", root / "a/link");
  expect(FolderSizes::count(root, go, 10s) == 123, "a link to a folder is not followed");
  fs::create_directory(root / "empty");
  expect(FolderSizes::count(root / "empty", go, 10s) == 0, "an empty folder holds nothing");
  const std::atomic<bool> stop{true};
  expect(!FolderSizes::count(root, stop, 10s).has_value(), "a stopped count gives no size");
  expect(!FolderSizes::count(root, go, -1ms).has_value(), "a count that takes too long gives no size");
  expect(!FolderSizes::count("/proc", go, 10s).has_value(), "/proc is not counted");
  expect(!FolderSizes::count(root / "gone", go, 10s).has_value(), "a missing folder has no size");
  fs::remove_all(root);
  return g_failures == 0 ? 0 : 1;
}
