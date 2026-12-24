#include "notes_window.h"

#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/input/key_symbols.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "notes/folder.h"
#include "notes/note.h"
#include "platform/display.h"
#include "platform/input_events.h"
#include "platform/toplevel.h"
#include "sidebar.h"
#include "system/launch_context.h"
#include "ui/builders.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <ctime>
#include <gio/gio.h>

namespace notes {

  namespace {
    constexpr Logger kLog("notes");

    // Rulebook §9.17 (narrow), logical px of the window.
    constexpr float kFloatBelow = 800.0F;
    constexpr float kOneColumnBelow = 560.0F;

    using desk::notes::Failure;
    using Text = std::expected<std::string, Failure>;
    using Path = std::expected<std::filesystem::path, Failure>;
    using Made = std::expected<desk::notes::Document, Failure>;
    using Discarded = std::expected<bool, Failure>;

    // Kept free of the store's limit for front matter a save may add.
    constexpr std::size_t kRoomReserve = 4096;

    float topLine(float s) { return NotesWindow::captionHeight() * s; }

    bool inside(const Node* node, const Node* ancestor) {
      while (node != nullptr && node != ancestor) {
        node = node->parent();
      }
      return node != nullptr && ancestor != nullptr;
    }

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

    std::unique_ptr<Button> iconButton(const char* glyph, std::string tooltip, float s, std::function<void()> click) {
      const float side = Tokens::sizeControlM * s;
      return ui::button({.glyph = std::string(glyph),
                         .glyphSize = Tokens::sizeSymbol * s,
                         .variant = ButtonVariant::Ghost,
                         .tooltip = std::move(tooltip),
                         .padding = 0.0F,
                         .radius = Style::scaledRadiusMd(s),
                         .width = side,
                         .height = side,
                         .onClick = std::move(click)});
    }
  } // namespace

  NotesWindow::NotesWindow(AppWindow& window, Display& display, Library& library, LinkShare* link, SessionBus* bus,
                           std::function<void()> rowsShown)
      : m_window(window), m_display(display), m_library(library), m_link(link),
        m_chooser(std::make_unique<desk::FileChooser>(bus)), m_rowsShown(std::move(rowsShown)),
        m_page(library.folder(), pageEvents()), m_drop(display, window, m_page),
        m_notes([this] { return m_page.body(); }, library.folder()), m_list(library.folder()) {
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
    m_window.setCloseGuard([this] {
      // Unset while the jobs apply: they would close the window from inside its own guard.
      m_closing = false;
      // Files on their way are put into their note first.
      if (m_copies == 0) {
        apply(m_notes.close());
      }
      m_closing = m_copies > 0 || !m_notes.idle();
      return !m_closing;
    });
    m_window.setActiveCallback([this](bool active) {
      if (active) {
        // "Today" and the times move on while the window is away.
        readTimes();
      } else {
        apply(m_notes.flush());
      }
    });
    waitForMidnight();
  }

  PageEvents NotesWindow::pageEvents() {
    return {.edited = [this] { apply(m_notes.edited()); },
            .openLink = [this](const std::string& uri) { openLink(uri); },
            .copy = [this](std::vector<desk::notes::Attachment> files,
                           std::function<void(Copied)> done) { keepFiles(std::move(files), std::move(done)); },
            .change = [this](std::uint64_t note, LateEdits edits) { apply(m_notes.change(note, std::move(edits))); },
            .pickPictures = [this](Files files) { pickPictures(std::move(files)); },
            .pastePicture = [this](Files files) { notes::pastePicture(m_display, std::move(files)); }};
  }

  void NotesWindow::openLink(const std::string& uri) {
    GError* error = nullptr;
    const auto mint = [this](const std::string& appId) { return m_window.activationToken(appId); };
    if (!app_launch::openUri(uri, mint, &error)) {
      kLog.warn("open link: {}", error != nullptr ? error->message : "?");
      g_clear_error(&error);
      actionFailed("notes.failed.open");
    }
  }

  std::shared_ptr<void> NotesWindow::holdShown() {
    const SessionId id = m_notes.hold();
    return {nullptr, [this, id, alive = std::weak_ptr<int>(m_alive)](void*) {
              DeferredCall::callLaterIfAlive(alive, [this, id] { apply(m_notes.release(id)); });
            }};
  }

  void NotesWindow::pickPictures(Files files) {
    notes::pickPictures(*m_chooser, m_window,
                        [this, alive = std::weak_ptr<int>(m_alive), held = holdShown(),
                         files = std::move(files)](std::vector<desk::notes::Attachment> picked) {
                          if (alive.expired()) {
                            return;
                          }
                          m_picked = held;
                          files(std::move(picked));
                          m_picked.reset();
                        });
  }

  void NotesWindow::keepFiles(std::vector<desk::notes::Attachment> files, std::function<void(Copied)> done) {
    using Kept = std::expected<std::vector<std::filesystem::path>, Failure>;
    ++m_copies;
    m_library.attach(std::move(files),
                     guarded<Kept>([this, held = m_picked ? m_picked : holdShown(), done = std::move(done)](Kept kept) {
                       if (kept) {
                         done(std::move(*kept));
                       } else {
                         kLog.warn("a file could not be kept");
                         done(std::nullopt);
                       }
                       if (--m_copies == 0 && m_closing) {
                         apply(m_notes.close());
                       }
                     }));
  }

  bool NotesWindow::takesPicture(const Input& input) const {
    return m_notes.shownEditable() && inside(&input, m_pageNode)
        && std::ranges::any_of(m_display.clipboardTypes(),
                               [](const std::string& type) { return type.starts_with("image/"); });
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
    m_page.refresh();
  }

  NotesWindow::~NotesWindow() = default;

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
    m_edge = root->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)}));
    m_pageColumn = static_cast<Flex*>(root->addChild(buildPageColumn()));
    m_windowButtons = nullptr;
    if (auto buttons = m_window.buildWindowButtons()) {
      m_windowButtons = m_pageTop->addChild(std::move(buttons));
    }
    m_emptyShown = -1;
    contentSized();
    refreshList();
    refreshPage();
    arrange();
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
    // An empty state takes the only column, so its button is in reach.
    const bool page = !m_oneColumn || m_pageInFront || m_emptyShown > 0;
    const bool list = !m_oneColumn || !page;
    const float listWidth = m_oneColumn ? width : Tokens::componentSidebarWidthWide * s;
    const float pageX = m_oneColumn ? 0.0F : listWidth;
    const float pageWidth = std::max(0.0F, width - pageX);
    const float pageHeight = std::max(0.0F, height - topLine(s));
    const float line = std::max(1.0F, s);

    m_root->setSize(width, height);
    m_listColumn->setVisible(list);
    m_listColumn->setPosition(0.0F, 0.0F);
    m_listColumn->setSize(listWidth, height);
    m_separator->setVisible(!m_oneColumn);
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
    m_pageArea->setSize(pageWidth, pageHeight);
    m_pageNode->setSize(pageWidth, pageHeight);
    m_empty->setSize(pageWidth, pageHeight);
    m_page.resize(pageWidth, pageHeight);

    if (m_windowButtons != nullptr) {
      const bool left = Style::windowButtonsLeft();
      Flex* host = left ? (list ? m_listHead : m_pageTop) : (page ? m_pageTop : m_listHead);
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
      Flex* host = m_oneColumn && m_emptyShown > 0 ? m_pageTop : m_listHead;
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
    ensureSelection({});
    if (first && !m_catalogue->rows.empty() && m_rowsShown) {
      m_rowsShown();
    }
  }

  void NotesWindow::fileChanged(const std::filesystem::path& note) { apply(m_notes.changed(note)); }

  void NotesWindow::fileRenamed(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (m_shown == from) {
      m_shown = to;
      markSelection();
    }
    apply(m_notes.renamed(from, to));
  }

  void NotesWindow::choose(const Selection& selection) {
    m_selection = selection;
    m_pageInFront = false;
    m_failure.clear();
    refreshSidebar();
    refreshList();
    refreshPage();
    // The page follows the place: its first note, or nothing when it lists none.
    if (!m_oneColumn && m_list.indexOf(m_shown) == m_list.itemCount()) {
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
                       }
                     }));
  }

  bool NotesWindow::searchKey(std::uint32_t sym) {
    if (KeySymbol::isUp(sym) || KeySymbol::isDown(sym)) {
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
    m_list.set(std::move(rows), m_shown, m_window.uiScale());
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

  void NotesWindow::refreshPage() {
    if (m_pageColumn == nullptr) {
      return;
    }
    const std::filesystem::path* shown = m_notes.shownPath();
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
    } else if (m_notes.trouble() == Trouble::NotSaved) {
      state = i18n::tr("notes.page.not-saved");
    } else if (m_notes.trouble() == Trouble::SavedBeside) {
      state = i18n::tr("notes.page.saved-beside");
    } else {
      warning = false;
      if (entry != nullptr) {
        state = i18n::tr("notes.page.edited", "time",
                         timeLabel(std::chrono::time_point_cast<std::chrono::system_clock::duration>(entry->modified),
                                   std::chrono::system_clock::now()));
      }
    }
    m_state->setText(state);
    m_state->setColor(colorSpecFromRole(warning ? ColorRole::Warning : ColorRole::Label3));
    m_restore->setVisible(deleted);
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
    if (m_root == nullptr || m_oneColumn || m_loading || !m_shown.empty() || m_list.itemCount() == 0) {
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

  void NotesWindow::select(const std::filesystem::path& note, bool front, bool focusPage) {
    const std::filesystem::path path = note; // the rows it may point into can be replaced
    m_failure.clear();
    m_closing = false;
    m_pageInFront = m_pageInFront || front;
    m_shown = path;
    markSelection();
    const std::filesystem::path* current = m_notes.shownPath();
    if (current != nullptr && *current == path) {
      m_load.cancel();
      m_loading = false;
      refreshPage();
      arrange();
      if (focusPage) {
        m_page.focus();
      }
      return;
    }
    if (m_notes.holds(path)) {
      m_load.cancel();
      m_loading = false;
      open(path, {}, focusPage);
      return;
    }
    m_loading = true;
    const auto ticket = m_load.begin();
    m_library.read(path, guarded<Text>([this, ticket, path, focusPage](Text text) {
                     if (!m_load.current(ticket)) {
                       return;
                     }
                     m_loading = false;
                     if (!text) {
                       const std::filesystem::path* kept = m_notes.shownPath();
                       m_shown = kept != nullptr ? *kept : std::filesystem::path();
                       markSelection();
                       actionFailed("notes.failed.read");
                       return;
                     }
                     open(path, std::move(*text), focusPage);
                   }));
    arrange();
  }

  void NotesWindow::open(const std::filesystem::path& note, std::string text, bool focusPage, bool made) {
    const bool editable = !isDeleted(note) && desk::notes::editable(text);
    m_closing = false;
    Jobs jobs = m_notes.show(note, std::move(text), editable, made);
    showInPage();
    apply(std::move(jobs));
    arrange();
    if (focusPage) {
      m_page.focus();
    }
  }

  void NotesWindow::showInPage() {
    const std::filesystem::path* shown = m_notes.shownPath();
    m_pageFolder = shown != nullptr ? m_library.folder() / shown->parent_path() : m_library.folder();
    m_pageNote = m_notes.shownId();
    m_page.show(m_notes.shownBody(), m_pageFolder, m_notes.shownEditable(), m_pageNote);
    m_roomFront = std::string::npos;
    followRoom();
  }

  void NotesWindow::followFolder() {
    const std::filesystem::path* shown = m_notes.shownPath();
    if (shown == nullptr || m_notes.shownId() != m_pageNote) {
      return;
    }
    if (auto folder = m_library.folder() / shown->parent_path(); folder != m_pageFolder) {
      m_pageFolder = std::move(folder);
      m_page.moved(m_pageFolder);
    }
  }

  void NotesWindow::followRoom() {
    const std::size_t front = m_notes.shownFront().size();
    if (front != m_roomFront) {
      m_roomFront = front;
      m_page.setRoom(desk::notes::kMaxEditableBytes - std::min(front + kRoomReserve, desk::notes::kMaxEditableBytes));
    }
  }

  void NotesWindow::closeNote() {
    Jobs jobs = m_notes.hide();
    showInPage();
    apply(std::move(jobs));
  }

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
    if (KeySymbol::isUp(event.sym) || KeySymbol::isDown(event.sym)) {
      moveSelection(KeySymbol::isUp(event.sym) ? -1 : 1);
      return true;
    }
    if (KeySymbol::isDelete(event.sym) && !event.repeat) {
      deleteShown();
      return true;
    }
    if (KeySymbol::isEnter(event.sym) && m_notes.shownPath() != nullptr) {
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

  void NotesWindow::apply(Jobs jobs) {
    followFolder();
    for (Job& job : jobs) {
      std::visit(
          [this](auto& work) {
            using Kind = std::decay_t<decltype(work)>;
            if constexpr (std::is_same_v<Kind, SaveJob>) {
              m_library.save(work.path, work.base, work.next, guarded<Text>([this, id = work.id](Text result) {
                               apply(m_notes.saved(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, BesideJob>) {
              m_library.create(work.notebook, work.text, guarded<Made>([this, id = work.id](Made result) {
                                 apply(m_notes.created(id, std::move(result)));
                               }));
            } else if constexpr (std::is_same_v<Kind, ReadJob>) {
              m_library.read(work.path, guarded<Text>([this, id = work.id](Text result) {
                               apply(m_notes.read(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, FollowJob>) {
              m_library.followTitle(work.path, guarded<Path>([this, id = work.id](Path result) {
                                      apply(m_notes.moved(id, std::move(result)));
                                    }));
            } else if constexpr (std::is_same_v<Kind, MoveJob>) {
              m_library.move(work.path, work.notebook, guarded<Path>([this, id = work.id](Path result) {
                               if (!result) {
                                 actionFailed("notes.failed.move");
                               }
                               apply(m_notes.moved(id, std::move(result)));
                             }));
            } else if constexpr (std::is_same_v<Kind, RemoveJob>) {
              m_library.remove(work.path, guarded<Path>([this, id = work.id](Path result) {
                                 if (!result) {
                                   actionFailed("notes.failed.delete");
                                 }
                                 apply(m_notes.removed(id, std::move(result)));
                               }));
            } else if constexpr (std::is_same_v<Kind, DiscardJob>) {
              m_library.discardEmpty(work.path, work.made, guarded<Discarded>([this, id = work.id](Discarded result) {
                                       apply(m_notes.discarded(id, result));
                                     }));
            } else if constexpr (std::is_same_v<Kind, RestoreJob>) {
              m_library.restore(work.path, guarded<Path>([this, id = work.id, path = work.path](Path result) {
                                  if (!result) {
                                    actionFailed("notes.failed.restore");
                                  } else if (m_shown == path) {
                                    closeNote();
                                  }
                                  apply(m_notes.moved(id, std::move(result)));
                                }));
            } else if constexpr (std::is_same_v<Kind, EditJob>) {
              using Done = std::expected<void, Failure>;
              m_library.edit(work.path, work.noteId, std::move(work.edits),
                             guarded<Done>([this, path = work.path](Done done) {
                               if (!done && done.error() != Failure::Missing) {
                                 actionFailed("notes.page.copy-failed");
                               }
                               apply(m_notes.changed(path));
                             }));
            } else if constexpr (std::is_same_v<Kind, DroppedJob>) {
              actionFailed("notes.page.copy-failed");
            } else if constexpr (std::is_same_v<Kind, BlockedJob>) {
              actionFailed(work.action == Action::Delete       ? "notes.failed.delete"
                               : work.action == Action::Restore ? "notes.failed.restore"
                                                                : "notes.failed.move");
            } else if constexpr (std::is_same_v<Kind, TimerJob>) {
              m_timers[work.id].start(work.delay, [this, id = work.id] { apply(m_notes.timer(id)); });
            } else if constexpr (std::is_same_v<Kind, ReshowJob>) {
              showInPage();
            } else {
              static_assert(std::is_same_v<Kind, AdoptJob>);
              m_page.adopt(std::move(work.body));
            }
          },
          job);
    }
    settled();
  }

  void NotesWindow::settled() {
    // A closing window keeps what it shows: choosing another note would give up the close.
    if (!m_closing) {
      if (m_notes.shownGone()) {
        closeNote();
        return;
      }
      const std::filesystem::path* current = m_notes.shownPath();
      if (!m_loading && current == nullptr && !m_shown.empty()) {
        const std::filesystem::path gone = std::exchange(m_shown, {});
        showInPage();
        markSelection();
        m_pageInFront = false;
        ensureSelection(gone);
        arrange();
      } else if (!m_loading && current != nullptr && *current != m_shown) {
        m_shown = *current;
        markSelection();
      }
    }
    followRoom();
    refreshPage();
    if (!m_closing) {
      return;
    }
    askAboutUnsaved();
    if (!m_copying && m_copies == 0 && m_notes.idle()) {
      m_closing = false;
      m_window.deferClose([this] { m_window.finishClose(); });
    }
  }

  std::vector<Unsaved> NotesWindow::saveAll() {
    m_closing = false;
    if (m_copies > 0) {
      m_library.finish();
    }
    apply(m_notes.close());
    // Each round runs the replies of the last; a failed write gets a few more tries.
    for (int round = 0; round < 8 && !m_notes.idle(); ++round) {
      m_library.finish();
      apply(m_notes.flush());
    }
    return m_notes.unsaved();
  }

  void NotesWindow::focusSearch() {
    if (m_floating) {
      closeFloatingSidebar(); // it would lie over the field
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
