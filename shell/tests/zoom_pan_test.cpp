// Zoom and pan of a picture: a repeated step goes on from the scale on screen, the point under the pointer stays, and a
// layout or a zoom under a running pan does not stop it.

#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/scene/node.h"
#include "ui/controls/zoom_pan.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <print>
#include <string_view>

namespace {

  int gFailures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "zoom_pan_test: {}", message);
      ++gFailures;
    }
  }

  // An 800 x 600 picture in a 400 x 300 view.
  struct Bench {
    AnimationManager frames;
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
    Node owner;
    ZoomPan pan{owner, [] {}};

    Bench() {
      frames.tickAt(time);
      owner.setAnimationManager(&frames);
      pan.setLimits(0.5F, 8.0F);
      pan.setPlace({.scale = 1.0F});
      pan.layout(800.0F, 600.0F, 400.0F, 300.0F);
    }
    void frame() { frames.tickAt(time += std::chrono::milliseconds(8)); }
    void rest() {
      for (int i = 0; i < 1000 && frames.hasActive(); ++i) {
        frame();
      }
    }
    // Where the picture's point at the fraction (x, y) shows.
    [[nodiscard]] float shownX(float x) const { return pan.box().x + x * pan.box().width; }
    [[nodiscard]] float pointX(float viewX) const { return (viewX - pan.box().x) / pan.box().width; }
    void drag(float pxPerSecond, int events) {
      pan.grab();
      for (int i = 0; i < events; ++i) {
        InputClock::now += 8;
        pan.drag(pxPerSecond * 0.008F, 0.0F);
      }
    }
  };

  void stepsRunTogether() {
    Bench bench;
    const float point = bench.pointX(300.0F);
    bench.pan.zoomTo(bench.pan.target() * 1.25F, 300.0F, 100.0F);
    float before = bench.pan.scale();
    float grown = 0.0F;
    for (int i = 0; i < 6; ++i) {
      bench.frame();
      grown = bench.pan.scale() - before;
      before = bench.pan.scale();
    }
    bench.pan.zoomTo(bench.pan.target() * 1.25F, 300.0F, 100.0F);
    expect(bench.pan.scale() == before, "a second step must not move the picture by itself");
    bench.frame();
    expect(bench.pan.scale() - before > grown * 0.8F, "a second step must go on at the speed of the first");
    expect(std::abs(bench.shownX(point) - 300.0F) < 0.1F, "the point under the pointer must stay there");
    bench.rest();
    expect(std::abs(bench.pan.scale() - 1.5625F) < 0.0001F, "two steps must add up");
    expect(std::abs(bench.shownX(point) - 300.0F) < 0.1F, "the point under the pointer must stay there to the end");
  }

  void fitFollowsTheView() {
    Bench bench;
    bench.pan.fit();
    bench.rest();
    expect(bench.pan.scale() == 0.5F && bench.pan.box().x == 0.0F, "fit must show the whole picture");
    bench.pan.layout(800.0F, 600.0F, 600.0F, 300.0F);
    expect(bench.pan.box().x == 100.0F && bench.pan.box().width == 400.0F, "a fitted picture must stay in the middle");
    bench.pan.layout(800.0F, 600.0F, 800.0F, 600.0F);
    expect(bench.pan.scale() == 1.0F, "a fitted picture must grow with its view");
  }

  void aLayoutDoesNotStopAGlide() {
    Bench bench;
    bench.drag(-600.0F, 6);
    bench.pan.release();
    bench.frame();
    const float before = bench.pan.place().x;
    bench.frame();
    const float step = bench.pan.place().x - before;
    bench.pan.layout(808.0F, 606.0F, 400.0F, 300.0F);
    expect(std::abs(bench.pan.place().x - before - step) < 0.0001F, "a layout must keep the view's middle");
    const float laidOut = bench.pan.place().x;
    bench.frame();
    expect(bench.pan.place().x - laidOut > step * 0.8F, "a glide must go on through a layout");
    bench.rest();
    expect(bench.pan.place().x > laidOut + 0.03F, "a glide must run its course after a layout");
  }

  void aPinchGivesPastItsLimit() {
    Bench bench;
    bench.pan.pinchBegin();
    bench.pan.pinch(0.25, 200.0F, 150.0F);
    expect(bench.pan.scale() < 0.5F && bench.pan.scale() > 0.25F, "a pinch must give a little past its limit");
    bench.pan.pinchEnd(false, 200.0F, 150.0F);
    bench.rest();
    expect(bench.pan.scale() == 0.5F, "a pinch past its limit must come back to it");
    expect(bench.pan.box().x == 0.0F && bench.pan.box().y == 0.0F, "a picture as large as its view must fill it");
  }

  void aDragEndsAtTheEdge() {
    Bench bench;
    bench.drag(2000.0F, 40);
    expect(bench.pan.box().x > 0.0F && bench.pan.box().x < 400.0F, "a drag past an edge must give");
    bench.pan.release();
    bench.rest();
    expect(bench.pan.box().x == 0.0F, "the picture must come back to its edge");
  }

} // namespace

TEST_MAIN(zoom_pan) {
  stepsRunTogether();
  fitFollowsTheView();
  aLayoutDoesNotStopAGlide();
  aPinchGivesPastItsLimit();
  aDragEndsAtTheEdge();
  return gFailures == 0 ? 0 : 1;
}
