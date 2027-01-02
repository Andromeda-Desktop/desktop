// Touchpad scrolling through the input dispatcher: tracking, the glide after the fingers lift, the give at an end, and
// a range that changes under a running scroll.

#include "core/input/pointer_axis.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "ui/controls/scroll_view.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <print>
#include <string_view>

namespace {

  int gFailures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "scroll_view_motion_test: {}", message);
      ++gFailures;
    }
  }

  class StubRenderer final : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view, float fontSize, const TextFont&, float, int, TextAlign, TextEllipsize, bool
    ) override {
      return TextMetrics{.bottom = fontSize};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float) override { return TextMetrics{}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  constexpr float kStepMs = 8.0F;
  // The content travels this far per px of a finger scroll event.
  const float kFingerScale = InputArea::PointerData{.axisSource = AxisSource::Finger, .axisValue = 1.0}.scrollDelta(1.0F);

  // A 200 x 200 view over content of a given height, with a finger and a frame clock.
  struct Bench {
    StubRenderer renderer;
    AnimationManager frames;
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
    ScrollView view;
    Node* filler = nullptr;
    InputDispatcher input;

    explicit Bench(float contentHeight, ScrollOrientation orientation = ScrollOrientation::Vertical) {
      frames.tickAt(time);
      view.setAnimationManager(&frames);
      view.setOrientation(orientation);
      view.setViewportPaddingV(0.0F);
      view.setViewportPaddingH(0.0F);
      view.setScrollbarVisible(false);
      view.setSize(200.0F, 200.0F);
      auto node = std::make_unique<Node>();
      filler = view.content()->addChild(std::move(node));
      resize(contentHeight);
      input.setSceneRoot(&view);
      input.pointerEnter(100.0F, 100.0F, 1);
    }

    void resize(float extent) {
      const bool across = view.orientation() == ScrollOrientation::Horizontal;
      filler->setSize(across ? extent : 200.0F, across ? 200.0F : extent);
      view.content()->markLayoutDirty();
      view.layout(renderer);
    }

    // `px`: of the content.
    void finger(float px) {
      InputClock::now += static_cast<std::uint32_t>(kStepMs);
      const std::uint32_t axis =
          view.orientation() == ScrollOrientation::Horizontal ? PointerAxis::Horizontal : PointerAxis::Vertical;
      (void)input.pointerAxis(100.0F, 100.0F, axis, AxisSource::Finger, px / kFingerScale, 0, 0, 0.0F);
    }
    void swipe(float pxPerSecond, int events) {
      for (int i = 0; i < events; ++i) {
        finger(pxPerSecond * kStepMs / 1000.0F);
      }
    }
    // Turns a wheel by `notches` in events of `part` notches, `gapMs` per notch; returns how far the view goes, px.
    float wheel(float notches, float gapMs, float part = 1.0F) {
      const float before = view.scrollOffset();
      const int events = static_cast<int>(std::lround(std::abs(notches) / part));
      for (int i = 0; i < events; ++i) {
        InputClock::now += static_cast<std::uint32_t>(std::lround(gapMs * part));
        const float lines = std::copysign(part, notches);
        (void)input.pointerAxis(100.0F, 100.0F, PointerAxis::Vertical, AxisSource::Wheel, 15.0 * lines, 0,
                                static_cast<std::int32_t>(std::lround(120.0F * lines)), lines);
      }
      rest();
      return view.scrollOffset() - before;
    }
    void lift(std::uint32_t restMs = 8) {
      InputClock::now += restMs;
      InputDispatcher::axisStopped(
          view.orientation() == ScrollOrientation::Horizontal ? PointerAxis::Horizontal : PointerAxis::Vertical
      );
    }
    // One frame; returns the speed it showed, px/s.
    float frame() {
      const float before = view.scrollPosition();
      frames.tickAt(time += std::chrono::milliseconds(static_cast<int>(kStepMs)));
      return (view.scrollPosition() - before) * 1000.0F / kStepMs;
    }
    void rest() {
      for (int i = 0; i < 1000 && frames.hasActive(); ++i) {
        (void)frame();
      }
    }
  };

  void glideOnlySlowsDown() {
    Bench bench(20000.0F);
    bench.swipe(1500.0F, 12);
    expect(std::abs(bench.view.scrollOffset() - 144.0F) < 0.5F, "the view must follow the finger 1:1");
    const float lifted = bench.view.scrollOffset();
    bench.lift();
    float speed = bench.frame();
    expect(std::abs(speed - 1500.0F) < 60.0F, "the first frame after the lift must move at the finger's speed");
    bool slower = true;
    while (bench.frames.hasActive()) {
      const float next = bench.frame();
      slower = slower && next <= speed + 1.0F;
      speed = next;
    }
    expect(slower, "a glide must never speed up");
    const float travel = bench.view.scrollOffset() - lifted;
    expect(travel > 700.0F && travel < 760.0F, "a glide must travel its projected distance");
  }

  void restingFingerDoesNotGlide() {
    Bench bench(20000.0F);
    bench.swipe(1500.0F, 12);
    const float held = bench.view.scrollOffset();
    bench.lift(200);
    bench.rest();
    expect(bench.view.scrollOffset() == held, "a finger that rested before the lift must leave the view there");
  }

  void newFingerCatchesTheGlide() {
    Bench bench(20000.0F);
    bench.swipe(1500.0F, 12);
    bench.lift();
    for (int i = 0; i < 10; ++i) {
      (void)bench.frame();
    }
    const float caught = bench.view.scrollOffset();
    bench.finger(2.0F);
    expect(std::abs(bench.view.scrollOffset() - caught - 2.0F) < 0.01F, "a new finger must take over from the view on screen");
    expect(!bench.frames.hasActive(), "nothing else may move a view a finger holds");
  }

  void endsGiveAndReturn() {
    Bench bench(1000.0F);
    bench.swipe(-1000.0F, 20);
    const float shown = bench.view.scrollPosition();
    expect(shown < -30.0F && shown > -88.0F, "content pulled 160 px past its start must give, but less than the finger");
    expect(bench.view.scrollOffset() == 0.0F, "the reported offset must stay within the range");
    // A layout in the middle of the pull (a clock tick) must not let go of the content.
    bench.view.content()->markLayoutDirty();
    bench.view.layout(bench.renderer);
    expect(std::abs(bench.view.scrollPosition() - shown) < 0.01F, "a layout must keep the give");
    bench.lift(200);
    float worst = 0.0F;
    while (bench.frames.hasActive()) {
      const float before = bench.view.scrollPosition();
      (void)bench.frame();
      worst = std::max(worst, std::abs(bench.view.scrollPosition() - before));
    }
    expect(bench.view.scrollPosition() == 0.0F, "content past its start must return to it");
    expect(worst < 12.0F, "the return must be a motion, not a jump");
  }

  void glideBouncesOffTheEnd() {
    Bench bench(700.0F);
    bench.swipe(2500.0F, 12);
    bench.lift();
    float furthest = 0.0F;
    while (bench.frames.hasActive()) {
      (void)bench.frame();
      furthest = std::max(furthest, bench.view.scrollPosition());
    }
    expect(furthest > 505.0F && furthest < 620.0F, "a glide into the end must overshoot it by its remaining speed");
    expect(bench.view.scrollPosition() == 500.0F, "a glide into the end must rest on it");
  }

  void leavingEndsTheGesture() {
    Bench bench(1000.0F);
    bench.swipe(-1000.0F, 10);
    bench.input.pointerLeave();
    bench.rest();
    expect(bench.view.scrollPosition() == 0.0F, "a pointer that leaves during a pull must not leave the content past its end");
  }

  void shorterContentStopsTheScroll() {
    Bench bench(3000.0F);
    bench.view.scrollBy(2000.0F);
    for (int i = 0; i < 12; ++i) {
      (void)bench.frame();
    }
    bench.resize(900.0F);
    bench.rest();
    expect(bench.view.scrollPosition() == 700.0F, "a running scroll must end inside a range that shrank");
  }

  void jumpToTheEndIsNotPulledBack() {
    Bench bench(3000.0F);
    bench.view.setScrollOffset(2000.0F);
    bench.view.scrollBy(-600.0F);
    (void)bench.frame();
    bench.view.requestScrollToBottom();
    bench.view.layout(bench.renderer);
    bench.rest();
    expect(bench.view.scrollOffset() == 2800.0F, "a jump to the end must end the scroll before it");
  }

  void aStripBringsATileIntoView() {
    Bench bench(3000.0F, ScrollOrientation::Horizontal);
    auto tile = std::make_unique<Node>();
    tile->setParticipatesInLayout(false);
    tile->setSize(50.0F, 50.0F);
    tile->setPosition(1000.0F, 0.0F);
    const Node* wanted = bench.view.content()->addChild(std::move(tile));
    bench.view.requestScrollIntoView(wanted);
    bench.view.layout(bench.renderer);
    expect(bench.view.scrollOffset() == 850.0F, "a strip must go just far enough to show the tile");
  }

  void pagesFollowTheFinger() {
    Bench bench(800.0F, ScrollOrientation::Horizontal);
    bench.view.setPaging(200.0F);
    bench.swipe(500.0F, 10);
    expect(std::abs(bench.view.scrollOffset() - 40.0F) < 0.5F, "a pager must follow the finger 1:1");
    bench.lift();
    bench.rest();
    expect(bench.view.scrollOffset() == 200.0F, "a flick must turn one page");
    bench.swipe(50.0F, 40);
    bench.lift(200);
    bench.rest();
    expect(bench.view.scrollOffset() == 200.0F, "a short slow pull must return to its page");
    bench.swipe(6000.0F, 6);
    bench.lift();
    bench.rest();
    expect(bench.view.scrollOffset() == 400.0F, "a hard flick must still turn only one page");
  }

  void reducedMotionDoesNotGlide() {
    MotionService::instance().setReduced(true);
    Bench bench(20000.0F);
    bench.swipe(1500.0F, 12);
    const float lifted = bench.view.scrollOffset();
    bench.lift();
    bench.rest();
    expect(bench.view.scrollOffset() == lifted, "reduced motion must not glide");
    MotionService::instance().setReduced(false);
  }

  void fastWheelGoesFarther() {
    const float notch = Bench(200000.0F).wheel(1.0F, 1000.0F);
    expect(notch > 0.0F, "a notch must scroll");
    expect(std::abs(Bench(200000.0F).wheel(8.0F, 250.0F) - 8.0F * notch) < 0.5F,
           "notches turned slowly must each scroll the plain distance");
    const float medium = Bench(200000.0F).wheel(12.0F, 80.0F);
    const float fast = Bench(200000.0F).wheel(12.0F, 30.0F);
    expect(medium > 13.0F * notch && fast > 1.5F * medium, "the faster the wheel turns, the farther a notch must go");
    expect(fast < 12.0F * 5.0F * notch + 0.5F, "the speed-up must have a limit");
    const float parts = Bench(200000.0F).wheel(12.0F, 40.0F, 0.125F);
    const float whole = Bench(200000.0F).wheel(12.0F, 40.0F);
    expect(std::abs(parts - whole) < 0.1F * whole, "a wheel that reports parts of a notch must go as far as one that reports whole ones");

    Bench turned(200000.0F);
    (void)turned.wheel(20.0F, 30.0F);
    expect(std::abs(turned.wheel(-1.0F, 30.0F) + notch) < 0.5F, "turning back must drop the speed-up at once");
  }

  void glideCanEndOnAStep() {
    AnimationManager frames;
    auto time = std::chrono::steady_clock::now();
    frames.tickAt(time);
    float at = 130.0F;
    float previous = at;
    bool forward = true;
    frames.animateGlide(at, 900.0F, [&](float value) { at = value; }, {}, nullptr, 18.0F);
    while (frames.hasActive()) {
      frames.tickAt(time += std::chrono::milliseconds(8));
      forward = forward && at >= previous - 0.01F;
      previous = at;
    }
    const float off = std::abs(at - std::round(at / 18.0F) * 18.0F);
    expect(forward && off <= 5.5F, "a glide with a step must run out at a multiple of it, without turning back");
    expect(frames.animateGlide(130.0F, 5.0F, [](float) {}, {}, nullptr) == 0, "a resting finger starts no glide");
  }

  void glideToTravelsOneViewAtMost() {
    Bench bench(20000.0F);
    bench.view.glideTo(300.0F);
    expect(bench.view.scrollOffset() == 0.0F && bench.view.scrollTarget() == 300.0F, "a near goal is travelled to");
    (void)bench.frame();
    (void)bench.frame();
    const float reached = bench.view.scrollOffset();
    bench.view.glideTo(350.0F);
    expect(bench.view.scrollOffset() == reached && bench.view.scrollTarget() == 350.0F, "a new goal takes over on the way");
    bench.rest();
    expect(bench.view.scrollOffset() == 350.0F, "the view rests on the goal");
    bench.view.glideTo(9000.0F);
    expect(bench.view.scrollOffset() == 8800.0F, "of a long way only the last view is travelled");
    bench.rest();
    expect(bench.view.scrollOffset() == 9000.0F, "the view rests on a far goal");
  }

  void selectingDragScrollsAtTheEdges() {
    Bench bench(20000.0F);
    ScrollView::DragHover drag;
    const auto run = [&](int frames) {
      const float before = bench.view.scrollOffset();
      for (int i = 0; i < frames; ++i) {
        (void)bench.frame();
      }
      return bench.view.scrollOffset() - before;
    };
    bench.view.setScrollOffset(5000.0F);
    bench.view.dragSelect(drag, 100.0F, 198.0F, 197.0F);
    expect(run(10) == 0.0F, "a press on the last line scrolls nothing");
    bench.view.dragSelect(drag, 100.0F, 120.0F, 50.0F);
    expect(run(10) == 0.0F, "a drag in the middle scrolls nothing");
    bench.view.dragSelect(drag, 100.0F, 199.0F, 50.0F);
    const float atEdge = run(10);
    expect(atEdge > 0.0F, "a drag at the lower edge scrolls down while the pointer is still");
    bench.view.dragSelect(drag, 400.0F, 250.0F, 50.0F);
    const float past = run(10);
    expect(past > 1.5F * atEdge, "farther past the edge it scrolls faster, also beside the view");
    bench.view.dragSelect(drag, 100.0F, 2000.0F, 50.0F);
    expect(run(10) < 3.0F * past, "but never too fast to follow");
    bench.view.dragSelect(drag, 100.0F, -20.0F, 50.0F);
    expect(run(10) < 0.0F, "above the view it scrolls up");
    bench.view.dragSelect(drag, 100.0F, 150.0F, 50.0F, 60.0F);
    expect(run(10) > 0.0F, "what covers the end of the view counts as past it");
    drag.reset();
    expect(run(10) == 0.0F, "the end of the drag ends the scroll");
  }

} // namespace

TEST_MAIN(scroll_view_motion) {
  InputClock::now = 1000;
  glideToTravelsOneViewAtMost();
  glideOnlySlowsDown();
  restingFingerDoesNotGlide();
  newFingerCatchesTheGlide();
  endsGiveAndReturn();
  glideBouncesOffTheEnd();
  leavingEndsTheGesture();
  shorterContentStopsTheScroll();
  jumpToTheEndIsNotPulledBack();
  aStripBringsATileIntoView();
  pagesFollowTheFinger();
  reducedMotionDoesNotGlide();
  fastWheelGoesFarther();
  glideCanEndOnAStep();
  selectingDragScrollsAtTheEdges();
  return gFailures == 0 ? 0 : 1;
}
