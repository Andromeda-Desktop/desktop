#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/split_view.h"
#include "app/window_toast.h"
#include "core/timer_manager.h"
#include "tab_set.h"
#include "viewer_window.h"

class AppLoop;
class AppWindow;
class Node;
class Button;
class InputArea;
struct ContextMenuControlEntry;
class Renderer;
struct wl_surface;

class StateStore;

namespace viewer {

  class Comparison;
  class KeepReading;
  class ManyCopies;
  class NewScans;

  class UnsavedDot;
  class ViewerWindow;

  // The documents of one window as tabs. It alone installs the window's content, caption, sidebar, key, layout and close
  // callbacks and shows the active tab; the sidebar lists the documents with two or more.
  class ViewerTabs {
  public:
    ViewerTabs(AppLoop& loop, AppWindow& window, StateStore& state, TextShared& text, FileWatcher& files);
    ~ViewerTabs();
    // TextShared::settings changed.
    void textSettingsChanged();
    // TextShared::cache dropped these results.
    void textDropped(const std::vector<TextKey>& keys);
    ViewerTabs(const ViewerTabs&) = delete;
    ViewerTabs& operator=(const ViewerTabs&) = delete;

    // Opens `path` in a new tab after the active one and shows it.
    // `later`: the file itself opens when its tab is first shown.
    std::uint64_t add(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group, bool later = false);
    // The tab already showing `file`, reloaded when it failed or the file changed and it holds no unsaved edits.
    [[nodiscard]] std::optional<std::uint64_t> reuse(const std::filesystem::path& path, FileId file,
                                                     const DocumentGroup& group);
    std::function<bool(const std::vector<std::filesystem::path>&)> openDropped;
    std::function<desk::FileChooser*()> chooser;
    [[nodiscard]] ViewerWindow* active() const;
    void select(std::uint64_t id);
    // The window of Office: it starts with its page, and a Word file has every tool in view.
    void setOffice();
    [[nodiscard]] bool office() const { return m_office; }
    // A new document from this page, in a tab.
    void newDocument(const std::filesystem::path& from);
    void next() { step(1); }
    void previous() { step(-1); }
    // Focus moves to the split pane nearest in direction (dx, dy).
    void focusPane(float dx, float dy);
    // Shows where the active document and another differ: the one beside it, or one that is chosen.
    void compareWith();
    [[nodiscard]] bool comparing() const { return m_comparison != nullptr; }
    // A PDF with a page for each, cleaned if they are scans, in a new tab. `folder`: all there is in one.
    void newFromScans(const std::vector<std::filesystem::path>& pictures, bool folder);
    void say(std::string text) { showToast(std::move(text), {}, {}); }
    // One job for all of its PDFs.
    [[nodiscard]] bool canChangeAll() const; // more than one PDF is open
    void changeAll();
    void nextChange() { stepChange(1); }
    void previousChange() { stepChange(-1); }
    void endCompare();
    // Asks first when the tab has unsaved edits; the last tab closes the window.
    void closeActive();

  private:
    [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
    [[nodiscard]] std::unique_ptr<Node> buildSidebar(Renderer& renderer, float width);
    [[nodiscard]] std::unique_ptr<Node> buildDocuments(float width);
    // The open files in the title line (viewer_tabs_strip.cpp); null while the title shows.
    [[nodiscard]] std::unique_ptr<Node> buildTabs();
    // The window has the toolbar of Office mode, or not, as the document that shows wants it. True: it builds again.
    bool syncBars();
    void setToolbar(bool on);
    std::optional<bool> m_toolbar; // not known before the first Word file
    void otherTabs();
    void newTabMenu();
    void menuUnder(Node* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked);
    // What the pointer does on the row or the tab of a document.
    void wireDocument(InputArea& area, Node& row, std::uint64_t id);
    Button* m_moreTabs = nullptr;
    Button* m_newTab = nullptr;
    // Full screen hides the sidebar; leaving it brings back the user's choice.
    void syncImmersive();
    [[nodiscard]] std::optional<std::uint64_t> firstUnsaved() const;
    // Asks for each tab with unsaved edits in turn, then closes the window.
    void continueClose();
    void closeRows(std::vector<std::uint64_t> rows);
    void remove(std::uint64_t id);
    [[nodiscard]] std::optional<std::uint64_t> idOf(const ViewerWindow* tab) const;
    void step(int direction);
    void updateTitle();
    // After a tab event: title, the window's frame (cards while a split shows) and what fills it.
    void changed();
    // Ctrl+click: a free row joins the shown document's split, a member leaves it; else the row shows.
    void clickRow(std::uint64_t id);
    // `id` may join the focused document's split: it is free, not focused, and the split has room.
    [[nodiscard]] bool canJoin(std::uint64_t id) const;
    // `id` joins the focused document's split, or the half of a pane it was dropped on.
    void join(std::uint64_t id, const std::optional<ui::SplitDrop>& drop);
    void leave(std::uint64_t id);
    // The shown documents fill the emptied slot, with the focused one's caption and sidebar; the window keeps its scene.
    void refill();
    void fillSlot(Renderer& renderer, float width, float height);
    void showToast(std::string text, std::string actionLabel, std::function<void()> action);
    void syncToast();
    // These ViewerWindow::Part of a shown document build again in place.
    void rebuildPane(std::uint64_t id, unsigned parts);
    // rebuildPane once, after the current event, with every part asked for until then.
    void schedulePane(std::uint64_t id, unsigned parts);
    // `id`'s pane is now width x height px and at rest: its pages rebuild for it when they depend on the size.
    void settlePane(std::uint64_t id, float width, float height);
    // A Documents row dragged to the scene point: the drop preview, and on drop the join.
    void rowDrag(std::uint64_t id, bool drop, float sceneX, float sceneY);
    void openRowMenu(std::uint64_t id, float sceneX, float sceneY);
    [[nodiscard]] SplitView::Callbacks splitCallbacks();
    [[nodiscard]] std::vector<OpenPdf> pdfsBeside(std::uint64_t id) const;
    void stepChange(int by);
    // The comparison goes, and with it what it drew.
    void dropComparison();
    // The two stand side by side, the older one first, and show where they differ.
    void compare(std::uint64_t older, std::uint64_t newer);
    // compare(), older first by the time of the files.
    void compareByTime(std::uint64_t a, std::uint64_t b);
    // `path` in a tab of this window, not shown.
    [[nodiscard]] std::uint64_t tabFor(const std::filesystem::path& path);
    // Starts a comparison that waits for its documents, ends one whose documents went apart, and offers one.
    void syncCompare();
    void syncCompareLater();
    // Files dropped on the window open as tabs, or go into the document whose pages are being arranged.
    void registerDropTarget();

    AppLoop& m_loop;
    AppWindow& m_window;
    StateStore& m_state;
    TextShared& m_text;
    FileWatcher& m_files;
    ViewerWindow::RenderBudget m_budget; // before the documents: they give their jobs back on destruction
    TabSet m_set;
    std::unordered_map<std::uint64_t, std::unique_ptr<ViewerWindow>> m_docs;
    std::vector<std::unique_ptr<ViewerWindow>> m_closed; // the scene still holds their nodes, which call into them
    std::unique_ptr<Comparison> m_comparison; // of two of them, and it goes before they do
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_toCompare; // the older and the newer, until both show pages
    std::unique_ptr<NewScans> m_newScans; // while the file is put together
    std::unique_ptr<ManyCopies> m_manyCopies;
    Node* m_manyRow = nullptr; // in the sidebar
    std::shared_ptr<std::vector<UnsavedDot*>> m_unsavedDots = std::make_shared<std::vector<UnsavedDot*>>(); // the same
    std::uint64_t m_nextId = 1;
    SplitView m_split;
    WindowToast m_toast; // over the documents, in the slot
    Timer m_toastTimer;
    // A window with no tab shows this never-opened one: the toolbar and the open-or-drop message.
    std::unique_ptr<ViewerWindow> m_blank;
    [[nodiscard]] KeepReading& keepReading();
    bool m_office = false;
    std::unique_ptr<KeepReading> m_keepReading; // in its place, once there are documents to go back to
    Node* m_caption = nullptr; // the header accessory of the last build
    wl_surface* m_dropSurface = nullptr;
    bool m_immersive = false;
    Flex* m_slot = nullptr; // holds the split view; null while the never-opened document shows
    bool m_refill = false;  // the slot shows documents of before the last tab event until refill()
    std::unordered_map<std::uint64_t, unsigned> m_pendingPanes; // the parts each document builds again after this event
    bool m_dragGhost = false; // a dragged Documents row shows its ghost
    float m_rowWidth = 0.0F;  // a Documents row's width, for its drag ghost
    bool m_allDocuments = false;
    std::size_t m_rowStart = 0;
    bool m_sidebarBeforeImmersive = true;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
