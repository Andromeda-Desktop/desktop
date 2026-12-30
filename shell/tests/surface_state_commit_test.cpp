// A one-shot protocol command (a compositor animation) on a surface whose frame callback never arrives (a layer surface
// translated off every output) is committed in the loop pass that sent it; a render in that pass carries it with no
// second commit; before the first configure it waits for the first frame's commit; a redraw waiting for that frame
// callback does not hold it.

#include "platform/surface.h"
#include "render/backend/native_egl_window.h"
#include "tests/test_main.h"

#include <memory>
#include <print>
#include <utility>

namespace {
  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "surface_state_commit_test: {}", message);
      ++gFailures;
    }
  }

  class FakeSurface final : public Surface {
  public:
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

    void sendCommand() {
      m_uncommitted = true;
      queueStateCommit();
    }
    [[nodiscard]] int commits() const noexcept { return m_commits; }
    [[nodiscard]] int stateCommits() const noexcept { return m_stateCommits; }

  protected:
    // A present: commits the pending state with the buffer and asks for a callback the compositor never sends.
    void render() override {
      requestFrame();
      m_uncommitted = false;
      ++m_commits;
    }
    [[nodiscard]] bool hasNativeSurface() const noexcept override { return true; }
    [[nodiscard]] std::unique_ptr<NativeEglWindow> createNativeWindow() override { return nullptr; }
    [[nodiscard]] bool frameCallbackPending() const noexcept override { return m_callbackPending; }
    void requestFrameCallback() override { m_callbackPending = true; }
    void cancelFrameCallback() override { m_callbackPending = false; }
    void commitNative() override {
      m_uncommitted = false;
      ++m_commits;
      ++m_stateCommits;
    }
    [[nodiscard]] bool takeUncommittedState() noexcept override { return std::exchange(m_uncommitted, false); }
    [[nodiscard]] bool scalesByViewport() const noexcept override { return false; }
    void applyNativeScale() override {}

  private:
    bool m_callbackPending = false;
    bool m_uncommitted = false;
    int m_commits = 0;
    int m_stateCommits = 0;
  };

  void drain() {
    for (int i = 0; i < 4 && (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()); ++i) {
      Surface::drainPendingFrameWork();
      Surface::drainPendingRenders();
    }
  }
} // namespace

TEST_MAIN(surface_state_commit) {
  {
    FakeSurface surface;
    surface.sendCommand();
    drain();
    expect(surface.commits() == 0, "a command before the first configure committed on its own");
    surface.initialize();
    drain();
    expect(surface.commits() == 1, "the first frame did not carry the command sent before configure");
  }
  {
    FakeSurface surface;
    surface.initialize();
    drain();
    const int afterFirstFrame = surface.commits();
    surface.sendCommand();
    drain();
    expect(surface.commits() == afterFirstFrame + 1, "a command waited for a frame callback that never comes");
    drain();
    expect(surface.commits() == afterFirstFrame + 1, "an idle pass committed again");
  }
  {
    FakeSurface surface;
    surface.initialize();
    surface.sendCommand();
    drain();
    expect(surface.commits() == 1, "a render in the same pass did not carry the command, or it committed twice");
  }
  {
    FakeSurface surface;
    surface.initialize();
    drain();
    surface.sendCommand();
    surface.requestRedraw();
    drain();
    expect(surface.stateCommits() == 1, "a command waited for a redraw whose frame callback may never come");
  }
  return gFailures == 0 ? 0 : 1;
}
