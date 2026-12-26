// VirtualGridView::notifyItemsChanged: a tile that still shows its item is not bound again, the items in view move from
// their old place, and a second change goes on from where they are and at the speed they have.

#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/input_area.h"
#include "core/input/input_codes.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_grid_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <print>
#include <string_view>
#include <vector>

void virtualGridProofSetMode(bool enabled) noexcept;
std::uint64_t virtualGridProofLayouts() noexcept;
std::uint64_t virtualGridProofSkipped() noexcept;

namespace {

  int gFailures = 0;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "virtual_grid_reflow_test: {}", message);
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

  struct Row {
    std::uint64_t key = 0;
    int look = 0;
    bool operator==(const Row&) const = default;
  };

  class Tile final : public Node {
  public:
    Row shown;
  };

  class Adapter final : public VirtualGridAdapter {
  public:
    std::vector<Row> rows;
    std::vector<Row> before;
    int binds = 0;
    int cancels=0;
    bool captureOnPress=false;
    bool onPointerPress(std::size_t,float,float,float,float) override {return captureOnPress;}
    void onPointerCancel() override {++cancels;}

    [[nodiscard]] std::size_t itemCount() const override { return rows.size(); }
    [[nodiscard]] std::unique_ptr<Node> createTile() override { return std::make_unique<Tile>(); }
    void bindTile(Node& tile, std::size_t index, bool, bool) override {
      ++binds;
      static_cast<Tile&>(tile).shown = rows[index];
      tile.setOpacity(1.0F);
    }
    [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override { return rows[index].key; }
    [[nodiscard]] bool tileShows(const Node& tile, std::size_t index, bool, bool) const override {
      return static_cast<const Tile&>(tile).shown == rows[index];
    }
    [[nodiscard]] std::vector<std::optional<std::size_t>>
    findItems(std::span<const std::uint64_t> keys, bool old) const override {
      const auto& list = old ? before : rows;
      std::vector<std::optional<std::size_t>> out;
      for (const std::uint64_t key : keys) {
        const auto it = std::ranges::find(list, key, &Row::key);
        out.push_back(it != list.end() ? std::optional(static_cast<std::size_t>(it - list.begin())) : std::nullopt);
      }
      return out;
    }
  };

  constexpr float kRow = 20.0F;

  // Ten rows fit; one column.
  struct Bench {
    StubRenderer renderer;
    AnimationManager frames;
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
    Adapter adapter;
    VirtualGridView grid;

    explicit Bench(std::size_t count) {
      for (std::size_t i = 0; i < count; ++i) {
        adapter.rows.push_back({.key = i + 1});
      }
      frames.tickAt(time);
      grid.setAnimationManager(&frames);
      grid.setAdapter(&adapter);
      grid.setColumns(1);
      grid.setSquareCells(false);
      grid.setCellHeight(kRow);
      grid.setRowGap(0.0F);
      grid.setSize(200.0F, 10.0F * kRow);
      grid.layout(renderer);
      adapter.binds = 0;
    }

    void change(std::vector<Row> rows) {
      adapter.before = std::exchange(adapter.rows, std::move(rows));
      grid.notifyItemsChanged();
      grid.layout(renderer);
    }

    void run(int milliseconds) {
      for (int t = 0; t < milliseconds; t += 4) {
        time += std::chrono::milliseconds(4);
        frames.tickAt(time);
      }
    }

    [[nodiscard]] const Tile* tile(std::uint64_t key) const {
      const auto it = std::ranges::find(adapter.rows, key, &Row::key);
      return static_cast<const Tile*>(grid.nodeForIndex(static_cast<std::size_t>(it - adapter.rows.begin())));
    }
    [[nodiscard]] float seenAt(std::uint64_t key) const { return tile(key)->y() + tile(key)->translationY(); }
    [[nodiscard]] float seenAcross(std::uint64_t key) const { return tile(key)->x() + tile(key)->translationX(); }

    // As many 40 px columns as fit in the 200 px view: five.
    void useTiles() {
      grid.setColumns(0);
      grid.setMinCellWidth(2.0F * kRow);
      grid.setFixedCellWidth(true);
      grid.setColumnGap(0.0F);
      grid.setSize(200.0F, 10.0F * kRow);
      grid.layout(renderer);
    }
    void resize(float width) {
      grid.setSize(width, 10.0F * kRow);
      grid.layout(renderer);
    }
  };

  void prepare( Bench& bench) {
    const bool root=bench.grid.layoutDirty();
    if(root)bench.grid.layout(bench.renderer);
    if(bench.grid.localLayoutPending())bench.grid.layoutLocalPending(bench.renderer);
    if(root)bench.grid.clearLayoutDirty();
    bench.grid.clearDirty();
  }

  void stableRangeAndSafetyControls() {
    virtualGridProofSetMode(true);
    Bench bench(200);
    bench.grid.clearDirty();
    const auto first=virtualGridProofLayouts(),skips=virtualGridProofSkipped();
    bench.grid.scrollView().setScrollOffset(1.0F);
    prepare(bench);
    expect(virtualGridProofLayouts()==first&&virtualGridProofSkipped()>skips,
           "ordinary grid same-range scroll moves canvas without laying out tiles");
    expect(bench.adapter.binds==0,"same-range keeps bound tiles");

    const auto beforeBoundary=virtualGridProofLayouts();
    bench.grid.scrollView().setScrollOffset(20.0F*kRow);prepare(bench);
    expect(virtualGridProofLayouts()>beforeBoundary&&bench.tile(21)!=nullptr,
           "new rows still bind at a scroll boundary");

    const auto beforeSelection=virtualGridProofLayouts();
    bench.grid.setSelectedIndex(21,false);prepare(bench);
    expect(virtualGridProofLayouts()>beforeSelection,"selection retains normal pending layout");

    bench.grid.setSize(180.0F,10.0F*kRow);
    bench.grid.scrollView().setScrollOffset(20.0F*kRow+1.0F);
    const auto beforeResize=virtualGridProofLayouts();
    prepare(bench);
    expect(virtualGridProofLayouts()>beforeResize,"resize still lays out the grid");

    bench.grid.setSections({0,30},10.0F);prepare(bench);
    const auto beforeGrouped=virtualGridProofLayouts(),groupSkips=virtualGridProofSkipped();
    bench.grid.scrollView().setScrollOffset(20.0F*kRow+2.0F);prepare(bench);
    expect(virtualGridProofLayouts()>beforeGrouped&&virtualGridProofSkipped()==groupSkips,
           "sectioned grid never takes flat-range bypass");

    Bench pointer(200);pointer.grid.clearDirty();
    pointer.grid.focusArea()->dispatchEnter(2.0F,2.0F);prepare(pointer);
    const auto beforeHover=virtualGridProofLayouts(),hoverSkips=virtualGridProofSkipped();
    pointer.grid.scrollView().setScrollOffset(1.0F);prepare(pointer);
    expect(virtualGridProofLayouts()>beforeHover&&virtualGridProofSkipped()==hoverSkips,
           "scroll that clears hover retains original layout path");

    Bench capture(200);capture.grid.clearDirty();
    capture.adapter.captureOnPress=true;
    capture.grid.focusArea()->dispatchPress(2.0F,2.0F,BTN_LEFT,true);
    prepare(capture);
    const auto beforeCapture=virtualGridProofLayouts(),captureSkips=virtualGridProofSkipped();
    capture.grid.scrollView().setScrollOffset(1.0F);prepare(capture);
    expect(capture.adapter.cancels==1&&virtualGridProofLayouts()>beforeCapture&&virtualGridProofSkipped()==captureSkips,
           "captured pointer is cancelled and not bypassed during scroll");
    virtualGridProofSetMode(false);
  }

  void unchangedRowsStayBound() {
    Bench bench(200);
    auto same = bench.adapter.rows;
    bench.change(same);
    expect(bench.adapter.binds == 0, "the same rows again are not bound again");
    expect(!bench.frames.hasActive(), "the same rows again do not move");

    same[3].look = 1;
    bench.change(same);
    expect(bench.adapter.binds == 1, "one row that looks different is one bind");

    bench.adapter.binds = 0;
    auto inserted = same;
    inserted.insert(inserted.begin() + 2, Row{.key = 1000});
    bench.change(inserted);
    expect(bench.adapter.binds == 1, "a new row is one bind: the rows it pushes down keep their tiles");
    expect(bench.tile(1000)->shown.key == 1000, "the new row has a tile");
    expect(bench.tile(3)->shown.key == 3, "a pushed row keeps its item");
  }

  void secondChangeGoesOnFromTheFirst() {
    Bench bench(200);
    const auto rows = bench.adapter.rows;
    auto inserted = rows;
    inserted.insert(inserted.begin(), Row{.key = 1000});
    bench.change(inserted);
    expect(std::abs(bench.seenAt(1)) < 0.01F, "a pushed row starts at its old place");
    bench.run(60);
    const float midway = bench.seenAt(1);
    expect(midway > 1.0F && midway < kRow - 1.0F, "a pushed row is on its way");

    bench.change(rows);
    expect(std::abs(bench.seenAt(1) - midway) < 0.01F, "the change back starts where the row is");
    bench.run(4);
    expect(bench.seenAt(1) > midway, "the row keeps its speed when it turns");
    bench.run(2000);
    expect(bench.seenAt(1) == 0.0F, "the row comes to rest at its place");
    expect(!bench.frames.hasActive(), "nothing runs at rest");
  }

  void reducedMotionDoesNotTravel() {
    MotionService::instance().setReduced(true);
    Bench bench(200);
    auto inserted = bench.adapter.rows;
    inserted.insert(inserted.begin(), Row{.key = 1000});
    bench.change(inserted);
    expect(bench.seenAt(1) == kRow, "a pushed row is at its new place at once");
    MotionService::instance().setReduced(false);
  }

  void tilesGlideToOtherColumnsOnceWhenAsked() {
    Bench bench(20);
    bench.useTiles();
    // Item 5 is the last of the first row; three columns put it in the second row.
    expect(bench.seenAcross(5) == 160.0F && bench.seenAt(5) == 0.0F, "five columns fit at first");
    bench.adapter.binds = 0;
    bench.grid.glideNextLayout();
    bench.resize(120.0F);
    expect(bench.grid.layoutColumns() == 3, "three columns fit in the narrower view");
    expect(std::abs(bench.seenAcross(5) - 160.0F) < 0.01F && std::abs(bench.seenAt(5)) < 0.01F,
           "a tile of another column starts at its old place");
    expect(bench.adapter.binds == 0, "a tile that changes its column keeps its item");
    bench.run(60);
    const float across = bench.seenAcross(5);
    const float down = bench.seenAt(5);
    expect(across > 40.0F && across < 160.0F && down > 0.0F && down < kRow, "the tile is on its way");

    bench.grid.glideNextLayout();
    bench.resize(200.0F);
    expect(std::abs(bench.seenAcross(5) - across) < 0.01F && std::abs(bench.seenAt(5) - down) < 0.01F,
           "the way back starts where the tile is");
    bench.run(4);
    expect(bench.seenAcross(5) < across, "the tile keeps its speed when it turns");
    bench.run(2000);
    expect(bench.seenAcross(5) == 160.0F && bench.seenAt(5) == 0.0F, "the tile comes to rest at its place");

    bench.resize(120.0F);
    expect(bench.seenAcross(5) == 40.0F && bench.seenAt(5) == kRow, "the glide was for one layout");
  }

  void resizeDoesNotGlide() {
    Bench bench(20);
    bench.useTiles();
    bench.resize(120.0F);
    expect(bench.seenAcross(5) == 40.0F && bench.seenAt(5) == kRow, "a resize puts the tiles at their places at once");
    expect(!bench.frames.hasActive(), "a resize starts no motion");
  }

  void firstItemInViewStaysThroughAGlide() {
    Bench bench(400);
    bench.useTiles();
    bench.grid.scrollView().setScrollOffset(20.0F * kRow);
    bench.grid.layout(bench.renderer);
    const std::uint64_t top = (20 * bench.grid.layoutColumns()) + 1;
    bench.grid.glideNextLayout();
    bench.resize(120.0F);
    bench.run(2000);
    expect(bench.tile(top) != nullptr
               && std::abs(bench.seenAt(top) - bench.grid.scrollView().scrollOffset()) < 0.01F,
           "the first item in view is still at the top");
  }

  // The first item large and alone, then two tiles a row under a section header.
  void firstItemStandsAloneAboveTheRest() {
    Bench bench(40);
    bench.grid.setColumns(2);
    bench.grid.setLead(3.0F * kRow);
    bench.grid.setSections({0, 1}, 10.0F);
    bench.grid.setEndRoom(kRow);
    bench.grid.layout(bench.renderer);
    const float width = bench.grid.width();
    const Tile* first = bench.tile(1);
    expect(first->y() == 0.0F && first->width() > 0.9F * width && first->height() == 3.0F * kRow,
           "the first item fills a taller row of its own at the top");
    expect(bench.seenAt(2) == 3.0F * kRow + 10.0F && bench.seenAt(3) == bench.seenAt(2)
               && bench.seenAcross(3) > bench.seenAcross(2) && bench.tile(2)->width() < 0.6F * width,
           "the others follow two in a row under their header");
    expect(bench.grid.indexInNextRow(0, 1) == std::optional<std::size_t>(1)
               && bench.grid.indexInNextRow(2, -1) == std::optional<std::size_t>(0),
           "Up and Down pass between the first item and the row under it");
    const auto seen = bench.grid.indicesInRect(0.0F, 0.0F, width, 3.0F * kRow + 12.0F);
    expect(seen == std::vector<std::size_t>{0, 1, 2}, "the area of the first two rows holds three items");
    bench.grid.setSelectedIndex(39);
    bench.grid.layout(bench.renderer);
    const float bottom = bench.seenAt(40) + kRow - bench.grid.scrollView().scrollOffset();
    expect(bottom <= bench.grid.height() - kRow + 0.01F, "the last item scrolls clear of the room at the end");
  }

} // namespace

int main() {
  for(bool fast:{false,true}){
  virtualGridProofSetMode(fast);
  firstItemStandsAloneAboveTheRest();
  tilesGlideToOtherColumnsOnceWhenAsked();
  resizeDoesNotGlide();
  firstItemInViewStaysThroughAGlide();
  unchangedRowsStayBound();
  secondChangeGoesOnFromTheFirst();
  reducedMotionDoesNotTravel();
  }
  stableRangeAndSafetyControls();
  return gFailures == 0 ? 0 : 1;
}
