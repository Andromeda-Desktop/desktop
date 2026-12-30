#include "core/input/input_codes.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/controls/box.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/scrollbar.h"
#include "ui/style.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <print>
#include <string_view>
#include <thread>
#include <vector>

namespace {

  int gFailures = 0;

  void expectNear(float actual, float expected, std::string_view what) {
    if (std::abs(actual - expected) >= 0.01F) {
      std::println(stderr, "scrollbar_geometry_test: {} is {}, expected {}", what, actual, expected);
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

  // Scrollbar composes its children in this order.
  constexpr std::size_t kThumbIndex = 0;
  constexpr std::size_t kTrackAreaIndex = 1;
  constexpr std::size_t kThumbAreaIndex = 2;

  constexpr float kViewWidth = 200.0F;

  struct Harness {
    std::unique_ptr<ScrollView> view;
    Node* bar = nullptr;
    Node* thumb = nullptr;
    InputArea* trackArea = nullptr;
    InputArea* thumbArea = nullptr;
    InputArea* viewportArea = nullptr;
  };

  Harness layoutScrollView(
      Renderer& renderer, AnimationManager& animations, float contentScale, float viewportHeight, float contentHeight,
      float padH = 0.0F, float padV = 0.0F
  ) {
    Harness harness;
    harness.view = std::make_unique<ScrollView>();
    harness.view->setAnimationManager(&animations);
    harness.view->setContentScale(contentScale);
    harness.view->setViewportPaddingH(padH);
    harness.view->setViewportPaddingV(padV);

    auto content = std::make_unique<Box>();
    content->setSize(10.0F, contentHeight);
    harness.view->content()->addChild(std::move(content));

    harness.view->setSize(kViewWidth, viewportHeight);
    harness.view->layout(renderer);

    Node* bar = nullptr;
    InputArea* area = nullptr;
    for (const auto& child : harness.view->children()) {
      if (dynamic_cast<Scrollbar*>(child.get()) != nullptr) {
        bar = child.get();
      } else if (auto* inputArea = dynamic_cast<InputArea*>(child.get())) {
        area = inputArea;
      }
    }
    if (bar == nullptr || area == nullptr || bar->children().size() <= kThumbAreaIndex) {
      std::println(stderr, "scrollbar_geometry_test: scrollbar or viewport children missing");
      std::exit(1);
    }
    harness.bar = bar;
    harness.thumb = bar->children()[kThumbIndex].get();
    harness.trackArea = dynamic_cast<InputArea*>(bar->children()[kTrackAreaIndex].get());
    harness.thumbArea = dynamic_cast<InputArea*>(bar->children()[kThumbAreaIndex].get());
    harness.viewportArea = area;
    return harness;
  }

  // AnimationManager advances from wall time, so run it until the queue drains.
  void settle(AnimationManager& animations) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    animations.tick(0.0F);
    while (animations.hasActive() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      animations.tick(0.0F);
    }
  }

} // namespace

TEST_MAIN(scrollbar_geometry) {
  StubRenderer renderer;
  AnimationManager animations;

  // The bar lies over the content, inset from the edge, and is hidden until the view scrolls.
  {
    auto harness = layoutScrollView(renderer, animations, 1.0F, 100.0F, 400.0F);
    expectNear(harness.thumb->width(), Style::scrollbarWidth, "thumb thickness at scale 1");
    expectNear(harness.bar->x(), kViewWidth - Style::scrollbarWidth - Style::scrollbarGap, "bar inset at scale 1");
    expectNear(harness.view->contentViewportWidth(), kViewWidth, "content width at scale 1");
    expectNear(harness.bar->opacity(), 0.0F, "bar at rest");
    harness.view->setScrollOffset(50.0F);
    settle(animations);
    expectNear(harness.bar->opacity(), 1.0F, "bar after a scroll");
    expectNear(harness.trackArea->hitTestOutset().left, Style::scrollbarHitSlop, "track hit slop toward content");
    expectNear(harness.thumbArea->hitTestOutset().left, Style::scrollbarHitSlop, "thumb hit slop toward content");
    expectNear(harness.thumbArea->hitTestOutset().right, 0.0F, "no hit slop past the outer edge");
  }

  // The whole scrollbar family tracks the host surface scale, like every other Style constant.
  {
    auto harness = layoutScrollView(renderer, animations, 2.0F, 100.0F, 400.0F);
    expectNear(
        harness.bar->x(), kViewWidth - (Style::scrollbarWidth + Style::scrollbarGap) * 2.0F, "bar inset at scale 2"
    );
    expectNear(harness.thumb->width(), Style::scrollbarWidth * 2.0F, "thumb thickness at scale 2");
    expectNear(harness.thumb->height(), Style::scrollbarMinThumbHeight * 2.0F, "thumb floor at scale 2");
    expectNear(harness.trackArea->hitTestOutset().left, Style::scrollbarHitSlop * 2.0F, "hit slop at scale 2");
  }

  // Content clips at the border stroke's inner edge, the padding gutter stays inside the clip.
  {
    constexpr float kPadH = 4.0F;
    constexpr float kPadV = 8.0F;
    constexpr float kBorder = 5.0F;
    auto harness = layoutScrollView(renderer, animations, 1.0F, 100.0F, 400.0F, kPadH, kPadV);
    harness.view->setBorder(Color{.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F}, kBorder);
    harness.view->layout(renderer);
    if (!harness.viewportArea->clipChildren()) {
      std::println(stderr, "scrollbar_geometry_test: viewport area does not clip its children");
      ++gFailures;
    }
    expectNear(harness.viewportArea->x(), kBorder, "viewport x");
    expectNear(harness.viewportArea->y(), kBorder, "viewport y");
    expectNear(harness.viewportArea->width(), kViewWidth - kBorder * 2.0F, "viewport width");
    expectNear(harness.viewportArea->height(), 100.0F - kBorder * 2.0F, "viewport height");
    expectNear(harness.view->content()->x(), kPadH, "content gutter x");
    expectNear(harness.view->content()->y(), kPadV, "content gutter y");
    if (harness.view->content()->parent() != harness.viewportArea) {
      std::println(stderr, "scrollbar_geometry_test: content is not under the clipping viewport");
      ++gFailures;
    }
  }

  // Hovering shows the bar and grows it inward: its outer edge stays, or the view would clip it.
  {
    auto harness = layoutScrollView(renderer, animations, 1.0F, 100.0F, 400.0F);
    harness.trackArea->dispatchEnter(1.0F, 1.0F);
    settle(animations);
    expectNear(harness.bar->opacity(), 1.0F, "bar while hovered");
    expectNear(harness.thumb->width(), Style::scrollbarHoverWidth, "hovered thumb thickness");
    const float overlay = -(Style::scrollbarHoverWidth - Style::scrollbarWidth);
    expectNear(harness.thumb->x(), overlay, "hovered thumb grows inward");
    expectNear(harness.thumbArea->x(), overlay, "hovered thumb hit area grows inward");

    harness.trackArea->dispatchLeave();
    settle(animations);
    expectNear(harness.thumb->width(), Style::scrollbarWidth, "thickness after leave");
    expectNear(harness.thumb->x(), 0.0F, "thumb offset after leave");
    if (harness.trackArea->acceptsButton(BTN_LEFT)) {
      std::println(stderr, "scrollbar_geometry_test: the bar takes a press meant for the content below");
      ++gFailures;
    }
  }

  // Entering the bar only queues an animation; it mutates no node. Unless it also marks paint
  // dirty, the surface never schedules a frame, so the animation is not ticked until some
  // unrelated event repaints and the expansion snaps to its end value.
  {
    auto harness = layoutScrollView(renderer, animations, 1.0F, 100.0F, 400.0F);
    harness.view->clearDirty();
    if (harness.view->paintDirty()) {
      std::println(stderr, "scrollbar_geometry_test: clearDirty() left the tree dirty");
      ++gFailures;
    }
    harness.trackArea->dispatchEnter(1.0F, 1.0F);
    if (!harness.view->paintDirty()) {
      std::println(stderr, "scrollbar_geometry_test: hover did not request a repaint");
      ++gFailures;
    }
    settle(animations);
  }

  // A thumb thinner than the bar is thick would render as a blob.
  {
    auto harness = layoutScrollView(renderer, animations, 1.0F, 100.0F, 100000.0F);
    expectNear(harness.thumb->height(), Style::scrollbarMinThumbHeight, "thumb floor with tiny ratio");
    harness.thumbArea->dispatchEnter(1.0F, 1.0F);
    settle(animations);
    const bool floorHoldsHovered = harness.thumb->height() >= Style::scrollbarHoverWidth;
    if (!floorHoldsHovered) {
      std::println(stderr, "scrollbar_geometry_test: hovered thumb is thicker than it is long");
      ++gFailures;
    }
  }

  if (gFailures != 0) {
    std::println(stderr, "scrollbar_geometry_test: {} failure(s)", gFailures);
    return 1;
  }
  std::println("scrollbar_geometry_test: ok");
  return 0;
}
