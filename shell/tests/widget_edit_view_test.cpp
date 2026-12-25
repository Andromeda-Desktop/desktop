#include "i18n/i18n.h"
#include "shell/desktop/edit/widget_edit_view.h"
#include "tests/test_check.h"

#include <algorithm>
#include <string>
#include <vector>

namespace {

  using desktop_edit::EditMetrics;
  using desktop_edit::GalleryFilter;
  using desktop_edit::Part;
  using desktop_edit::View;
  using desktop_edit::ViewInput;
  using desktop_edit::ViewItem;
  using desktop_widgets::WidgetSize;

  ViewInput screen() {
    return {
        .screenWidth = 1440.0F,
        .screenHeight = 900.0F,
        .usable = {0.0F, 32.0F, 1440.0F, 820.0F},
        .widgets = {{"card", {100.0F, 120.0F, 160.0F, 160.0F}, 24.0F}, {"round", {600.0F, 200.0F, 72.0F, 72.0F}, 36.0F}},
        .chipWidths = {80.0F, 60.0F},
        .tileWidths = std::vector<float>(10, 160.0F),
    };
  }

  const ViewItem* find(const View& view, Part part, const std::string& id = {}, int index = 0) {
    const auto it = std::ranges::find_if(view.items, [&](const ViewItem& item) {
      return item.part == part && item.id == id && item.index == index;
    });
    return it == view.items.end() ? nullptr : &*it;
  }

  const ViewItem* hitCentre(const View& view, const ViewItem& item) {
    return desktop_edit::hitTest(view, item.rect.x + item.rect.width * 0.5F, item.rect.y + item.rect.height * 0.5F);
  }

  void testCloseButtonLiesOnTheWidget() {
    const EditMetrics m = EditMetrics::at(1.0F);
    const View view = desktop_edit::buildView(screen(), m);
    const ViewItem* close = find(view, Part::Close, "card");
    TEST_CHECK(close != nullptr && hitCentre(view, *close) == close);
    TEST_CHECK(close->rect.x + close->rect.width * 0.5F == 100.0F);
    // A round widget has no corner: its button stays within its box.
    const ViewItem* round = find(view, Part::Close, "round");
    TEST_CHECK(round != nullptr && round->rect.x + round->rect.width * 0.5F > 600.0F);
    TEST_CHECK(desktop_edit::hitTest(view, 180.0F, 200.0F) == find(view, Part::Widget, "card"));
    TEST_CHECK(desktop_edit::hitTest(view, 400.0F, 400.0F) == nullptr);
  }

  void testCloseButtonStaysOnTheScreen() {
    ViewInput input = screen();
    input.widgets = {{"corner", {0.0F, 0.0F, 160.0F, 160.0F}, 24.0F}};
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    const ViewItem* close = find(view, Part::Close, "corner");
    TEST_CHECK(close != nullptr && close->rect.x >= 0.0F && close->rect.y >= 0.0F);
  }

  void testNoCloseButtonUnderAPanel() {
    ViewInput input = screen();
    input.widgets = {{"card", {100.0F, 120.0F, 160.0F, 160.0F}, 24.0F}, {"under", {100.0F, 300.0F, 160.0F, 160.0F}, 24.0F}};
    View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Close, "under") != nullptr);
    // The first widget's popover covers the second one's corner.
    input.popover = {"card", {WidgetSize::Small, WidgetSize::Medium}};
    view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Close, "under") == nullptr);
    TEST_CHECK(find(view, Part::Close, "card") != nullptr);
    // So does the gallery.
    input.popover.reset();
    input.widgets = {{"low", {200.0F, 600.0F, 160.0F, 160.0F}, 24.0F}};
    view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Close, "low") == nullptr);
    TEST_CHECK(find(view, Part::Widget, "low") != nullptr);
  }

  void testLiftedWidgetIsNotAHitTarget() {
    ViewInput input = screen();
    input.lifted = "card";
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Widget, "card") == nullptr);
    TEST_CHECK(find(view, Part::Close, "card") == nullptr);
    TEST_CHECK(find(view, Part::Widget, "round") != nullptr);
  }

  void testTilesTakeThePointerInTheStripOnly() {
    ViewInput input = screen();
    const EditMetrics m = EditMetrics::at(1.0F);
    const View view = desktop_edit::buildView(input, m);
    TEST_CHECK(view.scrollMax > 0.0F);
    const ViewItem* last = find(view, Part::Tile, {}, 9);
    TEST_CHECK(last != nullptr && last->rect.x > view.strip.x + view.strip.width);
    const ViewItem* hit = hitCentre(view, *last);
    TEST_CHECK(hit == nullptr || hit->part != Part::Tile);
    // The caption under a preview belongs to it.
    const ViewItem* first = find(view, Part::Tile, {}, 0);
    TEST_CHECK(desktop_edit::hitTest(view, first->rect.x + 4.0F, view.strip.y + view.strip.height - 2.0F) == first);

    std::vector<float> widths = input.tileWidths;
    input.scroll = desktop_edit::scrollToTile(view, widths, m.previewGap, 9);
    const View scrolled = desktop_edit::buildView(input, m);
    const ViewItem* shown = find(scrolled, Part::Tile, {}, 9);
    TEST_CHECK(shown != nullptr && hitCentre(scrolled, *shown) == shown);
  }

  void testBarAndGalleryKeepToTheUsableArea() {
    ViewInput input = screen();
    input.usable = {64.0F, 48.0F, 900.0F, 700.0F};
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    for (const Part part : {Part::Bar, Part::Gallery}) {
      const ViewItem* item = find(view, part);
      TEST_CHECK(item != nullptr && item->rect.x >= input.usable.x && item->rect.y >= input.usable.y);
      TEST_CHECK(item->rect.x + item->rect.width <= input.usable.x + input.usable.width);
      TEST_CHECK(item->rect.y + item->rect.height <= input.usable.y + input.usable.height);
    }
  }

  void testPopoverStaysBesideItsWidget() {
    ViewInput input = screen();
    input.popover = {"card", {WidgetSize::Small, WidgetSize::Medium}};
    View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    const ViewItem* popover = find(view, Part::Popover, "card");
    TEST_CHECK(popover != nullptr && popover->rect.y > 280.0F);
    const ViewItem* second = find(view, Part::Size, "card", 1);
    TEST_CHECK(second != nullptr && hitCentre(view, *second) == second);

    // No room under it: above.
    input.widgets = {{"card", {100.0F, 680.0F, 160.0F, 160.0F}, 24.0F}};
    view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    popover = find(view, Part::Popover, "card");
    TEST_CHECK(popover != nullptr && popover->rect.y + popover->rect.height < 680.0F);
  }

  void testFocusWalksWidgetsThenControlsAndWraps() {
    ViewInput input = screen();
    input.popover = {"card", {WidgetSize::Small, WidgetSize::Medium}};
    input.tileWidths = {160.0F};
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    // The order the layout gives, another screen's widget included.
    const std::vector<std::string> widgets{"round", "card", "elsewhere"};
    const auto order = desktop_edit::focusOrder(view, widgets);
    std::vector<Part> parts;
    for (const auto& stop : order) {
      parts.push_back(stop.part);
    }
    TEST_CHECK(
        (parts
         == std::vector<Part>{
             Part::Widget, Part::Widget, Part::Widget, Part::Size, Part::Size, Part::Undo, Part::Tidy, Part::Done,
             Part::Search, Part::Chip, Part::Chip, Part::Tile
         })
    );
    TEST_CHECK(order.front().id == "round" && order[2].id == "elsewhere");

    TEST_CHECK(desktop_edit::nextStop(order, std::nullopt, false) == order.front());
    TEST_CHECK(desktop_edit::nextStop(order, std::nullopt, true) == order.back());
    TEST_CHECK(desktop_edit::nextStop(order, order.front(), false) == order[1]);
    TEST_CHECK(desktop_edit::nextStop(order, order.back(), false) == order.front());
    TEST_CHECK(desktop_edit::nextStop(order, order.front(), true) == order.back());
    // A stop that went, such as a removed widget, starts over.
    TEST_CHECK(desktop_edit::nextStop(order, desktop_edit::FocusStop{Part::Widget, "gone", 0}, false) == order.front());
  }

  void testGalleryFilterAndSearch() {
    const auto available = [](const desktop_edit::CatalogueEntry& entry) { return entry.type != "weather"; };
    const std::vector<desktop_edit::PluginKind> plugins{{"author/moon:phase", "Moon phase"}};
    const auto types = [&](GalleryFilter filter, std::string_view query) {
      std::vector<std::string> out;
      for (const auto& offer : desktop_edit::galleryOffers(filter, query, available, plugins)) {
        out.push_back(offer.type);
      }
      return out;
    };
    const auto all = types(GalleryFilter::ForYou, "");
    TEST_CHECK(std::ranges::contains(all, "clock"));
    TEST_CHECK(std::ranges::contains(all, "author/moon:phase"));
    TEST_CHECK(!std::ranges::contains(all, "weather"));
    TEST_CHECK(types(GalleryFilter::Time, "") != all);
    TEST_CHECK(!std::ranges::contains(types(GalleryFilter::Time, ""), "battery"));
    TEST_CHECK(std::ranges::contains(types(GalleryFilter::Time, ""), "clock"));
    TEST_CHECK(types(GalleryFilter::Plugins, "") == std::vector<std::string>{"author/moon:phase"});
    TEST_CHECK(types(GalleryFilter::ForYou, "MOON") == std::vector<std::string>{"author/moon:phase"});
    TEST_CHECK(types(GalleryFilter::Time, "moon").empty());
    TEST_CHECK(types(GalleryFilter::ForYou, "zzzz").empty());

    const auto filters = desktop_edit::galleryFilters(available, plugins);
    TEST_CHECK(filters.front() == GalleryFilter::ForYou);
    TEST_CHECK(!std::ranges::contains(filters, GalleryFilter::Weather));
    TEST_CHECK(std::ranges::contains(filters, GalleryFilter::Plugins));
    TEST_CHECK(!std::ranges::contains(desktop_edit::galleryFilters(available, {}), GalleryFilter::Plugins));
  }

} // namespace

int main() {
  i18n::Service::instance().init("en");
  testCloseButtonLiesOnTheWidget();
  testCloseButtonStaysOnTheScreen();
  testNoCloseButtonUnderAPanel();
  testLiftedWidgetIsNotAHitTarget();
  testTilesTakeThePointerInTheStripOnly();
  testBarAndGalleryKeepToTheUsableArea();
  testPopoverStaysBesideItsWidget();
  testFocusWalksWidgetsThenControlsAndWraps();
  testGalleryFilterAndSearch();
  return 0;
}
