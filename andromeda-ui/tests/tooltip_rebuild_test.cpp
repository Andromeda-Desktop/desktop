#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "core/input/pointer_axis.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "tests/test_main.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/tooltip/tooltip_manager.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_connection.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

class TooltipManagerTestAccess {
public:
  static void showing(TooltipManager& manager) {
    manager.m_showTimer.stop();
    manager.m_state = TooltipManager::State::Showing;
  }
  static bool retargetQueued(const TooltipManager& manager) {
    return manager.m_retargetQueued || manager.m_reshowQueued || manager.m_showAfterDestroy;
  }
  static bool hasTarget(const TooltipManager& manager) { return manager.m_pendingArea != nullptr; }
  static bool timed(const TooltipManager& manager) { return manager.m_showTimer.active(); }
  static bool isShowing(const TooltipManager& manager) { return manager.m_state == TooltipManager::State::Showing; }
  static bool isPending(const TooltipManager& manager) { return manager.m_state == TooltipManager::State::Pending; }
};

namespace {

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

  class ListAdapter final : public VirtualListAdapter {
  public:
    std::size_t count = 10;
    std::uint64_t firstKey = 1;
    std::uint64_t revision = 1;
    std::string label = "Item";
    [[nodiscard]] std::size_t itemCount() const override { return count; }
    [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override { return firstKey + index; }
    [[nodiscard]] std::uint64_t itemRevision(std::size_t) const override { return revision; }
    [[nodiscard]] bool itemInteractive(std::size_t) const override { return false; }
    [[nodiscard]] float measureItem(Renderer&, std::size_t, float) override { return 40.0F; }
    [[nodiscard]] std::unique_ptr<Node> createItem() override {
      auto row = std::make_unique<Node>();
      auto area = std::make_unique<InputArea>();
      area->setTooltip(label);
      row->addChild(std::move(area));
      return row;
    }
    void bindItem(Renderer&, Node& item, std::size_t, float width, bool) override {
      if (!item.children().empty()) {
        auto* area = static_cast<InputArea*>(item.children().front().get());
        area->setPosition(0.0F, 0.0F);
        area->setFrameSize(width, item.height());
        area->setTooltip(label);
      }
    }
  };

  void drainDeferred() {
    for (auto& callback : DeferredCall::takePending()) {
      callback();
    }
  }

  bool testScrollTooltips(Surface* parent, OutputId out) {
    bool ok = true;
    const auto check = [&](bool cond, const char* msg) {
      if (!cond) {
        std::fputs(msg, stderr);
        std::fputc('\n', stderr);
        ok = false;
      }
    };

    auto& mgr = TooltipManager::instance();
    StubRenderer renderer;
    const bool savedReduced = MotionService::instance().reduced();

    for (const bool reduced : {false, true}) {
      MotionService::instance().setReduced(reduced);

      AnimationManager anim;
      auto now = std::chrono::steady_clock::now();
      anim.tickAt(now);
      const auto stepFrames = [&](int count, int ms = 16) {
        for (int i = 0; i < count; ++i) {
          now += std::chrono::milliseconds(ms);
          anim.tickAt(now);
        }
      };

      Node root;
      root.setSize(300.0F, 200.0F);
      auto fixedButton = std::make_unique<InputArea>();
      fixedButton->setPosition(220.0F, 10.0F);
      fixedButton->setFrameSize(70.0F, 40.0F);
      fixedButton->setTooltip("Fixed");
      auto* fixedPtr = static_cast<InputArea*>(root.addChild(std::move(fixedButton)));

      auto scroll = std::make_unique<ScrollView>();
      scroll->setAnimationManager(&anim);
      scroll->setPosition(0.0F, 0.0F);
      scroll->setSize(200.0F, 200.0F);
      scroll->setViewportPaddingH(0.0F);
      scroll->setViewportPaddingV(0.0F);
      scroll->setScrollbarVisible(false);
      auto* scrollPtr = static_cast<ScrollView*>(root.addChild(std::move(scroll)));

      std::vector<InputArea*> rows;
      for (int i = 0; i < 10; ++i) {
        auto row = std::make_unique<InputArea>();
        row->setSize(200.0F, 60.0F);
        row->setTooltip("Row " + std::to_string(i));
        rows.push_back(static_cast<InputArea*>(scrollPtr->content()->addChild(std::move(row))));
      }
      scrollPtr->content()->markLayoutDirty();
      scrollPtr->layout(renderer);

      InputDispatcher input;
      input.setHoverChangeCallback([&](InputArea*, InputArea* next) { mgr.onHoverChange(next, parent, out); });
      input.setSceneRoot(&root);

      // 1. Wheel scroll while still inside the same row dismisses and restarts the delay.
      input.pointerEnter(50.0F, 20.0F, 1);
      TooltipManagerTestAccess::showing(mgr);
      (void)input.pointerAxis(50.0F, 20.0F, PointerAxis::Vertical, AxisSource::Wheel, 15.0, 1, 120, 1.0F);
      stepFrames(1);
      check(!TooltipManagerTestAccess::isShowing(mgr) && TooltipManagerTestAccess::isPending(mgr)
                && TooltipManagerTestAccess::timed(mgr) && !TooltipManagerTestAccess::retargetQueued(mgr),
            "wheel scroll on the same row keeps tooltip showing or retargets it");
      drainDeferred();

      // 2. Wheel scroll moving another row under the still pointer updates hover without retargeting.
      TooltipManagerTestAccess::showing(mgr);
      for (int i = 0; i < 6; ++i) {
        (void)input.pointerAxis(50.0F, 20.0F, PointerAxis::Vertical, AxisSource::Wheel, 15.0, 1, 120, 1.0F);
        stepFrames(2);
      }
      check(input.hoveredArea() != rows[0], "scroll did not move a different row under the still pointer");
      check(TooltipManagerTestAccess::isPending(mgr) && TooltipManagerTestAccess::timed(mgr)
                && !TooltipManagerTestAccess::retargetQueued(mgr),
            "scrolling a new row under the still pointer retargets instead of waiting the delay");
      drainDeferred();

      // 3. Pointer motion during scroll does not revive or retarget.
      input.pointerMotion(60.0F, 25.0F, 2);
      check(TooltipManagerTestAccess::isPending(mgr) && TooltipManagerTestAccess::timed(mgr)
                && !TooltipManagerTestAccess::retargetQueued(mgr),
            "pointer motion while pending from scroll retargets instead of waiting the delay");

      // 4. Touchpad scroll + glide keeps the tooltip dismissed and delayed.
      TooltipManagerTestAccess::showing(mgr);
      for (int i = 0; i < 4; ++i) {
        InputClock::now += 16;
        (void)input.pointerAxis(50.0F, 20.0F, PointerAxis::Vertical, AxisSource::Finger, 12.0, 0, 0, 0.0F);
      }
      (void)input.pointerAxisStop(PointerAxis::Vertical);
      stepFrames(4);
      check(TooltipManagerTestAccess::isPending(mgr) && TooltipManagerTestAccess::timed(mgr)
                && !TooltipManagerTestAccess::retargetQueued(mgr),
            "touchpad scroll glide keeps tooltip showing or retargets it");
      drainDeferred();

      // 5. Keyboard/programmatic scroll (setScrollOffset and requestScrollToOffset) dismisses tooltip.
      TooltipManagerTestAccess::showing(mgr);
      scrollPtr->setScrollOffset(0.0F);
      drainDeferred();
      check(!TooltipManagerTestAccess::hasTarget(mgr) && !TooltipManagerTestAccess::timed(mgr)
                && !TooltipManagerTestAccess::isShowing(mgr),
            "setScrollOffset leaves tooltip showing or pending");

      input.pointerEnter(50.0F, 20.0F, 3);
      TooltipManagerTestAccess::showing(mgr);
      scrollPtr->requestScrollToOffset(120.0F);
      scrollPtr->layout(renderer);
      drainDeferred();
      check(!TooltipManagerTestAccess::hasTarget(mgr) && !TooltipManagerTestAccess::timed(mgr)
                && !TooltipManagerTestAccess::isShowing(mgr),
            "requestScrollToOffset leaves tooltip showing or pending");

      // 6. Scrollbar drag while content tooltip is showing dismisses without rearming.
      scrollPtr->setScrollbarVisible(true);
      scrollPtr->layout(renderer);
      scrollPtr->setScrollOffset(0.0F);
      input.pointerMotion(50.0F, 20.0F, 4);
      TooltipManagerTestAccess::showing(mgr);
      const float thumbX = 195.0F;
      (void)input.pointerButton(thumbX, 20.0F, BTN_LEFT, true, 5, 10, false);
      input.pointerMotion(thumbX, 80.0F, 6);
      (void)input.pointerButton(thumbX, 80.0F, BTN_LEFT, false, 7, 20, false);
      drainDeferred();
      check(!TooltipManagerTestAccess::isShowing(mgr) && !TooltipManagerTestAccess::retargetQueued(mgr),
            "scrollbar drag leaves tooltip showing or retargets it");

      // 7. Tooltip on a fixed widget outside the scrolling view stays up while the view scrolls.
      input.pointerMotion(240.0F, 25.0F, 8);
      TooltipManagerTestAccess::showing(mgr);
      check(input.hoveredArea() == fixedPtr, "could not hover fixed button");
      scrollPtr->setScrollOffset(60.0F);
      drainDeferred();
      check(TooltipManagerTestAccess::hasTarget(mgr) && TooltipManagerTestAccess::isShowing(mgr)
                && !TooltipManagerTestAccess::timed(mgr),
            "scrolling another view dismissed the fixed button tooltip");

      input.setSceneRoot(nullptr);
      mgr.forceDestroy();
    }

    // 8. A list that updates without a scroll: the row's own new data keeps its tooltip, another item waits the delay.
    ListAdapter adapter;
    VirtualListView list;
    list.setSize(200.0F, 200.0F);
    list.setAdapter(&adapter);
    list.layout(renderer);
    InputDispatcher listInput;
    listInput.setHoverChangeCallback([&](InputArea*, InputArea* next) { mgr.onHoverChange(next, parent, out); });
    listInput.setSceneRoot(&list);
    listInput.pointerEnter(50.0F, 20.0F, 1);
    check(TooltipManagerTestAccess::hasTarget(mgr), "VirtualListView row tooltip was not targeted");
    TooltipManagerTestAccess::showing(mgr);
    const InputArea* row = listInput.hoveredArea();
    ++adapter.revision;
    list.notifyDataChanged();
    list.layout(renderer);
    check(TooltipManagerTestAccess::isShowing(mgr) && listInput.hoveredArea() == row,
          "new data for the same item dropped its tooltip or its hover");
    adapter.label = "Updated";
    ++adapter.firstKey;
    list.notifyDataChanged();
    list.layout(renderer);
    drainDeferred();
    check(TooltipManagerTestAccess::isPending(mgr) && TooltipManagerTestAccess::timed(mgr)
              && !TooltipManagerTestAccess::retargetQueued(mgr) && listInput.hoveredArea() == row,
          "another item under the still pointer kept the old tooltip or lost its hover");
    listInput.setSceneRoot(nullptr);
    mgr.forceDestroy();

    MotionService::instance().setReduced(savedReduced);
    return ok;
  }

} // namespace

TEST_MAIN(tooltip_rebuild) {
  auto& mgr = TooltipManager::instance();
  InputDispatcher input;
  WaylandConnection connection;
  ToplevelSurface fixture(connection);
  auto* const parent = &fixture;
  const OutputId out = static_cast<OutputId>(1);
  input.setHoverChangeCallback([&](InputArea*, InputArea* next) { mgr.onHoverChange(next, parent, out); });

  const auto makeScene = [](bool hasTooltip) {
    auto root = std::make_unique<Node>();
    root->setSize(100, 100);
    auto area = std::make_unique<InputArea>();
    area->setFrameSize(100, 100);
    if (hasTooltip) {
      area->setTooltip("File");
    }
    root->addChild(std::move(area));
    return root;
  };

  auto first = makeScene(true);
  input.setSceneRoot(first.get());
  input.pointerEnter(20, 20, 1);
  if (!TooltipManagerTestAccess::hasTarget(mgr)) {
    return 1;
  }
  TooltipManagerTestAccess::showing(mgr);
  input.setSceneRoot(nullptr);
  first.reset();
  if (TooltipManagerTestAccess::hasTarget(mgr)) {
    std::fputs("removed node still owns the tooltip\n", stderr);
    return 1;
  }
  auto replacement = makeScene(true);
  input.setSceneRoot(replacement.get());
  for (auto& callback : DeferredCall::takePending()) {
    callback();
  }
  const bool delayed = TooltipManagerTestAccess::timed(mgr) && !TooltipManagerTestAccess::retargetQueued(mgr);
  if (!delayed) {
    std::fputs("rebuild reuses old tooltip instead of waiting for a fresh hover delay\n", stderr);
  }

  input.setSceneRoot(nullptr);
  replacement.reset();
  auto empty = makeScene(false);
  input.setSceneRoot(empty.get());
  for (auto& callback : DeferredCall::takePending()) {
    callback();
  }
  const bool hidden = !TooltipManagerTestAccess::hasTarget(mgr) && !TooltipManagerTestAccess::timed(mgr)
      && !TooltipManagerTestAccess::retargetQueued(mgr);
  // Two buttons with a gap between them: crossing it with a tooltip showing retargets at once, no new delay.
  input.setSceneRoot(nullptr);
  empty.reset();
  auto buttons = std::make_unique<Node>();
  buttons->setSize(200, 100);
  for (const float x : {0.0F, 100.0F}) {
    auto area = std::make_unique<InputArea>();
    area->setFrameSize(80, 100);
    area->setPosition(x, 0);
    area->setTooltip("Button");
    buttons->addChild(std::move(area));
  }
  input.setSceneRoot(buttons.get());
  input.pointerMotion(10, 10, 2);
  TooltipManagerTestAccess::showing(mgr);
  input.pointerMotion(90, 10, 3);
  input.pointerMotion(110, 10, 4);
  const bool retargeted = TooltipManagerTestAccess::hasTarget(mgr) && !TooltipManagerTestAccess::timed(mgr)
      && TooltipManagerTestAccess::retargetQueued(mgr);
  if (!retargeted) {
    std::fputs("crossing the gap to the next button waits the full delay instead of retargeting\n", stderr);
  }
  input.setSceneRoot(nullptr);
  mgr.forceDestroy();
  const bool scrollOk = testScrollTooltips(parent, out);
  return delayed && hidden && retargeted && scrollOk ? 0 : 1;
}
