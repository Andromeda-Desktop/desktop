#include "store_pages.h"

#include "dbus/andromeda/app_access.h"
#include "i18n/i18n.h"
#include "store_list.h"
#include "store_words.h"
#include "tokens/page.h"
#include "tokens/page_dots.h"
#include "ui/builders.h"
#include "ui/files/file_format.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>

namespace {

  using Page = StoreRoute::Page;
  using Kind = StoreData::State::Kind;

  // The least width of a cell before a row of them takes one less.
  constexpr float kTile = 112.0F;
  constexpr float kRow = 280.0F;
  constexpr float kTask = 216.0F;
  constexpr float kCard = 248.0F;
  constexpr float kSide = 320.0F;
  // An app's page puts the facts beside the pictures from this width.
  constexpr float kTwoColumns = 760.0F;
  constexpr float kPageMost = 1280.0F;
  constexpr float kPhoneBadge = 36.0F;
  constexpr float kBring = 116.0F;
  constexpr float kTextMost = 720.0F;
  constexpr float kShotRatio = 10.0F / 16.0F;
  constexpr std::size_t kShelf = 8;

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

  std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  }

  std::string placeName(const std::string& place) { return tr("place." + place); }

  std::vector<StoreApp> firstOf(const std::vector<StoreApp>& apps, std::size_t most) {
    return {apps.begin(), apps.begin() + static_cast<std::ptrdiff_t>(std::min(most, apps.size()))};
  }

} // namespace

std::unique_ptr<Flex> StorePages::build(StoreVisit& visit, float width, float height, Input** field) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  m_lookAhead = {};
  m_shelves.clear();
  if (data.stock() == StoreData::Stock::Failed) {
    return closed("cloud-off", tr("closed.failed"), store_words::failure(data.stockReason()), true);
  }
  if (data.stock() != StoreData::Stock::Ready) {
    return closed("apps", tr("closed.loading"), tr("closed.loading-hint"), false);
  }
  const float padding = Tokens::componentPagePadding * s;
  const float inner = std::min(width - 2.0F * padding, kPageMost * s);
  const StoreRoute& route = visit.route;
  if (route.page == Page::New || route.page == Page::All) {
    auto content = ui::column({.align = FlexAlign::Stretch, .height = height});
    content->addChild(list(visit, inner, padding));
    return content;
  }
  auto scroll = ui::scrollView({.state = &visit.scroll, .contentScale = s,
                                .viewportPaddingH = padding, .maxContentWidth = kPageMost * s, .viewportPaddingV = 0.0F,
                                .height = height, .flexGrow = 1.0F});
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  page->setPadding(Tokens::spaceP16 * s, 0.0F, padding, 0.0F);
  switch (route.page) {
  case Page::Home:
    home(*page, inner, field);
    if (!m_shelves.empty()) {
      m_lookAhead = [this, view = scroll.get()] { askShelvesNear(*view); };
      scroll->setOnScrollChanged([this](float /*offset*/) { lookAhead(); });
    }
    break;
  case Page::Place:
    place(*page, route.about, inner);
    break;
  case Page::New:
  case Page::All:
    break; // built above
  case Page::Compare:
    compare(*page, route.about, inner);
    break;
  case Page::App:
    app(*page, visit, inner);
    break;
  case Page::Search:
    search(*page, visit, inner);
    break;
  case Page::Updates:
    updates(*page, inner);
    break;
  case Page::Yours:
    yours(*page, visit, inner);
    break;
  case Page::Listed:
    listed(*page, visit, inner);
    break;
  case Page::Sets:
    sets(*page, visit, inner);
    break;
  case Page::Origins:
    origins(*page, inner);
    break;
  case Page::Reviews:
    reviews(*page, route.about, inner);
    break;
  }
  scroll->content()->addChild(std::move(page));
  auto content = ui::column({.align = FlexAlign::Stretch, .height = height});
  content->addChild(std::move(scroll));
  if (route.page == Page::Yours) {
    if (auto bar = chosenBar(visit, width, height)) {
      content->addChild(std::move(bar));
    }
  }
  return content;
}

std::unique_ptr<Flex> StorePages::closed(
    const std::string& glyph, const std::string& title, const std::string& body, bool again
) {
  const float s = m_parts.scale();
  std::unique_ptr<Node> action;
  if (again) {
    action = ui::button({.text = tr("again"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s,
                         .onClick = [this] { m_parts.data().retry(); }});
  } else {
    action = ui::spinner({.color = colorSpecFromRole(ColorRole::Label2), .spinnerSize = Tokens::sizeControlS * s, .spinning = true});
  }
  return ui::emptyState({.glyph = glyph, .title = title, .body = body, .action = std::move(action), .scale = s});
}

std::unique_ptr<Node> StorePages::line() const {
  return ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = m_parts.scale()});
}

Label* StorePages::title(Flex& page, const std::string& title, const std::string& note) {
  const float s = m_parts.scale();
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
  words->addChild(m_parts.strong(title, Tokens::typeLarge.size));
  Label* below = nullptr;
  if (!note.empty()) {
    below = static_cast<Label*>(words->addChild(m_parts.text(note, Tokens::typeBody.size, ColorRole::Label2, 2)));
  }
  page.addChild(std::move(words));
  return below;
}

void StorePages::shelf(
    Flex& page, const std::string& title, const std::string& note, const std::vector<StoreApp>& apps, float width,
    const std::string& more, std::function<void()> onMore
) {
  if (apps.empty()) {
    return;
  }
  const float s = m_parts.scale();
  const std::size_t columns = StoreParts::columnsFor(width, kTile * s, Tokens::spaceP8 * s, kShelf);
  const float cell = (width - Tokens::spaceP8 * s * static_cast<float>(columns - 1)) / static_cast<float>(columns);
  std::vector<std::unique_ptr<Flex>> tiles;
  for (const StoreApp& app : firstOf(apps, columns)) {
    tiles.push_back(m_parts.tile(app, cell));
  }
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->addChild(m_parts.heading(title, note, more, std::move(onMore)));
  box->addChild(m_parts.grid(std::move(tiles), columns, width, Tokens::spaceP8 * s, 0.0F));
  page.addChild(std::move(box));
}

void StorePages::tasks(Flex& page, const std::string& place, std::size_t most, float width) {
  const float s = m_parts.scale();
  const std::size_t columns = StoreParts::columnsFor(width, kTask * s, Tokens::spaceP12 * s, 4);
  // Whole rows only, unless the first one is not full.
  std::vector<std::unique_ptr<Flex>> tiles;
  for (const StoreTask& task : m_parts.data().tasks()) {
    if (tiles.size() < most && (place.empty() || task.place == place)) {
      tiles.push_back(m_parts.task(task));
    }
  }
  if (tiles.empty()) {
    return;
  }
  page.addChild(m_parts.grid(std::move(tiles), columns, width, Tokens::spaceP12 * s, Tokens::spaceP12 * s));
}

void StorePages::rows(Flex& page, const std::vector<StoreApp>& apps, std::size_t most, float width) {
  const float s = m_parts.scale();
  const std::size_t columns = StoreParts::columnsFor(width, kRow * s, Tokens::spaceP32 * s, 3);
  const std::vector<StoreApp> shown = firstOf(apps, most);
  std::vector<std::unique_ptr<Flex>> cells;
  for (std::size_t i = 0; i < shown.size(); ++i) {
    const bool last = i / columns == (shown.size() - 1) / columns;
    cells.push_back(m_parts.row(shown[i], !last));
  }
  page.addChild(m_parts.grid(std::move(cells), columns, width, Tokens::spaceP32 * s, 0.0F));
}

void StorePages::home(Flex& page, float width, Input** field) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto top = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
  top->addChild(m_parts.strong(tr("home.question"), Tokens::typeLarge.size));
  top->addChild(ui::searchCapsule({.out = field, .placeholder = tr("search.hint"), .keycap = tr("search.key"),
                                   .height = Tokens::sizeControlXl, .radius = Tokens::radiusR12, .scale = s,
                                   .focusRing = true,
                                   .onChange = m_actions.search}));
  (*field)->inputArea()->setTabFocusKey("store.search"); // keeps the focus while answers arrive
  tasks(*top, "", StoreParts::columnsFor(width, kTask * s, Tokens::spaceP12 * s, 4) * 2, width);
  page.addChild(std::move(top));

  // One comparison laid open: what the store does that a list of apps does not.
  const StoreTask* open = data.task("edit-photos");
  if (open == nullptr && !data.tasks().empty()) {
    open = &data.tasks().front();
  }
  if (open != nullptr) {
    const std::vector<StoreApp> apps = data.appsOf(*open);
    const std::size_t columns = std::min(StoreParts::columnsFor(width, kCard * s, Tokens::spaceP16 * s, 3), std::max<std::size_t>(apps.size(), 1));
    const float cell = std::floor((width - Tokens::spaceP16 * s * static_cast<float>(columns - 1)) / static_cast<float>(columns));
    std::vector<std::unique_ptr<Flex>> cards;
    for (const StoreApp& app : firstOf(apps, columns)) {
      auto card = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
      auto picture = ui::column({.align = FlexAlign::Stretch,
                                 .onClick = [this, id = app.id] { m_parts.actions().show(id); }});
      picture->addChild(m_parts.cover(app.id, cell, std::round(cell * 0.52F)));
      card->addChild(std::move(picture));
      card->addChild(m_parts.row(app, false));
      cards.push_back(std::move(card));
    }
    if (!cards.empty()) {
      auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
      box->addChild(m_parts.heading(StoreParts::taskName(open->id), i18n::trp("store.home.side-by-side", static_cast<long>(apps.size())),
                                    tr("home.compare"), [this, id = open->id] { m_parts.actions().compare(id); }));
      box->addChild(m_parts.grid(std::move(cards), columns, width, Tokens::spaceP16 * s, 0.0F));
      page.addChild(std::move(box));
    }
  }
  shelf(page, tr("new.title"), tr("new.note"), data.browse("", "new", 2 * kShelf).apps, width, tr("see-all"),
        [this] { m_actions.go({.page = Page::New}); });
  shelf(page, tr("home.goes-with"), tr("home.goes-with-note"), data.similar("").apps, width);
  for (const auto& [place, count] : data.places()) {
    placeShelf(page, place, width);
  }
}

void StorePages::placeShelf(Flex& page, const std::string& place, float width) {
  const float s = m_parts.scale();
  const std::size_t columns = StoreParts::columnsFor(width, kTile * s, Tokens::spaceP8 * s, kShelf);
  const float cell = (width - Tokens::spaceP8 * s * static_cast<float>(columns - 1)) / static_cast<float>(columns);
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->addChild(m_parts.heading(placeName(place), {}, tr("see-all"),
                                [this, place] { m_actions.go({.page = Page::Place, .about = place}); }));
  Flex* tiles = static_cast<Flex*>(box->addChild(ui::column({.align = FlexAlign::Stretch})));
  const PlaceShelf shelf{.place = place, .box = box.get(), .tiles = tiles, .columns = columns, .width = width};
  page.addChild(std::move(box));
  const StoreData::List* known = m_parts.data().browsed(place, "kept");
  if (known != nullptr && (!known->loading || !known->apps.empty())) {
    fillShelf(shelf, known->apps);
    return;
  }
  std::vector<std::unique_ptr<Flex>> room;
  room.push_back(m_parts.blankTile(cell));
  tiles->addChild(m_parts.grid(std::move(room), columns, width, Tokens::spaceP8 * s, 0.0F));
  m_shelves.push_back(shelf);
}

void StorePages::askShelvesNear(ScrollView& view) {
  std::vector<std::size_t> near;
  for (std::size_t at = 0; at < m_shelves.size(); ++at) {
    float top = 0.0F;
    for (const Node* node = m_shelves[at].box; node != nullptr && node != view.content(); node = node->parent()) {
      top += node->y();
    }
    // Half a view before it shows.
    if (!m_shelves[at].asked && top < view.scrollOffset() + 1.5F * view.height()) {
      m_shelves[at].asked = true;
      near.push_back(at);
    }
  }
  if (!near.empty()) {
    m_actions.inPlace([this, &near] {
      for (const std::size_t at : near) {
        askShelf(at);
      }
    });
  }
}

void StorePages::askShelf(std::size_t at) {
  const PlaceShelf& shelf = m_shelves[at];
  const StoreData::List& found = m_parts.data().browse(shelf.place, "kept", kShelf);
  if (found.loading && found.apps.empty()) {
    m_parts.await(StoreData::listKey(shelf.place, "kept"), [this, at] { askShelf(at); });
    return;
  }
  fillShelf(shelf, found.apps);
}

void StorePages::fillShelf(const PlaceShelf& shelf, const std::vector<StoreApp>& apps) {
  const float s = m_parts.scale();
  if (apps.empty()) {
    shelf.box->setVisible(false);
    shelf.box->setParticipatesInLayout(false);
    return;
  }
  const float cell =
      (shelf.width - Tokens::spaceP8 * s * static_cast<float>(shelf.columns - 1)) / static_cast<float>(shelf.columns);
  std::vector<std::unique_ptr<Flex>> tiles;
  for (const StoreApp& app : firstOf(apps, shelf.columns)) {
    tiles.push_back(m_parts.tile(app, cell));
  }
  while (!shelf.tiles->children().empty()) {
    (void)shelf.tiles->removeChild(shelf.tiles->children().front().get());
  }
  shelf.tiles->addChild(m_parts.grid(std::move(tiles), shelf.columns, shelf.width, Tokens::spaceP8 * s, 0.0F));
}

void StorePages::place(Flex& page, const std::string& place, float width) {
  StoreData& data = m_parts.data();
  const float s = m_parts.scale();
  const StoreData::List& kept = data.browse(place, "kept", 12);
  title(page, placeName(place), i18n::tr("store.place." + place + "-note"));
  tasks(page, place, 12, width);
  if (!kept.apps.empty()) {
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    box->addChild(m_parts.heading(tr("place.kept"), tr("place.kept-note"), i18n::trp("store.all", static_cast<long>(kept.total)),
                                  [this, place] { m_actions.go({.page = Page::All, .about = place}); }));
    rows(*box, kept.apps, 12, width);
    page.addChild(std::move(box));
  }
  shelf(page, i18n::tr("store.new.in-place", "place", placeName(place)), {}, data.browse(place, "new", kShelf).apps, width);
}

std::unique_ptr<Node> StorePages::list(StoreVisit& visit, float width, float padding) {
  const float s = m_parts.scale();
  const bool fresh = visit.route.page == Page::New;
  const std::string& place = visit.route.about;
  const float gap = Tokens::spaceP32 * s;
  auto view = std::make_unique<StoreList>(m_parts, place, fresh ? "new" : "name", visit.rows,
                                          StoreParts::columnsFor(width, kRow * s, gap, 3), gap);
  view->setContentScale(s);
  view->setFlexGrow(1.0F);
  view->scrollView().setViewportPaddingH(padding);
  view->scrollView().setMaxContentWidth(kPageMost * s);
  auto head = ui::column({.align = FlexAlign::Stretch});
  head->setPadding(Tokens::spaceP16 * s, 0.0F, Tokens::spaceP24 * s, 0.0F);
  Label* note = title(*head, fresh ? tr("new.title") : placeName(place),
                      fresh ? tr("new.note") : i18n::trp("store.apps", 0));
  view->setHeader(std::move(head));
  view->setEndRoom(padding);
  if (!fresh) {
    view->setOnTotal([note](std::uint32_t total) { note->setText(i18n::trp("store.apps", static_cast<long>(total))); });
  }
  view->bindScrollState(&visit.scroll);
  view->take();
  m_lookAhead = [made = view.get()] { made->more(); };
  view->setOnScrolled([this] { lookAhead(); });
  return view;
}

void StorePages::onPhone(Flex& page, const StoreData::OnPhone& found, float width) {
  const float s = m_parts.scale();
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->setMinWidth(width);
  box->addChild(m_parts.heading(i18n::tr("store.search.looking", "name", found.app.name)));
  auto plate = m_parts.plate();
  plate->setPadding(Tokens::spaceP4 * s, Tokens::spaceP16 * s);
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::spaceP64 * s});
  row->addChild(StoreParts::picture(m_parts.renderer(), {}, kPhoneBadge * s, "device-mobile"));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.text(tr("search.on-phone"), Tokens::typeBody.size, ColorRole::Label1));
  Label* about = static_cast<Label*>(words->addChild(m_parts.text({}, Tokens::typeFootnote.size, ColorRole::Label2, 2)));
  row->addChild(std::move(words));
  auto made = ui::button({.fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s,
                          .variant = ButtonVariant::Primary, .minWidth = kBring * s,
                          .radius = Tokens::sizeControlM * s / 2.0F});
  made->setTabStop(true);
  Button* button = made.get();
  button->setOnClick([this, app = found.app] {
    StoreData& data = m_parts.data();
    const StoreData::Bringing now = data.bringing(app);
    switch (now.step) {
    case StoreData::Bringing::Step::No:
      if (!now.runs) {
        data.askPhoneOnly(m_actions.openAndroidSettings);
        return;
      }
      data.bring(app.package);
      return;
    case StoreData::Bringing::Step::Copying:
      data.stopBringing(app.package);
      return;
    case StoreData::Bringing::Step::Installing:
      return;
    case StoreData::Bringing::Step::Here:
      m_parts.actions().launch("apk/" + app.package);
    }
  });
  row->addChild(std::move(made));
  plate->addChild(std::move(row));
  box->addChild(std::move(plate));
  page.addChild(std::move(box));
  m_parts.watch([this, about, button, found] {
    using Step = StoreData::Bringing::Step;
    const StoreData::Bringing now = m_parts.data().bringing(found.app);
    const bool idle = now.step == Step::No;
    using Failure = PhoneApps::Failure;
    about->setText(now.step == Step::Here         ? tr("search.phone-here")
                   : now.step == Step::Installing ? tr("search.phone-installing")
                   : now.step == Step::Copying    ? i18n::tr("store.search.phone-copying", "percent", std::to_string(now.percent))
                   : !now.could                   ? tr("search.phone-never")
                   : !now.runs                    ? tr("search.phone-stays")
                   : now.failure == Failure::Copy ? tr("search.phone-copy-failed")
                   : now.failure == Failure::Room ? tr("search.phone-no-room")
                   : now.failure != Failure::None ? tr("search.phone-not-installed")
                                                  : i18n::tr("store.search.phone-has", "phone", found.phone));
    button->setText(now.step == Step::Here ? i18n::tr("store.open") : !idle ? tr("cancel") : now.runs ? tr("search.bring") : tr("search.phone-settings"));
    button->setVariant(idle || now.step == Step::Here ? ButtonVariant::Primary : ButtonVariant::Default);
    button->setControlHeight(Tokens::sizeControlM * m_parts.scale()); // a variant brings its own
    button->setEnabled(now.step != Step::Installing);
    button->setVisible(now.could);
  });
}

void StorePages::search(Flex& page, StoreVisit& visit, float width) {
  const float s = m_parts.scale();
  const StoreData::List& found = m_parts.data().search(visit.route.about);
  if (found.loading) {
    return;
  }
  const auto there = m_parts.data().onPhone(visit.route.about, found);
  if (there) {
    onPhone(page, *there, width);
  }
  if (found.apps.empty()) {
    if (there) {
      return;
    }
    auto none = ui::emptyState({.glyph = "search", .title = tr("search.nothing"), .body = tr("search.nothing-hint"), .scale = s});
    none->setMinWidth(width);
    none->setMinHeight(360.0F * s);
    page.addChild(std::move(none));
    return;
  }
  const auto stands = [](const StoreApp& app) { return !app.insteadOf.empty(); };
  const auto split = std::ranges::find_if_not(found.apps, stands);
  if (split != found.apps.begin()) {
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    box->addChild(m_parts.heading(i18n::tr("store.search.instead", "name", found.apps.front().insteadOf), tr("search.instead-note")));
    rows(*box, {found.apps.begin(), split}, 6, width);
    page.addChild(std::move(box));
  }
  std::vector<StoreApp> rest(split, found.apps.end());
  const auto android = [](const StoreApp& app) { return StoreData::android(app.id); };
  const bool both = std::ranges::any_of(rest, android) && !std::ranges::all_of(rest, android);
  if (both && visit.made != 0) {
    std::erase_if(rest, [&](const StoreApp& app) { return android(app) != (visit.made == 2); });
  }
  if (!rest.empty()) {
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    auto heading = m_parts.heading(i18n::trp("store.search.found", static_cast<long>(rest.size())));
    if (both) {
      heading->addChild(ui::segmented({.options = std::vector<ui::SegmentedOption>{{.label = tr("search.all")},
                                                                                   {.label = tr("search.linux")},
                                                                                   {.label = tr("search.android")}},
                                       .selectedIndex = visit.made,
                                       .scale = s,
                                       .onChange = [this, &visit](std::size_t made) {
                                         visit.made = made;
                                         visit.scroll = {};
                                         m_actions.rebuild();
                                       }}));
    }
    box->addChild(std::move(heading));
    rows(*box, rest, rest.size(), width);
    page.addChild(std::move(box));
  }
}

std::unique_ptr<Flex> StorePages::pair(const std::string& name, const std::string& value, Label** shown) {
  const float s = m_parts.scale();
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::sizeRow * s});
  row->addChild(m_parts.text(name, Tokens::typeBody.size, ColorRole::Label2));
  auto right = m_parts.text(value.empty() ? tr("unknown") : value, Tokens::typeBody.size, ColorRole::Label1);
  right->setFlexGrow(1.0F);
  right->setTextAlign(TextAlign::End);
  right->setFontWeight(FontWeight::Medium);
  if (shown != nullptr) {
    *shown = right.get();
  }
  row->addChild(std::move(right));
  return row;
}

void StorePages::offerFacts(const std::string& id, Label& download, Label& touches) {
  const auto* offer = m_parts.data().offer(id);
  if (offer == nullptr) {
    m_parts.await(StoreData::offerKey(id), [this, id, &download, &touches] { offerFacts(id, download, touches); });
    download.setText("…");
    touches.setText("…");
    return;
  }
  if (!offer->has_value()) {
    download.setText(tr("unknown"));
    touches.setText(tr("unknown"));
    return;
  }
  download.setText(formatFileSize((*offer)->downloadBytes));
  const std::string reach = app_access::line((*offer)->permissions);
  touches.setText(reach.empty() ? tr("access.nothing-short") : reach);
}

void StorePages::compare(Flex& page, const std::string& id, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const StoreTask* task = data.task(id);
  title(page, StoreParts::taskName(id), tr("compare.note"));
  if (task == nullptr) {
    return;
  }
  const std::vector<StoreApp> apps = data.appsOf(*task);
  if (apps.empty()) {
    return;
  }
  const std::size_t columns = std::min(StoreParts::columnsFor(width, kCard * s, Tokens::spaceP16 * s, 3), apps.size());
  const float cell = std::floor((width - Tokens::spaceP16 * s * static_cast<float>(columns - 1)) / static_cast<float>(columns));
  // The facts of the cards stay level: every card keeps room for the longest summary.
  const float letter = 0.52F * Tokens::typeParagraph.size;
  const float line = (cell - 2.0F * Tokens::spaceP16 * s) / (letter * s);
  const bool wraps = std::ranges::any_of(apps, [&](const StoreApp& app) { return static_cast<float>(app.summary.size()) > line; });
  const int lines = wraps ? 2 : 1;
  std::vector<std::unique_ptr<Flex>> cards;
  for (const StoreApp& app : apps) {
    cards.push_back(comparedCard(app, cards.empty(), cell, lines));
  }
  page.addChild(m_parts.grid(std::move(cards), columns, width, Tokens::spaceP16 * s, Tokens::spaceP16 * s));
  auto all = ui::row({.align = FlexAlign::Center});
  all->addChild(ui::button({.text = i18n::tr("store.compare.more", "place", placeName(task->place)), .fontSize = Tokens::typeBody.size * s,
                            .controlHeight = Tokens::sizeControlM * s,
                            .onClick = [this, place = task->place] { m_actions.go({.page = Page::Place, .about = place}); }}));
  page.addChild(std::move(all));
}

std::unique_ptr<Flex> StorePages::comparedCard(const StoreApp& app, bool first, float width, int lines) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto card = m_parts.plate();
  card->setGap(Tokens::spaceP12 * s);
  const float inner = width - 2.0F * Tokens::spaceP16 * s;
  auto picture = ui::column({.align = FlexAlign::Stretch, .onClick = [this, id = app.id] { m_parts.actions().show(id); }});
  picture->addChild(m_parts.cover(app.id, inner, std::round(inner * kShotRatio)));
  card->addChild(std::move(picture));

  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
  head->addChild(m_parts.icon(app, Tokens::sizeControlXl));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(app.name, Tokens::typeTitle3.size));
  words->addChild(m_parts.maker(app, Tokens::typeFootnote.size));
  head->addChild(std::move(words));
  if (first) {
    auto pick = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Fill2),
                         .radius = Tokens::sizeControlS * s / 2.0F, .minHeight = Tokens::sizeControlS * s});
    pick->addChild(m_parts.strong(tr("compare.pick"), Tokens::typeFootnote.size));
    head->addChild(std::move(pick));
  }
  card->addChild(std::move(head));
  auto summary = m_parts.text(app.summary, Tokens::typeParagraph.size, ColorRole::Label1, lines);
  summary->setLineHeight(Tokens::typeParagraph.line * s);
  auto held = ui::column({.align = FlexAlign::Stretch, .minHeight = static_cast<float>(lines) * Tokens::typeParagraph.line * s});
  held->addChild(std::move(summary));
  card->addChild(std::move(held));

  auto facts = ui::column({.align = FlexAlign::Stretch});
  facts->addChild(pair(tr("fact.updated"), store_words::ago(app.released, now())));
  facts->addChild(line());
  Label* download = nullptr;
  facts->addChild(pair(tr("fact.download"), {}, &download));
  facts->addChild(line());
  Label* touches = nullptr;
  facts->addChild(pair(tr("fact.touches"), {}, &touches));
  offerFacts(app.id, *download, *touches);
  facts->addChild(line());
  facts->addChild(pair(tr("fact.maker"), tr(app.verified ? "fact.maker-checked" : "fact.maker-unchecked")));
  card->addChild(std::move(facts));
  auto button = m_parts.installButton(app.id);
  if (first) {
    m_parts.watch(app.id, [b = button.get()](const StoreData::State& state) {
      b->setVariant(state.kind == Kind::Available ? ButtonVariant::Primary : ButtonVariant::Default);
    });
  }
  card->addChild(std::move(button));
  return card;
}

std::unique_ptr<Flex> StorePages::appHeader(const StoreApp& app, bool wide) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP20 * s});
  head->addChild(m_parts.icon(app, 80.0F));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(app.name, Tokens::typeLarge.size));
  words->addChild(m_parts.text(app.summary, Tokens::typeTitle3.size, ColorRole::Label1, 2));
  // Flathub checked who publishes it there; that says nothing about the other places.
  StoreApp made = app;
  made.verified = app.verified && data.source(app.id).source == "flathub";
  words->addChild(m_parts.maker(made, Tokens::typeBody.size));
  const StoreInstalled* installed = data.installed(app.id);
  const bool file = installed != nullptr && installed->source == "file"; // no other place knows it
  if (!file && StoreData::rated(app.id) && data.opinions() == StoreData::Opinions::Yes) {
    words->addChild(standing(app, wide));
  }
  head->addChild(std::move(words));

  const auto* offer = file ? nullptr : data.offer(app.id);
  const StoreSource from = file ? StoreSource{.source = "file"} : data.source(app.id);
  const std::uint64_t bytes = from.source != "flathub" ? from.downloadBytes
      : offer != nullptr && offer->has_value()         ? (*offer)->downloadBytes
                                                       : 0;
  const std::string size = bytes > 0 ? formatFileSize(bytes) : std::string();
  auto act = ui::column({.align = FlexAlign::End, .gap = Tokens::spaceP8 * s});
  auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  if (data.installed(app.id) != nullptr && !data.leaving(app.id)) {
    buttons->addChild(ui::button({.text = tr("remove"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlL * s,
                                  .radius = Tokens::sizeControlL * s / 2.0F, .onClick = [this, id = app.id] { m_actions.remove({id}, false); },
                                  .configure = [](Button& b) { b.setTabStop(true); }}));
  }
  if (const StoreData::Update* fresh = data.update(app.id); fresh != nullptr && !fresh->done) {
    // One that wants more is decided about where the page says what it wants.
    auto update = ui::button({.text = tr("updates.update"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlL * s,
                              .radius = Tokens::sizeControlL * s / 2.0F,
                              .onClick = [this, &data, id = app.id, asks = !fresh->about.wants.empty()] {
                                if (asks) {
                                  m_actions.go({.page = Page::Updates});
                                } else {
                                  data.startUpdate(id);
                                }
                              },
                              .configure = [](Button& b) { b.setTabStop(true); }});
    m_parts.watch([&data, id = app.id, b = update.get()] {
      const Kind kind = data.updateState(id).kind;
      b->setVisible(kind == Kind::Available || kind == Kind::Failed);
    });
    buttons->addChild(std::move(update));
  }
  const std::int64_t until = installed != nullptr ? installed->until : 0;
  if (until > 0 && !data.leaving(app.id)) {
    buttons->addChild(ui::button({.text = tr("try.keep"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlL * s,
                                  .radius = Tokens::sizeControlL * s / 2.0F,
                                  .onClick = [&data, id = app.id] { data.keepTried(id); },
                                  .configure = [](Button& b) { b.setTabStop(true); }}));
  } else if (installed == nullptr && from.source == "flathub") {
    auto trial = ui::button({.text = tr("try.day"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlL * s, .tooltip = tr("try.hint"),
                             .radius = Tokens::sizeControlL * s / 2.0F, .onClick = [&data, id = app.id] { data.tryOut(id); },
                             .configure = [](Button& b) { b.setTabStop(true); }});
    m_parts.watch(app.id, [b = trial.get()](const StoreData::State& state) {
      b->setVisible(state.kind == Kind::Available || state.kind == Kind::Failed);
    });
    buttons->addChild(std::move(trial));
  }
  buttons->addChild(m_parts.installButton(app.id, true, size));
  act->addChild(std::move(buttons));
  // How far it is, or why it stopped, has its own line, so nothing moves when it comes.
  auto below = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .minWidth = 168.0F * s,
                           .minHeight = (Tokens::typeFootnote.line + 8.0F) * s});
  ProgressBar* bar = static_cast<ProgressBar*>(
      below->addChild(ui::progressBar({.radius = 2.0F * s, .width = 168.0F * s, .height = Tokens::spaceP4 * s}))
  );
  Label* note = static_cast<Label*>(below->addChild(m_parts.text({}, Tokens::typeFootnote.size, ColorRole::Label2)));
  note->setTextAlign(TextAlign::End);
  note->setMaxWidth(320.0F * s);
  m_parts.watch(app.id, [bar, note, until](const StoreData::State& state) {
    bar->setVisible(state.kind == Kind::Installing || state.kind == Kind::Waiting);
    bar->setProgress(state.progress());
    const bool here = state.fixed && state.total > 0 && state.done == state.total;
    note->setText(here                                                             ? tr("putting-in-place")
                  : state.kind == Kind::Installing && state.total > 0
                      ? i18n::tr("store.done-of", "done", formatFileSize(state.done), "total", formatFileSize(state.total))
                  : state.kind == Kind::Installing && state.source != "flathub" && state.source != "f-droid" ? tr("waiting-password")
                  : state.kind == Kind::Waiting || state.kind == Kind::Installing ? tr("waiting-turn")
                  : state.kind == Kind::Removing                                  ? tr("removing")
                  : state.stayed                                                  ? store_words::stayed(state.reason, state.source)
                  : !state.reason.empty()                                         ? store_words::failure(state.reason, state.source)
                  : until > 0                                                     ? store_words::goes(until, now())
                                                                                  : std::string());
    note->setColor(colorSpecFromRole(state.reason.empty() ? ColorRole::Label2 : ColorRole::DangerText));
  });
  act->addChild(std::move(below));
  head->addChild(std::move(act));
  return head;
}

std::unique_ptr<Flex> StorePages::screenshots(StoreVisit& visit, const StorePage& page, float width) {
  const float s = m_parts.scale();
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  const std::size_t count = page.screenshots.size();
  visit.shot = std::min(visit.shot, count - 1);
  box->addChild(m_parts.screenshot(page.screenshots[visit.shot], width, std::round(width * kShotRatio), true));
  if (count > 1) {
    auto pager = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP8 * s});
    const auto step = [&](const char* glyph, const char* hint, std::size_t to) {
      return ui::button({.glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Ghost,
                         .tooltip = tr(hint), .radius = Tokens::sizeControlM * s / 2.0F, .width = Tokens::sizeControlM * s,
                         .height = Tokens::sizeControlM * s, .onClick = [this, &visit, to] {
                           visit.shot = to;
                           m_actions.rebuild();
                         },
                         .configure = [](Button& b) { b.setTabStop(true); }});
    };
    pager->addChild(step("chevron-left", "shot.previous", (visit.shot + count - 1) % count));
    for (std::size_t i = 0; i < count; ++i) {
      const float dot = Tokens::componentPageDotsDot * s;
      pager->addChild(ui::box({.fill = colorSpecFromRole(i == visit.shot ? ColorRole::Label1 : ColorRole::Fill3),
                               .radius = dot / 2.0F, .width = dot, .height = dot}));
    }
    pager->addChild(step("chevron-right", "shot.next", (visit.shot + 1) % count));
    box->addChild(std::move(pager));
  }
  return box;
}

std::unique_ptr<Flex> StorePages::paragraphs(const std::vector<std::string>& lines) {
  const float s = m_parts.scale();
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  for (const std::string& words : lines) {
    auto label = m_parts.text(words, Tokens::typeParagraph.size, ColorRole::Label1, 40);
    label->setLineHeight(Tokens::typeParagraph.line * s);
    label->setMaxWidth(kTextMost * s);
    box->addChild(std::move(label));
  }
  return box;
}

std::unique_ptr<Flex> StorePages::fact(const std::string& glyph, ColorRole color, const std::string& words) {
  const float s = m_parts.scale();
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::sizeRow * s});
  row->addChild(ui::glyph({.glyph = glyph, .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(color)}));
  auto label = m_parts.text(words, Tokens::typeBody.size, ColorRole::Label1, 2);
  label->setFlexGrow(1.0F);
  row->addChild(std::move(label));
  return row;
}

std::string StorePages::sourceName(const StoreSource& source) {
  return source.source == "system" ? i18n::tr("store.source.packages", "name", source.name)
      : source.source == "snap"    ? tr("source.snap")
      : source.source == "f-droid" ? tr("source.f-droid")
                                   : tr("source.flathub");
}

float StorePages::sourcePickerHeight(std::size_t places) {
  return (2.0F * Tokens::spaceP16) + Tokens::typeHeadline.line + (static_cast<float>(places) * (kPlace + Tokens::spaceP8)) +
      Tokens::spaceP12 + Tokens::typeFootnote.line;
}

std::unique_ptr<Flex> StorePages::sourcePicker(const StoreApp& app, float scale, std::function<void()> close) {
  const float s = scale;
  StoreData& data = m_parts.data();
  const std::string chosen = data.source(app.id).source;
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP16 * s,
                         .minWidth = kPicker * s, .maxWidth = kPicker * s});
  box->addChild(m_parts.strong(i18n::tr("store.source.question", "name", app.name), Tokens::typeHeadline.size));
  for (StoreSource place : data.sources(app.id)) {
    std::string missing;
    if (place.source == "flathub") {
      if (const auto* offer = data.offer(app.id); offer != nullptr && offer->has_value()) {
        place.downloadBytes = (*offer)->downloadBytes;
      }
    } else if (place.source == "snap") {
      const auto* snap = data.snap(app.id);
      if (snap == nullptr || !snap->has_value()) {
        missing = tr(snap == nullptr ? "source.asking" : "source.no-snap");
      } else {
        place = **snap;
      }
    }
    const bool flathub = place.source == "flathub";
    const bool on = place.source == chosen;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .paddingH = Tokens::spaceP12 * s,
                        .fill = on ? colorSpecFromRole(ColorRole::Accent, 0.12F) : colorSpecFromRole(ColorRole::Fill1),
                        .radius = Style::scaledRadius(Tokens::radiusR8, s), .minHeight = kPlace * s});
    row->addChild(ui::radioButton({.checked = on, .enabled = missing.empty(), .scale = s}));
    auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    top->addChild(m_parts.strong(sourceName(place), Tokens::typeBody.size));
    std::string about = place.version;
    if (place.downloadBytes > 0) {
      about += (about.empty() ? "" : ", ") + formatFileSize(place.downloadBytes);
    }
    auto facts = m_parts.text(missing.empty() ? about : std::string(), Tokens::typeFootnote.size, ColorRole::Label2);
    facts->setFlexGrow(1.0F);
    top->addChild(std::move(facts));
    if (missing.empty()) {
      const auto reach = flathub && data.offer(app.id) != nullptr && data.offer(app.id)->has_value()
          ? app_access::list((*data.offer(app.id))->permissions)
          : std::vector<app_access::Access>{};
      const bool boxed = flathub || place.sandboxed;
      const bool wide = std::ranges::any_of(reach, &app_access::Access::wide);
      top->addChild(ui::glyph({.glyph = std::string(!boxed ? "lock-open" : wide ? "shield-exclamation" : "shield-check"),
                               .glyphSize = Tokens::sizeSymbolInline * s,
                               .color = colorSpecFromRole(boxed && !wide ? ColorRole::Success : ColorRole::Warning)}));
      top->addChild(m_parts.text(tr(!boxed ? "source.full" : wide ? "yours.wide" : "yours.sandboxed"), Tokens::typeFootnote.size,
                                 ColorRole::Label2));
    }
    words->addChild(std::move(top));
    const std::string what = !missing.empty() ? missing
        : flathub                             ? tr("source.flathub-about")
                                              : tr(place.sandboxed ? "source.snap-about" : "source.full-about");
    words->addChild(m_parts.text(what, Tokens::typeFootnote.size, ColorRole::Label1));
    row->addChild(std::move(words));
    if (missing.empty()) {
      StoreParts::pressable(*row, sourceName(place), ColorRole::Fill2, [&data, id = app.id, source = place.source, close] {
        data.choose(id, source);
        close();
      });
    }
    box->addChild(std::move(row));
  }
  auto held = ui::column({.align = FlexAlign::Stretch});
  held->setPadding(Tokens::spaceP4 * s, 0.0F, 0.0F, 0.0F);
  held->addChild(m_parts.text(tr("source.all-signed"), Tokens::typeFootnote.size, ColorRole::Label2));
  box->addChild(std::move(held));
  return box;
}

std::unique_ptr<Flex> StorePages::source(const StorePage& page) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const StoreSource from = data.source(page.app.id);
  auto box = m_parts.plate();
  box->setPadding(Tokens::spaceP12 * s, Tokens::spaceP16 * s, Tokens::spaceP4 * s, Tokens::spaceP16 * s);
  // As high with the button as without, so nothing moves when the other places are known.
  auto top = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlM * s});
  auto title = m_parts.strong(tr("source.title"), Tokens::typeHeadline.size);
  title->setFlexGrow(1.0F);
  top->addChild(std::move(title));
  const std::string name = from.source == "system" ? from.name : sourceName(from);
  if (const StoreInstalled* here = data.installed(page.app.id); here != nullptr && !data.leaving(page.app.id)) {
    if (here->source != "flathub") {
      top->addChild(m_parts.text(name, Tokens::typeBody.size, ColorRole::Label2));
    }
  } else if (data.sources(page.app.id).size() > 1) {
    Button* pick = static_cast<Button*>(top->addChild(ui::button({.text = name, .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s,
                              .configure = [this, app = page.app](Button& b) {
                                b.setTabStop(true);
                                b.setGlyph("chevron-down");
                                b.setGlyphTrailing(true);
                                b.setOnClick([this, app, &b] { m_actions.pickSource(app, b); });
                              }})));
    m_parts.watch(page.app.id, [pick](const StoreData::State& state) { pick->setEnabled(!state.busy()); });
  } else if (from.source == "f-droid") {
    top->addChild(m_parts.text(from.name.empty() ? name : from.name, Tokens::typeBody.size, ColorRole::Label2));
  }
  box->addChild(std::move(top));
  if (from.source == "f-droid") {
    box->addChild(fact("device-mobile", ColorRole::Label2, tr("source.android-made")));
    box->addChild(line());
    box->addChild(fact("shield-check", ColorRole::Success, tr("source.box")));
    box->addChild(line());
    box->addChild(fact("lock", ColorRole::Label2, tr("source.signed")));
    box->addChild(line());
    box->addChild(fact("code", ColorRole::Label2, tr(store_words::openSource(page.license) ? "source.open" : "source.shut")));
    return box;
  }
  if (from.source != "flathub") {
    const bool snap = from.source == "snap";
    box->addChild(fact(from.sandboxed ? "shield-check" : "lock-open", from.sandboxed ? ColorRole::Success : ColorRole::Warning,
                       tr(from.sandboxed ? "source.snap-box" : "source.no-box")));
    box->addChild(line());
    if (!snap || !from.publisher.empty()) {
      box->addChild(fact(from.verified ? "rosette-discount-check-filled" : "users",
                         from.verified ? ColorRole::AccentText : ColorRole::Label2,
                         i18n::tr(snap ? "store.source.published" : "store.source.packaged", "name", snap ? from.publisher : from.name)));
      box->addChild(line());
    }
    box->addChild(fact("lock", ColorRole::Label2, tr("source.signed")));
    box->addChild(line());
    box->addChild(fact("key", ColorRole::Label2, tr("source.password")));
    return box;
  }
  if (const auto reach = m_parts.data().reach(page.app.id)) {
    const bool wide = std::ranges::any_of(app_access::list(*reach), &app_access::Access::wide);
    box->addChild(fact(wide ? "shield-exclamation" : "shield-check", wide ? ColorRole::Warning : ColorRole::Success,
                       tr(wide ? "source.box-wide" : "source.box")));
    box->addChild(line());
  }
  box->addChild(fact(page.app.verified ? "rosette-discount-check-filled" : "users",
                     page.app.verified ? ColorRole::AccentText : ColorRole::Label2,
                     tr(page.app.verified ? "source.makers" : "source.volunteers")));
  box->addChild(line());
  box->addChild(fact("lock", ColorRole::Label2, tr("source.signed")));
  box->addChild(line());
  box->addChild(fact("code", ColorRole::Label2, tr(store_words::openSource(page.license) ? "source.open" : "source.shut")));
  return box;
}

std::unique_ptr<Flex> StorePages::access(const StoreApp& app) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto box = m_parts.plate(tr("access.title"));
  const auto words = data.reach(app.id);
  if (!words.has_value()) {
    const bool asking = data.offer(app.id) == nullptr;
    box->addChild(fact(asking ? "refresh" : "cloud-off", ColorRole::Label2, tr(asking ? "access.asking" : "access.unknown")));
    return box;
  }
  const std::vector<app_access::Access> rows = app_access::list(*words);
  const std::vector<std::string>& refused = data.refused(app.id);
  for (const app_access::Access& reach : rows) {
    auto row = fact(reach.glyph, ColorRole::Label2, reach.label);
    const bool allowed = !std::ranges::all_of(reach.words, [&](const std::string& w) { return std::ranges::contains(refused, w); });
    if (!reach.fixed) {
      row->addChild(ui::toggle({.checkedImmediate = allowed, .toggleSize = ToggleSize::Small, .scale = s,
                              .onChange = [&data, id = app.id, words = reach.words](bool on) { data.refuse(id, words, !on); }}));
    }
    box->addChild(std::move(row));
    box->addChild(line());
  }
  const bool fixed = !rows.empty() && rows.front().fixed;
  const bool android = words->size() == 1 && words->front() == "android";
  auto note = m_parts.text(tr(rows.empty()                             ? "access.nothing"
                              : android                                ? "access.note-android"
                              : fixed                                  ? (rows.front().wide ? "access.note-full" : "access.note-snap")
                              : data.installed(app.id) != nullptr      ? "access.note-installed"
                                                                       : "access.note"),
                           Tokens::typeFootnote.size, ColorRole::Label2, 3);
  note->setLineHeight(Tokens::typeFootnote.line * s);
  auto held = ui::column({.align = FlexAlign::Stretch});
  held->setPadding(Tokens::spaceP12 * s, 0.0F, Tokens::spaceP12 * s, 0.0F);
  held->addChild(std::move(note));
  box->addChild(std::move(held));
  return box;
}

std::unique_ptr<Flex> StorePages::facts(const StorePage& page) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  auto box = m_parts.plate(tr("fact.title"));
  const StoreSource from = data.source(page.app.id);
  box->addChild(pair(tr("fact.version"), from.version.empty() ? page.app.version : from.version));
  // The date is Flathub's; the other places don't say when theirs came.
  if (from.source == "flathub") {
    box->addChild(line());
    box->addChild(pair(tr("fact.updated"), store_words::ago(page.app.released, now())));
  }
  const auto* offer = data.offer(page.app.id);
  if (const StoreInstalled* here = data.installed(page.app.id); here != nullptr) {
    box->addChild(line());
    box->addChild(pair(tr("fact.on-disk"), formatFileSize(here->bytes)));
  } else if (from.source != "flathub") {
    if (from.downloadBytes > 0) {
      box->addChild(line());
      box->addChild(pair(tr("fact.download"), formatFileSize(from.downloadBytes)));
    }
    if (from.installedBytes > 0) {
      box->addChild(line());
      box->addChild(pair(tr("fact.on-disk"), formatFileSize(from.installedBytes)));
    }
  } else if (offer != nullptr && offer->has_value()) {
    box->addChild(line());
    box->addChild(pair(tr("fact.download"), formatFileSize((*offer)->downloadBytes)));
    if ((*offer)->sharedBytes > 0) {
      auto held = ui::column({.align = FlexAlign::Stretch});
      held->setPadding(0.0F, 0.0F, Tokens::spaceP12 * s, 0.0F);
      held->addChild(m_parts.text(i18n::tr("store.fact.shared", "size", formatFileSize((*offer)->sharedBytes)),
                                  Tokens::typeFootnote.size, ColorRole::Label2, 2));
      box->addChild(std::move(held));
    }
    box->addChild(line());
    box->addChild(pair(tr("fact.on-disk"), formatFileSize((*offer)->installedBytes)));
  }
  if (const auto* downloads = data.downloads(page.app.id); downloads != nullptr && downloads->has_value() && (*downloads)->all > 0) {
    box->addChild(line());
    box->addChild(pair(tr("fact.downloads"), store_words::count((*downloads)->all)));
  }
  static constexpr std::array kLinks{"homepage", "bugtracker", "donation"};
  for (const char* kind : kLinks) {
    const auto link = std::ranges::find(page.links, kind, &std::pair<std::string, std::string>::first);
    if (link == page.links.end()) {
      continue;
    }
    box->addChild(line());
    const std::string name = tr(std::string("link.") + kind);
    auto row = ui::row({.align = FlexAlign::Center, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                        .minHeight = Tokens::sizeRow * s});
    row->setRowOutset(Tokens::spaceP8 * s);
    StoreParts::pressable(*row, name, ColorRole::Fill1, [this, address = link->second] { m_actions.openLink(address); });
    auto words = m_parts.text(name, Tokens::typeBody.size, ColorRole::AccentText);
    words->setFlexGrow(1.0F);
    row->addChild(std::move(words));
    row->addChild(ui::glyph({.glyph = std::string("external-link"), .glyphSize = Tokens::sizeSymbol * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
    box->addChild(std::move(row));
  }
  return box;
}

// An app that came from a file: the store knows nothing about it but what the file said.
void StorePages::fromFile(Flex& page, const StoreInstalled& here, float width) {
  const float s = m_parts.scale();
  page.addChild(appHeader(here.app, width >= kTwoColumns * s));
  auto box = m_parts.plate(tr("source.title"));
  const bool android = here.app.id.starts_with("apk/");
  box->addChild(android ? fact("device-mobile", ColorRole::Label2, tr("source.android"))
                        : fact("file", ColorRole::Label2, tr("source.file-packed")));
  box->addChild(line());
  box->addChild(fact("clock", ColorRole::Label2, tr("source.file-stays")));
  box->addChild(line());
  box->addChild(android ? fact("shield-check", ColorRole::Success, tr("source.box"))
                        : fact("lock-open", ColorRole::Warning, tr("source.no-box")));
  auto facts = m_parts.plate(tr("fact.title"));
  facts->addChild(pair(tr("fact.version"), here.app.version.empty() ? tr("unknown") : here.app.version));
  facts->addChild(line());
  facts->addChild(pair(tr("fact.on-disk"), formatFileSize(here.bytes)));
  std::vector<std::unique_ptr<Flex>> both;
  both.push_back(std::move(box));
  both.push_back(std::move(facts));
  const float gap = Tokens::spaceP16 * s;
  page.addChild(m_parts.grid(std::move(both), StoreParts::columnsFor(width, 280.0F * s, gap, 2), width, gap, gap));
}

void StorePages::app(Flex& page, StoreVisit& visit, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const std::string& id = visit.route.about;
  if (const StoreInstalled* here = data.installed(id); here != nullptr && here->source == "file") {
    fromFile(page, *here, width);
    return;
  }
  const auto* known = data.page(id);
  if (known == nullptr) {
    return;
  }
  if (!known->has_value()) {
    auto none = ui::emptyState({.glyph = "package", .title = tr("app.gone"), .body = tr("app.gone-hint"), .scale = s});
    none->setMinWidth(width);
    none->setMinHeight(360.0F * s);
    page.addChild(std::move(none));
    return;
  }
  const StorePage& shown = **known;
  const bool wide = width >= kTwoColumns * s;
  page.addChild(appHeader(shown.app, wide));

  const float side = kSide * s;
  const float main = wide ? width - side - Tokens::spaceP16 * s : width;
  auto left = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s, .minWidth = main, .maxWidth = main});
  if (!shown.screenshots.empty()) {
    left->addChild(screenshots(visit, shown, main));
  }
  if (!shown.description.empty()) {
    left->addChild(paragraphs(shown.description));
  }
  // Another place can have an older version, without what is new here.
  const StoreSource from = data.source(id);
  if (!shown.releaseNotes.empty() && (from.source == "flathub" || from.version.contains(shown.app.version))) {
    auto fresh = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    fresh->addChild(m_parts.heading(i18n::tr("store.app.news", "version", shown.app.version), store_words::ago(shown.app.released, now())));
    fresh->addChild(paragraphs(shown.releaseNotes));
    left->addChild(std::move(fresh));
  }
  ratings(*left, shown.app, main);
  auto right = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .minWidth = wide ? side : main,
                           .maxWidth = wide ? side : main});
  right->addChild(source(shown));
  right->addChild(access(shown.app));
  right->addChild(facts(shown));
  auto both = wide ? ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP16 * s})
                   : ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  both->addChild(std::move(left));
  both->addChild(std::move(right));
  page.addChild(std::move(both));
  shelf(page, i18n::tr("store.app.goes-with", "name", shown.app.name), {}, data.similar(id).apps, width);
}
