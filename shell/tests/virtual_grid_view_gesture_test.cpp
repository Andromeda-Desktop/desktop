// Covers the click-vs-drag split for adapter-consumed presses. Pointers emit
// motion between press and release (and a scene-root swap replays enter as
// motion), so a grid that forwards every motion as a drag turns each click on a
// reorderable item into a zero-distance drag the adapter can never tell apart
// from a real one.

#include "core/input/pointer_axis.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/style.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <print>
#include <string_view>
#include <vector>

namespace {

  int gFailures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "virtual_grid_view_gesture_test: {}", message);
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

  // Stands in for the launcher's pinned-entry adapters: consumes the press so it
  // can tell a reorder drag from an activation on release.
  class RecordingAdapter final : public VirtualGridAdapter {
  public:
    [[nodiscard]] std::size_t itemCount() const override { return 4; }
    [[nodiscard]] std::unique_ptr<Node> createTile() override { return std::make_unique<Node>(); }
    void bindTile(Node&, std::size_t, bool, bool) override {}

    bool onPointerPress(std::size_t index, float, float, float, float) override {
      presses.push_back(index);
      return true;
    }

    bool onPointerDrag(std::optional<std::size_t> index, float, float, float, float) override {
      drags.push_back(index);
      return false;
    }

    PointerReleaseResult onPointerRelease(std::optional<std::size_t> index) override {
      releases.push_back(index);
      return {};
    }

    void reset() {
      presses.clear();
      drags.clear();
      releases.clear();
    }

    std::vector<std::size_t> presses;
    std::vector<std::optional<std::size_t>> drags;
    std::vector<std::optional<std::size_t>> releases;
  };

  constexpr float kCellHeight = 40.0F;

} // namespace

TEST_MAIN(virtual_grid_view_gesture) {
  StubRenderer renderer;
  RecordingAdapter adapter;

  VirtualGridView grid;
  grid.setAdapter(&adapter);
  grid.setColumns(1);
  grid.setSquareCells(false);
  grid.setCellHeight(kCellHeight);
  grid.setRowGap(0.0F);
  grid.setSize(100.0F, 200.0F);
  grid.layout(renderer);

  InputArea* area = grid.focusArea();
  if (area == nullptr) {
    std::println(stderr, "virtual_grid_view_gesture_test: grid has no input area");
    return 1;
  }

  const float threshold = Style::dragStartThreshold;

  {
    // A click that jitters below the threshold is a click, not a drag.
    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F + threshold - 0.5F, 10.0F);
    area->dispatchPress(10.0F + threshold - 0.5F, 10.0F, BTN_LEFT, false);
    expect(adapter.presses == std::vector<std::size_t>{0}, "press did not reach the adapter");
    expect(adapter.drags.empty(), "sub-threshold motion was forwarded as a drag");
    expect(
        adapter.releases == std::vector<std::optional<std::size_t>>{std::optional<std::size_t>{0}},
        "release did not report the item under the pointer"
    );
  }

  {
    // The motion replayed after a scene-root swap carries the press position.
    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F, 10.0F);
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, false);
    expect(adapter.drags.empty(), "zero-distance motion was forwarded as a drag");
    expect(adapter.releases.size() == 1, "release was not delivered");
  }

  {
    // Past the threshold the adapter gets the drag, with the item under the
    // pointer, and no drag event for the travel that was still below it.
    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F, 10.0F + threshold - 0.5F);
    area->dispatchMotion(10.0F, 10.0F + threshold + 1.0F);
    area->dispatchMotion(10.0F, kCellHeight + 10.0F);
    area->dispatchPress(10.0F, kCellHeight + 10.0F, BTN_LEFT, false);
    expect(
        adapter.drags
            == std::vector<std::optional<std::size_t>>{
                std::optional<std::size_t>{0},
                std::optional<std::size_t>{1},
            },
        "drag delivery did not start exactly at the threshold crossing"
    );
    expect(
        adapter.releases == std::vector<std::optional<std::size_t>>{std::optional<std::size_t>{1}},
        "release did not report the item the drag ended on"
    );
  }

  {
    // Once armed, the gesture stays a drag even if the pointer returns inside
    // the threshold radius.
    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F, 10.0F + threshold + 1.0F);
    area->dispatchMotion(10.0F, 10.0F);
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, false);
    expect(
        adapter.drags
            == std::vector<std::optional<std::size_t>>{
                std::optional<std::size_t>{0},
                std::optional<std::size_t>{0},
            },
        "return inside the threshold radius disarmed the drag"
    );
  }

  {
    // The threshold is a logical distance: it scales with the surface.
    adapter.reset();
    grid.setScale(2.0F);
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F + threshold + 1.0F, 10.0F);
    expect(adapter.drags.empty(), "threshold ignored the content scale");
    area->dispatchMotion(10.0F + 2.0F * threshold + 1.0F, 10.0F);
    expect(adapter.drags.size() == 1, "scaled threshold never armed the drag");
    area->dispatchPress(10.0F + 2.0F * threshold + 1.0F, 10.0F, BTN_LEFT, false);
    grid.setScale(1.0F);
  }

  {
    // A fresh press re-arms: the anchor is the press point, not wherever the
    // previous gesture ended.
    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F, 10.0F + threshold + 1.0F);
    area->dispatchPress(10.0F, 10.0F + threshold + 1.0F, BTN_LEFT, false);
    expect(adapter.drags.size() == 1, "first gesture did not arm");

    adapter.reset();
    area->dispatchPress(10.0F, 10.0F, BTN_LEFT, true);
    area->dispatchMotion(10.0F, 10.0F + threshold - 0.5F);
    area->dispatchPress(10.0F, 10.0F + threshold - 0.5F, BTN_LEFT, false);
    expect(adapter.drags.empty(), "second press reused the previous drag state");
    expect(adapter.releases.size() == 1, "second release was not delivered");
  }

  {
    AnimationManager frames;
    auto time = std::chrono::steady_clock::now();
    frames.tickAt(time);
    const auto advance = [&] { frames.tickAt(time += std::chrono::milliseconds(16)); };
    VirtualGridView tray;
    tray.setAdapter(&adapter);
    tray.setColumns(1);
    tray.setSquareCells(false);
    tray.setCellHeight(kCellHeight);
    tray.setRowGap(0.0F);
    tray.setSize(100.0F, 80.0F);
    tray.setAnimationManager(&frames);
    tray.layout(renderer);
    auto& scroll = tray.scrollView();
    ScrollView::DragHover hover;
    scroll.dragHover(hover, 32.0F, 52.0F);
    advance();
    const auto slow = scroll.scrollOffset();
    scroll.dragHover(hover, 32.0F, 79.0F);
    advance();
    const auto fast = scroll.scrollOffset() - slow;
    expect(slow > 0 && fast > slow, "a drag must scroll faster closer to the bottom");
    scroll.dragHover(hover, 32.0F, 1.0F);
    advance();
    const float atLeave = scroll.scrollOffset();
    expect(atLeave < slow + fast, "a drag at the top must scroll up");
    scroll.dragHover(hover, 101.0F, 79.0F);
    advance();
    expect(scroll.scrollOffset() == atLeave, "outside the viewport must not scroll");
    scroll.dragHover(hover, 32.0F, 79.0F);
    hover.reset();
    advance();
    expect(scroll.scrollOffset() == atLeave, "leaving the target must stop drag scrolling");
  }

  {
    class StripAdapter final : public VirtualGridAdapter {
    public:
      [[nodiscard]] std::size_t itemCount() const override { return 1000; }
      [[nodiscard]] std::unique_ptr<Node> createTile() override {
        ++tiles;
        return std::make_unique<Node>();
      }
      void bindTile(Node&, std::size_t, bool, bool) override { ++binds; }
      void onActivate(std::size_t index) override { activated.push_back(index); }
      std::size_t tiles = 0;
      std::size_t binds = 0;
      std::vector<std::size_t> activated;
    };

    StripAdapter strip;
    VirtualGridView row;
    row.setAdapter(&strip);
    row.setStrip(true);
    row.setSquareCells(false);
    row.setMinCellWidth(40.0F);
    row.setCellHeight(30.0F);
    row.setColumnGap(4.0F);
    row.setOverscanRows(1);
    row.setSize(200.0F, 30.0F);
    row.layout(renderer);
    auto& scroll = row.scrollView();

    expect(row.strip() && row.layoutColumns() == 1, "strip mode must report one column");
    expect(strip.tiles <= 12, "the pool must follow the viewport, not the item count");
    expect(row.indexAtScene(10.0F, 10.0F) == 0, "first cell hit");
    expect(!row.indexAtScene(42.0F, 10.0F).has_value(), "the gap between cells holds no item");
    expect(row.indexAtScene(50.0F, 10.0F) == 1, "second cell hit");
    expect(row.indicesInRect(0.0F, 0.0F, 100.0F, 30.0F) == (std::vector<std::size_t>{0, 1, 2}), "rect selection");
    expect(row.indicesInRect(440.0F, 0.0F, 450.0F, 5.0F) == (std::vector<std::size_t>{10}), "rect past the viewport");
    expect(row.nodeForIndex(0) != nullptr && row.nodeForIndex(500) == nullptr, "only visible cells are bound");
    expect(!row.indexInNextRow(3, 1).has_value(), "a strip has no next row");
    expect(scroll.scrollable(), "a strip wider than the view must scroll");

    scroll.setScrollOffset(440.0F);
    row.layout(renderer);
    expect(row.nodeForIndex(10) != nullptr && row.nodeForIndex(0) == nullptr, "scrolling must move the window");
    expect(row.indexAtScene(10.0F, 10.0F) == 10, "hit testing includes the scroll offset");
    float anchorX = 0.0F;
    float anchorY = 0.0F;
    expect(row.absoluteAnchorForIndex(10, anchorX, anchorY) && std::abs(anchorX - 20.0F) < 0.5F, "anchor of a visible cell");

    Node* before = row.nodeForIndex(11);
    const std::size_t bindsBefore = strip.binds;
    scroll.setScrollOffset(484.0F);
    row.layout(renderer);
    expect(row.nodeForIndex(11) == before, "a visible cell keeps its tile while scrolling");
    expect(strip.binds - bindsBefore == 1, "scrolling by one cell must bind only the entering cell");

    auto* viewport = static_cast<InputArea*>(scroll.content()->parent());
    const float wheelStart = scroll.scrollOffset();
    (void)viewport->dispatchAxis(10.0F, 10.0F, PointerAxis::Vertical, AxisSource::Wheel, 0.0, 1, 120, 1.0F, 1);
    expect(scroll.scrollOffset() > wheelStart, "a vertical wheel must scroll the strip forward");
    const float wheelAfter = scroll.scrollOffset();
    (void)viewport->dispatchAxis(10.0F, 10.0F, PointerAxis::Horizontal, AxisSource::Wheel, 0.0, -1, -120, -1.0F, 2);
    expect(scroll.scrollOffset() < wheelAfter, "a horizontal wheel must scroll the strip back");

    row.setSelectedIndex(900, true);
    row.layout(renderer);
    expect(row.nodeForIndex(900) != nullptr, "selecting an index must reveal its cell");
    expect(std::abs(scroll.scrollOffset() - (900.0F * 44.0F + 40.0F - 200.0F)) < 0.5F, "reveal scrolls just enough");
    row.scrollToIndex(0);
    row.layout(renderer);
    expect(scroll.scrollOffset() < 0.5F, "scrollToIndex brings an earlier cell to the leading edge");

    strip.activated.clear();
    InputArea* stripArea = row.focusArea();
    stripArea->dispatchPress(50.0F, 10.0F, BTN_LEFT, true);
    stripArea->dispatchPress(50.0F, 10.0F, BTN_LEFT, false);
    expect(strip.activated == std::vector<std::size_t>{1}, "a click activates the cell under the pointer");

    row.setPaged(2, 8.0F);
    expect(!row.strip(), "paged mode replaces strip mode");
    row.setStrip(true);
    expect(row.strip(), "strip mode replaces paged mode");

    Style::setRtl(true);
    VirtualGridView rtl;
    rtl.setAdapter(&strip);
    rtl.setStrip(true);
    rtl.setSquareCells(false);
    rtl.setMinCellWidth(40.0F);
    rtl.setCellHeight(30.0F);
    rtl.setColumnGap(4.0F);
    rtl.setSize(200.0F, 30.0F);
    rtl.layout(renderer);
    rtl.layout(renderer);
    expect(rtl.nodeForIndex(0) != nullptr, "an RTL strip starts at its leading edge");
    expect(rtl.indexAtScene(195.0F, 10.0F) == 0, "an RTL strip puts the first cell at the right edge");
    Style::setRtl(false);
  }

  if (gFailures != 0) {
    std::println(stderr, "virtual_grid_view_gesture_test: {} failure(s)", gFailures);
    return 1;
  }
  return 0;
}
