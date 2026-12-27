#pragma once

#include "core/files/directory_watcher.h"
#include "core/latest_request.h"
#include "dbus/file_manager1.h"
#include "render/core/thumbnail_service.h"
#include "shell/panel/panel.h"
#include "shell/shelf/first_page.h"
#include "shell/shelf/listing.h"
#include "shell/shelf/shelf_edge.h"
#include "shell/shelf/shelf_store.h"
#include "system/index_search.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/virtual_grid_view.h"
#include "platform/input_events.h"

#include <map>

class Button;
class DragIconSurface;
class FileModelView;
class Input;
class QuickLookClient;
class Segmented;
class ToastOverlay;

namespace shelf {
  class Ledge;

  class ShelfPanel final : public Panel {
  public:
    ShelfPanel(ShellWaylandConnection&, ConfigService&, RenderContext&, Dock&, ToastOverlay&, ThumbnailService&, SessionBus*);
    ~ShelfPanel() override;
    void start(DirectoryWatcher&);
    void lock(bool);
    // The held files, for the bar's Shelf widget; lives as long as this panel.
    [[nodiscard]] Store& store() noexcept { return m_store; }
    // Runs after the held files changed.
    void setChangedCallback(std::function<void()> callback) { m_onChanged = std::move(callback); }
    [[nodiscard]] PollSource& indexPollSource() noexcept { return m_index; }
    bool pointer(const PointerEvent& event) { return m_edge.pointer(event); }

    void create() override;
    void onOpen(std::string_view) override;
    void onClose() override;
    float preferredWidth() const override;
    float preferredHeight() const override;
    [[nodiscard]] bool fillsWidth() const noexcept override;
    [[nodiscard]] bool fillsHeight() const noexcept override;
    [[nodiscard]] std::optional<CardSlotSize> modeCardSlotSize() const override;
    bool panelOpenNearClick() const override { return true; }
    // The glass boards run from edge to edge.
    [[nodiscard]] float contentPadding() const noexcept override {
      const bool boards = m_open ? m_glass : pendingOpenContext() != "browse" && glassDesign();
      return boards ? 0.0F : Panel::contentPadding();
    }
    InputArea* initialFocusArea() const override;
    bool isContextActive(std::string_view) const override;
    bool handleGlobalKey(std::uint32_t key, std::uint32_t mods, bool pressed, bool preedit) override;
    bool interceptPointerEvent(const PointerEvent&, float, float) override;
    void doLayout(Renderer&, float width, float height) override;
    void doUpdate(Renderer&) override;
  private:
    class Files;
    class Browse;
    class Cards;
    class Covers;
    class Kept;
    class Held;
    static float ring() { return 2.0F + Tokens::spaceP2; } // a focus ring and its gap, outside a cover
    static constexpr int kHeldBoard = -1; // the board above those of the places
    // One place of the glass design: its files on a glass board.
    struct Board {
      std::unique_ptr<Covers> files;
      Listing listing;
      bool loaded = false;
      VirtualGridView* grid = nullptr;
      Ledge* ledge = nullptr;
      Label* empty = nullptr;
    };
    // The thing a board names on its front edge.
    struct Named {
      std::optional<int> board;
      std::size_t index = 0;
      bool operator==(const Named&) const = default;
    };
    void changed();
    void syncHeld(bool animate = false);
    void armDrop(bool armed);
    // The classic design: the held row with its "Release to keep" slot, and how it stands to the list under it.
    void syncHeldRow();
    // The compact Shelf stands on glass boards, one for the held things and one per place; else it is the classic list with tabs.
    [[nodiscard]] bool glassDesign() const noexcept;
    // The glass design: where a drop goes, the whole held board while it is empty.
    void syncDropSlot();
    void armBoards(bool armed);
    void createBoards(Flex& body);
    void layoutBoards(Renderer&, float width, float height);
    void traceBoards(float dx, float dy);
    void displayBoard(Tab, Listing, bool refresh);
    // The keyboard goes on to a board that holds something once its own turns out empty.
    void leaveEmptyBoard();
    void openPlace(Tab);
    void pointAt(Named, bool over);
    void nameOnBoards();
    void changeBoard(bool down);
    void followFocus(const InputArea* focused);
    [[nodiscard]] bool onGrid(const InputArea*) const;
    // Moves a tile that a change of the held things put elsewhere there from its old place; a new one comes in from `enter`.
    void travel(Node& tile, const std::filesystem::path&, float enter);
    // Scroll and hover rebind pooled tiles outside the panel's layout pass.
    void requestPreviews();
    // The files the keyboard is on: of the place in view, or of the board it stands on.
    [[nodiscard]] const Listing& listing() const { return !m_glass ? m_listing : m_boards[static_cast<std::size_t>(m_tab)].listing; }
    [[nodiscard]] VirtualGridView& grid() const { return !m_glass ? *m_grid : *m_boards[static_cast<std::size_t>(m_tab)].grid; }
    // Compact: the field takes the title's place; closing it ends the search.
    void setSearchOpen(bool open);
    void pasteClipboard();
    void showInFiles(const std::filesystem::path&);
    // Browse: the grid shows the held items instead of a folder.
    void showOnShelf(bool show);
    void activateHeld(std::size_t index);
    void copySelection();
    void select(Tab);
    void requestList();
    // While the Shelf is open, a file that lands in or leaves one of its folders updates the list.
    void watchFolders();
    void listChanged();
    void display(Listing, bool refresh = false);
    void choose(bool tray, std::size_t index, bool focus);
    void showKeyRing(bool show);
    void open(std::filesystem::path);
    void showAll();
    // False when no switch started (one is running, or the output is gone).
    bool setExpanded(bool);
    void syncBrowseChrome();
    void refreshBreadcrumbs();
    void syncResultsHeading();
    void choosePlace(std::size_t);
    void openPlacesMenu();
    void browseBack();
    void goBrowse(std::filesystem::path, bool resetSearch = true, bool rememberBack = true);
    void showBrowseLocation();
    void presentFolder(bool preserveSelection);
    void setSearchScope(bool indexed);
    void invalidateSearch();
    void requestIndexed();
    void showIndexUnavailable();
    void clearPress();
    void releaseImages();
    void syncImages(Renderer&);
    void onDrag(const ShellWaylandConnection::ShelfDrag&);
    void beginDrag();
    ShellWaylandConnection& m_wayland;
    ConfigService& m_config;
    Dock& m_dock;
    ThumbnailService& m_thumbnails;
    ThumbnailService::Subscription m_pending;
    FileManager1 m_manager;
    std::unique_ptr<QuickLookClient> m_preview;
    ToastOverlay& m_toast;
    std::uint64_t m_undoReceipt = 0;
    Store m_store;
    std::function<void()> m_onChanged;
    Edge m_edge;
    Timer m_search;
    Timer m_indexDeadline;
    IndexSearch m_index;
    Tab m_tab = Tab::Recent;
    bool m_open = false, m_inTray = false, m_queued = false, m_expanded = false;
    bool m_searchIndexed = false, m_browseRail = false, m_transitionPending = false;
    DirectoryWatcher* m_dirs = nullptr;
    std::vector<DirectoryWatcher::WatchId> m_watches;
    Timer m_settle;
    std::unique_ptr<FileModelView> m_browseView;
    std::filesystem::path m_browseDirectory;
    std::array<std::optional<std::filesystem::path>, 3> m_browseLocations;
    std::vector<std::filesystem::path> m_backHistory;
    struct Transition {
      Tab tab;
      std::string query;
      bool indexed = false;
    };
    struct BrowseResume {
      Tab compactTab;
      std::string compactQuery;
      Transition browse;
    };
    std::optional<BrowseResume> m_browseResume;
    std::optional<Transition> m_transition;
    std::optional<InputRect> m_compactAnchor;
    std::optional<std::pair<int, int>> m_browseBounds;
    LatestRequest m_expandRequest;
    std::size_t m_selectedIndex = 0;
    std::uint64_t m_sequence = 0;
    std::string m_query;
    Listing m_listing;
    struct CompactView {
      Tab tab;
      std::string query;
      std::array<Listing, 3> listings;
      bool inTray;
      std::size_t index;
      std::array<float, 3> offsets;
    };
    std::optional<CompactView> m_compactView;
    std::array<Listing, 3> m_last;
    Paths m_held;
    // Only visible positions survive until the next layout, never the entire listing.
    std::map<std::filesystem::path, std::pair<float, float>> m_previous;
    bool m_reflow = false;
    std::vector<Id> m_ids;
    std::unique_ptr<Held> m_parked;
    std::unique_ptr<Kept> m_kept;
    std::unique_ptr<Browse> m_browse;
    std::unique_ptr<Cards> m_cards;
    std::array<Board, 3> m_boards;
    FirstPages m_pages;
    Named m_named; // what the pointer is on
    Timer m_leave;
    bool m_onShelf = false, m_dropArmed = false, m_searchOpen = false;
    bool m_keyRing = false; // the arrow keys chose the card, so it shows its ring
    bool m_glass = false; // the open panel is compact and in the glass design
    std::optional<float> m_listFrom; // where the tabs stood before the held row came or went
    std::uint32_t m_listMotion = 0, m_shift = 0, m_recede = 0;
    Flex* m_layout = nullptr;
    Label* m_title = nullptr;
    Label* m_count = nullptr;
    Button* m_clear = nullptr;
    Flex* m_heldRow = nullptr;
    Node* m_rest = nullptr; // the boards under the held one
    Ledge* m_heldLedge = nullptr;
    Flex* m_dropSlot = nullptr;
    Flex* m_dropButton = nullptr;
    Flex* m_tabsRow = nullptr;
    Label* m_dropText = nullptr;
    Button* m_searchButton = nullptr;
    Button* m_onShelfButton = nullptr;
    Label* m_browseTitle = nullptr;
    Flex* m_searchPill = nullptr;
    Button* m_bundle = nullptr;
    Button* m_more = nullptr;
    Button* m_expand = nullptr;
    Flex* m_pathRow = nullptr;
    Flex* m_crumbs = nullptr;
    Flex* m_placesRail = nullptr;
    Flex* m_scopeRow = nullptr;
    Button* m_placesMenu = nullptr;
    Button* m_back = nullptr;
    Button* m_parent = nullptr;
    Button* m_retryIndex = nullptr;
    Segmented* m_scopeControl = nullptr;
    Label* m_scopeNote = nullptr;
    std::array<Button*, 4> m_placeButtons{};
    std::optional<bool> m_recentScopeLabel;
    float m_browseWidth = 0.0F;
    float m_searchHeaderModeWidth = 0.0F;
    float m_searchHeaderTextScale = 0.0F;
    Label* m_status = nullptr;
    Label* m_resultsTitle = nullptr;
    Label* m_resultsCount = nullptr;
    VirtualGridView* m_tray = nullptr;
    VirtualGridView* m_grid = nullptr;
    Segmented* m_tabs = nullptr;
    Input* m_input = nullptr;
    wl_surface* m_target = nullptr;
    ScrollView::DragHover m_hover;
    std::vector<std::pair<std::string, int>> m_visible; // acquired previews: file and long edge
    std::optional<PointerEvent> m_press;
    Payload m_dragPayload;
    std::vector<Id> m_dragIds;
    std::unique_ptr<DragIconSurface> m_icon;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
