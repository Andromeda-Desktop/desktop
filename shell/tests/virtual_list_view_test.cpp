// A long list measures an item once per width and again only when the item changed.

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_list_view.h"

#include <cstdlib>
#include <memory>
#include <print>
#include <string_view>
#include <vector>

namespace {

  int gFailures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "virtual_list_view_test: {}", message);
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

  struct Rows final : VirtualListAdapter {
    std::vector<std::uint64_t> revisions;
    std::vector<float> heights;
    std::size_t measured = 0;
    bool shareHeight = false;
    mutable std::size_t asked = 0;

    explicit Rows(std::size_t count) : revisions(count, 1), heights(count, 30.0F) {}
    [[nodiscard]] std::size_t itemCount() const override { return revisions.size(); }
    [[nodiscard]] std::uint64_t itemRevision(std::size_t index) const override {
      ++asked;
      return revisions[index];
    }
    [[nodiscard]] bool itemsShareHeight() const override { return shareHeight; }
    [[nodiscard]] float measureItem(Renderer&, std::size_t index, float) override {
      ++measured;
      return heights[index];
    }
    [[nodiscard]] std::unique_ptr<Node> createItem() override { return std::make_unique<Node>(); }
    void bindItem(Renderer&, Node&, std::size_t, float, bool) override {}
    std::size_t takeMeasured() { return std::exchange(measured, 0); }
  };

  struct Bench {
    StubRenderer renderer;
    AnimationManager frames;
    Rows rows;
    VirtualListView list;

    explicit Bench(std::size_t count) : rows(count) {
      list.setAnimationManager(&frames);
      list.setAdapter(&rows);
      list.setSize(300.0F, 400.0F);
      list.layout(renderer);
    }
    void relayout() {
      list.markLayoutDirty();
      list.layout(renderer);
    }
  };

  void scrollingMeasuresNothing() {
    Bench bench(500);
    (void)bench.rows.takeMeasured();
    for (int i = 0; i < 10; ++i) {
      bench.list.scrollView().setScrollOffset(static_cast<float>(i) * 137.0F);
      bench.list.layoutLocalPending(bench.renderer);
      bench.relayout();
    }
    expect(bench.rows.takeMeasured() == 0, "a scroll must not measure items again");
    expect(bench.list.scrollView().scrollOffset() == 9.0F * 137.0F, "the list must be at the offset asked for");
  }

  void onlyChangedItemsAreMeasured() {
    Bench bench(500);
    (void)bench.rows.takeMeasured();
    const float before = bench.list.scrollView().maxScrollOffset();
    ++bench.rows.revisions[499];
    bench.rows.heights[499] = 90.0F;
    bench.relayout();
    expect(bench.rows.takeMeasured() == 1, "only the changed item may be measured");
    expect(bench.list.scrollView().maxScrollOffset() == before + 60.0F, "the content must take the item's new height");
  }

  void itemsOfOneHeightAreAskedOnlyInView() {
    Bench measured(5000);
    measured.list.setItemGap(4.0F);
    measured.relayout();
    Bench shared(5000);
    shared.rows.shareHeight = true;
    shared.list.setItemGap(4.0F);
    shared.relayout();
    expect(shared.list.scrollView().maxScrollOffset() == measured.list.scrollView().maxScrollOffset(),
           "the content must be as high as when every item is measured");
    shared.rows.asked = 0;
    (void)shared.rows.takeMeasured();
    shared.list.scrollView().setScrollOffset(90'000.0F);
    shared.list.layoutLocalPending(shared.renderer);
    shared.relayout();
    expect(shared.rows.asked > 0 && shared.rows.asked < 100, "a layout may ask for the items in view only");
    expect(shared.rows.takeMeasured() <= 2, "a layout may measure one item");
    shared.rows.revisions.clear();
    shared.relayout();
    expect(shared.list.scrollView().maxScrollOffset() == 0.0F, "an empty list must not scroll");
  }

  void aScrollbarTakesNoRoom() {
    Bench bench(5);
    const float wide = bench.list.scrollView().content()->width();
    bench.rows.revisions.resize(100, 1);
    bench.rows.heights.resize(100, 30.0F);
    bench.relayout();
    expect(bench.list.scrollView().maxScrollOffset() > 0.0F, "the longer list must scroll");
    expect(bench.list.scrollView().content()->width() == wide, "a list that scrolls must keep its full width");
  }

} // namespace

int main() {
  scrollingMeasuresNothing();
  onlyChangedItemsAreMeasured();
  itemsOfOneHeightAreAskedOnlyInView();
  aScrollbarTakesNoRoom();
  return gFailures == 0 ? 0 : 1;
}
