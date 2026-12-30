// A picture whose file was missing for a moment (a package update) is read again by retryFailed(): one in use gets its
// texture without being asked for again, one nobody holds comes with the next acquire(), and a read that was under way
// at that moment is repeated when it fails. A file that is still missing fails again.
#include "render/core/async_texture_cache.h"
#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
  namespace fs = std::filesystem;

  void writePicture(const std::string& path) {
    std::ofstream(path) << R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect width="16" height="16"/></svg>)";
  }

  // Waits for a decode to end without taking its result.
  template <typename Cache> void waitForResult(Cache& cache) {
    std::vector<pollfd> fds;
    cache.addPollFds(fds);
    TEST_CHECK(::poll(fds.data(), fds.size(), 5000) > 0);
  }

  template <typename Cache, typename Done> void pumpUntil(Cache& cache, Done&& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      TEST_CHECK(std::chrono::steady_clock::now() < deadline);
      std::vector<pollfd> fds;
      const std::size_t start = cache.addPollFds(fds);
      (void)::poll(fds.data(), fds.size(), 50);
      cache.dispatch(fds, start);
    }
  }

  void iconInUse(AsyncTextureCache& cache, const std::string& path) {
    int failures = 0;
    TextureHandle shown;
    (void)cache.acquire(path, 16);
    const auto ready = cache.subscribeReady(path, 16, false, [&](TextureHandle handle) {
      shown = handle;
      failures += handle.id == 0 ? 1 : 0;
    });
    pumpUntil(cache, [&] { return failures == 1; });
    cache.retryFailed();
    TEST_CHECK(!cache.failed(path, 16));
    pumpUntil(cache, [&] { return failures == 2; });
    TEST_CHECK(cache.failed(path, 16));

    writePicture(path);
    cache.retryFailed();
    pumpUntil(cache, [&] { return shown.id != 0; });
    TEST_CHECK(failures == 2 && !cache.failed(path, 16));
    cache.release(path, 16);
  }

  void iconNobodyHolds(AsyncTextureCache& cache, const std::string& path) {
    (void)cache.acquire(path, 16);
    pumpUntil(cache, [&] { return cache.failed(path, 16); });
    cache.release(path, 16);
    writePicture(path);
    cache.retryFailed();
    (void)cache.acquire(path, 16);
    pumpUntil(cache, [&] { return cache.peek(path, 16).id != 0; });
    cache.release(path, 16);
  }

  void iconReadUnderWay(AsyncTextureCache& cache, const std::string& path) {
    (void)cache.acquire(path, 16);
    waitForResult(cache);
    writePicture(path);
    cache.retryFailed();
    pumpUntil(cache, [&] { return cache.failed(path, 16) || cache.peek(path, 16).id != 0; });
    TEST_CHECK(!cache.failed(path, 16));
    cache.release(path, 16);
  }

  void sharedPicture(SharedTextureCache& cache, const std::string& path, bool underWay) {
    const auto lease = cache.acquire({.path = path}, nullptr, [] {});
    if (underWay) {
      waitForResult(cache);
    } else {
      pumpUntil(cache, [&] { return lease.failed(); });
    }
    writePicture(path);
    cache.retryFailed();
    pumpUntil(cache, [&] { return lease.failed() || lease.texture().valid(); });
    TEST_CHECK(lease.texture().valid());
  }
} // namespace

TEST_MAIN(texture_retry) {
  const fs::path dir = fs::temp_directory_path() / ("texture_retry_test." + std::to_string(::getpid()));
  fs::create_directories(dir);
  GlSharedContext gl;
  gl.initializeSurfaceless();
  {
    AsyncTextureCache icons;
    icons.initialize(&gl);
    iconInUse(icons, dir / "in-use.svg");
    iconNobodyHolds(icons, dir / "unused.svg");
    iconReadUnderWay(icons, dir / "under-way.svg");
    SharedTextureCache pictures;
    pictures.initialize(&gl);
    sharedPicture(pictures, dir / "shared.svg", false);
    sharedPicture(pictures, dir / "shared-under-way.svg", true);
  }
  fs::remove_all(dir);
  return 0;
}
