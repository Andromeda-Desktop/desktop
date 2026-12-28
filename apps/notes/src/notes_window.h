#pragma once

#include "core/latest_request.h"
#include "core/shown_timer.h"
#include "library.h"
#include "note_hub.h"
#include "note_list.h"
#include "page.h"
#include "page_files.h"
#include "places.h"
#include "points_view.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppWindow;
class Box;
class Button;
class Display;
class Flex;
class Input;
class Label;
class LinkShare;
class Node;
class VirtualListView;
struct KeyboardEvent;

namespace notes {

  class Sidebar;

  // The main window: places, list and the open note, or the key points of every note.
  class NotesWindow final : public NoteHub::Host {
  public:
    // `keepOnTop` opens the note in the small window; `hour24` is the desktop's clock and `reminds` its reminder
    // setting, both read at each build.
    NotesWindow(AppWindow& window, Display& display, NoteHub& hub, LinkShare* link, std::function<bool()> hour24,
                std::function<bool()> reminds, std::function<void()> rowsShown,
                std::function<void(const std::filesystem::path&)> keepOnTop);
    ~NotesWindow();

    // Each from whatever the window shows: the note at that line, the Today place, or word that the note is gone.
    void openAt(const std::filesystem::path& note, const desk::notes::LineRef& line);
    void showToday();
    void showMissing();

    void setCatalogue(std::shared_ptr<const Catalogue> catalogue);
    void fileRenamed(const std::filesystem::path& from, const std::filesystem::path& to);
    // Logical px of the row each column leads with.
    [[nodiscard]] static float captionHeight();
    static constexpr float kNarrow = 800.0F; // rulebook §9.17 (narrow), logical px of the window

    void newNote();
    void focusSearch();
    // Moves it to Recently Deleted, or asks before deleting one that is there.
    void deleteShown();
    [[nodiscard]] bool hasShown() const { return m_hub.notes().shownPath() != nullptr; }

    [[nodiscard]] Page& page() override { return m_page; }
    [[nodiscard]] AppWindow& window() override { return m_window; }
    void failed(const char* key) override;
    void settled() override;

  private:
    // As tall as the window gives it: a docked sidebar is resized, not rebuilt.
    [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width);
    [[nodiscard]] std::unique_ptr<Node> buildContent(float width, float height);
    [[nodiscard]] std::unique_ptr<Node> buildList();
    [[nodiscard]] std::unique_ptr<Node> buildPageColumn();
    // Decides from the window's width what shows beside each other.
    void contentSized();
    void arrange();
    // The one search field: over the list in a narrow window, else in the sidebar.
    [[nodiscard]] Input* searchInput() const;

    void choose(const Selection& selection);
    void search(const std::string& query);
    bool searchKey(std::uint32_t sym);
    void refreshList();
    void refreshSidebar();
    void refreshPage();
    // With nothing shown, shows the row where the last shown note was, never `gone`.
    void ensureSelection(const std::filesystem::path& gone);

    // `front`: in one column the page comes forward. `line`: the page goes to it.
    void select(const std::filesystem::path& note, bool front, bool focusPage,
                const std::optional<desk::notes::LineRef>& line = {});
    void open(const std::filesystem::path& note, std::string text, bool focusPage, bool made = false,
              const std::optional<desk::notes::LineRef>& line = {});
    void closeNote();

    // Key Points and Today take the place of the list and the page.
    [[nodiscard]] bool showsPoints() const {
      return m_selection.place == Place::KeyPoints || m_selection.place == Place::Today;
    }
    void refreshPoints();
    // What failed, or that a note cannot be written, over the cards.
    void showWarning();
    // Ticks or unticks a line in its note, open or not.
    void toggle(const Card& card, const desk::notes::ListedLine& point);
    // The note of a card's line, on the page.
    void openPoint(const Card& card, const desk::notes::ListedLine& point);
    // The note in All Notes, at that line.
    void showAt(const std::filesystem::path& note, const desk::notes::LineRef& line);
    // What was open over the window, and the search, make way.
    void makeWay();
    void addPoint(const std::string& words);
    void chooseNote(const Node* anchor);
    // The note a new key point goes to: the chosen one, else the one changed last; null when there is none.
    [[nodiscard]] const desk::notes::Row* target() const;

    [[nodiscard]] bool takesPicture(const Input& input) const;
    [[nodiscard]] bool typingInPage();
    void showList();
    // Times are read again at local midnight while the window is visible.
    void waitForMidnight();
    void readTimes();
    void markSelection();
    void moveSelection(int step);
    bool handleKey(const KeyboardEvent& event);

    template <typename T> std::function<void(T)> guarded(std::function<void(T)> callback) {
      return [alive = std::weak_ptr<int>(m_alive), callback = std::move(callback)](T value) {
        if (!alive.expired()) {
          callback(std::move(value));
        }
      };
    }
    [[nodiscard]] bool isDeleted(const std::filesystem::path& note) const;
    [[nodiscard]] const desk::notes::Row* row(const std::filesystem::path& note) const;
    [[nodiscard]] std::chrono::year_month_day today() const;

    void showMenu(const std::filesystem::path& note, float sceneX, float sceneY);
    void showShare(const std::filesystem::path& note, float sceneX, float sceneY);
    void runShare(const std::string& command, const std::filesystem::path& note);
    void moveNote(const std::filesystem::path& note, const std::string& notebook);
    void deleteNote(const std::filesystem::path& note);
    void restoreNote(const std::filesystem::path& note);
    void confirmDeleteForever(const std::filesystem::path& note);
    // Asks for a name, makes the notebook and hands it its folder name.
    void askNotebook(std::function<void(const std::string&)> made);
    void actionFailed(const char* key) { failed(key); }

    AppWindow& m_window;
    Display& m_display;
    NoteHub& m_hub;
    Library& m_library;
    LinkShare* m_link;
    std::function<bool()> m_hour24;
    std::function<bool()> m_reminds;
    std::function<void()> m_rowsShown;
    std::function<void(const std::filesystem::path&)> m_keepOnTop;

    Page m_page;
    PageDrop m_drop;
    PointsView m_points;
    PointFilter m_filter = PointFilter::Open;
    std::filesystem::path m_target; // chosen for new key points; empty: the note changed last
    ShownTimer m_midnight;

    std::shared_ptr<const Catalogue> m_catalogue = std::make_shared<Catalogue>();
    Selection m_selection;
    std::string m_query;
    std::optional<std::vector<desk::notes::Row>> m_found;
    NoteList m_list;

    LatestRequest m_load;
    bool m_loading = false;
    std::filesystem::path m_shown; // the note the list marks
    std::size_t m_shownAt = 0;
    std::string m_failure;         // a line for a failed move, delete or restore

    // Layout.
    float m_contentWidth = 0.0F;
    float m_contentHeight = 0.0F;
    bool m_narrow = false; // the sidebar is a strip, and the list has the search field
    bool m_oneColumn = false;
    bool m_pageInFront = false;
    std::vector<std::string> m_sidebarNotebooks;

    Sidebar* m_sidebar = nullptr;
    Node* m_root = nullptr;
    VirtualListView* m_listView = nullptr;
    Flex* m_listColumn = nullptr;
    Flex* m_listHead = nullptr;
    Input* m_listSearch = nullptr;
    Button* m_sidebarButton = nullptr;
    Node* m_separator = nullptr;
    Node* m_edge = nullptr;
    Flex* m_pageColumn = nullptr;
    Flex* m_pageTop = nullptr;
    Node* m_windowButtons = nullptr;
    Label* m_listTitle = nullptr;
    Label* m_listEmpty = nullptr;
    Button* m_back = nullptr;
    Box* m_dot = nullptr;
    Label* m_place = nullptr;
    Label* m_state = nullptr;
    Button* m_restore = nullptr;
    Button* m_pin = nullptr;
    Button* m_share = nullptr;
    Button* m_more = nullptr;
    Node* m_pointsNode = nullptr;
    Node* m_pageArea = nullptr;
    Node* m_pageNode = nullptr;
    Node* m_empty = nullptr; // the empty state's holder
    int m_emptyShown = 0;

    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace notes
