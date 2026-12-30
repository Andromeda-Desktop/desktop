#pragma once

#include "app/command_palette.h"
#include "app/config_file.h"
#include "app/desk_app.h"
#include "app/file_chooser.h"
#include "core/files/directory_watcher.h"
#include "lines.h"
#include "search.h"
#include "session.h"
#include "text_style.h"
#include "ui/text/document_input.h"
#include "ui/themes/theme_store.h"

#include <array>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>

class MarkdownView;
class Button;
class Flex;
class ScrollView;
class SelectionList;
class StatusRow;
namespace ui {
  class FindBar;
}

namespace editor {
  class PrefsWindow;

  class Editor final : public DeskApp {
  public:
    static constexpr const char* id = "dev.andromeda.TextEditor";
    explicit Editor(WaitRequest* wait=nullptr);
    ~Editor() override;

  private:
    using Tab = Session::Tab;
    enum class Panel { None, Find, Replace, Quick, Commands, Keys };
    void startup() override;
    // Settings: the file's text is the one store. change() is the only writer; apply() pushes the result everywhere.
    void loadSettings();
    void change(const std::function<void(EditorSettings&)>& edit);
    void apply();
    void applyLook();
    void applyKeys();
    [[nodiscard]] ColorSpec mainFill() const;
    void zoom(int step);
    void openSettingsFile();
    void openThemesFolder();
    [[nodiscard]] bool inPreferences() const;
    void openPreferences(const std::string& token);
    void textPopover(const Node* anchor);
    void open(const std::vector<std::string>& uris, const std::string& token) override;
    AppWindow& createWindow() override;
    void windowClosed(AppWindow&) override;
    void choose(bool save, Tab target = {}, Done done = {});
    void askClose(Tab page, std::function<void(Session::Answer)> respond);
    void saveActive();
    void conflict(Tab page, Path path, std::optional<Version> latest);
    // Shows the session's state in the scene after the current event. The scene is one column of slots (notice,
    // read-only bar, find bar, panes) with the chip and the command palette over it; sync() fills only the slots whose
    // state changed.
    void redraw();
    void sync();
    void syncContent();
    void syncNotice(const Tab& t);
    void syncBar(const Tab& t);
    // previewed: the last sync showed the line a ":line" query named.
    void syncArea(const Tab& t, bool previewed);
    void syncChip(const Tab& t);
    // asked: show() opened the panel since the last sync.
    void syncPalette(bool asked);
    void syncSidebar();
    // The next sync leaves the keys to the open panel's field or the focused pane.
    void focusText();
    void showChosen(); // the text takes the focus, and a sidebar that lies over it goes
    [[nodiscard]] SidebarSections sideSections() const;
    void showSide(std::size_t view);
    void resizeContent(float width, float height);
    // Shows the content `shown` px wide over its layout while the sidebar slides.
    PaneContent slideContent(float shown);
    [[nodiscard]] desk::text::DocumentInput* focusedField() const { return m_secondary && m_second ? m_second : m_primary; }
    // `part` (null: nothing) takes the slot; what it held is freed once the input dispatcher let go of it.
    void fill(Flex& slot, std::unique_ptr<Node> part);
    void drop(Node* part);
    void freeDropped();
    // The scene of the content, or of the sidebar, is gone or about to be built again.
    void forgetContent();
    void forgetSidebar();
    void scheduleSync();
    [[nodiscard]] bool listing() const { return m_panel==Panel::Quick || m_panel==Panel::Commands || m_panel==Panel::Keys; }
    void update();
    void remember();
    void rememberPane(const Tab& page,desk::text::DocumentInput* input,bool second);
    void show(Panel panel, std::string query = {});
    std::optional<std::size_t> lineTarget(const Tab& t) const;
    void find(bool reverse, bool replace = false, bool all = false);
    // The find bar's text and switches as a pattern; nullopt when it is empty or no valid expression.
    [[nodiscard]] std::optional<Pattern> pattern() const;
    // Every match of the bar's text, marked in the panes and counted in the bar, a moment after the last change.
    // `select`: also shows the first one from where the search began.
    void markMatches(bool select);
    void clearMarks();
    // The buffer changed once: the marks move along until the new search is done.
    void moveMarks();
    void showCount();
    void showScrollMarks();
    // The find bar for `panel`, looking for the selected text when it is short and on one line.
    void openFind(Panel panel);
    [[nodiscard]] bool finding() const { return m_panel==Panel::Find || m_panel==Panel::Replace; }
    void changeLines(LineEdit edit);
    void layoutChip();
    // Places the chip at the focused pane's end; returns how much of that pane it covers from the right.
    float placeChip();
    void refreshChip();
    void metadata(std::size_t slot, float x, float y);
    void setupCommands();
    std::unique_ptr<Node> sidebar(float width, float height);
    std::unique_ptr<Node> content(float width, float height);
    std::unique_ptr<Node> tools(float scale);
    std::unique_ptr<Node> pane(Tab page, bool secondary);
    // The document's look, then every pane at the area's size.
    void stylePanes();
    [[nodiscard]] std::size_t lineDigits() const; // of the last line's number
    void fitPanes();
    // The pane shows the page's stored view, or the line a ":line" query names.
    void showView(bool second);
    // The pane's line numbers and matches, from the rows it shows; `renumber` false: the matches alone.
    void number(bool second, bool renumber=true);
    void showPreview();
    std::unique_ptr<Node> chip(const std::vector<std::string>& labels);
    [[nodiscard]] float paneWidth() const;
    [[nodiscard]] float findWidth() const;
    std::unique_ptr<Node> search();
    std::unique_ptr<Node> empty();
    std::unique_ptr<Node> sideSearch();
    // A row's second line: what needs the user, else the folder where another open file has the same name.
    [[nodiscard]] std::string rowStatus(const Page& page) const;
    std::unique_ptr<Node> sideList();
    std::unique_ptr<Node> actionButton(std::string text, std::string glyph, std::string command);

    // The command palette of Panel::Quick, Commands and Keys.
    enum class ListMode { Files, Symbols, Line, Commands, Keys };
    // What the palette's items are made of; they are built again when it changes.
    struct ListKey {
      ListMode mode = ListMode::Files;
      std::vector<std::string> names;
      std::vector<Tab> tabs;
      std::shared_ptr<Session::Project> project;
      std::size_t files = 0;
      Tab page;
      std::uint64_t version = 0;
      std::optional<std::size_t> line;
      bool operator==(const ListKey&) const = default;
    };
    // The palette in a content `width` wide: the pane it dims and the area it docks to.
    struct PalettePlace {
      float width = 0.0F, height = 0.0F;
      LayoutRect dim, dock;
      bool operator==(const PalettePlace& other) const;
    };
    struct PaletteOpen {
      std::shared_ptr<CommandPalette> ui; // shared: the close motion keeps it until its root leaves the scene
      Node* root = nullptr;
      Panel panel = Panel::None;
      std::optional<ListKey> key;
      std::unordered_map<std::string, std::function<void()>> runs; // by item id
      PalettePlace place;
      bool laidOut = false;
      bool grows = false; // opens with motion
    };
    [[nodiscard]] ListMode listMode() const;
    [[nodiscard]] ListKey listKey();
    void fillList(ListKey key);
    void openPalette(bool grows);
    void closePalette(bool fades);
    // Escape in the palette's field, or focus left it.
    void dismissPalette();
    [[nodiscard]] PalettePlace palettePlace(float width) const;
    void layoutPalette();
    void slidePalette();

    struct Pane {
      desk::text::DocumentInput* field = nullptr;
      Flex* group = nullptr;
      Node* spacer = nullptr;
      Node* gutter = nullptr;
      std::function<void(desk::text::DocumentInput&, const desk::text::Document&, Renderer&,
                         std::span<const Selection>, bool renumber)> number;
      float gutterWidth = 0.0F, gutterHeight = 0.0F;
      bool spaced = false;
      // What the field was last told to show or last reported: a page whose stored view differs moves the field.
      Selection view;
      std::optional<desk::text::Viewport> viewport;
    };
    // What each slot shows; a slot is built again when its own key changes.
    struct NoticeKey {
      Tab page;
      std::string text;
      bool saveAs=false, conflict=false, external=false, compared=false;
      bool operator==(const NoticeKey&) const = default;
    };
    struct BarKey {
      Tab page;
      std::uintmax_t chunk=0, chunks=0; // chunks 0: a whole document without write access
      bool operator==(const BarKey&) const = default;
    };
    struct SideKey {
      std::size_t view=0;
      std::vector<Tab> tabs;
      std::shared_ptr<Session::Project> project;
      bool pending=false, limited=false, folder=false;
      Tab outlined;
      std::vector<std::string> symbols;
      std::shared_ptr<Session::Review> plan;
      bool operator==(const SideKey&) const = default;
    };
    struct Look {
      std::string language;
      std::optional<bool> proseFont;
      ResolvedIndent indent;
      EditorSettings settings;
      bool operator==(const Look&) const = default;
    };
    struct SideRow { StatusRow* row; Tab tab; Path path; };
    [[nodiscard]] SideKey sideKey() const;

    WaitRequest* m_wait;
    DirectoryWatcher m_dirs; // the settings, theme and open files' folders; before the members that watch it
    FileWatcher m_openFiles{m_dirs};
    ConfigFile m_config{"editor", m_dirs};
    desk::themes::ThemeStore m_themes{m_dirs};
    EditorSettings m_settings;
    desk::themes::ThemeSpec m_scheme = desk::themes::Theme::System;
    std::optional<SettingsError> m_settingsError;
    std::set<std::string> m_keyed; // the commands whose shortcut the settings set
    Signal<>::ScopedConnection m_configChanged, m_themesChanged, m_paletteChanged;
    AppWindow* m_prefsWindow = nullptr;
    std::unique_ptr<PrefsWindow> m_prefs;
    Button* m_findTool = nullptr; // in the header
    Button* m_textButton = nullptr;
    bool m_textOpen = false;
    std::shared_ptr<Session> m_session;
    std::unique_ptr<desk::FileChooser> m_chooser;
    AppWindow* m_window = nullptr;
    Input* m_prompt = nullptr; // the find bar's field
    ui::FindBar* m_findBar = nullptr;
    std::optional<PaletteOpen> m_palette;
    std::shared_ptr<int> m_scene; // lives as long as the content's scene
    float m_room = 0.0F;          // how much wider than its layout a sliding sidebar shows the content
    desk::text::DocumentInput* m_primary = nullptr;
    desk::text::DocumentInput* m_second = nullptr;
    MarkdownView* m_preview = nullptr;
    desk::text::DocumentInput* m_disk = nullptr; // the disk copy beside a changed document
    Node* m_chip = nullptr;
    bool m_compactChip = false, m_terseChip = false, m_focusMetadata = false;
    Path m_lastFile;
    // The content's scene; null until the first build.
    Flex* m_column = nullptr;
    Flex* m_noticeSlot = nullptr;
    Flex* m_barSlot = nullptr;
    Flex* m_findSlot = nullptr;
    Flex* m_area = nullptr;
    Flex* m_findBox = nullptr;
    Node* m_replaceRow = nullptr;
    Node* m_side2 = nullptr; // the split pane, the preview or the disk copy
    ScrollView* m_previewScroll = nullptr;
    std::array<Pane, 2> m_panes;
    std::vector<std::unique_ptr<Node>> m_dropped;
    float m_width = 0.0F, m_height = 0.0F;
    Panel m_shownPanel = Panel::None;
    NoticeKey m_noticeKey;
    BarKey m_barKey;
    std::optional<std::vector<std::string>> m_emptyKey;
    std::shared_ptr<desk::text::Document> m_shownBuffer, m_shownDisk;
    bool m_shownSplit = false, m_shownPreview = false;
    std::uint64_t m_previewRevision = 0;
    std::optional<Look> m_look;
    std::optional<TextStyle> m_style;
    float m_advance = 0.0F;
    float m_numberAdvance = 0.0F; // of a digit beside the lines
    std::size_t m_digits = 0;     // of the last line's number, which the room beside the lines holds
    std::vector<std::string> m_chipLabels;
    Tab m_shownPage;
    bool m_syncing = false;    // a sync runs after this event
    bool m_queryShown = true;  // false: show() changed m_query, the open panel's field takes it
    bool m_renumber = false;   // the next layout draws the line numbers again
    bool m_hoverStale = false; // the next layout finds what is under the pointer again
    // The sidebar's scene.
    Flex* m_side = nullptr;
    Node* m_sideSearch = nullptr;
    Segmented* m_sideSwitch = nullptr;
    ScrollView* m_sideScroll = nullptr;
    Flex* m_sideHead = nullptr; // the replace controls of the Search view
    Flex* m_sideSlot = nullptr;
    SelectionList* m_sideRowList = nullptr;
    Button* m_folderButton = nullptr;
    std::vector<SideRow> m_sideRows;
    StatusRow* m_sideSelected = nullptr;
    std::optional<SideKey> m_sideKey;
    float m_sideWidth = 0.0F;
    Tab m_built;
    std::shared_ptr<int> m_search;
    struct Marks {
      std::shared_ptr<desk::text::Document> buffer;
      std::uint64_t revision = 0;
      std::vector<Selection> ranges;
      std::vector<float> marks;  // of the ranges, on the scrollbar
      bool more = false; // the document holds more than were collected
      Found state = Found::None;
    };
    std::optional<Marks> m_marks;
    std::shared_ptr<int> m_marking; // the search under way
    Timer m_markDelay;
    std::string m_findText;       // what the find bar looked for last
    std::size_t m_findOrigin = 0; // typing in it starts from here
    std::optional<std::size_t> m_linePreview;
    Panel m_panel = Panel::None;
    std::string m_query, m_replacement, m_filter, m_lastStatus;
    Button* m_position = nullptr;
    Timer m_chipDelay;
    std::size_t m_sidebar = 0;
    std::string m_substitute;
    bool m_folder=false;
    bool m_case = false, m_word = false, m_regex = false, m_focus = false, m_secondary = false;
    Timer m_previewDelay;
  };
}
