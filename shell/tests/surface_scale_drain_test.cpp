// A surface's scale while its window touches monitors of different scales, and queued surfaces that a callback of an
// earlier one destroys (run it with the address sanitizer to see a use after free).

#include "platform/surface.h"
#include "render/backend/native_egl_window.h"
#include "tests/test_main.h"

#include <functional>
#include <memory>
#include <print>
#include <utility>

namespace {
  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "surface_scale_drain_test: {}", message);
      ++gFailures;
    }
  }

  class FakeSurface final : public Surface {
  public:
    explicit FakeSurface(bool compositorSendsScale = false) : m_viewport(compositorSendsScale) {}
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

    void enterOutput(int scale) { updateOutputScale(scale, static_cast<std::uint32_t>(scale) * 120U); }
    void preferScale(std::uint32_t numerator) { setPreferredScaleNumerator(numerator); }
    void queueCommit() {
      m_uncommitted = true;
      queueStateCommit();
    }
    std::function<void()> onRender;
    std::function<void()> onCommit;

  protected:
    void render() override {
      if (onRender) {
        onRender();
      }
    }
    [[nodiscard]] bool hasNativeSurface() const noexcept override { return true; }
    [[nodiscard]] std::unique_ptr<NativeEglWindow> createNativeWindow() override { return nullptr; }
    [[nodiscard]] bool frameCallbackPending() const noexcept override { return false; }
    void requestFrameCallback() override {}
    void cancelFrameCallback() override {}
    void commitNative() override {
      if (onCommit) {
        onCommit();
      }
    }
    [[nodiscard]] bool takeUncommittedState() noexcept override { return std::exchange(m_uncommitted, false); }
    [[nodiscard]] bool scalesByViewport() const noexcept override { return m_viewport; }
    void applyNativeScale() override {}

  private:
    bool m_viewport;
    bool m_uncommitted = false;
  };

  void drain() {
    for (int i = 0; i < 4 && (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()); ++i) {
      Surface::drainPendingFrameWork();
      Surface::drainPendingRenders();
    }
  }
} // namespace

TEST_MAIN(surface_scale_drain) {
  {
    FakeSurface surface(true);
    surface.initialize();
    surface.enterOutput(2);
    surface.preferScale(240);
    surface.enterOutput(1); // overlaps a second monitor and comes back: the compositor's scale never changed
    expect(surface.effectiveBufferScale() == 2.0F, "touching a monitor of a lower scale dropped the compositor's scale");
    surface.preferScale(120);
    expect(surface.effectiveBufferScale() == 1.0F, "a new scale from the compositor was not taken");
  }
  {
    FakeSurface surface(false);
    surface.initialize();
    surface.enterOutput(2);
    expect(surface.effectiveBufferScale() == 2.0F, "without a compositor scale the monitor's counts");
    surface.enterOutput(1);
    expect(surface.effectiveBufferScale() == 1.0F, "without a compositor scale the last monitor entered counts");
  }
  drain();
  {
    int renders = 0;
    auto first = std::make_unique<FakeSurface>();
    auto second = std::make_unique<FakeSurface>();
    auto third = std::make_unique<FakeSurface>();
    first->onRender = [&] { second.reset(); };
    second->onRender = [&] { ++renders; };
    third->onRender = [&] { ++renders; };
    for (auto* surface : {first.get(), second.get(), third.get()}) {
      surface->initialize();
      surface->requestRedraw();
    }
    drain();
    expect(second == nullptr && renders >= 1, "the surfaces after a destroyed one were not rendered");
    int commits = 0;
    first->onRender = {};
    third->onRender = {};
    drain();
    auto fourth = std::make_unique<FakeSurface>();
    fourth->initialize();
    drain();
    first->onCommit = [&] { fourth.reset(); };
    third->onCommit = [&] { ++commits; };
    first->queueCommit();
    fourth->queueCommit();
    third->queueCommit();
    drain();
    expect(fourth == nullptr && commits == 1, "a commit after a destroyed surface's was lost");
  }
  return gFailures == 0 ? 0 : 1;
}
