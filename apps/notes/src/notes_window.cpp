#include "notes_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "notes/note.h"
#include "platform/display.h"
#include "platform/input_events.h"
#include "platform/toplevel.h"
#include "sidebar.h"
#include "ui/builders.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/search_picker.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "window_parts.h"

#include <algorithm>
#include <ctime>

namespace notes {

  namespace {
    // Rulebook §9.17 (narrow), logical px of the window.
    constexpr float kFloatBelow = 800.0F;
    constexpr float kOneColumnBelow = 560.0F;

    using desk::notes::Failure;
    using Text = std::expected<std::string, Failure>;
    using Made = std::expected<desk::notes::Document, Failure>;

    // Notes to choose from, with the keys in its field.
    class NotePicker final : public SearchPicker, public AppPopover::KeyHandler {
    public:
      bool handlePopoverKey(const KeyboardEvent&) override { return false; }
      InputArea* popoverFocus() override { return filterInputArea(); }
    };

    float topLine(float s) { return NotesWindow::captionHeight() * s; }

    std::chrono::milliseconds untilMidnight() {
      const auto now = std::chrono::system_clock::now();
      const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
      std::tm day{};
      localtime_r(&seconds, &day);
      day.tm_hour = 0;
      day.tm_min = 0;
      day.tm_sec = 0;
      ++day.tm_mday;
      day.tm_isdst = -1;
      const auto next = std::chrono::system_clock::from_time_t(std::mktime(&day));
      return std::chrono::ceil<std::chrono::milliseconds>(next - now) + std::chrono::seconds(1);
    }
  } // namespace

  NotesWindow::NotesWindow(AppWindow& window, Display& display, NoteHub& hub, LinkShare* link,
                           std::function<bool()> hour24, std::function<bool()> reminds, std::function<void()> rowsShown,
                           std::function<void(const std::filesystem::path&)> keepOnTop)
      : m_window(window), m_display(display), m_hub(hub), m_library(hub.library()), m_link(link),
        m_hour24(std::move(hour24)), m_reminds(std::move(reminds)), m_rowsShown(std::move(rowsShown)),
        m_keepOnTop(std::move(keepOnTop)),
        m_page(hub.library().folder(), hub.events(View::Main)), m_drop(display, window, m_page),
        m_points(window.input(),
                 {.toggle = [this](const Card& card, const desk::notes::ListedLine& point) { toggle(card, point); },
                  .open = [this](const Card& card, const desk::notes::ListedLine& point) { openPoint(card, point); },
                  .add = [this](const std::string& words) { addPoint(words); },
                  .chooseNote = [this](const Node* anchor) { chooseNote(anchor); },
                  .filter =
                      [this](PointFilter filter) {
                        m_filter = filter;
                        refreshPoints();
                      },
                  .showAll = [this] { choose({.place = Place::KeyPoints, .notebook = {}}); }}),
        m_list(hub.library().folder()) {
    m_hub.attach(View::Main, *this);
    m_list.activated = [this](const std::filesystem::path& note) {
      // Typing never goes into a note the user has not clicked into.
      m_window.input().setFocus(nullptr);
      select(note, true, false);
    };
    m_list.menu = [this](const std::filesystem::path& note, float x, float y) { showMenu(note, x, y); };
    m_window.setSidebarBuilder([this](Renderer&, float, float) { return buildSidebar(); });
    m_window.setContentBuilder([this](Renderer&, float width, float height) { return buildContent(width, height); });
    m_window.setContentSizeCallback([this](float width, float height) {
      m_contentWidth = width;
      m_contentHeight = height;
      contentSized();
      arrange();
    });
    m_window.setKeyHandler([this](const KeyboardEvent& event) { return handleKey(event); });
    m_window.setFirstKeyHandler([this](const KeyboardEvent& event) {
      if (event.pressed && !event.preedit && event.modifiers == 0 && KeySymbol::isEscape(event.sym) && m_oneColumn
          && typingInPage()) {
        // The page has this key first: it closes what it has open, else leaves the text.
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          if (!typingInPage()) {
            showList();
          }
        });
      }
      return false;
    });
    m_window.setPasteElse([this](const Input& input) { return takesPicture(input); });
    m_window.setCloseGuard([this] { return m_hub.mayClose(View::Main); });
    m_window.setActiveCallback([this](bool active) {
      if (active) {
        // "Today" and the times move on while the window is away.
        readTimes();
      } else {
        m_hub.apply(m_hub.notes().flush());
      }
    });
    waitForMidnight();
  }

  bool NotesWindow::takesPicture(const Input& input) const {
    return m_hub.notes().shownEditable() && inside(&input, m_pageNode) && offersPicture(m_display.clipboardTypes());
  }

  bool NotesWindow::typingInPage() { return inside(m_window.input().focusedArea(), m_pageNode); }

  void NotesWindow::showList() {
    m_pageInFront = false;
    arrange();
  }

  void NotesWindow::waitForMidnight() {
    m_midnight.startRepeating(m_window.shownTimers(), untilMidnight(), [this] {
      readTimes();
      waitForMidnight();
    });
  }

  void NotesWindow::readTimes() {
    refreshSidebar();
    refreshList();
    refreshPage();
    refreshPoints();
    m_page.refresh();
  }

  NotesWindow::~NotesWindow() { m_hub.detach(View::Main); }

  float NotesWindow::captionHeight() { return Tokens::spaceP48 + Tokens::spaceP8; }

  std::chrono::year_month_day NotesWindow::today() const { return dayOf(std::chrono::system_clock::now()); }

  bool NotesWindow::isDeleted(const std::filesystem::path& note) const {
    return !note.empty() && *note.begin() == desk::notes::kDeletedFolder;
  }

  const desk::notes::Row* NotesWindow::row(const std::filesystem::path& note) const {
    for (const auto* rows : {&m_catalogue->rows, &m_catalogue->deleted}) {
      const auto at = std::ranges::find_if(*rows, [&](const desk::notes::Row& entry) { return entry.path == note; });
      if (at != rows->end()) {
        return &*at;
      }
    }
    return nullptr;
  }

  std::unique_ptr<Node> NotesWindow::buildSidebar() {
    const float s = m_window.uiScale();
    m_sidebarNotebooks = m_catalogue->notebooks;
    const auto pick = [this](const Selection& selection) {
      choose(selection);
      closeFloatingSidebar();
    };
    std::optional<SearchActions> searching;
    if (!m_floating) {
      searching = SearchActions{.changed = [this](const std::string& query) { search(query); },
                                .key = [this](std::uint32_t sym, std::uint32_t) { return searchKey(sym); }};
    }
    auto sidebar = std::make_unique<Sidebar>(
        s, m_sidebarNotebooks, countPlaces(*m_catalogue, today()), m_selection, m_query,
        Sidebar::Actions{
            .select = pick,
            .newNotebook = [this, pick] { askNotebook([pick](const std::string& name) {
                              pick({.place = Place::Notebook, .notebook = name});
                            }); },
            .search = std::move(searching)});
    // Window buttons on the left belong to the leftmost column; a floating sidebar is none.
    if (Style::windowButtonsLeft() && !m_floating) {
      if (auto buttons = m_window.buildWindowButtons()) {
        sidebar->insertChildAt(0, std::move(buttons));
      }
    }
    m_sidebar = sidebar.get();
    return sidebar;
  }

  std::unique_ptr<Node> NotesWindow::buildList() {
    const float s = m_window.uiScale();
    const float step =
        isResolvedLightTheme() ? Tokens::componentNoteListPlaneLight : Tokens::componentNoteListPlaneDark;
    auto plane = ui::column({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::View)});
    auto column = ui::column(
        {.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::SolidThin, step), .flexGrow = 1.0F});

    auto head = ui::row({.out = &m_listHead, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                         .minHeight = topLine(s)});
    head->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, (m_floating ? Tokens::spaceP12 : Tokens::spaceP20) * s);
    m_sidebarButton = nullptr;
    if (m_floating) {
      auto toggle = iconButton("layout-sidebar", i18n::tr("desk.window.sidebar"), s, [this] { m_window.toggleSidebar(); });
      m_sidebarButton = toggle.get();
      head->addChild(std::move(toggle));
    }
    head->addChild(ui::label({.out = &m_listTitle,
                              .fontSize = Tokens::typeTitle2.size * s,
                              .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::Label1),
                              .maxLines = 1,
                              .ellipsize = TextEllipsize::End,
                              .flexGrow = 1.0F}));
    const float side = Tokens::sizeControlM * s;
    head->addChild(ui::button({.glyph = std::string("plus"),
                               .glyphSize = Tokens::sizeSymbol * s,
                               .variant = ButtonVariant::Primary,
                               .tooltip = i18n::tr("notes.commands.new-note"),
                               .padding = 0.0F,
                               .radius = side / 2.0F,
                               .width = side,
                               .height = side,
                               .onClick = [this] { newNote(); }}));
    column->addChild(std::move(head));

    m_listSearch = nullptr;
    if (m_floating) {
      column->addChild(searchRow(s, Tokens::spaceP8 * s, m_query,
                                 {.changed = [this](const std::string& query) { search(query); },
                                  .key = [this](std::uint32_t sym, std::uint32_t) { return searchKey(sym); }},
                                 &m_listSearch));
    }

    auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .flexGrow = 1.0F});
    body->setPadding(Tokens::spaceP4 * s, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP8 * s);
    body->addChild(ui::label({.out = &m_listEmpty,
                              .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2),
                              .textAlign = TextAlign::Center,
                              .visible = false}));
    body->addChild(ui::virtualListView(
        {.out = &m_listView,
         .itemGap = Tokens::spaceP4 * s,
         .adapter = &m_list,
         .flexGrow = 1.0F,
         .configure = [](VirtualListView& list) { list.scrollView().setScrollbarAutoHide(true); }}));
    column->addChild(std::move(body));
    plane->addChild(std::move(column));
    return plane;
  }

  std::unique_ptr<Node> NotesWindow::buildPageColumn() {
    const float s = m_window.uiScale();
    auto column = ui::column({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::View)});
    auto top = ui::row({.out = &m_pageTop, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                        .minHeight = topLine(s)});
    top->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F, Tokens::spaceP32 * s);

    auto back = iconButton("chevron-left", i18n::tr("notes.page.back"), s, [this] { showList(); });
    m_back = back.get();
    top->addChild(std::move(back));
    const float dot = Tokens::spaceP8 * s;
    top->addChild(ui::box({.out = &m_dot, .radius = dot / 2.0F, .width = dot, .height = dot}));
    const auto footnote = [&](Label*& out, ColorRole ink, float grow) {
      top->addChild(ui::label({.out = &out,
                               .fontSize = Tokens::typeFootnote.size * s,
                               .fontFeatures = std::string("tnum"),
                               .color = colorSpecFromRole(ink),
                               .maxLines = 1,
                               .ellipsize = TextEllipsize::End,
                               .flexGrow = grow}));
    };
    footnote(m_place, ColorRole::Label2, 0.0F);
    footnote(m_state, ColorRole::Label3, 1.0F);
    top->addChild(ui::button({.out = &m_restore,
                              .text = i18n::tr("notes.commands.restore"),
                              .fontSize = Tokens::typeBody.size * s,
                              .variant = ButtonVariant::Default,
                              .onClick = [this] { restoreNote(m_shown); }}));
    auto pin = iconButton("pin", i18n::tr("notes.pin.button"), s, [this] { m_keepOnTop(m_shown); });
    m_pin = pin.get();
    top->addChild(std::move(pin));
    auto share = iconButton("share-2", i18n::tr("notes.commands.share"), s, [this] {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_share, 0.0F, m_share->height(), x, y);
      showShare(m_shown, x, y);
    });
    m_share = share.get();
    top->addChild(std::move(share));
    auto more = iconButton("dots", i18n::tr("notes.page.more"), s, [this] {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(m_more, 0.0F, m_more->height(), x, y);
      showMenu(m_shown, x, y);
    });
    m_more = more.get();
    top->addChild(std::move(more));
    column->addChild(std::move(top));

    auto area = ui::node({});
    m_page.setScale(s);
    // A change of the desktop's clock or of its reminders rebuilds the window.
    m_page.setClock(m_hour24());
    m_page.setReminds(m_reminds());
    m_pageNode = area->addChild(m_page.build(0.0F, 0.0F));
    m_empty = area->addChild(ui::column({.align = FlexAlign::Stretch}));
    area->setFlexGrow(1.0F);
    m_pageArea = column->addChild(std::move(area));
    return column;
  }

  std::unique_ptr<Node> NotesWindow::buildContent(float width, float height) {
    m_contentWidth = width;
    m_contentHeight = height;
    auto root = ui::node({});
    root->setFlexGrow(1.0F);
    m_root = root.get();
    m_listColumn = static_cast<Flex*>(root->addChild(buildList()));
    m_separator = root->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)}));
    m_pageColumn = static_cast<Flex*>(root->addChild(buildPageColumn()));
    m_pointsNode = root->addChild(m_points.build(m_window.uiScale()));
    m_edge = root->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)}));
    m_windowButtons = nullptr;
    if (auto buttons = m_window.buildWindowButtons()) {
      m_windowButtons = m_pageTop->addChild(std::move(buttons));
    }
    m_emptyShown = -1;
    contentSized();
    refreshList();
    refreshPage();
    arrange();
    refreshPoints();
    // Not from inside the build: showing a note changes the nodes it makes.
    DeferredCall::callLaterIfAlive(m_alive, [this] { ensureSelection({}); });
    m_drop.follow();
    return root;
  }

  void NotesWindow::contentSized() {
    const float s = m_window.uiScale();
    const auto window = static_cast<float>(m_window.surface()->windowWidth());
    const bool floating = window < kFloatBelow * s;
    m_oneColumn = window < kOneColumnBelow * s;
    if (floating != m_floating) {
      // It rebuilds the window, so not from inside a layout or a build.
      DeferredCall::callLaterIfAlive(m_alive, [this, floating] {
        if (floating != m_floating) {
          m_floating = floating;
          m_window.setSidebarFloating(floating);
        }
      });
    }
  }

  void NotesWindow::arrange() {
    if (m_root == nullptr) {
      return;
    }
    const float s = m_window.uiScale();
    const float width = m_contentWidth;
    const float height = m_contentHeight;
    const bool points = showsPoints();
    // An empty state takes the only column, so its button is in reach.
    const bool page = !points && (!m_oneColumn || m_pageInFront || m_emptyShown > 0);
    const bool list = !points && (!m_oneColumn || !page);
    const float listWidth = m_oneColumn ? width : Tokens::componentSidebarWidthWide * s;
    const float pageX = m_oneColumn ? 0.0F : listWidth;
    const float pageWidth = std::max(0.0F, width - pageX);
    const float pageHeight = std::max(0.0F, height - topLine(s));
    const float line = std::max(1.0F, s);

    m_root->setSize(width, height);
    m_listColumn->setVisible(list);
    m_listColumn->setPosition(0.0F, 0.0F);
    m_listColumn->setSize(listWidth, height);
    m_separator->setVisible(!m_oneColumn && !points);
    m_separator->setPosition(listWidth - line, 0.0F);
    m_separator->setSize(line, height);
    m_separator->setZIndex(1);
    // Against a docked sidebar.
    m_edge->setVisible(!m_floating && m_window.sidebarVisible());
    m_edge->setPosition(0.0F, 0.0F);
    m_edge->setSize(line, height);
    m_edge->setZIndex(1);
    m_pageColumn->setVisible(page);
    // Drops are tested by place alone, so a hidden page lies beside the window.
    m_pageColumn->setPosition(page ? pageX : width, 0.0F);
    m_pageColumn->setSize(pageWidth, height);
    m_back->setVisible(m_oneColumn && m_emptyShown <= 0);
    // Back stands where the list's sidebar button stands.
    m_pageTop->setPadding(0.0F, Tokens::spaceP8 * s, 0.0F,
                          (m_back->visible() ? Tokens::spaceP12 : Tokens::spaceP32) * s);
    m_pageArea->setSize(pageWidth, pageHeight);
    m_pageNode->setSize(pageWidth, pageHeight);
    m_empty->setSize(pageWidth, pageHeight);
    m_page.resize(pageWidth, pageHeight);

    m_pointsNode->setVisible(points);
    m_pointsNode->setPosition(0.0F, 0.0F);
    m_pointsNode->setSize(width, height);
    if (points) {
      const auto window = static_cast<float>(m_window.surface()->windowWidth());
      m_points.resize(width, height, window < kFloatBelow * s ? 1 : 2);
      // The sidebar button keeps its place from the list to the cards.
      const float left = m_floating ? Tokens::spaceP12 : Tokens::spaceP24;
      m_points.head()->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, left * s);
    }

    if (m_windowButtons != nullptr) {
      const bool left = Style::windowButtonsLeft();
      Flex* host = points ? m_points.head()
          : left          ? (list ? m_listHead : m_pageTop)
                          : (page ? m_pageTop : m_listHead);
      if (m_windowButtons->parent() != host) {
        auto buttons = m_windowButtons->parent()->removeChild(m_windowButtons);
        if (left) {
          host->insertChildAt(0, std::move(buttons));
        } else {
          host->addChild(std::move(buttons));
        }
      }
      // With a docked sidebar they are up there instead.
      m_windowButtons->setVisible(!left || m_floating || !m_window.sidebarVisible());
    }
    if (m_sidebarButton != nullptr) {
      // An empty state takes the list's place in one column, and there is no Back to it.
      Flex* host = points ? m_points.head() : m_oneColumn && m_emptyShown > 0 ? m_pageTop : m_listHead;
      if (m_sidebarButton->parent() != host) {
        const bool afterButtons = m_windowButtons != nullptr && m_windowButtons->parent() == host
            && Style::windowButtonsLeft();
        auto toggle = m_sidebarButton->parent()->removeChild(m_sidebarButton);
        host->insertChildAt(afterButtons ? 1 : 0, std::move(toggle));
      }
    }
    m_window.invalidate();
  }

  bool NotesWindow::closeFloatingSidebar() {
    if (!m_floating || !m_window.sidebarVisible()) {
      return false;
    }
    m_window.toggleSidebar();
    return true;
  }

  Input* NotesWindow::searchInput() const {
    if (m_floating) {
      return m_listSearch;
    }
    return m_sidebar != nullptr ? m_sidebar->searchInput() : nullptr;
  }

  void NotesWindow::setCatalogue(std::shared_ptr<const Catalogue> catalogue) {
    const bool first = m_catalogue->rows.empty();
    m_catalogue = std::move(catalogue);
    if (m_selection.place == Place::Notebook && !m_catalogue->scanning
        && !std::ranges::contains(m_catalogue->notebooks, m_selection.notebook)) {
      m_selection = {};
    }
    refreshList();
    if (!m_query.empty()) {
      search(m_query);
    }
    refreshSidebar();
    refreshPage();
    refreshPoints();
    ensureSelection({});
    if (first && !m_catalogue->rows.empty() && m_rowsShown) {
      m_rowsShown();
    }
  }

  void NotesWindow::fileRenamed(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (m_shown == from) {
      m_shown = to;
      markSelection();
    }
    if (m_target == from) {
      m_target = to;
    }
  }

  void NotesWindow::choose(const Selection& selection) {
    m_selection = selection;
    m_pageInFront = false;
    m_failure.clear();
    if (showsPoints()) {
      // A floating sidebar takes the search field with it: nothing may filter the cards unseen.
      if (m_floating && !m_query.empty()) {
        search({});
      }
      // The page is not on screen: its note is left as when another is chosen.
      m_load.cancel();
      m_loading = false;
      m_shown.clear();
      closeNote();
    }
    refreshSidebar();
    refreshList();
    refreshPage();
    refreshPoints();
    // The page follows the place: its first note, or nothing when it lists none.
    if (!showsPoints() && !m_oneColumn && m_list.indexOf(m_shown) == m_list.itemCount()) {
      if (m_list.itemCount() > 0) {
        select(m_list.rows().front()->path, false, false);
      } else {
        m_load.cancel();
        m_loading = false;
        m_shown.clear();
        closeNote();
      }
    }
    arrange();
  }

  void NotesWindow::search(const std::string& query) {
    const bool typed = query != m_query;
    m_query = query;
    if (Input* input = searchInput(); input != nullptr && input->value() != query) {
      input->setValue(query);
    }
    if (query.empty()) {
      m_library.cancelSearch();
      m_found.reset();
      refreshList();
      refreshPoints();
      return;
    }
    if (typed) {
      m_pageInFront = false;
      arrange();
    }
    m_library.search(query, guarded<std::vector<desk::notes::Row>>([this, query](std::vector<desk::notes::Row> rows) {
                       if (query == m_query) {
                         m_found = std::move(rows);
                         refreshList();
                         refreshPoints();
                       }
                     }));
  }

  bool NotesWindow::searchKey(std::uint32_t sym) {
    if (KeySymbol::isUp(sym) || KeySymbol::isDown(sym)) {
      if (showsPoints()) {
        m_window.input().setFocus(nullptr);
        return m_points.handleKey(sym);
      }
      moveSelection(KeySymbol::isUp(sym) ? -1 : 1);
      return true;
    }
    if (KeySymbol::isEscape(sym)) {
      if (!closeFloatingSidebar()) {
        search({});
        m_window.input().setFocus(nullptr);
      }
      return true;
    }
    return false;
  }

  void NotesWindow::refreshSidebar() {
    if (m_sidebar == nullptr) {
      return;
    }
    if (m_sidebarNotebooks != m_catalogue->notebooks) {
      m_window.rebuildSidebar();
    } else {
      m_sidebar->update(countPlaces(*m_catalogue, today()), m_selection, true);
      m_window.invalidate();
    }
  }

  void NotesWindow::refreshList() {
    const bool searching = !m_query.empty() && m_found.has_value();
    auto rows = notesIn(*m_catalogue, m_selection, today(), searching ? &*m_found : nullptr, m_query);
    m_list.set(std::move(rows), m_shown, m_window.uiScale(), when::clockOf(m_hour24()));
    if (m_listView == nullptr) {
      return;
    }
    m_listView->notifyDataChanged();
    const char* title = "notes.places.all";
    switch (m_selection.place) {
    case Place::Today:
      title = "notes.places.today";
      break;
    case Place::KeyPoints:
      title = "notes.places.key-points";
      break;
    case Place::OnDesktop:
      title = "notes.places.on-desktop";
      break;
    case Place::Deleted:
      title = "notes.places.deleted";
      break;
    case Place::All:
    case Place::Notebook:
      break;
    }
    m_listTitle->setText(m_selection.place == Place::Notebook ? m_selection.notebook : i18n::tr(title));
    // With no note at all the page says so, and the list shows nothing.
    const bool none = m_catalogue->rows.empty() && m_selection.place != Place::Deleted;
    const bool empty = m_list.itemCount() == 0 && !m_catalogue->scanning && m_catalogue->readable
        && (!m_query.empty() ? searching : !none);
    m_listEmpty->setVisible(empty);
    if (empty) {
      m_listEmpty->setText(i18n::tr(!m_query.empty() ? "notes.list.no-results" : "notes.list.empty"));
    }
    m_window.invalidate();
  }

  const desk::notes::Row* NotesWindow::target() const {
    if (const desk::notes::Row* chosen = m_target.empty() ? nullptr : row(m_target); chosen != nullptr) {
      return isDeleted(chosen->path) ? nullptr : chosen;
    }
    return m_catalogue->rows.empty() ? nullptr : &m_catalogue->rows.front();
  }

  void NotesWindow::refreshPoints() {
    if (m_root == nullptr || !showsPoints()) {
      return;
    }
    const bool searching = !m_query.empty() && m_found.has_value();
    m_points.show({.catalogue = m_catalogue,
                   .place = m_selection.place,
                   .filter = m_filter,
                   .found = searching ? &*m_found : nullptr,
                   .query = m_query,
                   .today = today(),
                   .clock = when::clockOf(m_hour24())});
    const desk::notes::Row* to = target();
    m_points.setTarget(to != nullptr ? to->title : std::string());
    showWarning();
  }

  void NotesWindow::showWarning() {
    if (m_root == nullptr || !showsPoints()) {
      return;
    }
    m_points.setWarning(!m_failure.empty()            ? m_failure
                            : m_hub.notes().failing() ? i18n::tr("notes.page.not-saved")
                                                      : std::string());
    m_window.invalidate();
  }

  void NotesWindow::toggle(const Card& card, const desk::notes::ListedLine& point) {
    m_failure.clear();
    m_hub.edit(card.note->path, card.note->id, {desk::notes::CheckLine{{point.content, point.index}, !point.done}});
  }

  void NotesWindow::openPoint(const Card& card, const desk::notes::ListedLine& point) {
    // Copies: the cards are built again below.
    const std::filesystem::path note = card.note->path;
    const desk::notes::LineRef line{point.content, point.index};
    showAt(note, line);
  }

  void NotesWindow::showAt(const std::filesystem::path& note, const desk::notes::LineRef& line) {
    // The list marks it, so choosing the place does not take the first one instead.
    m_shown = note;
    choose({});
    select(note, true, true, line);
    if (const std::size_t at = m_list.indexOf(note); m_listView != nullptr && at < m_list.itemCount()) {
      m_listView->scrollToIndex(at);
    }
  }

  void NotesWindow::makeWay() {
    m_hub.stayOpen();
    m_window.closePopover();
    closeFloatingSidebar();
    search({});
  }

  void NotesWindow::openAt(const std::filesystem::path& note, const desk::notes::LineRef& line) {
    makeWay();
    showAt(note, line);
  }

  void NotesWindow::showToday() {
    makeWay();
    choose({.place = Place::Today, .notebook = {}});
  }

  void NotesWindow::showMissing() {
    makeWay();
    // All Notes chooses its row now, so that no later choice takes the line about the gone note down.
    choose({});
    m_pageInFront = true;
    arrange();
    failed("notes.failed.read");
  }

  void NotesWindow::addPoint(const std::string& words) {
    m_failure.clear();
    const std::string line = "- [ ] " + words + " #key";
    if (const desk::notes::Row* to = target(); to != nullptr) {
      m_hub.edit(to->path, to->id, {desk::notes::AddLine{std::nullopt, line}});
      return;
    }
    m_library.create({}, line + "\n", guarded<Made>([this](Made made) {
                       if (!made) {
                         actionFailed("notes.failed.create");
                       }
                     }));
  }

  void NotesWindow::chooseNote(const Node* anchor) {
    std::vector<SearchPickerOption> options;
    for (const desk::notes::Row& note : m_catalogue->rows) {
      if (!isDeleted(note.path)) {
        options.push_back({.value = note.path.string(), .label = note.title, .description = note.notebook});
      }
    }
    const float side = Tokens::componentSidebarWidthWide;
    m_window.openPopover(anchor, side, side, [this, options = std::move(options)](float) -> std::unique_ptr<Node> {
      auto picker = std::make_unique<NotePicker>();
      picker->setPlaceholder(i18n::tr("notes.points.search-notes"));
      picker->setEmptyText(i18n::tr("notes.list.no-results"));
      picker->setOptions(options);
      picker->setOnActivated([this](const SearchPickerOption& option) {
        m_target = option.value;
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          m_window.closePopover();
          refreshPoints();
          m_points.startAdding();
        });
      });
      picker->setOnCancel([this] { DeferredCall::callLaterIfAlive(m_alive, [this] { m_window.closePopover(); }); });
      return picker;
    });
  }

  void NotesWindow::refreshPage() {
    if (m_pageColumn == nullptr) {
      return;
    }
    const std::filesystem::path* shown = m_hub.notes().shownPath();
    const Trouble trouble = m_hub.notes().trouble();
    const desk::notes::Row* entry = shown != nullptr ? row(*shown) : nullptr;
    const bool deleted = shown != nullptr && isDeleted(*shown);
    const std::string notebook = entry != nullptr ? entry->notebook
        : shown != nullptr                        ? shown->parent_path().string()
                                                  : std::string();
    m_dot->setVisible(shown != nullptr && !deleted && !notebook.empty());
    if (!notebook.empty()) {
      m_dot->setFill(fixedColorSpec(rgbHex(notebookColour(notebook))));
    }
    m_place->setVisible(shown != nullptr);
    if (shown != nullptr) {
      m_place->setText(deleted ? i18n::tr("notes.places.deleted")
                           : notebook.empty() ? i18n::tr("notes.places.all") : notebook);
    }

    std::string state;
    bool warning = true;
    // What was just asked and failed comes before the standing trouble.
    if (!m_failure.empty()) {
      state = m_failure;
    } else if (trouble == Trouble::NotSaved) {
      state = i18n::tr("notes.page.not-saved");
    } else if (trouble == Trouble::SavedBeside) {
      state = i18n::tr("notes.page.saved-beside");
    } else {
      warning = false;
      if (entry != nullptr) {
        state = i18n::tr("notes.page.edited", "time",
                         timeLabel(std::chrono::time_point_cast<std::chrono::system_clock::duration>(entry->modified),
                                   std::chrono::system_clock::now(), when::clockOf(m_hour24())));
      }
    }
    m_state->setText(state);
    m_state->setColor(colorSpecFromRole(warning ? ColorRole::WarningText : ColorRole::Label3));
    m_restore->setVisible(deleted);
    m_pin->setVisible(shown != nullptr && !deleted);
    m_share->setVisible(shown != nullptr && !deleted);
    m_more->setVisible(shown != nullptr);
    m_pageNode->setVisible(shown != nullptr);

    int empty = 0;
    if (shown == nullptr && !m_catalogue->readable) {
      empty = 1;
    } else if (shown == nullptr && !m_catalogue->scanning && m_catalogue->rows.empty() && m_query.empty()
               && m_selection.place != Place::Deleted) {
      empty = 2;
    }
    if (empty != m_emptyShown) {
      m_emptyShown = empty;
      while (!m_empty->children().empty()) {
        (void)m_empty->removeChild(m_empty->children().front().get());
      }
      const float s = m_window.uiScale();
      if (empty == 1) {
        m_empty->addChild(ui::emptyState({.glyph = "alert-triangle",
                                          .title = i18n::tr("notes.empty.unreadable"),
                                          .body = m_library.folder().string(),
                                          .action = nullptr,
                                          .scale = s}));
      } else if (empty == 2) {
        m_empty->addChild(ui::emptyState(
            {.glyph = "notes",
             .title = i18n::tr("notes.empty.first"),
             .body = {},
             .action = ui::button({.text = i18n::tr("notes.commands.new-note"),
                                   .fontSize = Tokens::typeBody.size * s,
                                   .variant = ButtonVariant::Primary,
                                   .onClick = [this] { newNote(); }}),
             .scale = s}));
      }
      m_empty->setVisible(empty != 0);
      arrange();
    }
    m_window.invalidate();
  }

  void NotesWindow::markSelection() {
    m_list.select(m_shown);
    if (const std::size_t at = m_list.indexOf(m_shown); at < m_list.itemCount()) {
      m_shownAt = at;
    }
    if (m_listView != nullptr) {
      m_listView->notifyDataChanged();
      m_window.invalidate();
    }
  }

  void NotesWindow::ensureSelection(const std::filesystem::path& gone) {
    if (m_root == nullptr || showsPoints() || m_oneColumn || m_loading || !m_shown.empty() || m_list.itemCount() == 0) {
      return;
    }
    const auto& rows = m_list.rows();
    std::size_t at = std::min(m_shownAt, rows.size() - 1);
    if (rows[at]->path == gone) {
      if (rows.size() == 1) {
        return;
      }
      at = at + 1 < rows.size() ? at + 1 : at - 1;
    }
    select(rows[at]->path, false, false);
  }

  void NotesWindow::select(const std::filesystem::path& note, bool front, bool focusPage,
                           const std::optional<desk::notes::LineRef>& line) {
    const std::filesystem::path path = note; // the rows it may point into can be replaced
    m_failure.clear();
    m_hub.stayOpen();
    m_pageInFront = m_pageInFront || front;
    m_shown = path;
    markSelection();
    const std::filesystem::path* current = m_hub.notes().shownPath();
    if (current != nullptr && *current == path) {
      m_load.cancel();
      m_loading = false;
      refreshPage();
      arrange();
      if (line) {
        m_page.reveal(*line);
      }
      if (focusPage) {
        m_page.focus();
      }
      return;
    }
    if (m_hub.notes().holds(path)) {
      m_load.cancel();
      m_loading = false;
      open(path, {}, focusPage, false, line);
      return;
    }
    m_loading = true;
    const auto ticket = m_load.begin();
    m_library.read(path, guarded<Text>([this, ticket, path, focusPage, line](Text text) {
                     if (!m_load.current(ticket)) {
                       return;
                     }
                     m_loading = false;
                     if (!text) {
                       const std::filesystem::path* kept = m_hub.notes().shownPath();
                       m_shown = kept != nullptr ? *kept : std::filesystem::path();
                       markSelection();
                       actionFailed("notes.failed.read");
                       return;
                     }
                     open(path, std::move(*text), focusPage, false, line);
                   }));
    arrange();
  }

  void NotesWindow::open(const std::filesystem::path& note, std::string text, bool focusPage, bool made,
                         const std::optional<desk::notes::LineRef>& line) {
    const bool editable = !isDeleted(note) && desk::notes::editable(text);
    m_hub.open(View::Main, note, std::move(text), editable, made);
    arrange();
    if (line) {
      m_page.reveal(*line);
    }
    if (focusPage) {
      m_page.focus();
    }
  }

  void NotesWindow::closeNote() { m_hub.hide(View::Main); }

  void NotesWindow::moveSelection(int step) {
    const std::size_t count = m_list.itemCount();
    if (count == 0) {
      return;
    }
    std::size_t at = m_list.indexOf(m_shown);
    if (at == count) {
      at = 0;
    } else if (step < 0) {
      at = at == 0 ? 0 : at - 1;
    } else {
      at = std::min(at + 1, count - 1);
    }
    select(m_list.rows()[at]->path, false, false);
    if (m_listView != nullptr) {
      m_listView->scrollToIndex(at);
    }
  }

  bool NotesWindow::handleKey(const KeyboardEvent& event) {
    if (!event.pressed || event.modifiers != 0) {
      return false;
    }
    if (showsPoints() && !KeySymbol::isEscape(event.sym)) {
      return m_points.handleKey(event.sym);
    }
    if (showsPoints() && m_points.adding()) {
      m_points.stopAdding();
      return true;
    }
    if (KeySymbol::isUp(event.sym) || KeySymbol::isDown(event.sym)) {
      moveSelection(KeySymbol::isUp(event.sym) ? -1 : 1);
      return true;
    }
    if (KeySymbol::isDelete(event.sym) && !event.repeat) {
      deleteShown();
      return true;
    }
    if (KeySymbol::isEnter(event.sym) && m_hub.notes().shownPath() != nullptr) {
      m_pageInFront = true;
      arrange();
      m_page.focus();
      return true;
    }
    if (KeySymbol::isEscape(event.sym)) {
      if (closeFloatingSidebar()) {
        return true;
      }
      m_window.input().setFocus(nullptr);
      if (!m_query.empty()) {
        search({});
        return true;
      }
      if (m_oneColumn && m_pageInFront) {
        showList();
      }
      return true;
    }
    return false;
  }

  void NotesWindow::settled() {
    // A closing window keeps what it shows: choosing another note would give up the close.
    if (!m_hub.closing(View::Main)) {
      if (m_hub.notes().shownGone()) {
        closeNote();
        return;
      }
      const std::filesystem::path* current = m_hub.notes().shownPath();
      if (!m_loading && current == nullptr && !m_shown.empty()) {
        const std::filesystem::path gone = std::exchange(m_shown, {});
        closeNote();
        markSelection();
        m_pageInFront = false;
        ensureSelection(gone);
        arrange();
      } else if (!m_loading && current != nullptr && *current != m_shown) {
        m_shown = *current;
        markSelection();
      }
    }
    refreshPage();
    // Not the cards: they follow the files, and this runs on every keystroke in another window.
    showWarning();
  }

  void NotesWindow::focusSearch() {
    if (m_floating) {
      closeFloatingSidebar(); // it would lie over the field
      // The field is over the list, which the cards replace.
      if (showsPoints()) {
        choose({});
      }
      if (m_oneColumn && m_pageInFront) {
        m_pageInFront = false;
        arrange();
      }
    } else if (!m_window.sidebarVisible()) {
      m_window.setSidebarVisible(true);
    }
    if (Input* input = searchInput()) {
      input->selectAll();
      m_window.input().setFocus(input->inputArea());
      m_window.invalidate();
    }
  }

} // namespace notes
