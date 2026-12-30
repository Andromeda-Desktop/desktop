// What a surface that presented nothing for the rest delay does: it parks without focus or out of sight, keeps a buffer
// with focus, and draws again when a capture watches it hidden. Takes one rest delay (run it with the address sanitizer
// for the surface destroyed while its timer waits).

#include "core/timer_manager.h"
#include "platform/surface.h"
#include "render/backend/native_egl_window.h"
#include "tests/test_main.h"

#include <chrono>
#include <memory>
#include <poll.h>
#include <print>

namespace {
  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "surface_rest_test: {}", message);
      ++gFailures;
    }
  }

  class FakeSurface final : public Surface {
  public:
    FakeSurface() {
      setParkedCallback([this] { ++parks; });
    }
    bool initialize() override {
      setRunning(true);
      onConfigure(64, 64);
      return true;
    }
    void setInputRegion(const std::vector<InputRect>& /*rects*/) override {}
    void setOpaqueRegion(const std::vector<InputRect>& /*rects*/) override {}
    void setBlurRegion(const std::vector<InputRect>& /*rects*/) override {}
    void setOpaque(bool /*opaque*/) override {}
    void clearBlurRegion() override {}

    void focus(bool focused) { setFocused(focused); }
    void suspend(bool suspended) { setSuspended(suspended); }
    void present(SurfacePresence presence) { setPresence(presence); }
    void slide(bool moving) { setMoving(moving); }
    int renders = 0;
    int parks = 0;

  protected:
    // A present: a new buffer goes out.
    void render() override {
      ++renders;
      framePresented(std::chrono::steady_clock::now());
    }
    [[nodiscard]] bool hasNativeSurface() const noexcept override { return true; }
    [[nodiscard]] std::unique_ptr<NativeEglWindow> createNativeWindow() override { return nullptr; }
    [[nodiscard]] bool frameCallbackPending() const noexcept override { return false; }
    void requestFrameCallback() override {}
    void cancelFrameCallback() override {}
    void commitNative() override {}
    [[nodiscard]] bool scalesByViewport() const noexcept override { return false; }
    void applyNativeScale() override {}
  };

  void drain() {
    for (int i = 0; i < 4 && (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()); ++i) {
      Surface::drainPendingFrameWork();
      Surface::drainPendingRenders();
    }
  }

  // Runs the timers and the queued frames until `done`; false after 20 s.
  template <typename Done> bool runUntil(Done done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      const int timeout = TimerManager::instance().pollTimeoutMs();
      (void)::poll(nullptr, 0, timeout < 0 ? 10 : timeout);
      TimerManager::instance().tick();
      drain();
    }
    return true;
  }
} // namespace

TEST_MAIN(surface_rest) {
  FakeSurface unfocused;
  FakeSurface focused;
  FakeSurface hidden;
  FakeSurface captured;
  auto destroyed = std::make_unique<FakeSurface>();
  focused.focus(true);
  hidden.focus(true);
  for (auto* surface : {&unfocused, &focused, &hidden, &captured, destroyed.get()}) {
    surface->initialize();
  }
  drain();
  hidden.suspend(true);
  destroyed.reset();
  // Presents after all the others, so their rest delays have run out when it parks.
  FakeSurface last;
  last.initialize();
  drain();

  expect(!unfocused.parked(), "a surface parked before the rest delay");
  expect(runUntil([&] { return last.parked(); }), "a surface without focus never parked");
  expect(unfocused.parked() && unfocused.parks == 1, "a surface without focus kept its buffers");
  expect(!focused.parked() && focused.parks == 0, "the focused surface gave up its buffer");
  expect(hidden.parked(), "a suspended surface with focus kept its buffer");

  // Both slide with their workspace and turn back hidden; only the captured one stays unsuspended.
  for (auto* surface : {&hidden, &captured}) {
    surface->slide(true);
    surface->present(SurfacePresence::Hidden);
  }
  const int hiddenRenders = hidden.renders;
  const int capturedRenders = captured.renders;
  hidden.slide(false);
  captured.slide(false);
  expect(runUntil([&] { return captured.renders > capturedRenders; }), "a hidden surface under capture never drew");
  expect(!captured.parked(), "a surface that drew still counts as parked");
  expect(hidden.renders == hiddenRenders, "a suspended surface drew");

  return gFailures == 0 ? 0 : 1;
}
