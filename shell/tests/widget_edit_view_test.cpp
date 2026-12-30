#include "i18n/i18n.h"
#include "shell/desktop_layer/edit/widget_edit_view.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace {

  using desktop_edit::EditMetrics;
  using desktop_edit::GalleryFilter;
  using desktop_edit::GalleryState;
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

    input.scroll = desktop_edit::scrollToShow(view.scroll, view.strip.width, input.tileWidths, m.previewGap, 9);
    const View scrolled = desktop_edit::buildView(input, m);
    const ViewItem* shown = find(scrolled, Part::Tile, {}, 9);
    TEST_CHECK(shown != nullptr && hitCentre(scrolled, *shown) == shown);
  }

  // A portrait screen at ui scale 1.25: the categories do not fit beside the search field.
  void testChipsScrollInsideTheGallery() {
    const EditMetrics m = EditMetrics::at(1.25F);
    ViewInput input = screen();
    input.screenWidth = 1080.0F;
    input.screenHeight = 1920.0F;
    input.usable = {0.0F, 40.0F, 1080.0F, 1780.0F};
    input.chipWidths = std::vector<float>(8, 110.0F);
    View view = desktop_edit::buildView(input, m);
    const desktop_widgets::WidgetBox gallery = find(view, Part::Gallery)->rect;
    const auto inside = [&gallery](const desktop_widgets::WidgetBox& rect) {
      return rect.x >= gallery.x && rect.x + rect.width <= gallery.x + gallery.width;
    };
    TEST_CHECK(inside(find(view, Part::Search)->rect));
    TEST_CHECK(inside(view.chips));
    const ViewItem* hide = find(view, Part::HideGallery);
    TEST_CHECK(hide != nullptr && inside(hide->rect) && hitCentre(view, *hide) == hide);
    TEST_CHECK(view.chips.x + view.chips.width <= hide->rect.x - m.chipGap + 0.01F);
    TEST_CHECK(view.chipScrollMax > 0.0F);
    const ViewItem* last = find(view, Part::Chip, {}, 7);
    TEST_CHECK(!inside(last->rect));
    const ViewItem* hit = hitCentre(view, *last);
    TEST_CHECK(hit == nullptr || hit->part != Part::Chip);

    input.chipScroll = desktop_edit::scrollToShow(view.chipScroll, view.chips.width, input.chipWidths, m.chipGap, 7);
    view = desktop_edit::buildView(input, m);
    last = find(view, Part::Chip, {}, 7);
    TEST_CHECK(inside(last->rect) && hitCentre(view, *last) == last);
    // The ones scrolled away take no click, also over the search field.
    const ViewItem* first = find(view, Part::Chip, {}, 0);
    TEST_CHECK(first->rect.x < view.chips.x);
    const ViewItem* under = hitCentre(view, *first);
    TEST_CHECK(under == nullptr || under->part != Part::Chip);
  }

  void testRightToLeftTurnsThePanelsAndKeepsTheWidgets() {
    ViewInput input = screen();
    input.popover = {"card", {WidgetSize::Small, WidgetSize::Medium}};
    input.rtl = true;
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    const auto x = [&view](Part part, const std::string& id = {}, int index = 0) {
      return find(view, part, id, index)->rect.x;
    };
    TEST_CHECK(x(Part::Widget, "card") == 100.0F);
    const ViewItem* close = find(view, Part::Close, "card");
    TEST_CHECK(close->rect.x + close->rect.width * 0.5F == 260.0F);
    TEST_CHECK(x(Part::Done) < x(Part::Tidy) && x(Part::Tidy) < x(Part::Undo));
    TEST_CHECK(x(Part::Chip, {}, 1) < x(Part::Chip, {}, 0));
    TEST_CHECK(x(Part::Chip, {}, 0) < x(Part::Search));
    const ViewItem* hide = find(view, Part::HideGallery);
    const ViewItem* gallery = find(view, Part::Gallery);
    TEST_CHECK(hide != nullptr && hide->rect.x < x(Part::Chip, {}, 1));
    TEST_CHECK(hide->rect.x == gallery->rect.x + EditMetrics::at(1.0F).galleryPadding);
    TEST_CHECK(hitCentre(view, *hide) == hide);
    TEST_CHECK(x(Part::Tile, {}, 1) < x(Part::Tile, {}, 0));
    const ViewItem* first = find(view, Part::Tile, {}, 0);
    TEST_CHECK(first->rect.x + first->rect.width == view.strip.x + view.strip.width);
    TEST_CHECK(hitCentre(view, *first) == first);
    TEST_CHECK(x(Part::Size, "card", 1) < x(Part::Size, "card", 0));
    const ViewItem* popover = find(view, Part::Popover, "card");
    TEST_CHECK(popover->rect.x + popover->rect.width == 260.0F);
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

  void testSettingsButtonFollowsTheSizes() {
    const EditMetrics m = EditMetrics::at(1.0F);
    ViewInput input = screen();
    input.popover = {"card", {WidgetSize::Small, WidgetSize::Medium}, true};
    View view = desktop_edit::buildView(input, m);
    const ViewItem* popover = find(view, Part::Popover, "card");
    const ViewItem* last = find(view, Part::Size, "card", 1);
    const ViewItem* style = find(view, Part::Style, "card");
    TEST_CHECK(popover != nullptr && last != nullptr && style != nullptr);
    TEST_CHECK(hitCentre(view, *style) == style);
    TEST_CHECK(style->rect.x == last->rect.x + last->rect.width);
    TEST_CHECK(style->rect.x + style->rect.width + m.panelGap == popover->rect.x + popover->rect.width);
    const std::vector<std::string> widgets{"card"};
    const auto order = desktop_edit::focusOrder(view, widgets);
    TEST_CHECK(order[1].part == Part::Size && order[2].part == Part::Size && order[3].part == Part::Style);
    // The other way round, it leads.
    input.rtl = true;
    view = desktop_edit::buildView(input, m);
    TEST_CHECK(find(view, Part::Style, "card")->rect.x < find(view, Part::Size, "card", 1)->rect.x);
  }

  void testSettingsPanelStaysBesideItsWidget() {
    const EditMetrics m = EditMetrics::at(1.0F);
    const auto panelOf = [&m](const ViewInput& input) {
      const View view = desktop_edit::buildView(input, m);
      const ViewItem* panel = find(view, Part::Panel, input.panel->id);
      TEST_CHECK(panel != nullptr && hitCentre(view, *panel) == panel);
      const auto& rect = panel->rect;
      TEST_CHECK(rect.x >= input.usable.x && rect.x + rect.width <= input.usable.x + input.usable.width);
      for (const ViewItem& item : view.items) {
        if (item.part == Part::Bar) {
          TEST_CHECK(rect.y >= item.rect.y + item.rect.height);
        } else if (item.part == Part::Gallery) {
          TEST_CHECK(rect.y + rect.height <= item.rect.y);
        }
      }
      return rect;
    };
    ViewInput input = screen();
    input.panel = {"card", 300.0F};
    auto rect = panelOf(input);
    TEST_CHECK(rect.width == m.styleWidth && rect.height == 300.0F);
    TEST_CHECK(rect.x > 260.0F && rect.y == 120.0F);
    // A widget at the right end has it on the left.
    input.widgets = {{"card", {1200.0F, 120.0F, 160.0F, 160.0F}, 24.0F}};
    rect = panelOf(input);
    TEST_CHECK(rect.x + rect.width < 1200.0F);
    // More rows than there is room for: it scrolls between the bar and the gallery.
    input.panel->height = 5000.0F;
    TEST_CHECK(panelOf(input).height < 500.0F);
    // A widget as wide as the screen leaves no side.
    input.panel->height = 200.0F;
    input.widgets = {{"card", {40.0F, 110.0F, 1360.0F, 100.0F}, 24.0F}};
    TEST_CHECK(panelOf(input).y >= 210.0F);
    // Right to left it reads the other way, and stays beside the widget.
    input.rtl = true;
    input.widgets = {{"card", {700.0F, 120.0F, 160.0F, 160.0F}, 24.0F}};
    rect = panelOf(input);
    TEST_CHECK(rect.x + rect.width < 700.0F);
    // Once open it does not follow a widget that grows away from it, or under it while the pointer holds a control.
    input.rtl = false;
    input.panel->at = desktop_edit::WidgetPoint{rect.x, rect.y};
    input.widgets = {{"card", {700.0F, 120.0F, 300.0F, 200.0F}, 24.0F}};
    auto kept = panelOf(input);
    TEST_CHECK(kept.x == rect.x && kept.y == rect.y);
    input.panel->held = true;
    input.widgets = {{"card", {200.0F, 120.0F, 700.0F, 300.0F}, 24.0F}};
    kept = panelOf(input);
    TEST_CHECK(kept.x == rect.x && kept.y == rect.y);
    // Let go, it uncovers the widget.
    input.panel->held = false;
    TEST_CHECK(panelOf(input).x >= 900.0F);
    // With no place that covers less, it stays.
    input.widgets = {{"card", {0.0F, 80.0F, 1440.0F, 700.0F}, 24.0F}};
    kept = panelOf(input);
    TEST_CHECK(kept.x == rect.x && kept.y == rect.y);
    // A small screen still shows all of its width.
    input.panel->at.reset();
    input.screenWidth = 340.0F;
    input.usable = {0.0F, 0.0F, 340.0F, 900.0F};
    input.widgets = {{"card", {20.0F, 100.0F, 160.0F, 160.0F}, 24.0F}};
    TEST_CHECK(panelOf(input).width < m.styleWidth);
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
             Part::Search, Part::Chip, Part::Chip, Part::HideGallery, Part::Tile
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

  void testOffersOfACategoryAndASearch() {
    const auto offers = [](GalleryFilter filter, std::string_view query) {
      return desktop_edit::galleryOffers(filter, query, {}, {});
    };
    // "For you" has every widget once.
    const auto forYou = offers(GalleryFilter::ForYou, "");
    TEST_CHECK(forYou.size() == desktop_edit::catalogue().size());

    std::set<std::string> keys;
    int sizes = 0;
    for (const auto& offer : offers(GalleryFilter::Weather, "")) {
      TEST_CHECK(offer.type == "weather" && keys.insert(offer.key()).second);
      ++sizes;
    }
    TEST_CHECK(sizes == 3);
    // A symbol looks the same at every size.
    TEST_CHECK(std::ranges::count(offers(GalleryFilter::Photos, ""), "sticker", &desktop_edit::Offer::type) == 1);

    const auto time = offers(GalleryFilter::Time, "");
    const auto serif = std::ranges::find_if(time, [](const auto& offer) {
      return offer.variant != nullptr && offer.variant->settings.contains("face")
          && offer.variant->settings.at("face") == WidgetSettingValue{std::string("serif")};
    });
    TEST_CHECK(serif != time.end() && serif->type == "clock" && serif->size == serif->entry->defaultSize);
    // It starts as the clock does, with its own face.
    TEST_CHECK(serif->newSettings().at("face") == WidgetSettingValue{std::string("serif")});
    TEST_CHECK(serif->newSettings().contains("size"));
    TEST_CHECK(serif->previewSettings().at("face") == WidgetSettingValue{std::string("serif")});
    // A clock is as large as its digits, so its sizes are no offers.
    TEST_CHECK(std::ranges::count_if(time, [](const auto& offer) {
                 return offer.type == "clock" && offer.variant == nullptr;
               }) == 1);

    keys.clear();
    for (const auto& offer : offers(GalleryFilter::ForYou, "volume")) {
      TEST_CHECK(keys.insert(offer.key()).second);
    }
    TEST_CHECK(keys.size() == 3); // two sizes and the microphone
  }

  void testGalleryStateDerivation() {
    TEST_CHECK(desktop_edit::galleryState(false, false) == GalleryState::Open);
    TEST_CHECK(desktop_edit::galleryState(false, true) == GalleryState::Folded);
    TEST_CHECK(desktop_edit::galleryState(true, false) == GalleryState::Away);
    TEST_CHECK(desktop_edit::galleryState(true, true) == GalleryState::Away);
  }

  void testFoldedAndAwayGalleryStates() {
    const EditMetrics m = EditMetrics::at(1.0F);
    ViewInput input = screen();
    input.pillWidth = 120.0F;
    input.widgets = {
        {"lowLeft", {100.0F, 600.0F, 160.0F, 160.0F}, 24.0F}, {"lowMid", {640.0F, 600.0F, 160.0F, 160.0F}, 24.0F}
    };

    // Open: gallery covers both low widgets' close buttons and forces popover above.
    input.gallery = GalleryState::Open;
    input.popover = {"lowLeft", {WidgetSize::Small, WidgetSize::Medium}};
    View open = desktop_edit::buildView(input, m);
    TEST_CHECK(find(open, Part::Gallery) != nullptr);
    TEST_CHECK(find(open, Part::HideGallery) != nullptr);
    TEST_CHECK(find(open, Part::ShowGallery) == nullptr);
    TEST_CHECK(find(open, Part::Close, "lowLeft") == nullptr);
    TEST_CHECK(find(open, Part::Popover, "lowLeft")->rect.y < 600.0F);

    // Folded: only the pill shows, low-left close button returns and popover sits below it.
    input.gallery = GalleryState::Folded;
    View folded = desktop_edit::buildView(input, m);
    for (const Part gone : {Part::Gallery, Part::Search, Part::Chip, Part::HideGallery, Part::Tile}) {
      TEST_CHECK(find(folded, gone) == nullptr);
    }
    const ViewItem* pill = find(folded, Part::ShowGallery);
    TEST_CHECK(pill != nullptr && hitCentre(folded, *pill) == pill);
    TEST_CHECK(pill->rect.width == 120.0F && pill->rect.height == m.panelHeight);
    TEST_CHECK(pill->rect.y + pill->rect.height == input.usable.y + input.usable.height - m.edge);
    TEST_CHECK(desktop_edit::hitTest(folded, 300.0F, 700.0F) == nullptr);
    TEST_CHECK(find(folded, Part::Close, "lowLeft") != nullptr);
    TEST_CHECK(find(folded, Part::Popover, "lowLeft")->rect.y > 760.0F);

    // A widget directly above the pill puts its popover above the pill.
    input.popover = {"lowMid", {WidgetSize::Small, WidgetSize::Medium}};
    const View midFolded = desktop_edit::buildView(input, m);
    TEST_CHECK(find(midFolded, Part::Popover, "lowMid")->rect.y + m.panelHeight <= 600.0F);

    // A close button directly under the pill is hidden.
    input.popover.reset();
    input.widgets.push_back({"underPill", {660.0F, pill->rect.y + 4.0F, 160.0F, 160.0F}, 24.0F});
    const View pillCover = desktop_edit::buildView(input, m);
    TEST_CHECK(find(pillCover, Part::Close, "underPill") == nullptr);

    // Focus order in Folded includes Bar and ShowGallery only.
    const std::vector<std::string> orderIds{"lowLeft", "lowMid"};
    std::vector<Part> foldedParts;
    for (const auto& stop : desktop_edit::focusOrder(folded, orderIds)) {
      foldedParts.push_back(stop.part);
    }
    TEST_CHECK(
        (foldedParts
         == std::vector<Part>{
             Part::Widget, Part::Widget, Part::Size, Part::Size, Part::Undo, Part::Tidy, Part::Done, Part::ShowGallery
         })
    );

    // Away: no gallery, no pill, close button under pill area returns, popover goes below lowMid.
    input.gallery = GalleryState::Away;
    TEST_CHECK(find(desktop_edit::buildView(input, m), Part::Close, "underPill") != nullptr);
    input.popover = {"lowMid", {WidgetSize::Small, WidgetSize::Medium}};
    const View away = desktop_edit::buildView(input, m);
    for (const Part gone :
         {Part::Gallery, Part::Search, Part::Chip, Part::HideGallery, Part::Tile, Part::ShowGallery}) {
      TEST_CHECK(find(away, gone) == nullptr);
    }
    TEST_CHECK(find(away, Part::Popover, "lowMid")->rect.y > 760.0F);
    TEST_CHECK(desktop_edit::hitTest(away, pill->rect.x + 10.0F, pill->rect.y + 10.0F) != nullptr);
    TEST_CHECK(desktop_edit::hitTest(away, 300.0F, 700.0F) == nullptr);
    std::vector<Part> awayParts;
    for (const auto& stop : desktop_edit::focusOrder(away, orderIds)) {
      awayParts.push_back(stop.part);
    }
    TEST_CHECK(
        (awayParts
         == std::vector<Part>{Part::Widget, Part::Widget, Part::Size, Part::Size, Part::Undo, Part::Tidy, Part::Done})
    );

    // Narrow screen in Open and Folded, LTR and RTL: Search and HideGallery never overlap, pill stays inside usable.
    for (const bool rtl : {false, true}) {
      ViewInput narrow = screen();
      narrow.screenWidth = 320.0F;
      narrow.screenHeight = 640.0F;
      narrow.usable = {16.0F, 32.0F, 288.0F, 580.0F};
      narrow.rtl = rtl;
      narrow.gallery = GalleryState::Open;
      const View nOpen = desktop_edit::buildView(narrow, m);
      const ViewItem* nSearch = find(nOpen, Part::Search);
      const ViewItem* nHide = find(nOpen, Part::HideGallery);
      const ViewItem* nGallery = find(nOpen, Part::Gallery);
      TEST_CHECK(nSearch != nullptr && nHide != nullptr && nGallery != nullptr);
      TEST_CHECK(nSearch->rect.x >= nGallery->rect.x && nHide->rect.x >= nGallery->rect.x);
      TEST_CHECK(nSearch->rect.x + nSearch->rect.width <= nGallery->rect.x + nGallery->rect.width);
      TEST_CHECK(nHide->rect.x + nHide->rect.width <= nGallery->rect.x + nGallery->rect.width);
      const bool apart = nSearch->rect.x + nSearch->rect.width <= nHide->rect.x
          || nHide->rect.x + nHide->rect.width <= nSearch->rect.x;
      TEST_CHECK(apart);
      TEST_CHECK(hitCentre(nOpen, *nHide) == nHide);

      narrow.gallery = GalleryState::Folded;
      narrow.pillWidth = 400.0F;
      const View nFolded = desktop_edit::buildView(narrow, m);
      const ViewItem* nPill = find(nFolded, Part::ShowGallery);
      TEST_CHECK(nPill != nullptr && nPill->rect.x >= narrow.usable.x);
      TEST_CHECK(nPill->rect.x + nPill->rect.width <= narrow.usable.x + narrow.usable.width);
      TEST_CHECK(hitCentre(nFolded, *nPill) == nPill);
    }
  }

} // namespace

TEST_MAIN(widget_edit_view) {
  i18n::Service::instance().init("en");
  testCloseButtonLiesOnTheWidget();
  testCloseButtonStaysOnTheScreen();
  testNoCloseButtonUnderAPanel();
  testLiftedWidgetIsNotAHitTarget();
  testTilesTakeThePointerInTheStripOnly();
  testChipsScrollInsideTheGallery();
  testRightToLeftTurnsThePanelsAndKeepsTheWidgets();
  testBarAndGalleryKeepToTheUsableArea();
  testPopoverStaysBesideItsWidget();
  testSettingsButtonFollowsTheSizes();
  testSettingsPanelStaysBesideItsWidget();
  testFocusWalksWidgetsThenControlsAndWraps();
  testGalleryFilterAndSearch();
  testOffersOfACategoryAndASearch();
  testGalleryStateDerivation();
  testFoldedAndAwayGalleryStates();
  return 0;
}
