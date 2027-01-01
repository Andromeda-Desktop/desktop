#include "core/blocking_pool.h"
#include "core/files/wallpaper_scanner.h"
#include "tests/test_deferred.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <latch>
#include <memory>
#include <print>
#include <string>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "wallpaper_scan_symlink_test: {}", message);
      return false;
    }
    return true;
  }

  void touch(const fs::path& path) {
    std::ofstream out(path);
    out << "x";
  }

  std::size_t countNamed(const std::vector<WallpaperEntry>& entries, std::string_view name) {
    return static_cast<std::size_t>(std::ranges::count_if(entries, [name](const WallpaperEntry& e) {
      return e.name == name;
    }));
  }

  // Runs the scan to completion through the main-loop callbacks, the same way the shell drives the scanner. Returns
  // nullptr if no result lands before the deadline.
  const WallpaperScanResult* scanBlocking(WallpaperScanner& scanner, const fs::path& dir) {
    if (scanner.requestScan(dir, true)) {
      return scanner.cached(dir, true);
    }
    runDeferredUntil([&] { return scanner.cached(dir, true) != nullptr; }, std::chrono::seconds(20));
    return scanner.cached(dir, true);
  }

  // Paths under a folder named "hung" are on one mount. Every thread it may take is held until release().
  class HungMount {
  public:
    explicit HungMount(const fs::path& path) {
      BlockingPool::instance().setMountLookup([](std::string_view at) {
        return at.find("/hung/") != std::string_view::npos ? std::string("hung") : std::string();
      });
      for (std::size_t i = 0; i < BlockingPool::kMaxThreadsPerMount; ++i) {
        BlockingPool::instance().run(path, [latches = m_latches] {
          latches->started.count_down();
          latches->released.wait();
        });
      }
    }
    void awaitHeld() { m_latches->started.wait(); }
    void release() { m_latches->released.count_down(); }

  private:
    struct Latches {
      std::latch released{1};
      std::latch started{static_cast<std::ptrdiff_t>(BlockingPool::kMaxThreadsPerMount)};
    };
    std::shared_ptr<Latches> m_latches = std::make_shared<Latches>();
  };

  // No file call runs on the calling thread: with the mount hung, a request answers from the cache alone.
  bool hungMount(const fs::path& dir) {
    fs::create_directories(dir);
    touch(dir / "first.png");
    WallpaperScanner scanner;
    int changes = 0;
    scanner.setOnComplete([&changes] { ++changes; });
    bool ok = expect(scanBlocking(scanner, dir) != nullptr, "first scan did not complete");
    changes = 0;

    {
      HungMount mount(dir);
      mount.awaitHeld();
      const fs::path gone = dir.parent_path() / "gone";
      ok = expect(!scanner.requestScan(gone, true), "a folder was looked for on the calling thread") && ok;
      ok = expect(scanner.cached(gone, true) == nullptr, "an answer came before the folder was looked at") && ok;
      ok = expect(scanner.scanning(gone, true), "a first scan is not pending") && ok;

      touch(dir / "second.png");
      fs::last_write_time(dir, fs::file_time_type::clock::now() + std::chrono::hours(1));
      ok = expect(scanner.requestScan(dir, true), "a changed folder was looked at on the calling thread") && ok;
      ok = expect(!scanner.scanning(dir, true), "a check of a cached folder reads as loading") && ok;
      ok = expect(scanner.cached(dir, true)->entries.size() == 1, "the cached pictures are gone while checked") && ok;
      mount.release();
      ok = expect(runDeferredUntil([&] {
             const WallpaperScanResult* now = scanner.cached(dir, true);
             return now->entries.size() == 2 && scanner.cached(gone, true) != nullptr;
           }),
           "the changed folder was not scanned again") && ok;
      ok = expect(!scanner.cached(gone, true)->stamp.directory, "a missing folder reads as there") && ok;
    }

    // An unchanged folder says nothing: a view that asks again on every answer would never rest.
    changes = 0;
    {
      HungMount mount(dir);
      mount.awaitHeld();
      (void)scanner.requestScan(dir, true);
      HungMount behind(dir);
      mount.release();
      behind.awaitHeld();
      runDeferredUntil([] { return true; });
      ok = expect(changes == 0, "an unchanged folder was reported") && ok;
      behind.release();
    }

    // Dropped while it is checked: it comes again.
    {
      HungMount mount(dir);
      mount.awaitHeld();
      (void)scanner.requestScan(dir, true);
      scanner.invalidate();
      mount.release();
      ok = expect(runDeferredUntil([&] { return scanner.cached(dir, true) != nullptr; }),
                  "a result dropped during its check never came back") && ok;
    }
    return ok;
  }

} // namespace

TEST_MAIN(wallpaper_scan_symlink) {
  const fs::path tempDir = fs::temp_directory_path()
      / ("noctalia-wallpaper-scan-symlink-"
         + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const fs::path root = tempDir / "root";
  const fs::path local = root / "local";
  const fs::path external = tempDir / "external";
  fs::create_directories(local);
  fs::create_directories(external / "nested");

  touch(local / "local.png");
  touch(external / "external.png");
  touch(external / "nested" / "nested.png");

  // The reported setup: a directory symlink sitting next to a real one.
  fs::create_directory_symlink(external, root / "linked");
  // A symlink pointing back at the scan root, which loops without a guard.
  fs::create_directory_symlink(root, external / "nested" / "loop");
  // A second symlink to the same target, which duplicates without a guard.
  fs::create_directory_symlink(external, root / "linked-again");

  bool ok = true;
  {
    WallpaperScanner scanner;
    const WallpaperScanResult* result = scanBlocking(scanner, root);
    ok = expect(result != nullptr, "flatten scan did not complete") && ok;
    if (result != nullptr) {
      ok = expect(countNamed(result->entries, "local.png") == 1, "local image missing or duplicated") && ok;
      ok = expect(countNamed(result->entries, "external.png") == 1, "symlinked image missing or duplicated") && ok;
      ok = expect(countNamed(result->entries, "nested.png") == 1, "image under symlinked subdirectory missing") && ok;
      ok = expect(result->entries.size() == 3, "flatten scan returned unexpected entries") && ok;
    }
  }
  {
    WallpaperScanner scanner;
    for (int i = 0; i < 9; ++i) {
      const fs::path folder = tempDir / ("folder" + std::to_string(i));
      fs::create_directories(folder);
      touch(folder / "picture.png");
      ok = expect(scanBlocking(scanner, folder) != nullptr, "folder scan did not complete") && ok;
    }
    ok = expect(scanner.cached(tempDir / "folder0", true) == nullptr, "a ninth folder must push out the oldest") && ok;
    ok = expect(scanner.cached(tempDir / "folder1", true) != nullptr, "eight folders must stay") && ok;
  }
  ok = hungMount(tempDir / "hung" / "pictures") && ok;

  std::error_code ec;
  fs::remove_all(tempDir, ec);
  if (!ok) {
    return 1;
  }
  std::println("wallpaper_scan_symlink_test: ok");
  return 0;
}
