// A folder's view is written on a worker: it reads back at once, also while the write waits, and the newest one wins.
#include "core/blocking_pool.h"
#include "tests/test_main.h"
#include "view_store.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "view_store_test: {}", what);
      ++failures;
    }
  }
} // namespace

TEST_MAIN(view_store) {
  char tmpl[] = "/tmp/files-views-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  const fs::path folder = root / "folder";
  fs::create_directories(folder);

  // Every job of the folder counts against one mount; with its threads held, a write stays queued.
  BlockingPool::instance().setMountLookup([](std::string_view) { return std::string("held"); });
  std::promise<void> release;
  const std::shared_future<void> released = release.get_future().share();
  for (std::size_t i = 0; i < BlockingPool::kMaxThreadsPerMount; ++i) {
    BlockingPool::instance().run(folder, [released] { released.wait(); });
  }

  view_store::write(folder, "v=list");
  expect(view_store::read(folder) == "v=list", "a queued write is not read back");
  view_store::write(folder, "v=columns");
  expect(view_store::read(folder) == "v=columns", "the second of two queued writes is not read back");
  expect(!view_store::flush(std::chrono::milliseconds(0)), "a queued write counts as written");

  release.set_value();
  expect(view_store::flush(std::chrono::seconds(10)), "the write never finished");
  // Nothing is pending now, so this comes from the disk.
  expect(view_store::read(folder) == "v=columns", "the newest write is not what was kept");

  view_store::write(folder, "v=gallery");
  expect(view_store::read(folder) == "v=gallery", "a write over a kept one is not read back");
  expect(view_store::flush(std::chrono::seconds(10)), "the second write never finished");
  expect(view_store::read(folder) == "v=gallery", "a later write did not replace the kept one");

  fs::remove_all(root);
  return failures == 0 ? 0 : 1;
}
