#include "core/signal.h"
#include "render/core/texture_manager.h"
#include "render/core/thumbnail_service.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <poll.h>
#include <print>
#include <string>
#include <vector>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "thumbnail_service_test: {}", what);
      ++g_failures;
    }
  }

  // Counts uploads; there is no GPU in the test.
  class FakeTextures final : public TextureManager {
  public:
    int uploads = 0;
    TextureHandle loadFromRgba(const std::uint8_t*, int width, int height, bool) override {
      ++uploads;
      return {.id = TextureId(static_cast<std::uint32_t>(uploads)), .width = width, .height = height};
    }
    TextureHandle loadFromRaw(const std::uint8_t*, std::size_t, int, int, int, PixmapFormat, bool) override { return {}; }
    TextureHandle loadFromPixels(const std::uint8_t*, int, int, TextureDataFormat, TextureFilter, bool) override {
      return {};
    }
    TextureHandle createEmpty(int, int, TextureDataFormat, TextureFilter) override { return {}; }
    bool replace(TextureHandle&, const std::uint8_t*, int, int, TextureDataFormat, TextureFilter, bool) override {
      return false;
    }
    bool updateSubImage(TextureHandle&, const std::uint8_t*, int, int, int, int, TextureDataFormat) override {
      return false;
    }
    TextureHandle importDmabuf(const DmabufImage&) override { return {}; }
    void setFilter(TextureId, TextureFilter) override {}
    int submittedWorkFence() override { return -1; }
    void unload(TextureHandle& handle) override { handle = {}; }
    void cleanup() override {}
    void abandonGpuResources() noexcept override {}
    void probeExtensions() override {}
  };

  // Holds "running" until opened and records the order of the work.
  struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool open = false;
    bool entered = false;
    std::vector<std::string> calls;
  };
} // namespace

TEST_MAIN(thumbnail_service) {
  Gate gate;
  FakeTextures textures; // outlives the service, which unloads its textures on destruction
  ThumbnailService service(
      [&gate](const std::string& path, int) {
        std::unique_lock lock(gate.mutex);
        gate.calls.push_back(path);
        if (path == "running") {
          gate.entered = true;
          gate.cv.notify_all();
          gate.cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate.open; });
        }
        return std::optional<thumbnail_pipeline::Pixels>(thumbnail_pipeline::Pixels{.rgba = {1, 2, 3, 255}, .width = 1, .height = 1});
      },
      1
  );

  (void)service.acquire("running");
  {
    std::unique_lock lock(gate.mutex);
    expect(gate.cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate.entered; }), "the worker takes the first request");
  }
  (void)service.acquire("queued");
  (void)service.acquire("p1", ThumbnailService::kDefaultTargetPx, ThumbnailService::Priority::Prefetch);
  (void)service.acquire("p2", ThumbnailService::kDefaultTargetPx, ThumbnailService::Priority::Prefetch);
  (void)service.acquire("p2", ThumbnailService::kDefaultTargetPx, ThumbnailService::Priority::Visible);
  service.release("queued");
  service.release("running");
  bool p1Ready = false;
  auto ready = service.subscribeReady("p1", [&](const std::string&, TextureHandle) { p1Ready = true; });
  (void)service.acquire("after");
  {
    std::scoped_lock lock(gate.mutex);
    gate.open = true;
  }
  gate.cv.notify_all();

  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!p1Ready && std::chrono::steady_clock::now() < until) {
    std::vector<pollfd> fds;
    const std::size_t start = service.addPollFds(fds);
    ::poll(fds.data(), fds.size(), 100);
    service.dispatch(fds, start);
    (void)service.uploadPending(textures);
  }
  expect(p1Ready, "the last request arrives");

  std::vector<std::string> calls;
  {
    std::scoped_lock lock(gate.mutex);
    calls = gate.calls;
  }
  expect(calls == std::vector<std::string>{"running", "p2", "after", "p1"},
         "a released queued request never runs, a Visible acquire lifts a Prefetch one");
  expect(textures.uploads == 3, "the released running request is not uploaded: " + std::to_string(textures.uploads));
  expect(service.peek("running").id.value() == 0, "the released running request has no texture");

  // A reload while the decode runs (the file changed under it, as a gallery rotate does) ends with the new pixels.
  Gate held;
  int version = 1; // the width the next decode reads; guarded by held.mutex
  FakeTextures reloadTextures;
  ThumbnailService reloading(
      [&held, &version](const std::string&, int) {
        std::unique_lock lock(held.mutex);
        const int width = version;
        held.entered = true;
        held.cv.notify_all();
        held.cv.wait_for(lock, std::chrono::seconds(3), [&] { return held.open; });
        return std::optional<thumbnail_pipeline::Pixels>(
            thumbnail_pipeline::Pixels{.rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * 4, 255),
                                       .width = width, .height = 1});
      },
      1
  );
  (void)reloading.acquire("photo");
  {
    std::unique_lock lock(held.mutex);
    expect(held.cv.wait_for(lock, std::chrono::seconds(3), [&] { return held.entered; }), "the worker takes the photo");
    version = 2;
  }
  reloading.reload("photo");
  {
    std::scoped_lock lock(held.mutex);
    held.open = true;
  }
  held.cv.notify_all();
  const auto reloadUntil = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (reloading.peek("photo").width != 2 && std::chrono::steady_clock::now() < reloadUntil) {
    std::vector<pollfd> fds;
    const std::size_t start = reloading.addPollFds(fds);
    ::poll(fds.data(), fds.size(), 100);
    reloading.dispatch(fds, start);
    (void)reloading.uploadPending(reloadTextures);
  }
  expect(reloading.peek("photo").width == 2,
         "a reload during the decode shows the changed file: width " + std::to_string(reloading.peek("photo").width));

  // A window rebuild releases a thumbnail and acquires it again in one loop turn: it keeps its texture, no new decode.
  int decodes = 0;
  FakeTextures keptTextures;
  ThumbnailService kept(
      [&decodes](const std::string&, int) {
        ++decodes;
        return std::optional<thumbnail_pipeline::Pixels>(thumbnail_pipeline::Pixels{.rgba = {1, 2, 3, 255}, .width = 1, .height = 1});
      },
      1
  );
  const auto turn = [&](int timeoutMs) {
    std::vector<pollfd> fds;
    const std::size_t start = kept.addPollFds(fds);
    ::poll(fds.data(), fds.size(), timeoutMs);
    kept.dispatch(fds, start);
    (void)kept.uploadPending(keptTextures);
  };
  (void)kept.acquire("photo");
  const auto keptUntil = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (kept.peek("photo").id.value() == 0 && std::chrono::steady_clock::now() < keptUntil) {
    turn(100);
  }
  kept.release("photo");
  const TextureHandle again = kept.acquire("photo");
  turn(0);
  expect(again.id.value() != 0 && kept.peek("photo").id.value() == again.id.value() && decodes == 1,
         "a release and acquire in one turn keeps the texture: decodes " + std::to_string(decodes));
  kept.release("photo");
  turn(0);
  expect(kept.peek("photo").id.value() == 0, "a release with no acquire in its turn drops the texture");

  // A window goes away while its picture is being read, and comes back after: the picture is read again.
  Gate away;
  FakeTextures awayTextures;
  ThumbnailService returning(
      [&away](const std::string& path, int) {
        std::unique_lock lock(away.mutex);
        away.calls.push_back(path);
        away.entered = true;
        away.cv.notify_all();
        away.cv.wait_for(lock, std::chrono::seconds(3), [&] { return away.open; });
        return std::optional<thumbnail_pipeline::Pixels>(thumbnail_pipeline::Pixels{.rgba = {1, 2, 3, 255}, .width = 1, .height = 1});
      },
      1
  );
  const auto returningTurn = [&] {
    std::vector<pollfd> fds;
    const std::size_t start = returning.addPollFds(fds);
    const bool woken = ::poll(fds.data(), fds.size(), 3000) > 0;
    returning.dispatch(fds, start);
    return woken;
  };
  (void)returning.acquire("video");
  {
    std::unique_lock lock(away.mutex);
    expect(away.cv.wait_for(lock, std::chrono::seconds(3), [&] { return away.entered; }), "the worker takes the video");
  }
  returning.release("video");
  expect(returningTurn(), "the release wakes the loop");
  {
    std::scoped_lock lock(away.mutex);
    away.open = true;
  }
  away.cv.notify_all();
  expect(returningTurn(), "the result nobody waits for wakes the loop");
  (void)returning.acquire("video");
  const auto returningUntil = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (returning.peek("video").id.value() == 0 && std::chrono::steady_clock::now() < returningUntil) {
    std::vector<pollfd> fds;
    const std::size_t start = returning.addPollFds(fds);
    ::poll(fds.data(), fds.size(), 100);
    returning.dispatch(fds, start);
    (void)returning.uploadPending(awayTextures);
  }
  expect(returning.peek("video").id.value() != 0, "a picture released while it was read shows when it is wanted again");

  // Scrolled out of sight and back: no second decode, until the idle cutoff passes the release or the file changes.
  int looks = 0;
  FakeTextures scrolledTextures;
  Signal<std::chrono::steady_clock::time_point> expiry;
  constexpr int kSide = 1024; // 4 MiB each: eight fill what stays
  ThumbnailService scrolled(
      [&looks](const std::string&, int) {
        ++looks;
        return std::optional<thumbnail_pipeline::Pixels>(
            thumbnail_pipeline::Pixels{.rgba = std::vector<std::uint8_t>(kSide * kSide * 4), .width = kSide, .height = kSide}
        );
      },
      1
  );
  scrolled.keepReleasedUntil(expiry);
  const auto scrolledTurn = [&](int timeoutMs) {
    std::vector<pollfd> fds;
    const std::size_t start = scrolled.addPollFds(fds);
    ::poll(fds.data(), fds.size(), timeoutMs);
    scrolled.dispatch(fds, start);
    (void)scrolled.uploadPending(scrolledTextures);
  };
  const auto show = [&](const std::string& name) {
    (void)scrolled.acquire(name);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!scrolled.peek(name).valid() && std::chrono::steady_clock::now() < until) {
      scrolledTurn(100);
    }
    scrolled.release(name);
    scrolledTurn(0);
  };
  show("top");
  expect(scrolled.acquire("top").valid() && looks == 1, "a picture back in sight needs no second decode");
  scrolled.release("top");
  scrolledTurn(0);
  scrolled.reload("top");
  show("top");
  expect(looks == 2, "a picture that changed out of sight is decoded again: " + std::to_string(looks));
  const auto beforeRows = std::chrono::steady_clock::now();
  for (int i = 0; i < 8; ++i) {
    show("row" + std::to_string(i));
  }
  expect(!scrolled.peek("top").valid() && scrolled.peek("row0").valid(), "past the room only the oldest release goes");
  expiry.emit(beforeRows);
  expect(scrolled.peek("row0").valid(), "a cutoff before the release keeps the texture");
  (void)scrolled.acquire("row7");
  expiry.emit(std::chrono::steady_clock::now());
  expect(!scrolled.peek("row0").valid() && scrolled.peek("row7").valid(), "idle frees what nobody shows, and only that");

  // Two windows share the service and one lays out before the wakeup arrives: both still learn of the upload.
  int wakes = 0;
  auto wake = kept.subscribePendingUpload([&wakes] { ++wakes; });
  const std::uint64_t before = kept.uploadRevision();
  (void)kept.acquire("early");
  const auto earlyUntil = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!kept.uploadPending(keptTextures) && std::chrono::steady_clock::now() < earlyUntil) {
    std::this_thread::yield();
  }
  expect(kept.uploadRevision() == before + 1, "an upload raises the revision once");
  turn(100);
  expect(wakes == 1, "an upload ahead of its wakeup still wakes the listeners: " + std::to_string(wakes));

  // Videos wait for another process, all of them at once: a photo asked for meanwhile still shows.
  Gate daemon;
  FakeTextures askedTextures;
  int asking = 0;
  int mostAsking = 0;
  std::vector<std::string> asked; // these four guarded by daemon.mutex
  ThumbnailService shared(
      [](const std::string& path, int) -> std::optional<thumbnail_pipeline::Pixels> {
        if (path.starts_with("clip")) {
          return std::nullopt;
        }
        return thumbnail_pipeline::Pixels{.rgba = {1, 2, 3, 255}, .width = 1, .height = 1};
      },
      2,
      [&](const std::string& path, int) -> std::optional<thumbnail_pipeline::Pixels> {
        std::unique_lock lock(daemon.mutex);
        asked.push_back(path);
        mostAsking = std::max(mostAsking, ++asking);
        daemon.entered = true;
        daemon.cv.notify_all();
        daemon.cv.wait_for(lock, std::chrono::seconds(10), [&] { return daemon.open; });
        --asking;
        return path == "clip4" ? std::nullopt
                               : std::optional(thumbnail_pipeline::Pixels{.rgba = {1, 2, 3, 255}, .width = 2, .height = 1});
      }
  );
  const auto sharedUntil = [&](const auto& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done() && std::chrono::steady_clock::now() < until) {
      std::vector<pollfd> fds;
      const std::size_t start = shared.addPollFds(fds);
      ::poll(fds.data(), fds.size(), 100);
      shared.dispatch(fds, start);
      (void)shared.uploadPending(askedTextures);
    }
    return done();
  };
  for (const char* clip : {"clip1", "clip2", "clip3", "clip4", "clip5"}) {
    (void)shared.acquire(clip);
  }
  {
    std::unique_lock lock(daemon.mutex);
    expect(daemon.cv.wait_for(lock, std::chrono::seconds(3), [&] { return daemon.entered; }), "a video goes to the outside work");
  }
  (void)shared.acquire("photo", ThumbnailService::kDefaultTargetPx, ThumbnailService::Priority::Now);
  (void)shared.acquire("neighbour");
  expect(sharedUntil([&] { return shared.peek("photo").id.value() != 0 && shared.peek("neighbour").id.value() != 0; }),
         "photos show while every video waits for the outside work");
  expect(shared.pending("clip1") && shared.pending("clip5"), "a video that waits is not a failed one");
  shared.release("clip5"); // it scrolled away before its turn
  (void)shared.acquire("clip6", ThumbnailService::kDefaultTargetPx, ThumbnailService::Priority::Now);
  (void)shared.acquire("last");
  (void)sharedUntil([&] { return shared.peek("last").id.value() != 0; });
  {
    std::scoped_lock lock(daemon.mutex);
    daemon.open = true;
  }
  daemon.cv.notify_all();
  expect(sharedUntil([&] {
           return std::ranges::none_of(std::array{"clip1", "clip2", "clip3", "clip4", "clip6"},
                                       [&](const char* clip) { return shared.pending(clip); });
         }), "every video is answered once the outside work goes on");
  expect(shared.peek("clip1").width == 2 && shared.peek("clip4").id.value() == 0, "an outside answer shows, a failed one does not");
  {
    std::scoped_lock lock(daemon.mutex);
    expect(mostAsking == 1, "the outside work runs one request at a time: " + std::to_string(mostAsking));
    expect(asked.size() == 5 && asked[1] == "clip6" && !std::ranges::contains(asked, "clip5"),
           "the outside work takes a Now request next and none that was released");
  }
  return g_failures == 0 ? 0 : 1;
}
