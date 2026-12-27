// A Settings page in one or two columns, and how the window's width sets the first screen and a page.
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "shell/settings/settings_page_columns.h"
#include "shell/settings/settings_selection_style.h"
#include "tests/test_check.h"

#include <array>
#include <cstdlib>
#include <memory>

std::unique_ptr<TextureManager> createDefaultTextureManager() { return nullptr; }

namespace {

  using settings::PageColumns;
  using settings::PageColumnsState;
  using settings::metrics::HomeLayout;
  using settings::metrics::homeLayoutFor;
  using settings::metrics::homeWidthFor;
  using settings::metrics::pageLayoutFor;
  using settings::metrics::pageRoomFor;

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

  Flex* add(Flex& page, FlexDirection direction, float height) {
    auto box = std::make_unique<Flex>();
    box->setDirection(direction);
    box->setMinHeight(height);
    auto* raw = box.get();
    page.addChild(std::move(box));
    return raw;
  }
  Flex* addCard(Flex& page, float height) { return add(page, FlexDirection::Vertical, height); }
  Flex* addLoose(Flex& page, float height) { return add(page, FlexDirection::Horizontal, height); }

  std::unique_ptr<PageColumns> makePage(PageColumnsState& state) {
    auto page = std::make_unique<PageColumns>(state);
    page->setDirection(FlexDirection::Vertical);
    page->setAlign(FlexAlign::Stretch);
    page->setGap(20.0F);
    page->setColumns(true, 20.0F, 600.0F);
    page->beginPage("page");
    return page;
  }

  float layOut(PageColumns& page, StubRenderer& renderer, float width = 1020.0F) {
    LayoutConstraints constraints;
    constraints.setExactWidth(width);
    const float height = page.measure(renderer, constraints).height;
    page.arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = width, .height = height});
    return height;
  }

  void cardsFillTwoColumnsUnderTheTitle(StubRenderer& renderer) {
    PageColumnsState state;
    auto page = makePage(state);
    auto* title = addLoose(*page, 30.0F);
    auto* a = addCard(*page, 100.0F);
    auto* b = addCard(*page, 100.0F);
    auto* note = addLoose(*page, 20.0F);
    auto* c = addCard(*page, 180.0F);
    TEST_CHECK(layOut(*page, renderer) == 310.0F);
    TEST_CHECK(title->width() == 1020.0F && title->y() == 0.0F);
    TEST_CHECK(a->x() == 0.0F && a->y() == 50.0F && a->width() == 500.0F);
    TEST_CHECK(b->x() == 0.0F && b->y() == 170.0F);
    TEST_CHECK(note->x() == 0.0F && note->y() == 290.0F && note->width() == 500.0F);
    TEST_CHECK(c->x() == 520.0F && c->y() == 50.0F && c->width() == 500.0F);
  }

  void aSpanningCardTakesTheWholeWidth(StubRenderer& renderer) {
    PageColumnsState state;
    auto page = makePage(state);
    auto* lead = addCard(*page, 200.0F);
    page->spanLast();
    auto* a = addCard(*page, 50.0F);
    auto* b = addCard(*page, 50.0F);
    TEST_CHECK(layOut(*page, renderer) == 270.0F);
    TEST_CHECK(lead->width() == 1020.0F);
    TEST_CHECK(a->x() == 0.0F && a->y() == 220.0F && b->x() == 520.0F && b->y() == 220.0F);
  }

  void oneCardStaysReadableInTheMiddle(StubRenderer& renderer) {
    PageColumnsState state;
    auto page = makePage(state);
    auto* title = addLoose(*page, 30.0F);
    auto* only = addCard(*page, 100.0F);
    (void)layOut(*page, renderer);
    TEST_CHECK(only->width() == 600.0F && only->x() == 210.0F);
    TEST_CHECK(title->x() == only->x());
  }

  void aRowThatAppearsMovesNoOtherCard(StubRenderer& renderer) {
    PageColumnsState state;
    auto page = makePage(state);
    auto* a = addCard(*page, 100.0F);
    auto* b = addCard(*page, 100.0F);
    auto* c = addCard(*page, 100.0F);
    auto* d = addCard(*page, 100.0F);
    (void)layOut(*page, renderer);
    TEST_CHECK(b->x() == 0.0F && c->x() == 520.0F);
    d->setMinHeight(250.0F);
    TEST_CHECK(settings::splitIntoColumns(std::array{100.0F, 100.0F, 100.0F, 250.0F}, 20.0F) == 3);
    (void)layOut(*page, renderer);
    TEST_CHECK(b->x() == 0.0F && c->x() == 520.0F && d->x() == 520.0F);
    a->setMinHeight(500.0F);
    b->setMinHeight(500.0F);
    d->setMinHeight(100.0F);
    (void)layOut(*page, renderer);
    TEST_CHECK(a->x() == 0.0F && b->x() == 520.0F);
  }

  void aPageThatFinishesLoadingSplitsEvenly(StubRenderer& renderer) {
    PageColumnsState state;
    auto page = makePage(state);
    (void)addCard(*page, 100.0F);
    (void)addCard(*page, 100.0F);
    auto* c = addCard(*page, 200.0F);
    (void)layOut(*page, renderer);
    TEST_CHECK(c->x() == 520.0F);
    (void)addCard(*page, 100.0F);
    (void)addCard(*page, 120.0F);
    (void)layOut(*page, renderer);
    TEST_CHECK(c->x() == 0.0F);
  }

  void aPageFillsItsBoxUpToItsWidestColumns() {
    for (float room = 300.0F; room <= 5120.0F; room += 16.0F) {
      const auto layout = pageLayoutFor(room);
      TEST_CHECK(layout.page <= room && layout.column <= (layout.twoColumns ? 720.0F : 960.0F));
      TEST_CHECK(!layout.twoColumns || layout.column >= 480.0F);
    }
    // The window opens 1152 wide: one column beside the sidebar, two without it.
    TEST_CHECK(pageRoomFor(1152.0F, true) == 856.0F && pageLayoutFor(856.0F).page == 856.0F);
    TEST_CHECK(!pageLayoutFor(pageRoomFor(1152.0F, true)).twoColumns);
    TEST_CHECK(pageLayoutFor(pageRoomFor(1152.0F, false)).twoColumns);
  }

  void theFirstScreenTurnsIntoAListInANarrowWindow() {
    TEST_CHECK(homeLayoutFor(1152.0F) == HomeLayout::Columns && homeWidthFor(1152.0F) == 1088.0F);
    TEST_CHECK(homeLayoutFor(1000.0F) == HomeLayout::NarrowColumns && homeWidthFor(1000.0F) == 936.0F);
    TEST_CHECK(homeLayoutFor(600.0F) == HomeLayout::List && homeWidthFor(600.0F) == 536.0F);
    TEST_CHECK(homeWidthFor(5120.0F) == 1240.0F);
  }

} // namespace

int main() {
  StubRenderer renderer;
  cardsFillTwoColumnsUnderTheTitle(renderer);
  aSpanningCardTakesTheWholeWidth(renderer);
  oneCardStaysReadableInTheMiddle(renderer);
  aRowThatAppearsMovesNoOtherCard(renderer);
  aPageThatFinishesLoadingSplitsEvenly(renderer);
  aPageFillsItsBoxUpToItsWidestColumns();
  theFirstScreenTurnsIntoAListInANarrowWindow();
  return 0;
}
