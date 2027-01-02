#pragma once

#include "core/files/file_model.h"
#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "render/core/color.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/scroll_view.h"
#include "ui/files/file_cells.h"
#include "ui/files/file_gallery.h"
#include "ui/files/type_ahead.h"
#include "ui/palette.h"
#include "util/bounded_cache.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Flex;
class AnimationManager;
class DirectoryWatcher;
class InputArea;
class Node;
class Renderer;
struct KeyboardEvent;
struct ListLinePlaces;

// One file browser (.agent/DESIGN.md "Files v2", FILES-UX.md): the listing of one folder with its history, views,
// sort, selection and keys. The Files window, the FileChooser portal sheets and shell file dialogs host it. A host
// places buildSidebar(), buildHeaderAccessory() and buildContent(); each call builds fresh nodes (the host rebuilds on
// resize or scale), and the browser keeps its state across builds and updates the latest nodes in place.
// What a folder keeps of its view (FILES-UI-SPEC §16).
enum class FileGroupBy : std::uint8_t { None, Kind, Date, Size, Tags };
struct FileBrowserViewState {
  std::uint8_t view = 0;  // FileBrowser::View
  float iconSize = 0.0F;  // 0 = component.grid.icon
  FileSort sort{};
  bool showHidden = false;
  FileGroupBy group = FileGroupBy::None;
  bool extensions = true; // false: names show without their extension (folders keep theirs)
  std::uint8_t columns = 0; // file_columns bits (file_cells.h)
};

// A tab for restore at the next launch or in another window: its folder (empty for a listing tab such as Recents) and
// the folders of its history, oldest first.
struct FileBrowserSavedTab {
  std::filesystem::path folder;
  std::vector<std::filesystem::path> back;
  std::vector<std::filesystem::path> forward;
};

class FileBrowser {
public:
  enum class View : std::uint8_t { Icons, List, Columns, Gallery };

  struct Place {
    std::string label;
    std::string glyph;
    std::filesystem::path path; // empty for a host place (onClick)
    std::string caption;        // trailing text, e.g. the Trash count
    std::function<void()> onClick;
    std::string id;             // matches listingId() while that listing shows
    bool dropTrash = false;     // a drop on this row moves to the Trash
    std::string art;            // Files art set name (files-icons/<art>.svg) or a picture file; empty = the glyph
    // OpenNow: the first group, under the caption "Open now". Favourites: above home. Tags: under the caption "Tags".
    // Last: no caption (Trash).
    enum class Group : std::uint8_t { OpenNow, Favourites, Locations, Tags, Last } group = Group::Locations;
    std::optional<Color> dot;   // set: a 12 px round dot in this colour replaces the art (tags)
    std::optional<float> usage; // set: a 40 x 4 usage bar, 0..1 used (This PC)
    bool eject = false;         // an eject button that runs onEject
    std::function<void()> onEject;
    bool dropFiles = false;     // a host place that takes dropped files (a phone): DropTarget::place = id
    // Set: a drag moves this row before or after another row of its group that also sets onReorder.
    std::function<void(const Place& target, bool after)> onReorder;
    std::string tooltip;
  };
  // A sidebar row for a folder, with the name and picture it has under Favourites (home, Downloads).
  [[nodiscard]] static Place placeFor(const std::filesystem::path& folder);

  // What stands in an empty folder or one that could not be read, in place of the browser's own words.
  struct EmptyPage {
    std::string art;   // as Place::art
    std::string title; // empty: nothing shows yet, and the host calls showEmptyAgain() when it knows
    std::string body;
    std::string action; // a button that runs `run`
    std::function<void()> run;
  };

  struct Host {
    std::function<void()> invalidate;                           // a node changed in place: relayout + repaint
    std::function<void()> rebuild;                              // the host builds the nodes again
    std::function<void(const std::filesystem::path&)> openFile; // Enter / double-click on a file
    std::function<void()> changed;                              // location, selection or status changed
    std::function<std::uint32_t()> modifiers;                   // KeyMod mask held now
    std::function<void(std::size_t index, float sceneX, float sceneY)> menu; // secondary click (FB4)
    std::function<void(float sceneX, float sceneY)> backgroundMenu;           // secondary click on empty space
    std::function<void(const Place& place, float sceneX, float sceneY)> placeMenu; // secondary click on a sidebar row
    // Asked when `folder` shows with nothing in it, or `failed`; nullopt: the browser's own words.
    std::function<std::optional<EmptyPage>(const std::filesystem::path& folder, bool failed)> emptyPage;
    std::function<void()> placeOpened; // a click on a sidebar row opened its place
    // A search that starts with "/" or "~" is a path: the host opens its path field with the text.
    std::function<void(const std::string& path)> pathTyped;
    // Starts a system drag of these paths; false when the platform has none. The host calls dragEnded() after.
    std::function<bool(const std::vector<std::filesystem::path>&)> startDrag;
    std::function<void(InputArea*)> focus;
    // True while a modal sheet covers the window: the search field behind it does not take the keys back.
    std::function<bool()> modal;
    // Renames `path` to `name`; `done` gets "" or the error to show under the field.
    std::function<void(const std::filesystem::path& path, const std::string& name,
                       std::function<void(const std::string& error)> done)>
        rename;
    // Space: Quick Look for the selected or cursor item (D9 runs it out of process).
    std::function<void(const std::filesystem::path&)> quickLook;
    // The view changed (Ctrl+1-4, the switch); the Files window hides its sidebar while the Gallery shows.
    std::function<void(View)> viewChanged;
    // Fills the path bar's command row (Paste, the selection's actions, Undo/Redo); runs on refreshBarActions.
    std::function<void(Flex& row, float scale)> barActions;
    // Adds the host's circles after the view switch (mockup .ahdr: split, info).
    std::function<void(Flex& row, float scale)> headerButtons;
    // Set: search covers the folders inside this one and offers the This PC scope (FILES-UI-SPEC §15). The host looks
    // for `text` below `folder` (empty = This PC) with an index kind word ("" = any, "pdf", "image", "doc", "sheet")
    // and answers with setSearchResults.
    std::function<void(const std::filesystem::path& folder, const std::string& text, std::string_view kind)> search;
    // A pointer press on an item or on empty space in the view (split view: the pane under it becomes active).
    std::function<void()> pressed;
    // Per-folder views (FILES-UI-SPEC §16): the view a folder opens with (nullopt = keep the current one), and the
    // view to keep after the user changes it there. Folders only: listings (Trash, Recents, search) never ask.
    // viewFor runs on a worker and touches nothing of the window; viewSaved returns at once.
    std::function<std::optional<struct FileBrowserViewState>(const std::filesystem::path&)> viewFor;
    // Set and returning true: the host shows something else in place of the view the Gallery was opened from.
    std::function<bool()> leaveGallery;
    std::function<void(const std::filesystem::path&, const struct FileBrowserViewState&)> viewSaved;
    std::function<void(const std::filesystem::path&)> copyPath; // set: a path part's menu offers Copy Path
    // Set: a path part's menu has the host's "Open In" submenu for the folder, with entry ids from `firstId`; openIn
    // runs a chosen one (id - firstId).
    std::function<ContextMenuControlEntry(const std::filesystem::path& dir, std::int32_t firstId)> openInEntry;
    std::function<void(const std::filesystem::path& dir, std::int32_t choice)> openIn;
    // Set: a tab can leave for a window of its own (its menu, or a drag off the strip).
    std::function<void(const struct FileBrowserSavedTab& tab)> tabToWindow;
    // List view: the size of a folder as text, or "" while the host does not know it.
    std::function<std::string(const std::filesystem::path& folder, std::int64_t mtimeNs)> folderSize;
    std::function<void(const ListColumnLayout& layout)> listLayoutChanged;
    std::function<void(const Node* anchor)> viewOptions; // set: the header sort button opens View Options here
    // Search mode starts (field focused or text) or ends: the window hides or shows its own header items.
    std::function<void(bool on)> searchMode;
    // Group By Tags: the first tag of a file with its rank in the tag list; nullopt = no tag. Memory only (a cache).
    std::function<std::optional<std::pair<int, std::string>>(const std::filesystem::path&)> tagOf;
    // Gallery (FileGallery::Host): its action capsule acts on the current photo, which is the selection.
    std::function<void(std::string_view action, float sceneX, float sceneY)> galleryAction;
    std::function<bool(const std::filesystem::path&)> starred;
    std::function<std::string()> phoneName;
    std::function<void(const std::filesystem::path&, int mapWidth, int mapHeight,
                       std::function<void(FileGallery::PhotoInfo)> done)>
        galleryInfo;
    std::function<void(const std::filesystem::path& video, bool sound, std::array<float, 4> rect)> galleryPlayVideo;
    std::function<void(std::array<float, 4> rect)> galleryPlaceVideo;
    std::function<void()> galleryToggleVideo;
    std::function<void()> galleryStopVideo;
    std::function<void(const std::filesystem::path& photo, std::function<void(std::filesystem::path)> done)>
        galleryMotionVideo;
    std::function<bool(const std::filesystem::path&)> galleryEditable;
    std::function<void(const std::shared_ptr<PhotoEditor::Session>&, PhotoEditor::Ask)> galleryEdit;
    // A menu of checkable rows at a scene point (the list header's column picker); `activated` gets the entry id.
    std::function<void(std::vector<ContextMenuControlEntry> entries, float sceneX, float sceneY,
                       std::function<void(std::int32_t)> activated)>
        contextMenu;
    // The same for a pop-up button (photo edits): short of room the menu slides instead of flipping over.
    std::function<void(std::vector<ContextMenuControlEntry> entries, float sceneX, float sceneY,
                       std::function<void(std::int32_t)> activated)>
        buttonMenu;
  };

  struct Options {
    float scale = 1.0F;
    View view = View::Icons;
    bool showHidden = false;
    std::vector<Place> extraPlaces; // after the folders (Trash in Files)
    // Rows this rejects are dimmed and not selectable (picker filters, D12); folders stay enabled.
    std::function<bool(const FileInfo&)> enabled;
    class ThumbnailService* thumbnails = nullptr; // previews in the icons; the host owns it and polls it
  };

  // A listing that is not one folder (Trash, Recents, search results). Row names that are absolute paths open as
  // paths; others resolve against location().
  struct Listing {
    std::string id;
    std::string title;
    std::vector<std::shared_ptr<const FileInfo>> rows;
    bool activatable = true; // false: Enter and double-click do nothing (Trash items open only after Put Back)
    bool renamable = false;  // true: F2 renames a row in place through Host::rename (the administrator view)
    // Set: drops land in this folder (or a folder row) with DropTarget::listing; the host makes the change.
    std::filesystem::path dropFolder;
    // Set: the listing draws this page instead of rows (This PC); built again on each content build.
    std::function<std::unique_ptr<Node>(float scale)> page;
    // The page shows the listing's rows itself (the photo library): it stays when they change, its host keeps the
    // selection with setSelection(), and the Gallery shows the rows one by one as for any listing.
    bool pageOfRows = false;
    // Set: activating a row runs this first (folders inside an archive); true = handled.
    std::function<bool(const FileInfo&)> open;
    // Set: a bar above the rows (the archive Extract bar); built again on each content build.
    std::function<std::unique_ptr<Node>(float scale)> banner;
    // Set: the order this listing opens in; a refresh under the same id keeps the order chosen since.
    std::optional<FileSort> sort;
  };

  // The user's choices for the whole app (Files Settings); the defaults are what pickers and Photos do.
  struct Behavior {
    bool singleClick = false;  // a plain click opens; Ctrl and Shift clicks and the keys still select
    bool newTabAtEnd = false;  // else next to the shown one
    bool fullPath = false;     // the path starts at "/", not at the home folder
    bool foldersFirst = true;
    bool typeToSearch = false; // a typed letter starts a search instead of jumping to a name
    std::set<std::string> hiddenPlaces; // sidebar rows that do not show: a Place id, "tags", or an art name ("music")
    bool operator==(const Behavior&) const = default;
  };

  FileBrowser(DirectoryWatcher& watcher, AnimationManager& animations, Host host, Options options);
  ~FileBrowser();
  FileBrowser(const FileBrowser&) = delete;
  FileBrowser& operator=(const FileBrowser&) = delete;

  [[nodiscard]] std::unique_ptr<Node> buildSidebar(float width);
  // The host shows another browser's sidebar and header accessory (split view): forget the nodes this one built.
  void releaseChrome();
  [[nodiscard]] std::unique_ptr<Node> buildHeaderAccessory(bool keepFirstAction);
  [[nodiscard]] std::unique_ptr<Node> buildHeaderAccessory(); // view switch + sort (rulebook 9.12 header)
  void setPathBarAbove(bool above); // keep navigation visible above the listing, even during selection
  // The host shows the path in its window header (buildHeaderPath): the bar under the listing keeps status and actions.
  void setPathInHeader(bool header);
  // The clickable path for the host's header: a click on a part goes there, on the chevron after it picks a folder in
  // it, and files drop on it. The first parts fold into "…" when it is narrow.
  [[nodiscard]] std::unique_ptr<Node> buildHeaderPath();
  void releaseHeaderPath(); // the host took the path out of its header (it shows a text field there): forget its nodes
  // The header accessory with every tool and the search at its full width.
  [[nodiscard]] float headerAccessoryPreferred(class Renderer& renderer) const;
  // The listing and, with `pathBar`, the path bar under it (split view: only the active pane has one). `crumbs` adds
  // the split-pane crumb row on top (FILES-UI-SPEC §13).
  [[nodiscard]] std::unique_ptr<Node> buildContent(bool pathBar = true, bool crumbs = false);
  // Shows or hides the path bar and the crumb row of the content that is built. A crumb row that goes stays drawn until
  // showSlide() has its share at 0.
  void showPathBar(bool shown);
  void showCrumbs(bool shown);
  // The pane is about to move to another width: the next layout is the one its motion ends with, and the items glide from
  // where they are drawn to their places in it.
  void beginSlide();
  // Draws the content `shown` px wide with this share (0..1) of the crumb row, without a layout; runs again after each
  // layout.
  void showSlide(float shown, float crumbs);
  void stopVideo(); // the Gallery's, before the pane leaves the window
  [[nodiscard]] std::shared_ptr<const ListLinePlaces> listColumnsFrom() const; // internal: for the grid adapter
  [[nodiscard]] bool pathBarShown() const noexcept;
  // The path bar's nodes in the content: the row, its rule and the first child that stays at the trailing edge.
  struct PathBarParts {
    Flex* row = nullptr;
    Node* rule = nullptr;
    const Node* trail = nullptr;
  };
  [[nodiscard]] PathBarParts pathBar() const noexcept;
  [[nodiscard]] InputArea* searchArea() const noexcept; // null while another browser has the header
  void focusRename(); // a running rename field takes the keys back
  // Text after the status ("N items · free"), e.g. the other split pane's folder; empty = none.
  void setStatusSuffix(std::string suffix);
  void setStatusNote(std::string note); // about the folder itself, before the suffix; "" = none
  void setCrumbAccent(bool accent); // the active split pane shows its last crumb in accent text
  [[nodiscard]] InputArea* focusArea() const noexcept;
  void setScale(float scale);

  // Navigation switches the page at once; only a skeleton crossfades into its listing.
  void go(const std::filesystem::path& dir);
  void jump(const std::filesystem::path& dir);
  void showListing(Listing listing); // a jump
  // The host's first folder comes later: until a navigation the browser stays empty instead of opening home.
  void awaitLocation() { m_awaitsLocation = true; }
  void back();
  void forward();
  void up();
  [[nodiscard]] bool canBack() const noexcept { return !m_back.empty(); }
  [[nodiscard]] bool canForward() const noexcept { return !m_forward.empty(); }

  void setView(View view);
  // Tabs (FB4, mockup §1): the strip shows with 2 or more. A new tab opens the current folder (Finder).
  void newTab();
  void openInNewTab(std::size_t index); // a folder row; files are ignored
  void openPathInNewTab(const std::filesystem::path& dir);
  // False with one tab left: the host closes the window (Ctrl+W).
  bool closeTab();
  void selectTab(std::size_t index);
  void stepTab(int delta); // Ctrl+Tab, Ctrl+Shift+Tab
  void closeTabAt(std::size_t index); // the shown tab stays when another one closes
  void closeOtherTabs(std::size_t index);
  void duplicateTab(std::size_t index);
  void moveTab(std::size_t from, std::size_t to);
  void moveTabToWindow(std::size_t index);
  bool reopenTab(); // the tab closed last, with its history; false when none was closed
  [[nodiscard]] bool canReopenTab() const noexcept { return !m_closedTabs.empty(); }
  // The strip shows with one tab too (a Files window); else from two tabs on (pickers, Photos).
  void setTabsAlways(bool always);
  [[nodiscard]] std::size_t tabCount() const noexcept { return m_tabs.size(); }
  [[nodiscard]] std::size_t currentTab() const noexcept { return m_tab; }
  // Each tab's listing id (empty for a folder tab).
  [[nodiscard]] std::vector<std::string> tabListingIds() const;
  using SavedTab = FileBrowserSavedTab; // at most kSavedHistory folders each way; listings are left out
  static constexpr std::size_t kSavedHistory = 30;
  [[nodiscard]] std::vector<SavedTab> savedTabs() const;
  // Tab 0 is the open one; one tab per later folder follows it. Each gets its saved history, then tab `current` shows.
  // A folder a worker finds gone loses its tab; the first tab goes back to where the window opened.
  void restoreTabs(const std::vector<SavedTab>& tabs, std::size_t current);
  // The folder just navigated to gives way to `dir`, without history, if it turns out not to be there.
  void fallBackTo(std::filesystem::path dir);
  // Icons view icon size in logical px, 48-128 on the 16 grid (path bar zoom slider); 0 = component.grid.icon.
  void setIconSize(float size);
  [[nodiscard]] float iconSize() const noexcept;
  // The window is active: selections draw the accent tint; inactive windows draw them fill_2.
  void setActive(bool active);
  void setSort(FileSortKey key); // the current key again flips the direction
  void setSortOrder(FileSort sort);
  [[nodiscard]] FileSort sortOrder() const noexcept { return m_sort; }
  void setBehavior(Behavior behavior);
  void reloadView(); // Host::viewFor may answer differently for the folder shown
  [[nodiscard]] struct FileBrowserViewState viewState() const;
  [[nodiscard]] bool searchMode() const noexcept; // the search field has focus or text: the header shows only search
  [[nodiscard]] const Node* viewOptionsAnchor() const; // the header sort button; null before the header is built
  void setShowHidden(bool show);
  void setGroupBy(FileGroupBy group);
  [[nodiscard]] FileGroupBy groupBy() const noexcept { return m_group; }
  void regroup(); // the host's tags changed: Group By Tags orders the rows again
  void setShowExtensions(bool show);
  [[nodiscard]] bool showExtensions() const noexcept { return m_extensions; }
  void setListColumns(std::uint8_t columns); // file_columns bits
  // The order and widths of the list's columns. A drag in the header changes them too, then Host::listLayoutChanged runs.
  void setListLayout(const ListColumnLayout& layout);
  void folderSizesChanged(); // Host::folderSize has new answers
  [[nodiscard]] std::uint8_t listColumns() const noexcept { return m_listColumns; }
  // Coloured bars on rows by name (split-view folder compare); an empty map clears them, and so does a location change.
  void setRowMarks(std::map<std::string, ColorSpec> marks);
  [[nodiscard]] bool showHidden() const noexcept { return m_options.showHidden; }
  void setExtraPlaces(std::vector<Place> places);
  // Before first build, hosts that do not accept drops or Paste can omit the empty folder hint.
  void setEmptyDropHintVisible(bool visible);
  // The current Gallery photo changed outside (starred, rotated): draw its state again.
  void refreshGallery(bool info = false); // info: what the Info card says changed too
  // Photo edits (rulebook 9.19) on the current Gallery photo. False when that photo is not on screen.
  bool editPhoto(std::shared_ptr<PhotoEditor::Session> session);
  [[nodiscard]] std::shared_ptr<PhotoEditor::Session> photoEdit() const; // the running one
  void syncPhotoEdit(); // the session changed: its pixels came, or a save began or failed
  void endPhotoEdit();
  bool photoEditKey(const KeyboardEvent& event);
  [[nodiscard]] float galleryBottom() const; // FileGallery::bottomControl(), 0 in the other views
  // From the host's Gallery video player.
  void galleryVideoProgress(bool playing, float progress, const std::string& time);
  void galleryVideoEnded();
    void setEnabledPredicate(std::function<bool(const FileInfo&)> enabled);
  // Shows only the items whose name contains `text` (case and accents folded); cleared when the folder changes.
  void setFilter(std::string text);
  // Folder: this one and those inside it. Everywhere: the home folder, which the index covers. Level: a filter of the
  // rows shown, which keeps the view.
  enum class SearchScope : std::uint8_t { Folder, Everywhere, Level };
  enum class SearchKind : std::uint8_t { All, Pdf, Image, Doc, Sheet, Recent };
  void setSearchScope(SearchScope scope);
  void setSearchKind(SearchKind kind);
  struct SearchState {
    std::string text;
    SearchScope scope = SearchScope::Folder;
    SearchKind kind = SearchKind::All; // Recent = changed in the last 30 days
  };
  // The search the header shows now (Save Search); nullopt while no search runs.
  [[nodiscard]] std::optional<SearchState> searchState() const;
  // The host's answer to `search`; rows have absolute names. An answer for an older text or folder is dropped.
  void setSearchResults(const std::filesystem::path& folder, const std::string& text,
                        std::vector<std::shared_ptr<const FileInfo>> rows);
  void refreshSearch(); // files changed: asks the host again; the rows shown stay until its answer
  void focusSearch(); // Ctrl+F
  void focusList();
  void reload();
  void showEmptyAgain() { refreshRows(); } // Host::emptyPage may answer differently now

  [[nodiscard]] const std::filesystem::path& location() const noexcept { return m_location; }
  [[nodiscard]] const std::string& listingId() const noexcept { return m_listingId; }
  // Rises when another folder shows or a file joins or leaves the one shown, not when the details of a row arrive.
  [[nodiscard]] std::uint64_t namesRevision() const noexcept { return m_namesRevision; }
  [[nodiscard]] std::string title() const;
  [[nodiscard]] View view() const noexcept { return m_options.view; }
  [[nodiscard]] FileSortKey sortKey() const noexcept { return m_sort.key; }
  [[nodiscard]] FileModel::Status status() const;
  [[nodiscard]] const std::vector<std::shared_ptr<const FileInfo>>& rows() const noexcept { return m_rows; }
  [[nodiscard]] std::vector<std::filesystem::path> selectedPaths() const;
  [[nodiscard]] std::vector<std::shared_ptr<const FileInfo>> selectedRows() const;
  [[nodiscard]] std::size_t selectionCount() const noexcept { return m_selected.size(); }
  // Something is selected that did not come selected with the folder (Up selects the folder it left).
  [[nodiscard]] bool selectionPicked() const { return !m_selected.empty() && m_selected != m_openedSelection; }
  // The next layout has another width: the cursor's item stays in view if it is in view now.
  void keepCursorInView();
  [[nodiscard]] std::filesystem::path pathOf(const FileInfo& info) const;
  void selectNames(const std::vector<std::string>& names);
  void leaveGallery(); // back to the view it was opened from, or where Host::leaveGallery goes
  void setSelection(std::set<std::string> names); // row names, all in the listing (Listing::pageOfRows)
  // FileManager1: exact siblings, including dotfiles only while selected in this folder view.
  void revealNames(const std::vector<std::string>& names);
  // Opens the file's folder with the file selected (Go to Folder on a file path, Show in Folder).
  void reveal(const std::filesystem::path& file) { goSelecting(file.parent_path(), {file.filename().string()}); }
  // Shows a listed photo in the Gallery without making it the folder's view; false for other files.
  bool openInGallery(const std::filesystem::path& file);
  // The same for a file of this folder that may not be listed yet: it opens once the listing lands.
  void showInGallery(const std::string& name);
  void selectAll();
  void invertSelection();
  // Moves the cursor and the selection by `delta` items in view order (Quick Look walk, FILES-UX 3.6).
  void walk(int delta);
  struct WalkPosition {
    std::uint32_t index;
    std::uint32_t total;
  };
  [[nodiscard]] WalkPosition walkPosition(const std::filesystem::path& path) const;
  [[nodiscard]] std::optional<std::filesystem::path> cursorPath() const;
  void clearSelection();
  // Rebuilds the path bar's command row: its inputs changed (selection, clipboard, undo).
  void refreshBarActions();
  // The stage is too narrow for labelled commands: the host draws them as icons with tooltips.
  [[nodiscard]] bool barNarrow() const noexcept { return m_barNarrow; }

  // Drag and drop (FILES-UX §2.3). A drag over the browser at a scene point updates the drop cue and spring-load and
  // returns where a drop there goes; nullopt = no drop (a dragged item, a descendant, a file, a read-only folder).
  struct DropTarget {
    // Listing: into a Listing::dropFolder or a folder row of that listing; the host makes the change.
    // Pin: a folder dropped between sidebar rows gets a row there.
    enum class Kind : std::uint8_t { Folder, Listing, Trash, Place, Pin };
    Kind kind = Kind::Folder;
    std::filesystem::path folder; // Folder and Listing; Pin: the pinned folder beside it, empty = after the last one
    std::string place;            // Place: a Place::dropFiles row's id
    bool after = false;           // Pin
    bool operator==(const DropTarget&) const = default;
  };
  std::optional<DropTarget> dragOver(float sceneX, float sceneY);
  void dragLeave(bool gone = false); // gone: the pointer left the window, not only this browser
  // The drag dropped or was cancelled: the cue clears and a spring-loaded navigation returns (D15).
  void dragEnded();
  [[nodiscard]] const std::vector<std::filesystem::path>& draggedPaths() const noexcept { return m_dragPaths; }
  // The drag image (mockup §22): the first 3 dragged items stacked, a count badge for 2 or more. Size: dragImageSize().
  [[nodiscard]] std::unique_ptr<Node> buildDragImage(Renderer& renderer) const;
  [[nodiscard]] float dragImageSize() const noexcept;

  // Inline rename (FILES-UX §2.5): F2 selects the stem, F2 again all; Enter commits, Escape cancels, Tab commits and
  // renames the next item.
  void beginRename();
  [[nodiscard]] bool renaming() const noexcept { return m_rename.has_value(); }
  // After a host-created item appears (New Folder), select it and rename it.
  void renameWhenListed(std::string name);

  // Keys no text field took (FILES-UX §2.4). True = handled.
  bool onKey(const KeyboardEvent& event);

  // Item pointer input from the views (also used by tests through the adapters).
  void onItemPress(std::size_t index);
  void onItemActivate(std::size_t index);
  // The one selected item opens as on a double-click; false when the selection is not one item.
  bool activateSelection();
  void onItemDrag(std::size_t index);
  void onItemRelease(std::size_t index);
  // A bound cell shows a row whose stat is not read yet (FB-SPEED).
  void wantStat(const std::shared_ptr<const FileInfo>& row, std::size_t index);
  void onBandStart(bool icons, float x, float y);
  void backgroundMenu(float sceneX, float sceneY); // clears the selection, then the host's background menu
  void onBandMove(bool icons, float x, float y);
  void onBandEnd(bool icons);
  // Icons view press feedback: the pressed cell runs to 0.98 and back on spring.press.
  void pressItem(std::optional<std::size_t> index);
  // The scale of the cell of `name` now, for a cell bound again during the press.
  [[nodiscard]] float pressScaleOf(const std::string& name) const { return name == m_pressName ? m_pressScale : 1.0F; }
  // List view (FB2): a folder row expands in place, its items 16 further in; Right/Left keys and the triangle.
  void setExpanded(std::size_t index, bool expanded);
  [[nodiscard]] bool expanded(const std::string& name) const { return m_expanded.contains(name); }
  [[nodiscard]] bool listExpandable() const; // list view of a folder, no filter

private:
  struct Ui;
  struct Page;
  enum class Motion : std::uint8_t { None, Fade };
  struct HistoryEntry {
    std::filesystem::path path;
    std::optional<Listing> listing;
  };

  void navigate(HistoryEntry target, Motion motion, std::vector<std::string> select = {});
  void pushHistory();
  void goSelecting(const std::filesystem::path& dir, std::vector<std::string> select);
  void clearSkeleton(Page& page);
  void showEmpty(Page& page, bool show, bool replacesRows);
  void attachModel();
  void onModelChanged();
  void onRowsPatched(std::span<const std::size_t> rows);
  void logLoadTimes(bool rowsStatted = false);
  void updateStatDemand(bool selecting);
  void present(Motion motion);
  void refreshRows();
  [[nodiscard]] Node* pressedTile() const;
  void rebindPages(); // the state of some cells changed (selection, cursor, marks): only those are bound again
  void redrawPages(); // icons or thumbnails changed: every cell is bound again
  void select(std::size_t index, std::uint32_t modifiers);
  void moveCursor(std::ptrdiff_t delta, std::uint32_t modifiers);
  void setCursor(std::size_t index, bool scroll);
  void refreshChrome();
  void refreshPath(); // the parts of the path bar or header path, when they changed
  void partMenu(const std::filesystem::path& dir, float sceneX, float sceneY);
  void foldedMenu(const Node* anchor); // the parts behind "…"
  void subfolderMenu(const std::filesystem::path& dir, const std::filesystem::path& child, const Node* anchor);
  void syncListHeader(); // the list header columns follow the stage width, as FileListRow does
  void refreshViewSwitch();
  void refreshTabs();
  [[nodiscard]] std::string tabTitle(std::size_t index) const;
  void setSearchFocused(bool focused);
  void syncSearchMode();
  void closeSearch(); // clears the text and leaves search mode
  [[nodiscard]] bool searchingEverywhere() const;
  [[nodiscard]] bool searchingHost() const; // the rows come from the host's search: This PC, or a folder and those in it
  void addSearchRows();
  void refreshChips();
  void showChips();
  void querySearch();
  void syncSearchView();
  void refreshSidebar(bool look = true); // look: see again which of the user's folders are there
  void lookForUserFolders();
  void releaseSidebar();
  [[nodiscard]] bool sidebarRail() const;
  [[nodiscard]] std::unique_ptr<Node> buildSidebarCaption(const std::string& text, bool first) const;
  [[nodiscard]] std::unique_ptr<Node> buildSidebarRow();
  void fillSidebarRow(Node& node, const Place& place);
  void selectSidebarRow(bool animate);
  [[nodiscard]] const Place* sidebarPlace(const Node* row) const;
  std::optional<std::pair<Place, bool>> markReorder(const Place& dragged, std::optional<std::pair<float, float>> scene);
  void showSkeleton(bool show);
  void applyViewMix();
  void notifyChanged();
  [[nodiscard]] std::vector<std::size_t> walkSelection() const;
  [[nodiscard]] std::optional<std::size_t> cursorIndex() const;
  [[nodiscard]] std::optional<std::size_t> indexOf(const std::string& name) const;
  [[nodiscard]] std::optional<std::size_t> indexOfPath(const std::filesystem::path& path) const;
  [[nodiscard]] bool rowEnabled(const FileInfo& info) const;
  [[nodiscard]] HistoryEntry current() const;
  [[nodiscard]] std::size_t columns() const;
  void setDropCue(std::optional<std::string> item);
  void setPlaceCue(Node* row);
  void showPlaceCue(Node* row, bool on);
  [[nodiscard]] class VirtualGridView* activeGrid() const;
  void syncColumns();
  void syncGallery();
  void galleryStep(int delta);
  void galleryAction(std::string_view action, float sceneX, float sceneY);
  void syncCustomPage(Page& page);
  [[nodiscard]] bool ownPageShown() const; // the listing's page, not hidden behind the Gallery
  void logGeometry();
  void springLoad();
  void placeRenameField();
  void restoreRename();
  void syncPathBar();
  void commitRename(bool next);
  void cancelRename();
  void startRename(std::size_t index, bool all);

  DirectoryWatcher& m_watcher;
  AnimationManager& m_animations;
  Host m_host;
  Options m_options;

  Behavior m_behavior;
  std::optional<std::string> m_openOnRelease; // single click: the pressed row, unless a drag starts

  std::filesystem::path m_location;
  std::string m_listingId;
  std::uint64_t m_namesRevision = 0;
  std::string m_filter; // the header search text
  SearchScope m_searchScope = SearchScope::Folder;
  SearchKind m_searchKind = SearchKind::All;
  std::string m_searchText; // the text m_searchRows answer; another one than m_filter = the answer is on its way
  std::vector<std::shared_ptr<const FileInfo>> m_searchRows;
  std::optional<View> m_viewBeforeSearch; // the view the search results replaced with the list
  bool m_searchViewSwitch = false;         // setView for search: the host does not save it
  std::string m_pendingGallery;
  bool m_galleryTransient = false; // the Gallery opened on one photo: leaving it restores the view, nothing is saved
  bool m_applyingView = false;             // navigate applies the folder's stored view: nothing to save
  // The folder's stored view on its way from a worker: the new listing waits for it.
  struct FolderView {
    bool arrived = false;
    std::optional<FileBrowserViewState> stored;
  };
  std::optional<FolderView> m_folderView; // from navigate until applied
  LatestRequest m_viewRead;
  // The parts of the view picked while m_folderView was set: they stay over the stored ones.
  static constexpr std::uint8_t kChoseView = 1, kChoseIconSize = 2, kChoseSort = 4, kChoseHidden = 8, kChoseGroup = 16,
                                kChoseExtensions = 32, kChoseColumns = 64;
  std::uint8_t m_viewChosen = 0;
  void chose(std::uint8_t part);
  void readFolderView();
  void applyFolderView();
  void applyReloadedView(const FileBrowserViewState& view);
  void saveView();
  void applySort();
  void openSoon(const std::string& name); // after the running input callback
  std::vector<std::filesystem::path> m_galleryItems; // what the Gallery shows, in view order
  std::shared_ptr<FileGallery::State> m_galleryState = std::make_shared<FileGallery::State>(); // across rebuilds
  std::size_t m_galleryCurrent = 0;
  View m_beforeGallery = View::Icons;
  std::optional<Listing> m_listing;
  std::vector<HistoryEntry> m_back;
  std::vector<HistoryEntry> m_forward;
  std::shared_ptr<FileModel> m_model;
  std::unique_ptr<FileModelView> m_modelView;
  std::shared_ptr<void> m_allStats; // needAllStats() while a group, view, filter or selection reads every row
  std::shared_ptr<void> m_modelEdits; // FileModel subscription: an edited file's preview decodes again
  std::set<std::string> m_staleThumbs; // edited files whose previews reload once they are quiet
  Timer m_staleTimer;
  FileSort m_sort;
  std::vector<std::shared_ptr<const FileInfo>> m_rows; // what the current page shows
  bool m_barNarrow = false;

  std::set<std::string> m_selected;
  std::optional<std::string> m_anchor;
  std::optional<std::string> m_cursor;
  struct PendingSelection {
    std::vector<std::string> names;
    bool exact = false;
    bool opened = false; // comes with the folder
  } m_pendingSelect;
  std::set<std::string> m_openedSelection; // what the folder opened with, until a press or a key selects
  bool m_pruneRevealPosted = false;
  std::set<std::filesystem::path> m_goneFolders; // of the user's folders; a sidebar row shows until a look says so
  struct {
    bool busy = false;
    bool again = false;
  } m_folderLook;
  void selectMatching(const std::vector<std::string>& names, bool exact);
  TypeAhead m_typeAhead;
  struct Band {
    bool icons = true;
    float x0 = 0.0F, y0 = 0.0F, x1 = 0.0F, y1 = 0.0F;
    bool moved = false;
    std::uint32_t mods = 0;
    std::set<std::string> before; // the selection when the band started (Shift adds to it, Ctrl toggles it)
  };
  std::optional<Band> m_band;
  std::string m_lastPressName;
  std::optional<std::string> m_collapseOnRelease;
  float m_iconSize = 0.0F; // 0 = component.grid.icon
  struct Expansion {
    std::shared_ptr<FileModel> model;
    std::unique_ptr<FileModelView> view;
  };
  std::map<std::string, Expansion> m_expanded;
  struct Tab {
    HistoryEntry entry;
    std::vector<HistoryEntry> back;
    std::vector<HistoryEntry> forward;
    std::vector<std::string> selected;
    std::uint64_t id = nextTabId(); // the same tab in the strip across changes
  };
  [[nodiscard]] static std::uint64_t nextTabId();
  struct ClosedTab {
    Tab tab;
    std::size_t index = 0; // its place in the strip
  };
  static constexpr std::size_t kClosedTabs = 20;
  std::vector<ClosedTab> m_closedTabs; // the last one closed is at the back
  bool m_tabsAlways = false;
  [[nodiscard]] Tab tabNow() const;         // the shown tab with its history and selection
  void showTab(Tab tab);                    // m_tab's place and history become the shown ones
  using TabFolder = std::pair<std::uint64_t, std::filesystem::path>; // a tab's id and the folder it was restored on
  void dropGoneTabs(const std::vector<TabFolder>& gone, std::uint64_t first, const HistoryEntry& opened);
  bool fallBack(); // true: the shown folder is not there, and m_fallback follows
  std::optional<std::filesystem::path> m_fallback;
  void rememberClosed(Tab tab, std::size_t index);
  [[nodiscard]] SavedTab savedTab(std::size_t index) const;
  void tabsChanged(); // the strip changed around the shown tab
  void tabMenu(std::size_t index, float sceneX, float sceneY);
  // The place a dragged tab would take under the pointer, with its insertion line; nullopt off the strip.
  std::optional<std::size_t> markTabDrop(std::size_t from, std::optional<std::pair<float, float>> scene);
  std::vector<Tab> m_tabs{Tab{}}; // the current tab's slot is stale until a switch saves into it
  std::size_t m_tab = 0; // list view: expanded folder rows by row name (relative path)
  [[nodiscard]] bool expandable() const;
  bool m_active = true;
  std::string m_pressName;
  std::optional<std::size_t> m_pressIndex; // of m_pressName in m_rows
  float m_pressScale = 1.0F;
  std::uint32_t m_pressAnim = 0;
  bool m_keyboardCursor = false; // the focus ring shows after a key moved the cursor, not after a click
  std::chrono::steady_clock::time_point m_lastPressAt{};
  std::chrono::steady_clock::time_point m_navigateAt{}; // DESK speed log: the folder listing started
  bool m_listedLogged = false;

  Motion m_pendingMotion = Motion::None;
  std::uint64_t m_presentGen = 0; // bumps per present(); stale settle callbacks skip
  bool m_waiting = false;    // a navigation waits for its listing
  bool m_awaitsLocation = false;
  Timer m_skeletonTimer;     // 200 ms after a listing starts
  Timer m_skeletonHoldTimer; // a shown skeleton stays >= 400 ms
  bool m_skeletonShown = false;
  bool m_skeletonHeld = false;

  std::vector<std::filesystem::path> m_dragPaths; // our own drag; empty for other apps' drags
  bool m_dragFolders = false; // every dragged item is a folder that can get a sidebar row
  bool m_pinMarked = false;
  [[nodiscard]] std::optional<DropTarget> pinDrop(const Node& row, const Place& place, float sceneX, float sceneY) const;
  void markPinDrop(const std::optional<DropTarget>& target);
  // Write access per drop folder for the drag in progress: one access() per folder, not per motion (NFS, FUSE).
  std::map<std::filesystem::path, bool> m_dropWritable;
  Node* m_placeCue = nullptr;                    // the Place::dropFiles row with the drop cue
  std::optional<std::string> m_dropItem;         // the folder row with the drop cue
  std::string m_statusSuffix;
  std::string m_statusNote;
  // The status bar's free space, read off the UI thread (statvfs blocks on a hung network mount); one read at a time.
  void startMediaWorker();
  void readFreeSpace();

public:
  // The location's free space as last read off the UI thread (empty until known); asks for a fresh read when stale.
  [[nodiscard]] std::optional<std::uint64_t> freeSpace() {
    readFreeSpace();
    return m_freeFor == m_location ? m_free : std::nullopt;
  }

private:
  std::filesystem::path m_freeFor;
  std::optional<std::uint64_t> m_free;
  std::chrono::steady_clock::time_point m_freeAt{};
  bool m_freePending = false;
  std::map<std::string, ColorSpec> m_rowMarks;
  bool m_crumbAccent = false;
  struct Spring {
    DropTarget target;
    bool sidebar = false;
    std::optional<std::size_t> tab; // set: the hovered tab opens instead of a folder
  };
  std::optional<Spring> m_springTarget;
  struct SpringFrom {
    HistoryEntry entry; // where the drag started before spring-loaded navigation
    std::vector<HistoryEntry> back;
    std::vector<HistoryEntry> forward;
    std::vector<Tab> tabs; // as they were, with the one shown
    std::size_t tab = 0;
  };
  std::optional<SpringFrom> m_springFrom;
  Timer m_springTimer;
  ScrollView::DragHover m_edgeScroll;
  void updateEdgeScroll(float sceneX, float sceneY);
  std::optional<DropTarget> m_lastDrop;

  struct Rename {
    std::uint64_t id = 0;     // a reply that comes late belongs to the field that asked
    std::string name; // FileInfo::name of the row
    std::string error;
    std::string text;    // the field text, kept across content rebuilds
    bool revealPending = true; // until the first layout places the field: the columns reveal the current column
    bool edited = false; // typed into: a rebuild keeps the text, not the stem selection
    bool busy = false;
  };
  std::optional<Rename> m_rename;
  std::uint64_t m_renames = 0;
  std::string m_renamePending;
  std::string m_geometry; // last DESK_FILES_GEOMETRY dump
  int m_peekListener = 0;
  std::shared_ptr<void> m_thumbWake; // ThumbnailService::Subscription
  std::uint64_t m_thumbRevision = 0; // ThumbnailService::uploadRevision() the pages last drew
  std::vector<std::shared_ptr<const FileInfo>> m_statWanted;
  std::optional<std::pair<std::size_t, std::size_t>> m_statShown; // first and last row bound since the last ask
  bool m_statPosted = false;
  FileGroupBy m_group = FileGroupBy::None;
  bool m_extensions = true;
  std::uint8_t m_listColumns = 0;
  std::shared_ptr<const ListColumnLayout> m_listLayout; // null = the columns' own
  bool m_headerDragged = false; // the click at the end of a header drag does not sort
  void wireColumnHeader(Page& page, std::uint8_t column);
  void addColumnGrips(Page& page, Flex& header);
  void placeColumnGrips(Page& page);
  void showColumnLine(Page& page, std::optional<std::size_t> at);
  void columnsSettled();
  // Optional list columns: header facts per absolute path, read off the main thread (wantMedia).
  struct MediaText {
    std::string dimensions;
    std::string duration;
    std::string artist;
  };
  // Kept while the browser lives.
  BoundedCache<std::string, MediaText> m_media{"files.media-text", {.entries = 8192}, [](const MediaText& text) {
    return sizeof(MediaText) + text.dimensions.size() + text.duration.size() + text.artist.size();
  }};
  std::set<std::string> m_mediaPending;
  std::vector<std::string> m_mediaWanted;
  bool m_mediaPosted = false;
  bool m_mediaRunning = false;
  void wantMedia(const std::string& path);
  void groupRows(); // Group By: orders m_rows by group, keeps the sort inside each, fills Page::groups
  void columnsMenu(float sceneX, float sceneY);
  [[nodiscard]] std::ptrdiff_t rowStep(int rows, std::ptrdiff_t columns) const; // Up/Down in item indexes
  std::chrono::steady_clock::time_point m_statHoldSince{};

  std::unique_ptr<class FileColumns> m_columns;
  std::unique_ptr<Ui> m_ui;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
