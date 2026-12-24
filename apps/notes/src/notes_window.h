#pragma once

#include "core/latest_request.h"
#include "core/shown_timer.h"
#include "core/timer_manager.h"
#include "library.h"
#include "note_list.h"
#include "open_note.h"
#include "page.h"
#include "page_files.h"
#include "places.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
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
class SessionBus;
class VirtualListView;
struct KeyboardEvent;

namespace desk {
  class FileChooser;
}

namespace notes {

  class Sidebar;

  // The one window: places, list and the open note.
  class NotesWindow {
  public:
    NotesWindow(AppWindow& window, Display& display, Library& library, LinkShare* link, SessionBus* bus,
                std::function<void()> rowsShown);
    ~NotesWindow();

    void setCatalogue(std::shared_ptr<const Catalogue> catalogue);
    void fileChanged(const std::filesystem::path& note);
    void fileRenamed(const std::filesystem::path& from, const std::filesystem::path& to);
    // Logical px of the row each column leads with.
    [[nodiscard]] static float captionHeight();

    void newNote();
    void focusSearch();
    // Moves it to Recently Deleted, or asks before deleting one that is there.
    void deleteShown();
    [[nodiscard]] bool hasShown() const { return m_notes.shownPath() != nullptr; }

    // The process ends: saves at once. Returns the texts no write took.
    [[nodiscard]] std::vector<Unsaved> saveAll();

  private:
    // As tall as the window gives it: a docked sidebar is resized, not rebuilt.
    [[nodiscard]] std::unique_ptr<Node> buildSidebar();
    [[nodiscard]] std::unique_ptr<Node> buildContent(float width, float height);
    [[nodiscard]] std::unique_ptr<Node> buildList();
    [[nodiscard]] std::unique_ptr<Node> buildPageColumn();
    // Decides from the window's width what shows beside each other.
    void contentSized();
    void arrange();
    // False when no floating sidebar was open.
    bool closeFloatingSidebar();
    // The one search field: over the list while the sidebar floats, else in the sidebar.
    [[nodiscard]] Input* searchInput() const;

    void choose(const Selection& selection);
    void search(const std::string& query);
    bool searchKey(std::uint32_t sym);
    void refreshList();
    void refreshSidebar();
    void refreshPage();
    // With nothing shown, shows the row where the last shown note was, never `gone`.
    void ensureSelection(const std::filesystem::path& gone);

    // `front`: in one column the page comes forward.
    void select(const std::filesystem::path& note, bool front, bool focusPage);
    void open(const std::filesystem::path& note, std::string text, bool focusPage, bool made = false);
    void showInPage();
    void closeNote();

    [[nodiscard]] PageEvents pageEvents();
    // Tells the page its note's folder, and the room its body has, when either has changed.
    void followFolder();
    void followRoom();
    void openLink(const std::string& uri);
    void pickPictures(Files files);
    void keepFiles(std::vector<desk::notes::Attachment> files, std::function<void(Copied)> done);
    // Holds the shown note until the last copy of the result is gone.
    [[nodiscard]] std::shared_ptr<void> holdShown();
    [[nodiscard]] bool takesPicture(const Input& input) const;
    [[nodiscard]] bool typingInPage();
    void showList();
    // Times are read again at local midnight while the window is visible.
    void waitForMidnight();
    void readTimes();
    void markSelection();
    void moveSelection(int step);
    bool handleKey(const KeyboardEvent& event);

    void apply(Jobs jobs);
    void settled();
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
    void actionFailed(const char* key);

    // Shows or takes down the question a close asks while a note cannot be written.
    void askAboutUnsaved();
    void saveCopies();
    void copyNext(std::vector<Unsaved> texts);
    void giveUpClose();

    AppWindow& m_window;
    Display& m_display;
    Library& m_library;
    LinkShare* m_link;
    std::unique_ptr<desk::FileChooser> m_chooser;
    std::function<void()> m_rowsShown;

    Page m_page;
    PageDrop m_drop;
    std::filesystem::path m_pageFolder; // as the page knows it
    std::uint64_t m_pageNote = 0;
    std::size_t m_roomFront = 0;
    OpenNotes m_notes;
    std::map<SessionId, Timer> m_timers;
    ShownTimer m_midnight;
    int m_copies = 0; // files on their way into a note
    std::shared_ptr<void> m_picked; // the hold of the dialog whose files are being taken
    bool m_closing = false;
    bool m_asking = false;  // the question about unsaved text is up
    bool m_copying = false; // the user is choosing where a copy goes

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
    bool m_floating = false; // the sidebar lies over the content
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
    Button* m_share = nullptr;
    Button* m_more = nullptr;
    Node* m_pageArea = nullptr;
    Node* m_pageNode = nullptr;
    Node* m_empty = nullptr; // the empty state's holder
    int m_emptyShown = 0;

    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace notes
