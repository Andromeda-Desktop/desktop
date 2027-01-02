#pragma once

#include "app/sidebar_strip.h"
#include "core/files/file_watcher.h"
#include "core/latest_request.h"
#include "annotations.h"
#include "core/timer_manager.h"
#include "compare_list.h"
#include "aloud.h"
#include "chapters.h"
#include "document_model.h"
#include "links.h"
#include "form_fields.h"
#include "form_maker.h"
#include "hide_view.h"
#include "marks.h"
#include "office_places.h"
#include "opened_file.h"
#include "tab_set.h"
#include "unsaved_changes.h"
#include "file_kind.h"
#include "helper_client.h"
#include "image_loader.h"
#include "page_text.h"
#include "page_edit.h"
#include "word_edit.h"
#include "word_tools.h"
#include "flow_view.h"
#include "pages_view.h"
#include "scan_pages.h"
#include "seal_view.h"
#include "seals.h"
#include "render/animation/animation_manager.h"
#include "render/core/texture_handle.h"
#include "render/scene/input_area.h"
#include "ui/controls/multi_click.h"
#include "ui/controls/zoom_area.h"
#include "ui/palette.h"
#include "upload_retry.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

class AppLoop;
class AppWindow;
class Image;
class Label;
class Box;
class Flex;
class Button;
class Input;
class Node;
class Renderer;
class LinkShare;
class ScrollView;
class Segmented;
struct SearchPickerOption;
class SelectionList;
class Slider;
class StateStore;
struct KeyboardEvent;
struct ContextMenuControlEntry;
namespace desk {
  class FileChooser;
  class PrintDialog;
}

namespace viewer {


  class ChaptersView;
  class NotesView;
  class SaveCopy;
  class Comparison;

  // One Viewer window (.agent/DESIGN-viewer.md): a PDF with thumbnails, search and text selection, or an image with
  // its folder neighbours.
  class ViewerWindow {
  public:
    // What a press on a page does.
    enum class Tool : std::uint8_t { Select, Edit, Highlight, Underline, Strike, Note, Draw, Arrow, Line, Square, Circle, Link, Type, Tick, Sign, Form, Hide, Arrange };
    // The words in the caption: each brings its own tools to the bar at the bottom.
    enum class Word : std::uint8_t { Read, Edit, Mark, Sign, Hide, Pages };

    // Helper jobs in flight across every document of one window; `released` runs when one ends.
    struct RenderBudget {
      int inFlight = 0;
      std::function<void(ViewerWindow* from)> released;
    };

    ViewerWindow(AppLoop& loop, AppWindow& window, StateStore& state, RenderBudget& budget, TextShared& text, FileWatcher& files);
    ~ViewerWindow();
    ViewerWindow(const ViewerWindow&) = delete;
    ViewerWindow& operator=(const ViewerWindow&) = delete;

    void open(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group);
    // Looks whether another program wrote the file: without unsaved changes the new content shows, with them the
    // question a refused save asks (viewer_window_follow.cpp). Also for when events may be missing.
    void checkFile();
    void unfollow(); // the tab is closing
    void setPhotoSet(const DocumentGroup& photos);
    [[nodiscard]] std::optional<FileId> identity() const { return m_identity; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }

    // Commands (the app's command table calls these for the active window).
    void focusSearch();
    void searchFor(const std::string& query);
    void copySelection();
    void copyPath();
    // Share › phones (Link), Email, Copy Path for the open file, under the toolbar Share button.
    void showShareMenu(LinkShare* link);
    void selectAll();
    void zoomIn();
    void zoomOut();
    void zoomFit();
    void zoomFitPage();
    void zoomActual();
    void toggleSidebar();
    // What a narrow window's strip shows, and which of it the sidebar holds.
    [[nodiscard]] SidebarSections sidebarSections() const;
    void chooseSection(std::size_t section);
    void step(int direction);
    void undo();
    void redo();
    void save() { saveThen({}); }
    // The colour the pages show on. One choice for every document; the file and its print stay as they are.
    enum class Paper : std::uint8_t { White, Cream, Dark };
    void setPaper(Paper paper);
    void setFlowing(bool flowing);
    void toggleFlowing() { setFlowing(!m_flowing); }
    void toggleDarkPaper() { setPaper(m_paper == Paper::Dark ? Paper::White : Paper::Dark); }
    // Two pages side by side, or one; kept for the document.
    void setSpreads(bool spreads);
    void toggleSpreads() { setSpreads(!m_model.spreads()); }
    // Turns a page, or all of them, by quarters clockwise to read them; kept for the document, not in the file.
    void turnPage(std::size_t page, int quarters);
    // Among the pages: the chosen ones, in the file.
    void turnPageLeft();
    void turnPageRight();
    void turnAll(int quarters);
    void turnAllLeft() { turnAll(-1); }
    void turnAllRight() { turnAll(1); }
    // One page or two, the paper and the turns, as pictures under the toolbar button.
    void openPageView();
    void toggleOffice();
    void findTool();
    void replaceWords();
    // The sections of the toolbar.
    enum class Section : std::uint8_t { Write, Insert };
    // It shows as Office does: the tools as wide as the window.
    [[nodiscard]] bool office() const;
    [[nodiscard]] std::unique_ptr<Node> buildOffice(Renderer& renderer, float width);
    [[nodiscard]] std::unique_ptr<Node> buildOfficeFoot(float width);
    // What stands beside the title line, over the sidebar: the search field, or its sign over a strip.
    [[nodiscard]] std::unique_ptr<Node> buildOfficeSearch(float width);
    void fitOffice(float width); // the window has this width now
    // office() may be another than before; it says whether the window builds again for it.
    void setFrameChanged(std::function<bool()> changed) { m_frameChanged = std::move(changed); }
    [[nodiscard]] bool canPrint() const noexcept { return m_mode == Mode::Pdf; }
    // Opens the system print dialog with the pages as they show, unsaved annotations included.
    void print(desk::PrintDialog& dialog);
    void setTool(Tool tool);
    [[nodiscard]] static constexpr Word wordOf(Tool tool) {
      return tool == Tool::Select ? Word::Read : tool == Tool::Edit ? Word::Edit : tool <= Tool::Link ? Word::Mark : tool <= Tool::Form ? Word::Sign : tool == Tool::Hide ? Word::Hide : Word::Pages;
    }
    // A link on the words that are selected; with none, the tool for it.
    void readAloud(); // from what is chosen or the top of the view; ends it when it reads
    [[nodiscard]] bool canReadAloud() const;
    void addLink();
    // To where a link in the document was followed from.
    void back();
    // Takes up the tool that was last in hand under this word.
    void setWord(Word word);
    void read() { setWord(Word::Read); }
    void edit() { setWord(Word::Edit); }
    void mark() { setWord(Word::Mark); }
    void sign() { setWord(Word::Sign); }
    void hide() { setWord(Word::Hide); }
    void arrange() { setWord(Word::Pages); }
    void cleanScans(); // in Pages: the chosen ones, or all
    // Its pages are scans, just put together: they are cleaned once it shows, and the file saved.
    void cleanWhenOpen() { m_cleanNew = true; }
    void makePdf(); // of the photo
    void addPages(); // from other files, which the system's dialog asks for
    void splitPages(); // into several files
    void numberPages();
    void addChapter();
    void findChapters();
    void watermarkPages();
    void sizePages();
    void hideForGood();
    void clearForm();
    void makeForm(); // draws and changes its boxes
    void sealDocument(); // with a certificate
    // Save a copy (smaller, locked, without its details, as pictures) and where to send it, under the share button.
    void showSaveCopy(desk::FileChooser* chooser, LinkShare* link, bool inside = false); // `inside`: at the pictures in it
    // TextShared::settings changed.
    void textSettingsChanged();
    // The cache dropped these results.
    void textDropped(const std::vector<TextKey>& keys);

    // ViewerTabs drives these for the tab it shows. The window builds the caption, then the content, then the sidebar.
    [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
    // The caption's tools: the words, print and share; a find button while the sidebar is hidden.
    [[nodiscard]] std::unique_ptr<Node> buildCaption();
    [[nodiscard]] std::unique_ptr<Node> buildHistory(); // undo and redo, before the title; null without a PDF
    void fitCaption(Renderer& renderer, Node& caption, float available);
    // The sidebar's search capsule; null when the document cannot be searched.
    [[nodiscard]] std::unique_ptr<Node> buildSearch();
    void beginSidebar() { forgetSidebar(); } // it builds again
    [[nodiscard]] bool searchOnTop() const { return m_searchOnTop; }
    [[nodiscard]] bool isPdf() const noexcept { return m_mode == Mode::Pdf && !m_word; }
    // A Word file, which shows its pages as a PDF does.
    [[nodiscard]] bool isWord() const noexcept { return m_mode == Mode::Pdf && m_word; }
    // Its file is a PDF, whether its pages are there yet or not.
    [[nodiscard]] bool holdsPdf() const;
    // The file opens when it is first shown: one of many must not cost what an open one does.
    void openLater(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group);
    void wake();
    [[nodiscard]] bool sealed() const noexcept { return !m_seals.empty(); }
    [[nodiscard]] bool unlocked() const noexcept { return m_unlocked; }
    [[nodiscard]] bool failed() const noexcept { return m_mode == Mode::Error; }
    void fitButtons(float width); // the pages have this width now
    [[nodiscard]] bool loading() const noexcept { return m_mode == Mode::Loading; }
    // The sidebar's switch (Pages, Outline, Results) and its list; null when there is no page list.
    [[nodiscard]] std::unique_ptr<Node> buildSidebarList(Renderer& renderer, float width);
    [[nodiscard]] bool onKey(const KeyboardEvent& event);
    void onLayout(bool active);
    void resizeUnlock(float width, float height);
    // The pane is now `width` px wide: its pages lay out once for it and spring from where they were.
    void resizePane(float width);
    void retainNoteEditor();
    [[nodiscard]] bool unsaved() const { return m_changing > 0 || writing() || m_savedDepth != m_depth || typed() || noted(); }
    // Closing now would lose changes: they are in no file, not even a copy.
    // Letters that wait for the caret to arrive, as right after a click.
    [[nodiscard]] bool writing() const { return m_wordEdit && m_wordEdit->waiting(); }
    [[nodiscard]] bool losesWork() const { return unsaved() && (m_changing > 0 || writing() || m_copiedDepth != m_depth || typed() || noted()); }
    [[nodiscard]] std::string title() const { return m_path.filename().string(); }
    // The window shows its Word files with all tools in view, or none of them so.
    void setOfficeWindow(bool on) { m_officeWindow = m_office = on; }
    [[nodiscard]] bool wantsOffice() const { return m_office; }
    void setTitleChanged(std::function<void()> changed) { m_titleChanged = std::move(changed); }
    // The parts of the window a document draws; a change builds again only the ones it touches.
    enum Part : std::uint8_t { kPages = 1, kCaption = 2, kSidebar = 4, kAllParts = 7 };
    // Builds these parts again in place, after the event that asked; unset: the whole window rebuilds.
    void setRebuild(std::function<void(unsigned parts)> rebuild) { m_rebuild = std::move(rebuild); }
    // The window's short message, with an optional button; an empty one takes it away.
    using Toast = std::function<void(std::string text, std::string actionLabel, std::function<void()> action)>;
    void setToast(Toast toast) { m_toast = std::move(toast); }
    // The other PDFs that are open, and the system's file dialog; for pages that come in or go out.
    void setPagesFrom(std::function<std::vector<OpenPdf>()> others, std::function<desk::FileChooser*()> chooser) {
      m_otherPdfs = std::move(others);
      m_chooser = std::move(chooser);
    }
    // Opens a file in a tab beside this one.
    void setOpenBeside(std::function<void(const std::filesystem::path&)> open) { m_openBeside = std::move(open); }
    // Opens an older version of this document beside it and shows where they differ.
    void setCompareWith(std::function<void(const std::filesystem::path& older)> compare) { m_compareWith = std::move(compare); }
    // Another tab has this file: that one comes forward, and this one goes. False: no other has it.
    void setGoTo(std::function<bool(const std::filesystem::path&)> go) { m_goTo = std::move(go); }
    // The document's pages are there.
    void setMakePdf(std::function<void(const DocumentGroup&)> make) { m_makePdf = std::move(make); }
    void setOpened(std::function<void()> opened) { m_opened = std::move(opened); }
    // This document is one side of a comparison, or no longer (viewer_window_compare.cpp). comparisonChanged() draws it.
    void setComparison(Comparison* comparison, std::size_t side);
    // Two PDFs stand side by side: the bar offers to show where they differ. Empty: it does not.
    void setCompareOffer(std::function<void()> offer);
    void comparisonChanged();
    void copyFor(std::function<void(std::shared_ptr<preview::SharedFd> copy)> ready);
    // The place at the height where both versions keep the same words, and the way there.
    [[nodiscard]] std::optional<ComparePlace> lookingAt() const;
    void follow(std::size_t page, float y);
    void lookAt(const ComparePlace& place);
    // This document for another one that takes pages of it.
    [[nodiscard]] OpenPdf asOpenPdf();
    // Files dragged over the pages while they are arranged, or dropped there; false: not there.
    bool aimFiles(float sceneX, float sceneY) { return arranging() && m_pagesView->aimFiles(sceneX, sceneY); }
    bool dropFiles(const std::vector<std::filesystem::path>& paths, float sceneX, float sceneY) {
      return arranging() && m_pagesView->dropFiles(paths, sceneX, sceneY);
    }
    void endAim() {
      if (m_pagesView) {
        m_pagesView->endAim();
      }
    }
    // px at the lower edge that the floating bars take, with the strip above them when it shows.
    [[nodiscard]] float barSpace() const { return barSpace(m_strip); }
    [[nodiscard]] float barSpace(bool strip) const;
    [[nodiscard]] float barBottom() const; // from the bars to the lower edge
    void coverBars(bool covered);          // a message stands in their place
    // The caption shows a find button while the sidebar is hidden.
    void syncFindButton();
    // The pages lay out for the built width; an image only fits the node it shows in.
    [[nodiscard]] bool widthBound() const noexcept { return m_mode == Mode::Pdf; }
    [[nodiscard]] float builtWidth() const { return m_areaWidth; }
    [[nodiscard]] float builtHeight() const { return m_areaHeight; }
    // A photo takes a new pane size in place: it keeps its fit, or its zoom around the view's centre.
    void followSize(float width, float height);
    // Shows a photo as its pane changes width on screen, without a layout. False: this document is no photo.
    bool showWidth(float width);
    // Another tab shows: this one's scene nodes are about to go; its next build makes them again.
    void detach();
    // Sends queued render jobs while the window's budget has room.
    void resume() { pump(); }
    // Another pane of the split takes focus: this one's caption tools and sidebar nodes go; its pages stay.
    void blur() {
      forgetCaption();
      forgetSidebar();
    }
    // Asks Save / Don't Save / Cancel; `close` runs once the tab may close.
    void askSaveBeforeClose(std::function<void()> close);

  private:
    enum class Mode : std::uint8_t { Empty, Loading, Locked, Pdf, Image, Error };
    struct Picture {
      TextureHandle texture;
      int turn = 0; // of the page when it was drawn
      std::uint64_t age = 0;
    };
    struct Page {
      std::shared_ptr<preview::MappedFd> pixels;
      std::uint32_t width = 0;
      std::uint32_t height = 0;
      std::uint32_t stride = 0;
      std::uint32_t requestedWidth = 0;
      // The pixels go once they are a texture. That one waits in `next` until it can take the place of what is shown.
      TextureHandle next;
      TextureHandle texture;
      int nextTurn = 0; // of the page when the pixels, or `next`, were drawn
      int turn = 0;     // when `texture` was
      Picture small; // of one that takes long to draw: it stays when the page is let go and stands in for the next
    };
    struct Job {
      enum class Kind : std::uint8_t { Page, Tile, Thumb };
      Kind kind = Kind::Page;
      std::size_t page = 0;
      std::uint32_t width = 0; // the whole page width in device px
      std::uint32_t x = 0;     // tile only: its rect in device px of that width
      std::uint32_t y = 0;
      std::uint32_t w = 0;
      std::uint32_t h = 0;
      std::uint64_t key = 0;
      // The order in the queue: a page without pixels is blank, a page without tiles only soft.
      enum class Need : std::uint8_t { PageInView, TileInView, PageAhead, PageBehind, TileNear, Thumb };
      Need need = Need::PageInView;
    };
    struct Tile {
      std::size_t page = 0;
      std::uint32_t pageWidth = 0; // 0 after an edit: rendered again on the next pass
      std::uint32_t drawn = 0;     // the page width its texture is for
      std::uint32_t x = 0;
      std::uint32_t y = 0;
      Page px;
      Image* node = nullptr;
    };
    // A finished stroke, or words that were typed, stay drawn until a page render made after the helper took it shows it.
    struct PendingInk {
      std::size_t page = 0;
      annot::Stroke stroke;
      std::optional<std::uint64_t> shownAfter; // set when the helper took it
      std::function<void(Node& layer, float zoom)> words = nullptr; // in place of a stroke
      std::uint64_t id = 0;
      std::uint32_t rgb = 0; // of the stroke, and its pen in points
      float pen = 2.0F;
    };
    std::uint64_t m_nextInk = 1;
    // Keeps it drawn; the id is for inkTaken, or inkDropped when the helper refused it.
    std::uint64_t keepInk(PendingInk ink);
    void inkTaken(std::uint64_t id);
    void inkDropped(std::uint64_t id);
    struct Selection {
      std::size_t page = 0;
      float x0 = 0.0F; // points, page-local
      float y0 = 0.0F;
      float x1 = 0.0F;
      float y1 = 0.0F;
      std::uint32_t unit = preview::kSelectGlyph; // a double click selects words, a triple click lines
      std::vector<RectF> rects;
      std::string text;
      // For text read from pixels (a photo, a scanned page): its words and their outlines. Its places, these and
      // x0..y1, are photo pixels, or points of the page.
      std::optional<picture_text::Range> words;
      std::vector<picture_text::Quad> quads;
      // A drag that left its page, down (1) or up (-1), takes `page` from the press to that end of it, and `more` holds
      // the other pages. `text` is then that of all of them, and `own` what `page` adds. The text that fits the window
      // has its further pages in `more` too.
      struct Part {
        std::optional<annot::Point> from; // without: the page's start
        std::optional<annot::Point> to;   // without: its end
        std::vector<RectF> rects;
        std::string text;
        bool known = false; // rects and text are those between `from` and `to`
      };
      int over = 0;
      bool whole = false; // the page from start to end
      std::map<std::size_t, Part> more;
      std::string own;

      [[nodiscard]] Part* partOn(std::size_t at) {
        const auto it = more.find(at);
        return it != more.end() ? &it->second : nullptr;
      }
      // The first page with a part of it, and its boxes there.
      [[nodiscard]] std::pair<std::size_t, const std::vector<RectF>*> first() const {
        return !more.empty() && more.begin()->first < page ? std::pair{more.begin()->first, &more.begin()->second.rects}
                                                           : std::pair{page, &rects};
      }
      void join(); // makes `text`
    };

    [[nodiscard]] std::unique_ptr<Node> buildPages(Renderer& renderer);
    [[nodiscard]] std::unique_ptr<Node> buildThumbs(Renderer& renderer, float width);
    [[nodiscard]] std::unique_ptr<Node> buildNoteField(annot::Point at, float pageWidth);
    [[nodiscard]] float pageAreaWidth() const;
    [[nodiscard]] float pagesWidth(float paneWidth) const; // without the padding beside the pages
    float m_areaWidth = 0.0F; // the width of the last build: the window's content or this document's pane
    float m_areaHeight = 0.0F;
    [[nodiscard]] std::unique_ptr<Node> buildResults(float width);
    // One SELECT_LINE at a time fills the snippet of the next built result row that has none.
    void requestSnippet();
    [[nodiscard]] bool isCurrentRow(std::size_t page, std::size_t index) const; // the row shown as the current hit
    void refreshResults();
    // "3 of 17", "No results" or "" (nothing searched yet, or still scanning with no hits).
    [[nodiscard]] std::string countText() const;
    // Asks for the sizes of the pages from `first` on; the document shows once the first ones are known.
    void requestSizes(std::size_t first);
    void showPdf();
    [[nodiscard]] std::unique_ptr<Node> buildMessage(const std::string& title, const std::string& caption);

    void openOffice(const std::string& password = {}); // makes a PDF of it, beside it, and opens that
    void getOffice();
    [[nodiscard]] std::unique_ptr<Node> buildMaking();
    // `kept`: the password is m_openPassword, not one the user just typed.
    void openPdf(const std::string& password = {}, bool kept = false);
    void unlock();
    void openImage();
    void loadFolder();
    // `at`: the pointer on `page`, in points; x and y: in the scene.
    void pageMenu(std::size_t page, const annot::Point& at, float x, float y);
    // What a tool of Mark puts on the page: preview::kAnnot*.
    [[nodiscard]] static std::uint32_t markKind(Tool tool);
    // The selected words get a mark; `done` hears its id.
    void markSelection(std::uint32_t kind, std::function<void(std::size_t page, std::uint32_t id)> done = {});
    // The bars that float over the lower edge of the pages: the tools, page and zoom, and above them a strip for the tool in hand.
    void addBars(Renderer& renderer);
    void refreshBars();
    void refillBars(Renderer& renderer); // after the event that asked
    [[nodiscard]] std::unique_ptr<Flex> buildToolBar(int fit);
    [[nodiscard]] std::unique_ptr<Flex> buildStrip(bool wide);
    [[nodiscard]] std::unique_ptr<Flex> buildToolStrip(bool wide);
    [[nodiscard]] std::unique_ptr<Flex> buildPageBar(int fit);
    [[nodiscard]] std::unique_ptr<Node> buildZoom(bool framed);
    void fillBars(Renderer& renderer);
    void takeTool(Tool tool); // one of the bar
    void moreTools(Button* plus);
    // What can be done with the words that are chosen, on a bar beside them while reading (viewer_window_chosen.cpp).
    [[nodiscard]] bool chosenWords() const;
    void syncChosenBar(); // after the event that asked
    void placeChosenBar();
    void dropChosenBar();
    [[nodiscard]] std::unique_ptr<Node> buildChosenBar(Renderer& renderer, bool wide);
    void noteChosen();
    void changeChosen();
    void hideChosen();
    // The colour the next mark of a kind gets: the last one picked. Lines and shapes share one, and the pen's width.
    [[nodiscard]] const HighlightColor& markColor(std::uint32_t kind) const;
    void setMarkColor(std::uint32_t kind, const HighlightColor& color);
    [[nodiscard]] float penWidth() const;
    void penMenu(Node* button);
    [[nodiscard]] static ContextMenuControlEntry colorRow(std::int32_t first, std::uint32_t kind, std::uint32_t current);
    // The colour a row's dot stands for; null for another id.
    [[nodiscard]] static const HighlightColor* pickedColor(std::int32_t id, std::int32_t first, std::uint32_t kind);
    [[nodiscard]] std::unique_ptr<Node> buildMarkColors(std::uint32_t kind);
    void syncHighlighters();

    // Text read from pixels (viewer_window_text.cpp). A scanned page is one the helper finds no text on.
    enum class PageText : std::uint8_t { Unasked, Asked, Text, Scanned };
    void initText();
    [[nodiscard]] bool readsText(std::size_t page) const; // the page's text comes from the reader
    [[nodiscard]] TextKey textKey(std::size_t page) const;
    [[nodiscard]] const PageResult* pageText(std::size_t page) const;
    // Pixels or page points to the pixels of the picture that was read.
    [[nodiscard]] float textScaleOf(std::size_t page, const PageResult& result) const;
    void updateTextShown(); // tells the reader what is on screen
    void textMoved();
    void askPageText(std::size_t page);
    void textPixels(const TextKey& key, std::function<void(std::optional<PageReader::Raster>)> done);
    void textChanged(const TextKey& key);
    void pressSelect(std::size_t page, float x, float y, std::uint32_t time);
    void selectRead();
    void selectReadPart(std::size_t page, Selection::Part& part);
    void showReadSelection(const PageResult& result, const picture_text::Range& range);
    void refreshSelection(std::size_t page);
    void clearSelection();
    bool selectionMenu(std::size_t page, float x, float y); // false: nothing was read on the page
    // The shell searches the web for `text`, or reads it aloud.
    void sendToShell(bool readAloud, const std::string& text);
    void offerScript(const std::string& model, bool foundText); // the notice with Download
    [[nodiscard]] std::vector<std::size_t> pagesOnScreen() const;
    void addPhotoText(ZoomArea& canvas);
    void placePhotoText();
    void markPhotoText();
    void markReadPage(Node& layer, std::size_t page);
    static void markQuad(Node& layer, const picture_text::Quad& quad, float scale, float opacity, float radius);
    void photoPress(const InputArea::PointerData& data);
    [[nodiscard]] std::optional<annot::Point> photoPixel(float sceneX, float sceneY) const;
    void addTextButton(Renderer& renderer, Node& content);
    void placeTextButton();
    void updateTextButton();
    void toggleShowText();
    void fail(std::string reason);
    void dropHelper();
    // All that belongs to the pages on screen goes; the changes and what is saved of them stay.
    void clearDocument();
    void layOutPages(const preview::HelperMsg& info, const std::vector<PageSize>& sizes = {}); // without them it asks
    [[nodiscard]] static std::vector<PageSize> sizesIn(const preview::HelperReply& reply);
    // What the pages showed of the version before: each stays until its page of this one is drawn.
    struct Before {
      std::vector<Page> pages;
      std::vector<Page> thumbs;
      std::vector<float> shapes; // width by height
    };
    std::optional<Before> m_before;
    void lendThumbs(); // to the pages side by side, which draw their own larger
    void takeThumbs(); // and theirs, back
    void keepBefore();
    void wearBefore();
    // The helper ended while the document is open (viewer_window_repair.cpp): another one gets the file as it was
    // opened and every change again. Until it has them m_lost is true, and new changes wait in m_again.
    void watchHelper();
    void repair();
    void changeAgain(std::size_t done = 0);
    void repaired();
    void tellNotRepaired(bool changed);
    void unloadTextures();
    void requestVisiblePages();
    void requestThumbs();
    void queueTiles();
    void queueThumbs();
    void pump();
    static constexpr UploadRetry::Key kPhotoKey = 2ULL << 32U;
    [[nodiscard]] static UploadRetry::Key thumbKey(std::size_t page) { return 1ULL << 32U | page; }
    [[nodiscard]] static std::uint64_t tileKey(std::size_t page, std::uint32_t tx, std::uint32_t ty);
    void dropTile(Tile& tile);
    void requestTile(const Job& job);
    void arrivedFor(std::size_t page); // what was on its way for it
    void showTile(Tile& tile);
    [[nodiscard]] Image* placeTile(const Tile& tile);
    void requestRender(std::vector<Page>& cache, std::size_t page, std::uint32_t width);
    void dropPage(Page& page);
    // One that is not needed now.
    void releasePage(std::vector<Page>& cache, std::size_t page);
    // A page shows its texture, or its small picture until that one comes, turned as the page is now.
    void dressPage(Renderer& renderer, std::size_t page);
    void dressImage(Renderer& renderer, Image* image, std::size_t page, const Page& own, const Page& other) const;
    void keepSmall(std::size_t page);
    void dropSmall(Page& page);
    // What there is of a page as it stands now, its own size or smaller.
    [[nodiscard]] TextureHandle pictureOf(std::size_t page);
    // After an edit or a zoom a page keeps what it shows until all of the new is there, then it changes in one frame:
    // its picture, the tiles in view, and the ink that stood for what was not drawn yet.
    void swapPage(std::size_t page) { m_swaps.insert(page); }
    void finishSwap(std::size_t page);
    void dropOldTiles(std::optional<std::size_t> page = std::nullopt); // of every page without one
    void showRender(std::vector<Page>& cache, std::size_t page);
    void fillMarks(std::size_t page);
    void addInkSegment(Node* layer, const annot::Point& a, const annot::Point& b, float pen, std::uint32_t rgb);
    // Search hits, the selection, the stroke and the toolbar counts change in place, without a rebuild.
    void refreshMarks();
    void refreshLabels();
    void revealThumb(std::size_t page);
    // Forgets textures that went with their GL context; true when the picture has to be drawn again.
    [[nodiscard]] static bool lostPicture(Renderer& renderer, Page& page);
    void unloadDropped(Renderer& renderer);
    // Makes the pixels a texture, next to the one that is shown. False when that failed: nothing changed then.
    [[nodiscard]] bool stagePicture(Renderer& renderer, Page& page);
    void wearPicture(Page& page); // the staged one in place of the other
    // Both, for a picture that changes alone; with `key` it waits its turn after a failure.
    void freshenPicture(Renderer& renderer, Page& page, UploadRetry::Key key);
    [[nodiscard]] bool stageTile(Renderer& renderer, Tile& tile);
    void wearTile(Renderer& renderer, Tile& tile);
    void uploadFailed(UploadRetry::Key key);
    void retryUploads();
    void requestSoon();
    void onScroll();
    void search(const std::string& query);
    void scanNext();
    void showCurrentHit();
    void moveHit(bool forward);
    void beginSelect(std::size_t page, float x, float y);
    void updateSelect(float x, float y);
    // The same for a drag that goes on over the end of its page; the point is still one of that page.
    void dragSelect(float x, float y);
    void requestSelect();
    [[nodiscard]] bool requestPart(); // asks for a page of `more`; false when all are known
    void selectNext();                // what an answer leaves to do
    // From one point of a page to another, or its start and end, for the helper.
    [[nodiscard]] std::vector<std::uint8_t> dragPayload(std::size_t page, const std::optional<annot::Point>& from,
                                                        const std::optional<annot::Point>& to) const;
    // The left button is held on a page. While it selects, the view scrolls at its edges, and the selection goes on
    // under the pointer whatever scrolls the view.
    struct PageDrag {
      std::size_t page = 0;
      float sceneX = 0.0F;
      float sceneY = 0.0F;
      float pressY = 0.0F; // scene
    };
    std::optional<PageDrag> m_drag;
    ScrollView::DragHover m_dragEdge;
    [[nodiscard]] bool dragSelects() const;
    void dragMoved(float sceneX, float sceneY);
    void followDrag();
    void endDrag();
    void rebuild(unsigned parts = kAllParts);
    [[nodiscard]] std::size_t currentPage() const;
    // Where a running glide ends; otherwise currentPage().
    [[nodiscard]] std::size_t targetPage() const;
    void onPagePress(std::size_t page, float x, float y, bool pressed, std::uint32_t time);
    void goToPage(std::size_t page);
    [[nodiscard]] float pageTop(std::size_t page) const;
    // To a place down the column. A long way is taken once the pages there are drawn, so none of them passes as white.
    void goTo(float top);
    void arrive();
    [[nodiscard]] bool drawnAhead() const;
    [[nodiscard]] std::pair<std::size_t, std::size_t> wayTo(float goal) const; // the pages that pass on it
    void onPageMotion(float x, float y, bool even);
    // Changes to the document (viewer_window_edit.cpp). The helper makes them, in the order they are sent, and holds
    // the undo history; its reply says which pages to draw again.
    struct Change {
      preview::HelperMsg msg;
      std::vector<std::uint8_t> body;      // goes along in a memfd when it holds something
      std::optional<RectF> box = std::nullopt; // AnnotPlace: as the file has it
      std::shared_ptr<preview::SharedFd> fd = nullptr; // in place of a body: another document
      std::string payload = {};
      // Gets what the reply says behind the pages, and draws them; without it they are drawn again here.
      std::function<void(std::span<const std::uint8_t> rest)> made = nullptr;
    };
    // `done` gets the id of the mark or field, `refused` the helper's error.
    void change(const Change& change, std::function<void(std::uint32_t id)> done = {},
                std::function<void(std::uint32_t error)> refused = {});
    void changeLater(const Change& change); // for the next helper
    // Edit: the text and pictures of the pages (viewer_window_edit.cpp).
    void enterEdit();
    void enterWord();
    void keepInView(std::size_t page, const RectF& area); // scrolls as far as it takes
    std::unique_ptr<PageEdit> m_edit;
    std::unique_ptr<WordEdit> m_wordEdit; // of a Word file
    // The Pages view (viewer_window_pages.cpp).
    [[nodiscard]] bool arranging() const { return m_mode == Mode::Pdf && m_tool == Tool::Arrange && m_pagesView; }
    void enterPages();
    // Pages came, went or moved: page i is the one that was at was[i], UINT32_MAX for a new one. `changed` look different.
    void pagesMoved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& changed);
    void applyMoved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& changed, const std::vector<PageSize>& sizes);
    [[nodiscard]] PageSize fileSize(std::size_t page) const; // before the turn it is read with
    [[nodiscard]] std::vector<PageSplit::Chapter> chapters() const;
    std::unique_ptr<PagesView> m_pagesView;
    // The document as text that fits the window, while it is read (viewer_window_flow.cpp).
    [[nodiscard]] bool flows() const;
    void enterFlow();
    void turnFlow(bool flowed, std::size_t page, float down); // builds the text or the pages, where the other was
    [[nodiscard]] std::pair<std::size_t, float> flowPlace() const;
    [[nodiscard]] std::unique_ptr<Node> buildFlow();
    [[nodiscard]] std::vector<FlowView::Tint> flowTints(std::size_t page) const;
    [[nodiscard]] int flowSize() const;
    void setFlowSize(int step);
    std::unique_ptr<FlowView> m_flow;
    bool m_flowing = false;       // chosen for this document
    Timer m_flowWait;        // until its first page is read
    bool m_flowRead = false; // it is, or takes too long
    float m_flowWheel = 0.0F;     // turns that made no whole step yet
    std::size_t m_restoreBlock = 0; // of the page to restore
    float m_restoreDown = 0.0F;   // below the top of that page, in points of the file
    std::unique_ptr<ScanPages> m_scans; // while they are cleaned
    bool m_cleanNew = false;
    std::optional<DocumentGroup> m_asleep; // openLater
    bool m_making = false;   // a PDF of the Office file at m_path
    bool m_noOffice = false; // what makes one is not here
    bool m_makeAgain = false; // though there is one
    bool m_unlocked = false;     // opened with a password
    bool m_word = false;
    bool m_lockedOffice = false; // the password is for the Office file
    Button* m_makePdfButton = nullptr;
    std::function<void(const DocumentGroup&)> m_makePdf;
    std::function<bool(const std::filesystem::path&)> m_goTo;
    // Hide (viewer_window_hide.cpp).
    [[nodiscard]] bool hiding() const { return m_mode == Mode::Pdf && m_tool == Tool::Hide && m_hideView; }
    void enterHide();
    void hidePress(std::size_t page, float x, float y, bool pressed);
    void hideMotion(float x, float y);
    void hideSettle();
    void drawHide(Node& layer, std::size_t page);
    void refreshHideList();
    static constexpr float kHidePanel = 264.0F;  // wide
    static constexpr float kHideBeside = 720.0F; // from here the panel stands beside the pages
    [[nodiscard]] float besideWidth(float area) const;
    void toggleHidePanel();
    [[nodiscard]] std::unique_ptr<Node> buildHidePanel(float width, float height);
    void addHidePanel(Renderer& renderer);
    bool m_hideShown = false;
    Input* m_hideInput = nullptr;
    // The small pages of the sidebar: they are chosen, carried to another place, turned and taken out there.
    void thumbPress(std::size_t page, const InputArea::PointerData& d);
    void thumbMotion(const InputArea::PointerData& d);
    void chooseThumbs(std::set<std::size_t> pages);
    void endThumbDrag();
    [[nodiscard]] std::optional<std::size_t> thumbGap(float sceneX, float sceneY); // shows the line there
    [[nodiscard]] std::unique_ptr<Node> buildThumbChoice(std::size_t page, float width, float height);
    PagesView& pagesFor(const std::set<std::size_t>& pages); // with these chosen
    std::set<std::size_t> m_thumbChosen; // none: the page that is read
    std::size_t m_thumbAnchor = 0;
    std::vector<Node*> m_thumbMarks;     // what shows that one is chosen
    Box* m_thumbLine = nullptr;          // where the pages that are dragged go
    struct ThumbDrag {
      std::size_t page = 0;
      float x = 0.0F; // in the scene
      float y = 0.0F;
      bool plain = true; // released in place it goes there
      bool moves = false;
    };
    std::optional<ThumbDrag> m_thumbDrag;
    ScrollView::DragHover m_thumbEdge;

    // A press on a page while it hides, in points of the page as it shows: over words it takes them, else a part of the page.
    struct HideDrag {
      enum class Kind : std::uint8_t { Unknown, Words, Part };
      std::size_t page = 0;
      float x0 = 0.0F;
      float y0 = 0.0F;
      float x1 = 0.0F;
      float y1 = 0.0F;
      Kind kind = Kind::Unknown;
      bool over = false; // the button is up
      [[nodiscard]] bool still() const;
    };
    // The areas of the words that are selected, a scan's too, in points of the page as it shows.
    [[nodiscard]] std::vector<RectF> selectedAreas() const;
    // Links (viewer_window_links.cpp). The Link tool takes words or a part of a page as Hide does.
    void askLinks(std::size_t page); // again: they changed
    void drawLinks(Node& layer, std::size_t page);
    void linkPart(std::size_t page, std::vector<RectF> areas, std::string text); // as it shows
    bool changeLink(std::size_t page, float x, float y);
    void removeLink(std::uint32_t id);
    void addLinkEntries(std::vector<ContextMenuControlEntry>& entries, const PageLink& link) const;
    bool pickLinkEntry(std::int32_t id, std::size_t page, const PageLink& link);
    void lookUpLink();
    void openLinkPanel();
    [[nodiscard]] float linkPanelHeight() const;
    [[nodiscard]] std::unique_ptr<Node> buildLinkPanel(float s);
    void linkTyped(const std::string& text);
    void linkTo(const links::Offer& offer);
    [[nodiscard]] std::string offerName(const links::Offer& offer) const;
    [[nodiscard]] std::string goalName(const LinkGoal& goal) const;
    // What the open panel is about: a new link on `areas`, or the one that is there.
    struct Linking {
      std::size_t page = 0;
      std::uint32_t id = 0;
      std::vector<RectF> areas;
      std::string text; // the words it is on
      std::string typed;
      std::vector<links::Offer> offers;
      std::size_t chosen = 0;
      Input* field = nullptr;
      std::optional<std::size_t> caret; // none: all of it is selected
      struct {
        LayoutRect at;
        float height = 0.0F;
      } shown;
    };
    std::optional<Linking> m_linking;
    std::vector<std::pair<std::size_t, float>> m_cameFrom; // places links were followed from, the last one last
    std::unique_ptr<HideView> m_hideView;
    std::optional<HideDrag> m_hideDrag;
    Flex* m_hideSide = nullptr; // holds its list in the sidebar
    bool m_hideDue = false;
    std::function<void(const std::filesystem::path&)> m_openBeside;
    std::function<void(const std::filesystem::path&)> m_compareWith;
    std::function<void()> m_opened;
    Comparison* m_comparison = nullptr;
    std::size_t m_compareSide = 0; // 0: the older version
    std::function<void()> m_compareOffer;
    std::optional<float> m_guidedTo; // lookAt() scrolls there: the other version does not follow
    void drawComparison(Node& layer, std::size_t page) const;
    // Places to look at after the document was saved as a Word or Excel file (viewer_window_places.cpp).
    struct Unsure {
      std::vector<OfficePlace> places;
      std::size_t current = 0;
      std::size_t depth = 0; // of the document they are of
      bool open = false;     // the way through them; before, the bar only says that there are some
    };
    std::optional<Unsure> m_unsure;
    // Reading aloud (viewer_window_aloud.cpp).
    std::unique_ptr<Aloud> m_aloud;
    std::optional<ComparePlace> m_aloudAt;  // the word spoken last
    std::vector<std::size_t> m_aloudPages; // where words are marked
    struct ScanSpoken {
      std::size_t page = 0;
      std::function<void(std::optional<spoken::Texts>)> done;
    } m_scanSpoken; // waits for the words of a scan
    Timer m_scanWait;
    Button* m_rateButton = nullptr;
    void readAloudFrom(std::size_t page, const annot::Point& at);
    void beginAloud(std::size_t page, Aloud::Find find);
    void endAloud();
    [[nodiscard]] double aloudRate() const;
    void askSpoken(std::size_t page, std::function<void(std::optional<spoken::Texts>, bool)> done);
    void scanSpoken(std::size_t page, std::function<void(std::optional<spoken::Texts>)> done);
    void scanRead(bool late);
    void aloudMoved();
    [[nodiscard]] bool aloudShown() const; // it has the bar
    [[nodiscard]] bool inView(std::size_t page, const RectF& area, float margin) const;
    void drawAloud(Node& layer, std::size_t page) const;
    [[nodiscard]] bool aloudKey(const KeyboardEvent& event);
    void addAloudTools(Flex& bar, bool wide, float s);
    void rateMenu();
    void showPlaces(std::vector<OfficePlace> places);
    void stepPlace(int by);
    void endPlaces();
    void addPlaceTools(Flex& bar, bool wide, float s);
    void drawPlaces(Node& layer, std::size_t page) const;
    std::function<std::vector<OpenPdf>()> m_otherPdfs;
    std::function<desk::FileChooser*()> m_chooser;
    std::uint64_t m_shape = 0; // goes up when pages move: renders asked for before are of other pages
    void addMark(std::size_t page, std::uint32_t kind, std::uint32_t rgb, std::vector<std::uint8_t> body,
                 std::function<void(std::uint32_t id)> done = {});
    void removeMark(std::uint32_t id);
    void history(std::uint32_t op); // Undo or Redo
    // True when the press or release went to the selected stamp.
    bool stampPress(std::size_t page, float x, float y, bool pressed);
    void moveStamp(const RectF& box);
    void rerenderPage(std::size_t page);
    // Asks for the page's marks again when an edit changed them.
    void requestMarks(std::size_t page);
    [[nodiscard]] const Mark* markAt(std::size_t page, float x, float y) const;
    // The colours and Remove for the mark under the pointer.
    void addMarkEntries(std::vector<ContextMenuControlEntry>& entries, const Mark& mark) const;
    // True when `id` was one of those entries.
    bool pickMarkEntry(std::int32_t id, std::size_t page, const Mark& mark);
    void markMenu(std::size_t page, const Mark& mark, float x, float y); // at a point of the page

    // Forms, words typed on the page and signatures (viewer_window_sign.cpp).
    void requestFields();
    void refreshFilled(); // counts the questions that have an answer
    // Places without a field (viewer_window_form.cpp).
    void lookForPlaces(); // page after page, those in view first
    [[nodiscard]] bool lookingForPlaces() const;
    [[nodiscard]] std::optional<std::size_t> nextPlacePage() const;
    void showPlaces(); // among the boxes of the form while Sign is in hand
    void placesChanged(const std::vector<std::size_t>& pages);
    void forgetPlaces();
    void enterForm();
    [[nodiscard]] bool beingMade(const Field& place) const;
    void formLooked(); // no page is left to be looked at
    void fillPlace(const Field& field, const std::string& value, std::uint64_t kept);
    void addFieldMarks(Node& layer, std::size_t page); // the boxes to fill in, tinted, and the one in hand
    [[nodiscard]] const Field* fieldById(std::uint32_t id) const;
    [[nodiscard]] bool signedAt(const Field& field) const; // a signature or a drawing lies on it
    void pressField(const Field& field);
    void setField(const Field& field, const std::string& value);
    void openChoices(const Field& field);
    // Tab: the next box takes the keys; false past the last one.
    void moveField(std::uint32_t from, bool forward);
    void focusField(const Field& field);
    void showNextEmpty();
    void reveal(std::size_t page, const RectF& box); // scrolls when it is out of view
    [[nodiscard]] bool fieldKey(const KeyboardEvent& event);
    void signPress(std::size_t page, float x, float y, bool pressed, std::uint32_t time);
    void hoverPage(std::size_t page, float x, float y);
    void beginTyping(const Field& field);
    void beginTyping(std::size_t page, const annot::Point& at);
    void beginTyping(std::size_t page, const Mark& mark);
    [[nodiscard]] std::unique_ptr<Node> buildTyping();
    void showTyping();
    void restyle(const annot::Look& look);
    void typeMenu(); // another font, size or colour for the words being typed
    void layoutTyping(); // typed words take the room they need
    // What is being typed goes into the document, or is dropped.
    void finishTyping();
    void cancelTyping();
    void removeTyping();
    [[nodiscard]] bool noted() const { return m_pendingNote && !m_pendingNote->text.empty(); }
    [[nodiscard]] bool typed() const { return m_typing && (m_typing->text != m_typing->was || restyled()); }
    // Words that were there get another look.
    [[nodiscard]] bool restyled() const { return m_typing && m_typing->mark != 0 && m_typing->look != m_typing->before; }
    void tick(std::size_t page, float x, float y);
    void placeSignature(std::size_t page, float x, float y);
    void placeSignature(const Field& field);
    void addSignature(std::size_t page, const RectF& box, bool grab);
    void armSignature();
    void hideGhost();
    void openSignatures(std::optional<std::uint32_t> field, bool sealing = false);
    [[nodiscard]] std::unique_ptr<Node> buildSignatures(float scale);
    void pickSignature(const std::filesystem::path& path);
    void dropSignature(const std::filesystem::path& path);
    // Undoes a removal; `image` is the only copy until it is on the disk again. `shown` runs once it is.
    void restoreSignature(const annot::Signature& image, const std::function<void()>& shown);
    void resizeSignatures();
    [[nodiscard]] std::pair<float, float> signaturesSize() const;
    [[nodiscard]] LayoutRect signaturesAnchor() const;
    void updateTitle();
    // Forget the scene nodes of one build part: the tree they were in is gone.
    void forgetNodes();
    void forgetCaption();
    void forgetCaptionEnd(); // the part after the title
    void forgetSidebar();
    // What a save writes to: the file, only while it is the version `over`, or a copy beside it.
    struct SaveTo {
      std::optional<FileId> over;
      bool copy = false;
      std::optional<std::filesystem::path> at = std::nullopt; // the place a new document got
    };
    // The first save of a new document asks where it goes, then saves it there.
    void choosePlace(std::function<void()> then);
    // `then` runs once a file on disk holds every edit. A file that changed since it was opened stays as it is
    // until askChanged has an answer.
    void saveThen(std::function<void()> then) { saveTo({.over = m_identity}, std::move(then)); }
    // The file on disk, as the tab follows it (viewer_window_follow.cpp).
    struct NextVersion {
      std::unique_ptr<OpenedFile> file;
      std::unique_ptr<preview::HelperClient> helper;
      bool withPassword = false;
      std::vector<PageSize> sizes; // of its pages, as far as they were read
    };
    void readSizes(const preview::HelperMsg& info, std::uint64_t look); // of m_next, then shows it
    void follow(); // watches m_path
    void sayChanged();
    void readAgain(std::unique_ptr<OpenedFile> file, bool withPassword = false);
    void showAgain(const preview::HelperMsg& info);
    void dropNext();
    [[nodiscard]] bool inHand() const; // something a new version would throw away and no save keeps
    FileWatcher::WatchId m_watch = -1;
    std::filesystem::path m_watched;
    std::uint64_t m_look = 0;        // at the file: only the last one's answer counts
    std::optional<FileId> m_foreign; // on disk while changes are unsaved
    std::optional<FileId> m_told;    // the version the question was about
    bool m_held = false;             // a new version waits for what is in hand
    std::unique_ptr<NextVersion> m_next; // while a new PDF opens; the old pages show
    // The page in view and how far below its top the view was, through reading the file again.
    std::optional<std::pair<std::size_t, float>> m_keepPlace;
    float m_restoreShift = 0.0F;
    bool m_readAgain = false;
    // The page and place of the current match, through reading the file again.
    std::optional<std::pair<std::size_t, RectF>> m_keepHit;
    bool m_searchKeepsView = false; // a search run again picks its match and leaves the view
    void saveTo(const SaveTo& to, std::function<void()> then);
    void askChanged(const FileId& other, std::function<void()> then);
    // Saves once the save under way is done, or the document has a helper again.
    void saveLater(const SaveTo& to, std::function<void()> then);
    void saveWaiting();
    void lookForUnsaved();
    void bringBack(std::unique_ptr<UnsavedChanges::Found> found);
    void keepUnsaved(); // on disk is what a new Viewer needs, or nothing when all is saved
    void sayNotSaved(const char* why = "no reason known"); // `why` for the log
    void askScans();
    void cleanPages(std::vector<std::size_t> pages);
    void stopCleaning();
    void cleaned(const ScanPages::Result& result);
    // `ready` gets the document with every edit and without a lock, open for reading, or null when that failed.
    void openCopy(std::function<void(std::shared_ptr<preview::SharedFd> copy)> ready);
    void tellPrintFailed(const char* reason);

    // Per document (key: SHA-1 of the path): page, fit and zoom, for the 50 documents changed last.
    struct ViewState {
      std::size_t page = 0;
      DocumentModel::Fit fit = DocumentModel::Fit::Width;
      float zoom = 1.0F;
      bool spreads = false;
      PageTurns turns;
      bool flowing = false;
      bool office = false;
      std::size_t block = 0; // at the top of the text
      bool operator==(const ViewState&) const = default;
    };
    void restoreViewState();
    void saveViewState();
    [[nodiscard]] std::unique_ptr<Node> buildPageView(float scale);
    void setTurns(PageTurns turns);
    // The helper knows the pages as the file has them. An area of a page there and as the page shows, in points.
    [[nodiscard]] RectF fromFile(std::size_t page, const RectF& area) const;
    [[nodiscard]] RectF toFile(std::size_t page, const RectF& area) const;
    [[nodiscard]] annot::Point toFile(std::size_t page, annot::Point at) const;
    // A page and its turn, for a render.
    [[nodiscard]] std::uint32_t renderPage(std::size_t page) const;
    // Every page renders again on the paper the state holds, when it is not the one they are on.
    void followPaper();
    Paper m_paper = Paper::White; // what the helper draws on

    AppLoop& m_loop;
    AppWindow& m_window;
    Button* m_shareButton = nullptr;
    Flex* m_saveBar = nullptr; // Save and the button beside it, in one capsule
    Button* m_saveNow = nullptr;
    Button* m_saveMore = nullptr;
    Box* m_saveLine = nullptr;
    Button* m_undoButton = nullptr;
    Button* m_redoButton = nullptr;
    enum class SaveLook : std::uint8_t { Unchanged, Unsaved, Saved };
    std::optional<SaveLook> m_saveLook; // of m_saveBar
    bool m_savedHere = false;           // since the document was opened
    std::unique_ptr<Node> buildSave();
    void syncSave();
    void syncHistory();
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;
    void fileToShare(std::function<void(const std::filesystem::path&)> ready);
    void writeTo(const std::filesystem::path& path, std::function<void(bool ok)> done); // the document with its changes
    void saveWordCopy(desk::FileChooser* chooser);
    Button* m_printButton = nullptr; // a PDF's; these two hide with the share button
    Button* m_viewButton = nullptr;
    StateStore& m_state;
    std::optional<std::size_t> m_restorePage; // applied at the first layout that keeps the scene
    std::optional<ViewState> m_savedView;
    std::string m_documentKey; // SHA-1 of the canonical path: the entry under /viewer/documents
    Mode m_mode = Mode::Empty;
    std::filesystem::path m_path;
    std::optional<FileId> m_identity;
    std::string m_error;
    Node* m_unlockPane = nullptr;
    Input* m_password = nullptr;
    bool m_focusPassword = false;
    bool m_encrypted = false; // it opened with a password
    std::string m_openPassword; // of m_path, for its next version; never written or logged
    std::uint64_t m_generation = 0; // of the helper and the pages: a repair is another one
    std::uint64_t m_document = 0;   // of open()
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true); // a tab closed in the same loop pass frees this before its deferred calls run
    RequestEpoch m_search;

    std::unique_ptr<preview::HelperClient> m_helper;
    std::unique_ptr<OpenedFile> m_file;
    bool m_lost = false;
    std::vector<preview::HelperClient::Sent> m_again;
    std::size_t m_repeated = 0; // how many of them the helper has answered
    bool m_leftOut = false;     // and one it did not take
    // The unsaved changes on disk, for when the Viewer ends (viewer_window_unsaved.cpp).
    std::unique_ptr<UnsavedChanges> m_kept;
    std::size_t m_keptCount = 0; // of the helper's changes, how many are there
    UnsavedChanges::State m_keptState;
    bool m_keeps = false;        // what was there before is known and dealt with
    bool m_bringingBack = false; // the changes made again are from an earlier Viewer
    bool m_discard = false;      // the person wants none of them
    struct Losses {
      std::chrono::steady_clock::time_point last{};
      int count = 0; // in a row
      int saves = 0; // of them while it wrote the file
      std::map<preview::HelperClient::About, int> over;
    };
    Losses m_losses;
    DocumentModel m_model;
    std::vector<Page> m_pages;
    std::vector<Page> m_thumbs;
    struct PageLinks {
      enum class State : std::uint8_t { Unasked, Asked, Known };
      State state = State::Unasked;
      std::vector<PageLink> links;
    };
    std::vector<PageLinks> m_links;
    struct PageMarks {
      bool stale = true; // not asked since the last edit on the page
      bool asked = false;
      std::vector<Mark> marks;
    };
    std::vector<PageMarks> m_marks;
    // Results exists only while a search is open (m_searchText non-empty); closing it returns to m_viewBeforeSearch.
    enum class SidebarView : std::uint8_t { Pages, Outline, Notes, Results };
    SidebarView m_sidebarView = SidebarView::Pages;
    SidebarView m_viewBeforeSearch = SidebarView::Pages;
    void setSidebarView(SidebarView view);
    [[nodiscard]] std::vector<SidebarView> sidebarViews() const;
    [[nodiscard]] static SidebarSections::Section sectionOf(SidebarView view);
    // The switch and the list under it follow m_sidebarView and the views there are; the rest of the sidebar stays.
    void refreshSidebarList();
    void fillSidebarList(Renderer& renderer);
    void forgetLists();
    Flex* m_sidebarColumn = nullptr; // holds the switch and the list
    float m_sidebarWidth = 0.0F;
    Segmented* m_viewSwitch = nullptr; // null while there is one view
    std::vector<SidebarView> m_views; // the switch's options
    Node* m_listNode = nullptr;
    SidebarView m_listView = SidebarView::Pages; // what m_listNode shows
    bool m_listFilled = false; // the next layout asks for what the new list shows
    std::array<Button*, 2> m_searchArrows{}; // previous, next: shown while a search is open
    // Result rows of the last sidebar build, in page order: at most kMaxResultRows from the first hit.
    struct ResultRow {
      std::size_t page = 0;
      std::size_t index = 0; // in m_model.hits(page)
      Flex* row = nullptr;
      Label* snippet = nullptr;
    };
    std::vector<ResultRow> m_resultRows;
    SelectionList* m_resultList = nullptr;
    float m_resultWidth = 0.0F;
    Label* m_resultCount = nullptr;
    std::optional<std::pair<std::size_t, std::size_t>> m_shownHit;
    std::unordered_map<std::uint64_t, std::string> m_snippets; // by page << 32 | index, for m_search
    bool m_snippetPending = false;
    void requestLinks(std::size_t page);
    [[nodiscard]] const PageLink* linkAt(std::size_t page, float x, float y) const;
    void follow(const PageLink& link);
    std::unordered_map<std::uint64_t, Tile> m_tiles; // by tileKey
    std::vector<Tile> m_oldTiles; // of the zoom before, under the new ones until all of those are there
    std::unordered_set<std::size_t> m_swaps;
    std::unordered_map<std::size_t, int> m_coming;             // renders under way that a swap waits for, by page
    std::unordered_map<std::size_t, std::uint64_t> m_drawnAt; // the render a page shows, or will with its swap
    UploadRetry m_uploads; // by page, its tiles with it, and by thumbKey
    Timer m_uploadAgain;
    bool m_requestsSoon = false;
    std::vector<Job> m_jobs;
    Timer m_sharpen; // a zoom that came to rest
    std::optional<float> m_ahead; // where a long way leads to, while its pages are drawn
    float m_aheadFrom = 0.0F;     // and where the view was going before
    Timer m_aheadWait;
    bool m_exact = false;
    float m_pixels = 1.0F;    // device px per logical px m_jobs was last made for
    float m_queuedTop = 0.0F; // the scroll offset m_jobs was last made for
    bool m_scrollsUp = false;
    int m_inFlight = 0; // this document's share of m_budget.inFlight
    RenderBudget& m_budget;
    void takeJob();
    void endJob();
    // Stale replies are dropped: this document's jobs leave the window's budget at once.
    void releaseJobs();
    std::uint64_t m_renderOrdinal = 0;
    std::vector<PendingInk> m_pendingInk;
    std::vector<Node*> m_tileLayers;
    // Textures of evicted pages; build() unloads them, as only it has the renderer.
    std::vector<TextureHandle> m_dropped;
    std::chrono::steady_clock::time_point m_drew{}; // when the helper last had a page or a tile ready
    ScrollView* m_thumbScroll = nullptr;
    ScrollView* m_scroll = nullptr;  // vertical; holds m_hscroll, which pans a zoomed page sideways
    ScrollView* m_hscroll = nullptr;
    Node* m_column = nullptr;         // the page column inside m_hscroll
    // Nodes of the last build, by page; a build replaces them all.
    std::vector<Image*> m_pageImages;
    std::vector<Image*> m_thumbImages;
    std::vector<Box*> m_thumbFrames;
    std::vector<Node*> m_markLayers;
    Input* m_pageInput = nullptr;
    Button* m_zoomLabel = nullptr;
    Button* m_zoomOut = nullptr;
    Button* m_zoomIn = nullptr;
    Button* m_findButton = nullptr;
    enum class CaptionFit : std::uint8_t { All, NoShare, SaveAlone };
    CaptionFit m_captionFit = CaptionFit::All;
    [[nodiscard]] CaptionFit captionFit(float width) const;
    Node* m_root = nullptr;            // what build() made
    Node* m_bars = nullptr;            // over the pages
    bool m_barsCovered = false;
    bool m_strip = false;              // one stands above the bar
    bool m_fewTools = false;           // some of the bar are in the menu of its plus
    Node* m_chosenBar = nullptr;       // over the pages
    bool m_chosenDue = false;
    bool m_barsDue = false;            // a refresh waits for the end of the event
    Segmented* m_toolSwitch = nullptr; // the kinds of the tool in hand
    // The bar of a Word file (viewer_window_word.cpp); null while none is there.
    struct WordBar {
      Button* font = nullptr;
      Input* size = nullptr;
      Button* sizes = nullptr;
      std::array<Button*, kWordToolCount> tools{}; // null where it is in a menu
      Button* letters = nullptr;
      Button* color = nullptr;
      Box* ink = nullptr;
      Button* marker = nullptr;
      Button* paragraph = nullptr;
      Button* lines = nullptr;
      Button* rest = nullptr;
      Button* letterCase = nullptr;
      Button* painter = nullptr;
      Button* replace = nullptr;
      Button* signs = nullptr;
      Button* dates = nullptr;
      Button* moreStyles = nullptr;
      std::vector<std::pair<std::string, Button*>> styles; // the cards, by the id of the style
      Label* styleSample = nullptr;                        // of the one card that shows the style at the caret
      Label* styleName = nullptr;
      bool few = false;
    };
    WordBar m_wordBar;
    [[nodiscard]] std::unique_ptr<Flex> buildWordBar(int fit);
    [[nodiscard]] std::unique_ptr<Button> wordButton(WordTool tool, float radius);
    [[nodiscard]] std::unique_ptr<Button> wordMore(Button** out, const char* tip, void (ViewerWindow::*run)(), float radius);
    [[nodiscard]] std::unique_ptr<Button> wordFontWell(float wide, float radius);
    [[nodiscard]] std::unique_ptr<Input> wordSizeField();
    [[nodiscard]] std::unique_ptr<Button> wordInk(bool marker, float radius);
    void syncWordBar();
    // viewer_window_writing.cpp
    struct Replacing {
      std::string what;
      std::string with;
      WordEdit::Seek how;
      std::uint32_t all = 0; // places, when one of them is selected
      std::string said;
      Label* places = nullptr;
    };
    [[nodiscard]] float styleCardStep() const;
    [[nodiscard]] std::size_t styleCards(float room) const;
    [[nodiscard]] std::unique_ptr<Flex> buildStyles(std::size_t cards);
    [[nodiscard]] std::vector<const WordEdit::Style*> shownStyles(std::size_t most) const;
    void dressCard(Label& sample, const WordEdit::Style& style) const;
    void showStyleHere();
    void wordStylesKnown();
    [[nodiscard]] Node* wordAnchor(Button* own) const;
    void wordStyles();
    void wordCase();
    void pickUpLook();
    void paintWords();
    void wordSigns();
    void wordDates();
    void showWordCount();
    void showPlaces(Replacing& state, std::string said);
    std::vector<std::string> m_painter; // the look that goes to what is chosen next
    WordEdit::Seek m_replaceHow;
    Label* m_wordCount = nullptr;
    std::size_t m_styleCards = 0; // the toolbar has room for
    // Office mode (viewer_window_toolbar.cpp).
    std::optional<bool> m_officeWindow; // what the window has; without, as the file was left
    bool m_fresh = false; // a new document: it has no place of its own yet (new_document.h)
    bool m_office = false; // the file is to show so; office() says whether it does
    Node* m_officeBar = nullptr;
    Button* m_officeButton = nullptr;
    Section m_section = Section::Write; // of the toolbar
    int m_officeForm = 0;
    struct {
      float scale = 0.0F; // it was measured at
      std::array<float, 3> forms{};
    } m_officeNeeds; // the width of each form of the toolbar
    Node* m_officeFoot = nullptr;
    bool m_footNarrow = false;
    Slider* m_zoomSlider = nullptr;
    bool m_keepLine = false; // the next build keeps the line in view at its height
    float m_builtTop = 0.0F; // from the window's top edge to the pages
    Node* m_searchPlace = nullptr;
    bool m_searchOnTop = false; // the search field stands in the toolbar's band and not in the sidebar
    std::function<bool()> m_frameChanged;
    void forgetOffice();
    void forgetSearch();
    [[nodiscard]] std::unique_ptr<Node> buildSearchField();
    [[nodiscard]] std::unique_ptr<Flex> buildSections();
    [[nodiscard]] std::unique_ptr<Flex> buildOfficeTools(int form);
    [[nodiscard]] int officeForm(Renderer& renderer, float room);
    void officeRest();
    [[nodiscard]] std::vector<SearchPickerOption> allTools() const;
    // The tools that fit what is typed in the one search field, under it.
    void showToolHits();
    [[nodiscard]] bool toolHitKey(std::uint32_t sym); // true: the list took it
    void dropToolHits();
    void takeToolHit(const std::string& id);
    bool m_zoomShows = false; // the slider is being set to the zoom, not the zoom to it
    void goToTyped(const std::string& number);
    std::vector<SearchPickerOption> m_toolHits;
    std::vector<Node*> m_toolHitRows;
    std::optional<std::size_t> m_toolHit; // in hand; none: Enter goes to the next place in the text
    std::optional<float> m_beforeSearch;  // where the pages stood
    bool m_toolsFirst = false;            // a tool is what was asked for: the best one is in hand at once
    void markToolHit();
    [[nodiscard]] std::unique_ptr<Button> buildOfficeButton();
    void runTool(const std::string& id);
    void insertPageBreak();
    void showWordLooks();
    void wordLook(const std::string& look);
    void useWordTool(WordTool tool);
    void pickWordEntry(std::int32_t id);
    void takeWordSize(const std::string& text);
    void wordMenuAt(Node* button, std::vector<ContextMenuControlEntry> entries, std::function<void(std::int32_t)> picked);
    void wordFonts();
    void wordSizes();
    void wordLetters();
    void wordColors();
    void wordMarkers();
    void wordInks(Node* button, bool inks, bool markers);
    bool m_anyColor = false; // the panel of colors shows the one for any color
    void wordParagraph();
    void wordLines();
    void wordTextMenu(std::size_t page, const annot::Point& at, float x, float y);
    Button* m_filledLabel = nullptr;
    void forgetTools(); // the bar that held them is going
    std::vector<Node*> m_colorRings; // of the mark tool's colours
    void zoomMenu();
    Label* m_countLabel = nullptr;
    std::size_t m_shownPage = 0;
    float m_hOffset = 0.0F;
    // The page column as a pinch or a zoom spring shows it; at rest the scale is 1 and nothing is shifted. Its scrolls are
    // m_hOffset and m_scrollOffset, set for each use.
    ColumnAxis m_columnX;
    ColumnAxis m_columnY;
    float m_columnScale = 1.0F;
    float m_columnScaleSpeed = 0.0F;
    std::array<AnimationManager::Id, 3> m_columnAnims{}; // scale, shift x, shift y
    bool m_columnSettles = false; // the next page column springs to rest
    void holdColumn();
    // The pages get another width without a column to lead over: what is in the middle of the view stays there.
    void keepPlace(float viewHeight, const std::function<void()>& apply);
    void settleColumn();
    void showColumn();
    void resetColumn();
    // `apply` changes the model's zoom or width for a view `viewWidth` px wide. False: there is no page geometry yet.
    bool relayoutColumn(const std::function<void()>& apply, float viewWidth, float anchorX, float anchorY);
    // (anchorX, anchorY): the viewport point that stays in place (negative = the middle).
    void zoomTo(const std::function<void()>& apply, float anchorX = -1.0F, float anchorY = -1.0F);
    void pinch(const InputArea::PinchData& data);
    [[nodiscard]] bool wheelZoom(const InputArea::PointerData& data);
    std::optional<float> m_pinchScale; // the column's scale when the running pinch began
    float m_pinchX = 0.0F;        // viewport point under the fingers at the pinch start
    float m_pinchY = 0.0F;
    float m_scrollOffset = 0.0F;
    bool m_restoreScroll = false;
    Input* m_searchInput = nullptr;
    std::string m_searchText;
    bool m_scanPending = false;
    std::optional<Selection> m_selection;
    // A middle-button drag pans: the pointer (scene px) and both scroll offsets at the press.
    struct Pan {
      float x = 0.0F;
      float y = 0.0F;
      float top = 0.0F;
      float left = 0.0F;
    };
    std::optional<Pan> m_pan;
    bool m_selecting = false;
    // The last left press on a page, to count double and triple clicks.
    struct Click {
      std::uint32_t time = 0; // ms
      std::size_t page = 0;
      float x = 0.0F;
      float y = 0.0F;
      int count = 0;
    };
    Click m_lastClick;
    bool m_selectPending = false;
    bool m_selectDirty = false;

    Tool m_tool = Tool::Select;
    Tool m_markTool = Tool::Highlight; // the last one under its word
    Tool m_wordTool = Tool::Highlight; // the last one for words, and for drawing
    Tool m_drawTool = Tool::Draw;
    Tool m_signTool = Tool::Type;
    // How many changes the helper's document holds, and how many when the file on disk, or a copy, last matched; empty
    // once undo went below that and another change came.
    std::size_t m_depth = 0;
    std::size_t m_lastDepth = 0; // after the last change that was not taken back
    std::optional<std::size_t> m_savedDepth = 0;
    std::optional<std::size_t> m_copiedDepth;
    // The depth now, for a file that is still being written: empty by the time it is there, when a change took that
    // state's place meanwhile.
    [[nodiscard]] std::shared_ptr<std::optional<std::size_t>> holdDepth() {
      auto held = std::make_shared<std::optional<std::size_t>>(m_depth);
      m_heldDepths.push_back(held);
      return held;
    }
    std::vector<std::weak_ptr<std::optional<std::size_t>>> m_heldDepths;
    bool m_stepEnds = false; // a file was asked for: what is typed next is not in it, and so a step of its own
    int m_changing = 0; // changes on their way to the helper
    bool m_saving = false;
    struct WaitingSave {
      SaveTo to;
      bool own = false; // over the version this document knows then, as the save before it writes a new one
      std::function<void()> then;
    };
    std::optional<WaitingSave> m_waitingSave;
    struct PendingNote {
      std::size_t page;
      annot::Point at;
      std::string text = {}; // as typed so far
      bool focus = true;
      Input* field = nullptr;
      std::unique_ptr<Node> editor = nullptr;
    };
    std::optional<PendingNote> m_pendingNote;
    Node* m_noteCard = nullptr; // the note field on its page
    // The note's pin and field join its page, or leave it, in place.
    void showNote();
    void endNote(bool keep = true); // with words in it, it becomes a mark
    // The card with what a mark on a page says and the answers, beside it until the next press.
    struct Comment {
      std::uint32_t id = 0;
      std::size_t page = 0;
    };
    std::unique_ptr<NotesView> m_notes;
    // The chapters (viewer_window_chapters.cpp).
    void enterChapters();
    void goTo(const Chapter& chapter);
    void chapterHere(std::function<void(Chapter)> then);
    [[nodiscard]] std::pair<std::size_t, float> readingAt() const; // a page, and how far down it, as the file has it
    [[nodiscard]] bool hasChapters() const;
    std::unique_ptr<ChaptersView> m_chapters;
    void enterNotes();
    std::optional<Comment> m_comment;
    Node* m_commentCard = nullptr;
    std::uint32_t m_closedComment = 0; // the mark whose text the press under way put away
    void readComment(std::size_t page, const Mark& mark); // when it says something
    void openRemark(std::size_t page, std::uint32_t id, bool focus);
    void refreshCard(); // the marks were read again, or its words are being changed
    bool m_cardDue = false;
    [[nodiscard]] std::unique_ptr<Node> buildComment(Renderer& renderer, float pageWidth, float pageHeight);
    void closeComment();
    std::size_t m_strokePage = 0;
    annot::Stroke m_stroke;
    bool m_drawing = false;
    std::vector<Field> m_fields; // empty: no form
    bool m_fieldsAsked = false;
    bool m_fieldsStale = false; // a change came after the ask
    struct Places {
      struct Page {
        bool known = false;
        bool form = false;         // it looks like one of a form
        std::vector<Field> found; // boxes in points of the file
      };
      std::vector<Page> pages;
      bool asked = false;
      bool own = false;   // the file has a form of its own
      bool whole = false; // every page is to be looked at
      std::uint64_t age = 0;
      struct Made {
        std::uint32_t id = 0;
        std::size_t page = 0;
        RectF box;
      };
      std::vector<Made> making; // those that are being made fields
    };
    Places m_places;
    std::unique_ptr<FormMaker> m_formMaker; // since its tool was first taken up
    Filled m_filled;
    std::uint32_t m_fieldFocus = 0; // the box that takes the keys without being typed in
    // Words being typed: into a box of the form, or anywhere on a page.
    struct Typing {
      std::size_t page = 0;
      RectF box;               // points, as the page shows
      std::uint32_t field = 0; // or
      std::uint32_t mark = 0;  // words that were there; both 0: new ones
      annot::Look look;
      annot::Look before;    // of words that were there
      float baseline = 0.0F; // of the first line of typed words, points from the top
      std::string text;
      std::string was;
      Input* input = nullptr; // null until its page is built
      Node* card = nullptr;
      Button* other = nullptr;   // opens typeMenu()
      Node* otherBack = nullptr; // what it stands on, so that it shows on every paper
      bool focus = true;
      bool keep = false; // the words stay as they are when it shows again, not selected
    };
    std::optional<Typing> m_typing;
    std::uint64_t m_typeAsk = 0; // the last press that words are to go to
    // A look a person picked, for the words typed from then on; without it they look like the page.
    struct Picked {
      std::optional<std::string> family;
      std::optional<float> size;
      std::optional<bool> bold;
      std::optional<std::uint32_t> rgb;
      [[nodiscard]] bool any() const { return family || size || bold || rgb; }
      void apply(annot::Look& look) const;
    };
    Picked m_picked;
    MultiClick m_signClicks;
    // The signature the next press places, and its picture under the pointer.
    std::optional<annot::Signature> m_signature;
    struct Ghost {
      std::size_t page = 0;
      Image* node = nullptr;
    };
    std::optional<Ghost> m_ghost;
    // The popover to pick or make a signature.
    struct Signatures {
      enum class Page : std::uint8_t { Choose, Draw, Type, Seal };
      Page page = Page::Choose;
      std::optional<std::uint32_t> field; // the box of the form it is for
      std::vector<std::filesystem::path> saved;
      std::vector<annot::Stroke> strokes;
      bool drawing = false;
      bool saving = false;
      std::string name;
      Button* use = nullptr;
      std::function<void()> repaint;
    };
    std::optional<Signatures> m_signatures;
    std::unique_ptr<SaveCopy> m_saveCopy;
    // Seals (viewer_window_seal.cpp): what the document has, and the steps to a new one, in the signatures' popover.
    std::vector<Seal> m_seals; // the newest last
    bool m_sealsAsked = false;
    bool m_sealsStale = false;
    std::unique_ptr<SealView> m_sealView;
    std::optional<std::uint32_t> m_sealField; // the box of the form it goes in
    Button* m_sealButton = nullptr;
    void requestSeals();
    void beginSeal(std::optional<std::uint32_t> field);
    [[nodiscard]] SealLook sealLook();
    [[nodiscard]] const Seal* sealAt(std::size_t page, float x, float y) const;
    void openSeals(const Node* anchor, std::optional<LayoutRect> at = {});
    void showSealAt(std::size_t page, const RectF& box);
    [[nodiscard]] std::unique_ptr<Node> buildSeals(float s);
    [[nodiscard]] float sealsHeight() const;
    void openAsSealed(std::size_t index);
    // The mark the user can move (drag inside) or resize (drag the corner handle); points.
    struct StampFocus {
      enum class Drag : std::uint8_t { None, Move, Resize };
      std::uint32_t id = 0;
      std::uint32_t kind = preview::kAnnotStamp;
      std::size_t page = 0;
      RectF at;  // where the helper has it
      RectF box; // where the frame shows it
      Drag drag = Drag::None;
      bool fresh = false; // taken up by the press under way
      annot::Point grab;
    };
    std::optional<StampFocus> m_stamp;
    // A line, an arrow, a box or a circle that is being drawn, or that was taken up to be moved. Points, as the page shows.
    struct ShapeFocus {
      enum class Drag : std::uint8_t { None, Move, Start, End };
      std::uint32_t id = 0; // 0: not in the document yet
      std::uint32_t kind = preview::kAnnotArrow;
      std::size_t page = 0;
      RectF at;   // where the helper has it
      RectF ends; // where it shows
      std::uint32_t rgb = 0;
      float pen = 2.0F;
      Drag drag = Drag::None;
      annot::Point grab;
      bool moved = false; // since the helper heard of it
    };
    std::optional<ShapeFocus> m_shapeFocus;
    LatestRequest m_shapeRequest; // for the id that the helper gives it
    [[nodiscard]] RectF endsFromFile(std::size_t page, const RectF& ends) const;
    [[nodiscard]] RectF endsToFile(std::size_t page, const RectF& ends) const;
    void shapePress(std::size_t page, float x, float y, bool pressed);
    void shapeMotion(float x, float y, bool even);
    void sendShape(bool pen); // its new ends, and the pen when that changed
    [[nodiscard]] std::uint64_t keepShape(const ShapeFocus& shape);
    void drawFocusedShape(Node& layer, std::size_t page) const;
    void dropShape();
    std::function<void()> m_titleChanged;
    std::function<void(unsigned)> m_rebuild;
    std::string m_shownTitle;
    // The selection under a tool that marks words turns into its mark when its last select reply arrives.
    bool m_markOnSelect = false;

    struct Photo {
      std::filesystem::path path;
      std::optional<FileId> version;
      preview::Pixels pixels; // until the next build uploads them
      TextureHandle texture;
      float width = 0.0F;
      float height = 0.0F;
    };
    preview::ImageDecoder m_decoder;
    std::filesystem::path m_decoding;  // the file it works on; empty = none
    Photo m_photo;                     // on screen; the one before stays until the next is decoded
    std::optional<Photo> m_photoAhead; // the next one in the direction of the last step
    std::optional<Photo> m_photoLeft;  // the one on screen before, for a step back
    Timer m_photoLeftRest;
    int m_photoDirection = 1;
    ZoomPan::Place m_photoPlace{.fits = true};
    // `again`: the version of a file read once more; a failed decode then leaves the shown photo.
    void decodePhoto(const std::filesystem::path& path, std::optional<FileId> again = {});
    void showPhoto(Photo photo, ZoomPan::Place place = {.fits = true});
    void dropPhoto();
    void dropPhotoLeft();
    void layoutPhoto();
    [[nodiscard]] TextureHandle photoTexture(Renderer& renderer);
    Image* m_photoNode = nullptr;
    ZoomArea* m_photoCanvas = nullptr;
    Node* m_photoArrows = nullptr;
    Node* m_photoPrev = nullptr;
    Node* m_photoNext = nullptr;
    AnimationManager::Id m_arrowFade = 0;
    void showPhotoArrows(bool show);
    void placePhoto(const ZoomPan::Box& box);
    void placePhotoArrows();
    [[nodiscard]] std::string zoomText() const;
    void refreshZoom();
    [[nodiscard]] std::unique_ptr<Node> buildPhoto(Renderer& renderer);
    std::vector<std::filesystem::path> m_folder;
    std::size_t m_folderIndex = 0;

    TextShared& m_text;
    FileWatcher& m_files;
    Toast m_toast;
    Timer m_textRest;
    preview::Pixels m_textPixels; // of the shown photo until it was read
    std::unique_ptr<preview::ImageDecoder> m_textDecoder; // decodes a photo again when those are gone or too large
    std::vector<PageText> m_pageText;
    bool m_onScreen = false;
    bool m_showText = false; // Show Text marks everything found
    Node* m_photoMarks = nullptr;
    Node* m_photoHits = nullptr;
    std::vector<InputArea*> m_photoLines; // over the photo, by line of its result
    bool m_photoPanned = false;           // since the last click: a drag that pans does not deselect
    Button* m_textButton = nullptr;
    float m_textButtonWidth = 0.0F;
    std::unique_ptr<PageReader> m_reader; // null without a session bus; after what its hooks use
  };

  // The colour of a page, and of what is written on it.
  [[nodiscard]] ColorSpec paperSpec(ViewerWindow::Paper paper);
  [[nodiscard]] ColorSpec inkSpec(ViewerWindow::Paper paper);

  // Where the unsaved changes of all documents are.
  [[nodiscard]] std::filesystem::path unsavedFolder(const StateStore& state);

} // namespace viewer
