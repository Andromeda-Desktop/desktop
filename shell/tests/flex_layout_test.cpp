// Flex places children by padding, gap, grow, justify and align.
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/flex.h"

#include <cstdlib>
#include <memory>

namespace {

  class StubRenderer : public Renderer {
  public:
    TextMetrics measureText(std::string_view, float fontSize, const TextFont&, float, int, TextAlign, TextEllipsize, bool)
        override {
      return TextMetrics{.bottom = fontSize};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float fontSize) override { return TextMetrics{.bottom = fontSize}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  Flex* addBox(Flex& parent, float width, float height, float grow = 0.0F) {
    auto box = std::make_unique<Flex>();
    box->setMinWidth(width);
    box->setMinHeight(height);
    box->setFlexGrow(grow);
    auto* raw = box.get();
    parent.addChild(std::move(box));
    return raw;
  }

  std::unique_ptr<Flex> makeRow(FlexJustify justify, FlexAlign align) {
    auto row = std::make_unique<Flex>();
    row->setDirection(FlexDirection::Horizontal);
    row->setPadding(10.0F);
    row->setGap(8.0F);
    row->setJustify(justify);
    row->setAlign(align);
    return row;
  }

  void growFillsTheRest(StubRenderer& renderer) {
    auto row = makeRow(FlexJustify::Start, FlexAlign::Start);
    auto* a = addBox(*row, 50.0F, 20.0F);
    auto* b = addBox(*row, 50.0F, 20.0F, 1.0F);
    auto* c = addBox(*row, 50.0F, 20.0F);
    row->setSize(300.0F, 100.0F);
    row->layout(renderer);
    TEST_CHECK(a->x() == 10.0F && a->y() == 10.0F && a->width() == 50.0F);
    TEST_CHECK(b->x() == 68.0F && b->width() == 164.0F);
    TEST_CHECK(c->x() == 240.0F && c->width() == 50.0F);
  }

  void justifyAndAlignCenter(StubRenderer& renderer) {
    auto row = makeRow(FlexJustify::Center, FlexAlign::Center);
    auto* a = addBox(*row, 50.0F, 20.0F);
    auto* b = addBox(*row, 50.0F, 40.0F);
    row->setSize(300.0F, 100.0F);
    row->layout(renderer);
    TEST_CHECK(a->x() == 96.0F && a->y() == 40.0F);
    TEST_CHECK(b->x() == 154.0F && b->y() == 30.0F);
  }

  void justifyEndColumn(StubRenderer& renderer) {
    auto column = makeRow(FlexJustify::End, FlexAlign::End);
    column->setDirection(FlexDirection::Vertical);
    auto* a = addBox(*column, 50.0F, 20.0F);
    auto* b = addBox(*column, 30.0F, 20.0F);
    column->setSize(100.0F, 200.0F);
    column->layout(renderer);
    TEST_CHECK(b->y() == 170.0F && a->y() == 142.0F);
    TEST_CHECK(a->x() == 40.0F && b->x() == 60.0F);
  }

  // A hidden piece outside layout comes back into it: the row sizes it, a local layout must not shrink it after.
  void rejoinedChildKeepsRowLayout(StubRenderer& renderer) {
    auto row = makeRow(FlexJustify::Start, FlexAlign::Start);
    auto* piece = addBox(*row, 50.0F, 20.0F, 1.0F);
    piece->setVisible(false);
    piece->setParticipatesInLayout(false);
    row->setSize(300.0F, 100.0F);
    row->layout(renderer);
    row->clearDirty();
    piece->setVisible(true);
    piece->setParticipatesInLayout(true);
    TEST_CHECK(row->layoutDirty());
    row->layout(renderer);
    row->layoutLocalPending(renderer);
    TEST_CHECK(piece->width() == 280.0F);
  }

  // A change after a local layout, before any frame drew it (a held first frame), still asks for another local layout.
  void changeAfterLocalLayoutLaysOutAgain(StubRenderer& renderer) {
    auto row = makeRow(FlexJustify::Start, FlexAlign::Start);
    auto* slot = addBox(*row, 100.0F, 40.0F);
    slot->setParticipatesInLayout(false);
    slot->setSize(100.0F, 40.0F);
    auto* inner = addBox(*slot, 50.0F, 20.0F);
    auto* leaf = addBox(*inner, 10.0F, 10.0F);
    row->setSize(300.0F, 100.0F);
    row->layout(renderer);
    row->clearDirty();

    leaf->setMinWidth(20.0F);
    TEST_CHECK(row->localLayoutPending());
    row->layoutLocalPending(renderer);
    TEST_CHECK(!row->localLayoutPending());

    leaf->setMinWidth(30.0F);
    TEST_CHECK(row->localLayoutPending());
    row->layoutLocalPending(renderer);
    TEST_CHECK(leaf->width() == 30.0F);
  }

  // What a node changes below itself while it lays out alone does not ask for a layout of the whole tree.
  void localLayoutKeepsItsChangesToItself(StubRenderer& renderer) {
    struct Filling : Flex {
      Node* filled = nullptr;
      void doLayout(Renderer&) override { filled->setVisible(!filled->visible()); }
    };
    auto row = makeRow(FlexJustify::Start, FlexAlign::Start);
    auto* list = static_cast<Filling*>(row->addChild(std::make_unique<Filling>()));
    list->filled = addBox(*list, 10.0F, 10.0F);
    row->setSize(300.0F, 100.0F);
    row->layout(renderer);
    row->clearLayoutDirty();

    list->markLocalLayoutDirty();
    row->layoutLocalPending(renderer);
    TEST_CHECK(!row->layoutDirty());

    list->filled->setVisible(!list->filled->visible());
    TEST_CHECK(row->layoutDirty());
  }

  // A shrinkable child keeps its natural width while the row has room, so the next child follows it; on overflow it
  // gives up exactly the overflow.
  void shrinkTakesOnlyTheOverflow(StubRenderer& renderer) {
    for (const float rowWidth : {400.0F, 300.0F}) {
      auto row = makeRow(FlexJustify::Start, FlexAlign::Start);
      auto title = std::make_unique<Flex>();
      addBox(*title, 250.0F, 20.0F);
      title->setFlexShrink(1.0F);
      auto* shrinking = title.get();
      row->addChild(std::move(title));
      auto* mark = addBox(*row, 50.0F, 20.0F);
      row->setSize(rowWidth, 100.0F);
      row->layout(renderer);
      const float expected = rowWidth == 400.0F ? 250.0F : 222.0F;
      TEST_CHECK(shrinking->width() == expected);
      TEST_CHECK(mark->x() == 10.0F + expected + 8.0F);
    }
  }

  // A neighbour that takes no gap (the break between two islands) leaves none beside it.
  void gapsBesideFollowTheRow(StubRenderer& renderer) {
    Flex row;
    row.setDirection(FlexDirection::Horizontal);
    row.setGap(12.0F);
    auto* first = addBox(row, 20.0F, 20.0F);
    auto* gapless = addBox(row, 40.0F, 20.0F);
    row.setChildGapExcluded(gapless, true);
    auto* third = addBox(row, 20.0F, 20.0F);
    auto* last = addBox(row, 20.0F, 20.0F);
    row.layout(renderer);
    TEST_CHECK(third->x() == 60.0F && last->x() == 92.0F);
    TEST_CHECK(row.gapsBeside(first) == std::pair(false, false));
    TEST_CHECK(row.gapsBeside(third) == std::pair(false, true));
    TEST_CHECK(row.gapsBeside(last) == std::pair(true, false));
    gapless->setVisible(false);
    TEST_CHECK(row.gapsBeside(third) == std::pair(true, true));
  }

} // namespace

TEST_MAIN(flex_layout) {
  StubRenderer renderer;
  growFillsTheRest(renderer);
  justifyAndAlignCenter(renderer);
  justifyEndColumn(renderer);
  rejoinedChildKeepsRowLayout(renderer);
  changeAfterLocalLayoutLaysOutAgain(renderer);
  localLayoutKeepsItsChangesToItself(renderer);
  shrinkTakesOnlyTheOverflow(renderer);
  gapsBesideFollowTheRow(renderer);
  return EXIT_SUCCESS;
}
