#include "i18n/i18n.h"
#include "shell/desktop/widget_offers.h"
#include "shell/desktop_layer/edit/widget_edit_view.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <vector>

namespace {

  using desktop_edit::EditMetrics;
  using desktop_edit::GalleryFilter;
  using desktop_edit::Part;
  using desktop_edit::ToolsInput;
  using desktop_edit::View;
  using desktop_edit::ViewInput;
  using desktop_edit::ViewItem;
  using desktop_widgets::WidgetSize;

  constexpr float kTidyWidth = 90.0F;

  // The tray as wide as `usable` allows, with the gallery's row beside 400 px of tabs.
  ToolsInput openTools(const desktop_widgets::WidgetBox& usable, bool rtl = false) {
    const float width = std::min(1240.0F, usable.width - 32.0F);
    const desktop_widgets::WidgetBox tray{
        usable.x + (usable.width - width) * 0.5F, usable.y + usable.height - 16.0F - 198.0F, width, 198.0F
    };
    const float tabs = std::min(400.0F, width * 0.4F);
    return {
        .top = {usable.x + usable.width * 0.5F - 200.0F, usable.y + 16.0F, 400.0F, 48.0F},
        .tray = tray,
        .gallery = true,
        .body = {tray.x + 16.0F, tray.y + 14.0F, width - 32.0F, 138.0F},
        .row = {tray.x + (rtl ? 16.0F : tabs), tray.y + 152.0F, width - tabs - 16.0F, 36.0F},
    };
  }

  ToolsInput foldedTools(const desktop_widgets::WidgetBox& usable) {
    ToolsInput tools = openTools(usable);
    tools.gallery = false;
    tools.tray = {usable.x + usable.width * 0.5F - 250.0F, usable.y + usable.height - 72.0F, 500.0F, 56.0F};
    return tools;
  }

  ViewInput screen() {
    return {
        .screenWidth = 1440.0F,
        .screenHeight = 900.0F,
        .usable = {0.0F, 32.0F, 1440.0F, 820.0F},
        .widgets = {{"card", {100.0F, 120.0F, 160.0F, 160.0F}, 24.0F}, {"round", {600.0F, 200.0F, 72.0F, 72.0F}, 36.0F}},
        .chipWidths = {80.0F, 60.0F},
        .tileWidths = std::vector<float>(10, 160.0F),
        .tools = openTools({0.0F, 32.0F, 1440.0F, 820.0F}),
        .tidyWidth = kTidyWidth,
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
    input.widgets = {{"low", {200.0F, 680.0F, 160.0F, 160.0F}, 24.0F}};
    view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Close, "low") == nullptr);
    TEST_CHECK(find(view, Part::Widget, "low") != nullptr);
  }

  void testNoButtonsUnderAnotherWidget() {
    ViewInput input = screen();
    // The second lies over the first one's far corner, its handle.
    input.widgets = {{"below", {100.0F, 120.0F, 160.0F, 160.0F}, 24.0F}, {"above", {200.0F, 200.0F, 160.0F, 160.0F}, 24.0F}};
    View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Close, "below") != nullptr && find(view, Part::Handle, "below") == nullptr);
    TEST_CHECK(find(view, Part::Close, "above") != nullptr && find(view, Part::Handle, "above") != nullptr);
    input.lifted = "above";
    view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    TEST_CHECK(find(view, Part::Handle, "below") != nullptr);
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
    input.tools = openTools(input.usable);
    View view = desktop_edit::buildView(input, m);
    const desktop_widgets::WidgetBox gallery = find(view, Part::Gallery)->rect;
    const auto inside = [&gallery](const desktop_widgets::WidgetBox& rect) {
      return rect.x >= gallery.x && rect.x + rect.width <= gallery.x + gallery.width;
    };
    TEST_CHECK(inside(find(view, Part::Search)->rect));
    TEST_CHECK(inside(view.chips));
    const ViewItem* tidy = find(view, Part::Tidy);
    TEST_CHECK(tidy != nullptr && inside(tidy->rect) && hitCentre(view, *tidy) == tidy);
    TEST_CHECK(view.chips.x + view.chips.width <= tidy->rect.x - m.chipGap + 0.01F);
    TEST_CHECK(view.chipScrollMax > 0.0F);
    const ViewItem* last = find(view, Part::Chip, {}, 7);
    TEST_CHECK(last->rect.x + last->rect.width > view.chips.x + view.chips.width);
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
    input.tools = openTools(input.usable, true);
    const View view = desktop_edit::buildView(input, EditMetrics::at(1.0F));
    const auto x = [&view](Part part, const std::string& id = {}, int index = 0) {
      return find(view, part, id, index)->rect.x;
    };
    TEST_CHECK(x(Part::Widget, "card") == 100.0F);
    const ViewItem* close = find(view, Part::Close, "card");
    TEST_CHECK(close->rect.x + close->rect.width * 0.5F == 260.0F);
    TEST_CHECK(x(Part::Chip, {}, 1) < x(Part::Chip, {}, 0));
    TEST_CHECK(x(Part::Chip, {}, 0) < x(Part::Search));
    const ViewItem* tidy = find(view, Part::Tidy);
    TEST_CHECK(tidy != nullptr && tidy->rect.x < x(Part::Chip, {}, 1) && tidy->rect.x == input.tools.row.x);
    TEST_CHECK(hitCentre(view, *tidy) == tidy);
    TEST_CHECK(x(Part::Tile, {}, 1) < x(Part::Tile, {}, 0));
    const ViewItem* first = find(view, Part::Tile, {}, 0);
    TEST_CHECK(first->rect.x + first->rect.width == view.strip.x + view.strip.width);
    TEST_CHECK(hitCentre(view, *first) == first);
    TEST_CHECK(x(Part::Size, "card", 1) < x(Part::Size, "card", 0));
    const ViewItem* popover = find(view, Part::Popover, "card");
    TEST_CHECK(popover->rect.x + popover->rect.width == 260.0F);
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
      TEST_CHECK(rect.y >= input.tools.top.y + input.tools.top.height);
      TEST_CHECK(rect.y + rect.height <= input.tools.tray.y);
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
    // More rows than there is room for: it scrolls between the tools at the top and the tray.
    input.panel->height = 5000.0F;
    TEST_CHECK(panelOf(input).height < 540.0F);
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
    input.tools = openTools(input.usable);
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
             Part::Widget, Part::Widget, Part::Widget, Part::Size, Part::Size, Part::Search, Part::Chip, Part::Chip,
             Part::Tidy, Part::Tile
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

    // A text starts with words to see.
    const auto notes = offers(GalleryFilter::ForYou, "quote");
    TEST_CHECK(notes.size() == 1 && notes.front().type == "words" && notes.front().newSettings().contains("text"));

    keys.clear();
    for (const auto& offer : offers(GalleryFilter::ForYou, "volume")) {
      TEST_CHECK(keys.insert(offer.key()).second);
    }
    TEST_CHECK(keys.size() == 3); // two sizes and the microphone
  }

  void testTheTrayFoldsAndGoes() {
    const EditMetrics m = EditMetrics::at(1.0F);
    ViewInput input = screen();
    input.widgets = {
        {"lowLeft", {100.0F, 640.0F, 160.0F, 160.0F}, 24.0F}, {"lowMid", {640.0F, 640.0F, 160.0F, 160.0F}, 24.0F}
    };
    constexpr std::array kGallery{Part::Gallery, Part::Search, Part::Chip, Part::Tidy, Part::Tile};

    // The open tray covers both low widgets' close buttons and sends the popover above.
    input.popover = {"lowLeft", {WidgetSize::Small, WidgetSize::Medium}};
    const View open = desktop_edit::buildView(input, m);
    for (const Part part : kGallery) {
      TEST_CHECK(find(open, part) != nullptr);
    }
    TEST_CHECK(find(open, Part::Close, "lowLeft") == nullptr);
    TEST_CHECK(find(open, Part::Popover, "lowLeft")->rect.y < 640.0F);

    // Folded, only what lies under the tabs gives way.
    input.tools = foldedTools(input.usable);
    const View folded = desktop_edit::buildView(input, m);
    for (const Part gone : kGallery) {
      TEST_CHECK(find(folded, gone) == nullptr);
    }
    TEST_CHECK(find(folded, Part::Close, "lowLeft") != nullptr);
    input.popover = {"lowMid", {WidgetSize::Small, WidgetSize::Medium}};
    TEST_CHECK(find(desktop_edit::buildView(input, m), Part::Popover, "lowMid")->rect.y + m.panelHeight <= 640.0F);
    input.widgets.push_back({"under", {660.0F, input.tools.tray.y + 4.0F, 160.0F, 160.0F}, 24.0F});
    TEST_CHECK(find(desktop_edit::buildView(input, m), Part::Close, "under") == nullptr);

    // So does what lies under the clock's card.
    input.tools.card = {90.0F, 600.0F, 364.0F, 100.0F};
    TEST_CHECK(find(desktop_edit::buildView(input, m), Part::Close, "lowLeft") == nullptr);

    // With the tools away nothing does.
    input.tools = {};
    TEST_CHECK(find(desktop_edit::buildView(input, m), Part::Close, "under") != nullptr);
  }

  void testANarrowRowKeepsItsParts() {
    for (const bool rtl : {false, true}) {
      ViewInput narrow = screen();
      narrow.screenWidth = 320.0F;
      narrow.screenHeight = 640.0F;
      narrow.usable = {16.0F, 32.0F, 288.0F, 580.0F};
      narrow.rtl = rtl;
      narrow.tools = openTools(narrow.usable, rtl);
      const View view = desktop_edit::buildView(narrow, EditMetrics::at(1.0F));
      const auto& row = narrow.tools.row;
      const auto& search = find(view, Part::Search)->rect;
      const auto& tidy = find(view, Part::Tidy)->rect;
      TEST_CHECK(search.x >= row.x && search.x + search.width <= row.x + row.width);
      TEST_CHECK(tidy.x >= row.x && tidy.x + tidy.width <= row.x + row.width);
      TEST_CHECK(search.x + search.width <= tidy.x || tidy.x + tidy.width <= search.x);
      TEST_CHECK(hitCentre(view, *find(view, Part::Tidy)) == find(view, Part::Tidy));
    }
  }

} // namespace

TEST_MAIN(widget_edit_view) {
  i18n::Service::instance().init("en");
  testCloseButtonLiesOnTheWidget();
  testCloseButtonStaysOnTheScreen();
  testNoCloseButtonUnderAPanel();
  testNoButtonsUnderAnotherWidget();
  testLiftedWidgetIsNotAHitTarget();
  testTilesTakeThePointerInTheStripOnly();
  testChipsScrollInsideTheGallery();
  testRightToLeftTurnsThePanelsAndKeepsTheWidgets();
  testPopoverStaysBesideItsWidget();
  testSettingsButtonFollowsTheSizes();
  testSettingsPanelStaysBesideItsWidget();
  testFocusWalksWidgetsThenControlsAndWraps();
  testGalleryFilterAndSearch();
  testOffersOfACategoryAndASearch();
  testTheTrayFoldsAndGoes();
  testANarrowRowKeepsItsParts();
  return 0;
}
