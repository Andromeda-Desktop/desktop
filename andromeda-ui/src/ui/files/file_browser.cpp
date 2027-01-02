#include "ui/files/file_browser.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/media_info.h"
#include "core/input/key_modifiers.h"
#include "core/input/pointer_axis.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "core/input/cursor_shape.h"
#include "motion/desk_motion.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/core/thumbnail_service.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/segmented.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/slider.h"
#include "ui/controls/virtual_grid_view.h"
#include "ui/files/file_cells.h"
#include "ui/files/file_format.h"
#include "ui/files/file_columns.h"
#include "ui/files/file_gallery.h"
#include "ui/files/file_icon.h"
#include "ui/files/path_fold.h"
#include "ui/files/tab_strip.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/empty.h"
#include "tokens/files.h"
#include "tokens/grid.h"
#include "tokens/list.h"
#include "tokens/sidebar.h"
#include "tokens/window.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <map>
#include <set>
#include <cmath>
#include <cstdlib>
#include <format>
#include <glib.h>
#include "core/input/input_codes.h"
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace fs = std::filesystem;

namespace {
  std::string whereLabel(const fs::path& dir);
  bool matchesKind(const FileInfo& info, FileBrowser::SearchKind kind);
  struct GroupKey {
    int rank = 0;
    std::string label;
  };

  // Finder-style kinds, in this order.
  GroupKey kindGroup(const FileInfo& info) {
    const std::string_view t = info.contentType;
    const auto has = [&](std::string_view part) { return t.find(part) != std::string_view::npos; };
    if (info.isDir) {
      return {0, i18n::tr("file-browser.group.folders")};
    }
    if (t == "application/pdf") {
      return {2, i18n::tr("file-browser.group.pdf")};
    }
    if (t == "text/csv" || has("spreadsheet") || has("ms-excel")) {
      return {3, i18n::tr("file-browser.group.spreadsheets")};
    }
    if (has("presentation") || has("powerpoint")) {
      return {4, i18n::tr("file-browser.group.presentations")};
    }
    if (has("msword") || has("wordprocessing") || has("opendocument.text") || t == "application/rtf") {
      return {1, i18n::tr("file-browser.group.documents")};
    }
    if (t.starts_with("text/")) {
      return {5, i18n::tr("file-browser.group.text")};
    }
    if (t.starts_with("image/")) {
      return {6, i18n::tr("file-browser.group.images")};
    }
    if (t.starts_with("video/")) {
      return {7, i18n::tr("file-browser.group.videos")};
    }
    if (t.starts_with("audio/")) {
      return {8, i18n::tr("file-browser.group.music")};
    }
    if (has("zip") || has("tar") || has("compressed") || has("rar") || has("7z") || has("xz") || has("zstd") ||
        has("bzip") || has("iso9660")) {
      return {9, i18n::tr("file-browser.group.archives")};
    }
    if (has("executable") || has("x-desktop") || has("appimage") || has("sharedlib")) {
      return {10, i18n::tr("file-browser.group.applications")};
    }
    return {11, i18n::tr("file-browser.group.other")};
  }

  // Modified: Today, Yesterday, Previous 7 Days, Previous 30 Days, Earlier This Year, then one group per year.
  GroupKey dateGroup(const FileInfo& info, std::int64_t midnightNs, int year) {
    constexpr std::int64_t kDay = 24LL * 3600 * 1000000000LL;
    const std::int64_t t = info.mtimeNs;
    if (t >= midnightNs) {
      return {0, i18n::tr("file-browser.group.today")};
    }
    if (t >= midnightNs - kDay) {
      return {1, i18n::tr("file-browser.group.yesterday")};
    }
    if (t >= midnightNs - 7 * kDay) {
      return {2, i18n::tr("file-browser.group.previous-7-days")};
    }
    if (t >= midnightNs - 30 * kDay) {
      return {3, i18n::tr("file-browser.group.previous-30-days")};
    }
    GDateTime* dt = g_date_time_new_from_unix_local(t / 1000000000LL);
    const int y = dt != nullptr ? g_date_time_get_year(dt) : year;
    if (dt != nullptr) {
      g_date_time_unref(dt);
    }
    if (y == year) {
      return {4, i18n::tr("file-browser.group.earlier-this-year")};
    }
    return {5 + std::max(0, year - y), std::to_string(y)};
  }

  GroupKey sizeGroup(const FileInfo& info) {
    constexpr std::uint64_t kKB = 1000;
    if (info.isDir) {
      return {0, i18n::tr("file-browser.group.folders")};
    }
    if (info.size >= kKB * kKB * kKB) {
      return {1, i18n::tr("file-browser.group.huge")};
    }
    if (info.size >= 100 * kKB * kKB) {
      return {2, i18n::tr("file-browser.group.large")};
    }
    if (info.size >= kKB * kKB) {
      return {3, i18n::tr("file-browser.group.medium")};
    }
    if (info.size >= 100 * kKB) {
      return {4, i18n::tr("file-browser.group.small")};
    }
    return {5, i18n::tr("file-browser.group.tiny")};
  }

  constexpr Logger kLog("file-browser");
  constexpr auto kSkeletonDelay = std::chrono::milliseconds(200);
  constexpr auto kSkeletonHold = std::chrono::milliseconds(0); // content replaces the skeleton the moment it lands
  constexpr auto kDoubleClick = std::chrono::milliseconds(400);
  constexpr float kColumnMin = 48.0F; // logical px of the narrowest list column a drag leaves
  constexpr auto kSpringLoad = std::chrono::milliseconds(700); // FILES-UX §2.3
  const float& kSidebarRow = Tokens::componentSidebarRow;
  const float& kPathBar = Tokens::sizeRowCompact; // FILES-UX §0.2: compact row, not 28
  constexpr float kBarLabelsMin = 600.0F; // logical stage width the labelled command bar needs; below it, icons only
  const float& kListHeader = Tokens::componentListTableHeader;
  const float& kIconGap = Tokens::componentGridGap;
  const float& kContentPad = Tokens::componentFilesGridPadding;

  std::string homeName() {
    const fs::path home = g_get_home_dir();
    return home.filename().string();
  }

  // The user's own folders in the sidebar: the label's key and the picture, which is also the row's name in files.toml.
  constexpr std::pair<GUserDirectory, std::pair<const char*, const char*>> kUserFolders[] = {
      {G_USER_DIRECTORY_DESKTOP, {"file-browser.place.desktop", "desktop"}},
      {G_USER_DIRECTORY_DOCUMENTS, {"file-browser.place.documents", "documents"}},
      {G_USER_DIRECTORY_DOWNLOAD, {"file-browser.place.downloads", "downloads"}},
      {G_USER_DIRECTORY_PICTURES, {"file-browser.place.pictures", "pictures"}},
      {G_USER_DIRECTORY_MUSIC, {"file-browser.place.music", "music"}},
      {G_USER_DIRECTORY_VIDEOS, {"file-browser.place.videos", "videos"}},
  };

  // What the last look of any browser found, so that a new sidebar starts with it.
  std::set<fs::path> g_goneUserFolders;

  // A full path, displayed from the home folder ("sitish › Documents"), or from / outside home.
  std::vector<std::pair<std::string, fs::path>> pathSegments(const fs::path& dir, bool full) {
    std::vector<std::pair<std::string, fs::path>> out;
    if (dir.empty()) {
      return out; // a browser that opened no place yet
    }
    const fs::path home = g_get_home_dir();
    fs::path p = dir;
    while (true) {
      if (p == home && !full) {
        out.emplace_back(homeName(), p);
        break;
      }
      if (!p.has_relative_path()) {
        out.emplace_back("/", p);
        break;
      }
      out.emplace_back(p.filename().string(), p);
      p = p.parent_path();
    }
    std::ranges::reverse(out);
    return out;
  }

  std::optional<std::uint64_t> freeBytes(const fs::path& dir) {
    struct statvfs st {};
    if (dir.empty() || ::statvfs(dir.c_str(), &st) != 0) {
      return std::nullopt;
    }
    return static_cast<std::uint64_t>(st.f_bavail) * st.f_frsize;
  }

  // A sidebar row or tab: a flex body with an input area over all of it (hover, click, drop target).
  class SidebarRow final : public Flex {
  public:
    InputArea* area = nullptr;
    Glyph* glyph = nullptr; // the symbol of a place without art: label_1 while selected
    Node* dropLine = nullptr; // the insertion line of a pin drag, at the top or bottom edge

    void showDropLine(std::optional<bool> after) {
      if (dropLine == nullptr) {
        return;
      }
      dropLine->setVisible(after.has_value());
      if (after.has_value()) {
        dropLine->setPosition(0.0F, *after ? height() - dropLine->height() : 0.0F);
      }
    }

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      placeArea();
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      placeArea();
    }

  private:
    void placeArea() {
      if (area != nullptr) {
        area->setPosition(0.0F, 0.0F);
        area->setSize(width(), height());
      }
      if (dropLine != nullptr) {
        dropLine->setSize(width(), dropLine->height());
      }
    }
  };

  // The two places draw the same sidebar row (SidebarRow keeps its place's callbacks apart from its look).
  bool sameLook(const FileBrowser::Place& a, const FileBrowser::Place& b) {
    return a.label == b.label && a.glyph == b.glyph && a.caption == b.caption && a.art == b.art && a.dot == b.dot
        && a.tooltip == b.tooltip && a.usage == b.usage && (a.eject && a.onEject) == (b.eject && b.onEject)
        && static_cast<bool>(a.onReorder) == static_cast<bool>(b.onReorder);
  }

  // Lays its children out to fill it; the browser positions the pages for the slide.
  class FillNode final : public Node {
  public:
    std::function<void(Renderer&, float, float)> onLayout;

  protected:
    void doLayout(Renderer& renderer) override {
      if (onLayout) {
        onLayout(renderer, width(), height());
      }
    }
    LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
      return constraints.constrain(LayoutSize{});
    }
  };
} // namespace

// Binds the rows of one page to one view's pooled cells.
class FileItemAdapter final : public VirtualGridAdapter {
public:
  FileItemAdapter(FileBrowser& browser, bool icons) : m_browser(browser), m_icons(icons) {}

  using Rows = std::vector<std::shared_ptr<const FileInfo>>;
  void setRows(const Rows* rows) { m_rows = rows; }
  // The rows of this view's last layout, until its grid shows the change; the first of several changes counts.
  void keepBefore(const std::shared_ptr<const Rows>& before) {
    if (m_before == nullptr) {
      m_before = before;
    }
  }
  void dropBefore() { m_before.reset(); }
  void setGroups(const std::vector<std::pair<std::size_t, std::string>>* groups) { m_groups = groups; }
  void setRenderer(Renderer* renderer) { m_renderer = renderer; }
  void setScale(float scale) { m_scale = scale; }
  void setStateFn(std::function<FileCellState(const FileInfo&, std::size_t)> fn) { m_state = std::move(fn); }
  void setLive(bool live) { m_live = live; }

  [[nodiscard]] std::size_t itemCount() const override { return m_rows != nullptr ? m_rows->size() : 0; }
  [[nodiscard]] std::unique_ptr<Node> createTile() override {
    if (m_icons) {
      return std::make_unique<FileIconCell>(m_scale);
    }
    return std::make_unique<FileListRow>(m_scale);
  }
  void bindTile(Node& tile, std::size_t index, bool /*selected*/, bool hovered) override {
    if (m_renderer == nullptr || m_rows == nullptr || index >= m_rows->size()) {
      return;
    }
    const std::shared_ptr<const FileInfo>& row = (*m_rows)[index];
    if (m_live) {
      m_browser.wantStat(row, index);
    }
    FileCellState state = stateFor(index, hovered);
    const float width = tile.width();
    const float height = tile.height();
    if (m_icons) {
      auto& cell = static_cast<FileIconCell&>(tile);
      cell.bind(*m_renderer, *row, width, height, state);
      cell.setScale(m_live ? m_browser.pressScaleOf(row->name) : 1.0F);
      cell.shown.set(row, std::move(state), width, height);
    } else {
      auto& cell = static_cast<FileListRow&>(tile);
      cell.bind(*m_renderer, *row, width, state);
      cell.shown.set(row, std::move(state), width, height);
    }
  }
  [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override {
    return m_rows != nullptr && index < m_rows->size() ? fileRowKey(m_browser.location(), *(*m_rows)[index]) : 0;
  }
  [[nodiscard]] std::uint64_t sectionKey(std::size_t section) const override {
    return m_groups != nullptr && section < m_groups->size() ? std::hash<std::string>{}((*m_groups)[section].second) | 1U : 0;
  }
  [[nodiscard]] bool tileShows(const Node& tile, std::size_t index, bool /*selected*/, bool hovered) const override {
    if (m_rows == nullptr || index >= m_rows->size()) {
      return false;
    }
    const std::shared_ptr<const FileInfo>& row = (*m_rows)[index];
    const FileCellShown& shown =
        m_icons ? static_cast<const FileIconCell&>(tile).shown : static_cast<const FileListRow&>(tile).shown;
    if (!shown.matches(row, stateFor(index, hovered), tile.width(), tile.height())
        || (m_icons && tile.scale() != (m_live ? m_browser.pressScaleOf(row->name) : 1.0F))) {
      return false;
    }
    if (row->pendingStat && m_live && shown.info != row) { // a new listing: its model has not been asked yet
      m_browser.wantStat(row, index);
    }
    return true;
  }
  [[nodiscard]] std::vector<std::optional<std::size_t>>
  findItems(std::span<const std::uint64_t> keys, bool before) const override {
    return findFileRows(before && m_before != nullptr ? *m_before : *m_rows, m_browser.location(), keys);
  }
  void changeShown() override { dropBefore(); }
  bool onPointerPress(std::size_t index, float x, float y, float, float) override {
    m_band = false;
    if (!m_icons && m_live && m_rows != nullptr && index < m_rows->size() && (*m_rows)[index]->isDir &&
        m_browser.listExpandable()) {
      const FileInfo& row = *(*m_rows)[index];
      const auto [from, to] = FileListRow::disclosureSpan(static_cast<int>(std::ranges::count(row.name, '/')), m_scale);
      if (x >= from && x < to) {
        m_pressIndex.reset();
        m_browser.setExpanded(index, !m_browser.expanded(row.name));
        return true;
      }
    }
    m_pressIndex = index;
    if (m_live) {
      m_browser.onItemPress(index);
      if (m_icons) {
        m_browser.pressItem(index);
      }
    }
    (void)x;
    (void)y;
    return true;
  }
  bool onEmptyPointerPress(float x, float y) override {
    if (!m_live) {
      return false;
    }
    m_band = true;
    m_pressIndex.reset();
    m_browser.onBandStart(m_icons, x, y);
    return true;
  }
  bool onPointerDrag(std::optional<std::size_t> /*index*/, float x, float y, float, float) override {
    if (!m_live) {
      return false;
    }
    if (m_band) {
      m_browser.onBandMove(m_icons, x, y);
    } else if (m_pressIndex.has_value()) {
      m_browser.pressItem(std::nullopt);
      m_browser.onItemDrag(*m_pressIndex);
      m_pressIndex.reset();
    }
    return false;
  }
  PointerReleaseResult onPointerRelease(std::optional<std::size_t> index) override {
    PointerReleaseResult result;
    if (m_live && m_icons) {
      m_browser.pressItem(std::nullopt);
    }
    if (m_band) {
      m_band = false;
      m_browser.onBandEnd(m_icons);
      return result;
    }
    if (m_live && index.has_value() && m_pressIndex == index) {
      m_browser.onItemRelease(*index);
    }
    m_pressIndex.reset();
    return result;
  }
  void onPointerCancel() override {
    if (m_live && m_icons) {
      m_browser.pressItem(std::nullopt);
    }
    if (m_band) {
      m_band = false;
      m_browser.onBandEnd(m_icons);
    }
    m_pressIndex.reset();
  }
  void onActivate(std::size_t index) override {
    if (m_live) {
      m_browser.onItemActivate(index);
    }
  }
  void onMiddleActivate(std::size_t index) override {
    if (m_live) {
      m_browser.openInNewTab(index);
    }
  }
  void onSecondaryActivate(std::size_t index, float x, float y) override {
    if (m_live && m_menu) {
      m_menu(index, x, y);
    }
  }
  void onSecondaryEmpty(float x, float y) override {
    if (m_live) {
      m_browser.backgroundMenu(x, y);
    }
  }
  void setMenu(std::function<void(std::size_t, float, float)> menu) { m_menu = std::move(menu); }
  [[nodiscard]] std::string itemTooltip(std::size_t index) const override {
    return m_rows != nullptr && index < m_rows->size() ? (*m_rows)[index]->displayName() : std::string();
  }
  [[nodiscard]] std::unique_ptr<Node> createSectionHeader() override { return std::make_unique<FileGroupHeader>(m_scale); }
  void bindSectionHeader(Node& header, std::size_t section, float width, float height) override {
    if (m_renderer == nullptr || m_groups == nullptr || m_rows == nullptr || section >= m_groups->size()) {
      return;
    }
    const std::size_t start = (*m_groups)[section].first;
    const std::size_t end = section + 1 < m_groups->size() ? (*m_groups)[section + 1].first : m_rows->size();
    const float inset = m_icons ? 0.0F : FileListRow::textInset(m_scale);
    static_cast<FileGroupHeader&>(header).bind(*m_renderer, (*m_groups)[section].second, end - start, width, height, inset);
  }

private:
  [[nodiscard]] FileCellState stateFor(std::size_t index, bool hovered) const {
    FileCellState state = m_state && m_live ? m_state(*(*m_rows)[index], index) : FileCellState{};
    state.hovered = hovered && !state.selected && !state.disabled;
    if (!m_icons) {
      state.columnsFrom = m_browser.listColumnsFrom();
    }
    return state;
  }

  FileBrowser& m_browser;
  bool m_icons;
  bool m_live = false;
  float m_scale = 1.0F;
  Renderer* m_renderer = nullptr;
  const Rows* m_rows = nullptr;
  std::shared_ptr<const Rows> m_before;
  const std::vector<std::pair<std::size_t, std::string>>* m_groups = nullptr;
  std::function<FileCellState(const FileInfo&, std::size_t)> m_state;
  std::function<void(std::size_t, float, float)> m_menu;
  std::optional<std::size_t> m_pressIndex; // a press on an item that may become a drag
  bool m_band = false;
};

struct FileBrowser::Page {
  std::vector<std::shared_ptr<const FileInfo>> rows;
  std::vector<std::pair<std::size_t, std::string>> groups; // Group By: first row and title of each group
  std::unique_ptr<FileItemAdapter> iconsAdapter;
  std::unique_ptr<FileItemAdapter> listAdapter;
  ScrollViewState iconsScroll;
  ScrollViewState listScroll;
  std::string status; // empty-state key: "" = rows, "empty", "denied", "missing", "error"

  // Nodes of the latest build.
  Node* root = nullptr;
  VirtualGridView* icons = nullptr;
  Flex* listBox = nullptr;
  VirtualGridView* list = nullptr;
  Node* skeleton = nullptr;
  InputArea* empty = nullptr; // the view with nothing to show: the background menu opens on all of it
  Node* emptyState = nullptr;
  std::string emptyKey; // what emptyState says
  Node* custom = nullptr;  // Listing::page while that listing shows
  std::string customId;    // its listing id
  Node* banner = nullptr;  // Listing::banner
  std::string bannerId;
  std::array<Button*, 4> sortButtons{};
  Button* whereHeader = nullptr; // search results (mockup §5): Where after Name
  std::array<Button*, 3> extraHeaders{}; // Dimensions, Duration, Artist (View Options columns)
  Node* listRule = nullptr;
  Flex* listHeader = nullptr;
  std::array<InputArea*, ListColumnLayout::kCount> columnGrips{}; // by column, over its leading edge
  Box* columnLine = nullptr;                                      // where a dragged column would land
  std::array<std::uint8_t, ListColumnLayout::kCount> headerOrder = ListColumnLayout{}.order;

  [[nodiscard]] Button* columnHeader(std::uint8_t column) const {
    return column < 3 ? sortButtons[column + 1] : extraHeaders[column - 3];
  }

  [[nodiscard]] ListLine headerLine() const {
    return {.name = sortButtons[0], .columns = {whereHeader, sortButtons[1], sortButtons[2], sortButtons[3],
                                                extraHeaders[0], extraHeaders[1], extraHeaders[2]}};
  }

  // The page is opaque, so the incoming page hides the outgoing one; node opacity multiplies into each draw, so a
  // page without its own fill would show the other page's cells through its own.
  Box* background = nullptr;
  float opacity = 1.0F;
  AnimationManager::Id fadeAnim = 0;
  AnimationManager::Id emptyAnim = 0;
};

struct FileBrowser::Ui {
  std::array<Page, 2> pages;
  std::size_t current = 0;
  float scale = 1.0F;
  float stageWidth = 0.0F;
  float viewMix = 1.0F; // icons opacity during a view switch fades; list = 1 - mix for the other
  AnimationManager::Id viewAnim = 0;

  InputArea* focus = nullptr;
  FillNode* stage = nullptr;
  Flex* pathRow = nullptr;
  Flex* pathBar = nullptr;  // the rule and the bar: hidden in the immersive Gallery (mockup section 15)
  Node* pathRule = nullptr;
  bool showEmptyDropHint = true;
  bool pathBarWanted = false;
  bool pathBarAbove = false;
  bool pathInHeader = false;
  std::optional<std::pair<std::string, float>> pathShown; // what the path row was built for, and at which scale
  std::function<std::size_t()> pathFolded;                // header path: how many leading parts are behind "…"
  std::function<float(Renderer&)> accessoryPreferred;
  Flex* crumbRow = nullptr; // split pane only
  bool crumbs = false;      // the layout has the crumb row; it is still drawn while it leaves
  // The pane moves to the width of its layout (beginSlide, showSlide).
  bool slidePending = false; // the layout that the motion ends with is still to come
  bool sliding = false;
  float slideFrom = 0.0F;  // the width on screen when the motion started; 0 = not known
  float slideShown = 0.0F; // the width on screen now; 0 = the layout's
  std::shared_ptr<const ListLinePlaces> columnsFrom; // where the list's columns were then
  Label* status = nullptr;
  Flex* selChip = nullptr; // "N selected" and its clear button, in place of the crumbs while items are selected
  Label* selCount = nullptr;
  Flex* selGrow = nullptr;
  Flex* actions = nullptr;
  Segmented* views = nullptr;
  std::array<Box*, 4> galleryMarks{}; // the screen outline, then the three filmstrip dashes
  Flex* search = nullptr;
  Flex* tools = nullptr;        // view switch, host circles and sort: hidden in search mode
  Button* searchBack = nullptr; // search mode's back chevron (mockup §5 search frame)
  bool searchMode = false;
  Slider* zoom = nullptr;
  Button* sortButton = nullptr;
  SelectionList* sidebarList = nullptr;
  float sidebarWidth = 0.0F;
  std::vector<std::string> sidebarKeys; // the captions and places of sidebarList in order; the same = no new rows
  std::vector<Node*> sidebarCaptions;
  Node* sidebarCurrent = nullptr;       // the selected row
  const Node* sidebarPick = nullptr;    // the row clicked last
  bool searchFocused = false;
  std::vector<std::pair<Node*, Place>> sidebarRows;           // drop targets
  std::vector<std::pair<Node*, fs::path>> segments;           // path-bar drop targets
  std::vector<std::pair<Node*, fs::path>> chevrons;           // after a part in the header; for the geometry log
  Node* renameBox = nullptr;
  Node* columnsNode = nullptr;
  TabStrip* tabStrip = nullptr;
  std::vector<Node*> tabs; // the strip's tabs in order
  Node* tabLine = nullptr; // where a dragged tab would land
  Flex* chips = nullptr; // search scope + kind chips (FILES-UI-SPEC §15)
  std::vector<std::pair<Node*, std::string>> chipNodes;
  FileGallery* gallery = nullptr;
  Input* renameField = nullptr;
  Input* searchField = nullptr;
  Button* searchClear = nullptr; // the field's × while it has text (mockup §5)
  Label* renameError = nullptr;

  Page& cur() { return pages[current]; }
  Page& other() { return pages[1 - current]; }
};

FileBrowser::FileBrowser(DirectoryWatcher& watcher, AnimationManager& animations, Host host, Options options)
    : m_watcher(watcher), m_animations(animations), m_host(std::move(host)), m_options(std::move(options)),
      m_ui(std::make_unique<Ui>()) {
  m_goneFolders = g_goneUserFolders;
  m_ui->scale = m_options.scale;
  for (Page& page : m_ui->pages) {
    page.iconsAdapter = std::make_unique<FileItemAdapter>(*this, true);
    page.listAdapter = std::make_unique<FileItemAdapter>(*this, false);
    for (FileItemAdapter* a : {page.iconsAdapter.get(), page.listAdapter.get()}) {
      a->setRows(&page.rows);
      a->setGroups(&page.groups);
      a->setScale(m_ui->scale);
      a->setStateFn([this](const FileInfo& info, std::size_t index) {
        FileCellState state;
        state.selected = m_selected.contains(info.name);
        state.cursor = m_keyboardCursor && m_cursor == info.name;
        state.disabled = !rowEnabled(info);
        state.ghost = info.hidden;
        state.dropTarget = m_dropItem == info.name;
        state.path = pathOf(info);
        state.thumbnails = m_options.thumbnails;
        state.inactive = !m_active;
        state.iconSize = m_iconSize;
        if (const auto mark = m_rowMarks.find(info.name); mark != m_rowMarks.end()) {
          state.mark = mark->second;
        }
        if (searchingHost()) {
          state.where = whereLabel(pathOf(info).parent_path());
          if (info.textMatch) {
            state.where = i18n::tr("file-browser.text-inside", "where", state.where); // the name alone does not say why it is here
          }
        }
        state.match = m_filter;
        state.hideExtension = !m_extensions;
        if (m_options.view == View::List) {
          state.columnLayout = m_listLayout;
          if (info.isDir && m_host.folderSize && !m_listing.has_value() && !searchingHost()) {
            state.folderSize = m_host.folderSize(state.path, info.mtimeNs);
          }
        }
        if (m_listColumns != 0 && m_options.view == View::List && !info.isDir) {
          state.extraColumns = m_listColumns;
          const std::string& type = info.contentType;
          if (type.starts_with("image/") || type.starts_with("video/") || type.starts_with("audio/")) {
            const std::string path = state.path.string();
            if (const MediaText* media = m_media.find(path)) {
              state.dimensions = media->dimensions;
              state.duration = media->duration;
              state.artist = media->artist;
            } else {
              wantMedia(path);
            }
          }
        } else if (m_listColumns != 0 && m_options.view == View::List) {
          state.extraColumns = m_listColumns;
        } else if (m_options.view == View::Icons && info.contentType.starts_with("video/")) {
          // The video's duration chip (DESIGN "Files v2 icons and previews").
          const std::string path = state.path.string();
          if (const MediaText* media = m_media.find(path)) {
            state.duration = media->duration;
          } else {
            wantMedia(path);
          }
        }
        if (expandable()) {
          state.depth = static_cast<int>(std::ranges::count(info.name, '/'));
          state.disclosure = !info.isDir                    ? FileCellState::Disclosure::Leaf
                             : m_expanded.contains(info.name) ? FileCellState::Disclosure::Expanded
                                                              : FileCellState::Disclosure::Collapsed;
        }
        state.pressed = !m_pressName.empty() && info.name == m_pressName && !state.selected && !state.dropTarget;
        (void)index;
        return state;
      });
      a->setMenu([this](std::size_t index, float x, float y) {
        if (m_host.menu) {
          m_host.menu(index, x, y);
        }
      });
    }
  }
  m_ui->cur().iconsAdapter->setLive(true);
  m_ui->cur().listAdapter->setLive(true);
  m_peekListener = FileIcon::addPeekListener([this] { redrawPages(); });
  if (m_options.thumbnails != nullptr) {
    // A finished decode only wakes us: the next layout uploads it with the render context current.
    auto sub = std::make_shared<ThumbnailService::Subscription>(m_options.thumbnails->subscribePendingUpload([this] {
      if (m_ui->stage != nullptr) {
        m_ui->stage->markLayoutDirty(); // invalidate() asks for a layout only when a node is dirty
      }
      if (m_host.invalidate) {
        m_host.invalidate();
      }
    }));
    m_thumbWake = sub;
  }
  m_columns = std::make_unique<FileColumns>(
      m_watcher, m_animations,
      FileColumns::Host{
          .rows = [this]() -> const std::vector<std::shared_ptr<const FileInfo>>& { return m_rows; },
          .state =
              [this](const FileInfo& info, std::size_t) {
                FileCellState state;
                state.selected = m_selected.contains(info.name);
                state.cursor = m_keyboardCursor && m_cursor == info.name;
                state.disabled = !rowEnabled(info);
                state.ghost = info.hidden;
                state.dropTarget = m_dropItem == info.name;
                state.path = pathOf(info);
                state.thumbnails = m_options.thumbnails;
                state.inactive = state.inactive || !m_active;
                state.hideExtension = !m_extensions;
                return state;
              },
          .press = [this](std::size_t index) { onItemPress(index); },
          .activate = [this](std::size_t index) { onItemActivate(index); },
          .goSelect =
              [this](const fs::path& dir, const std::string& name) {
                if (dir == m_location && !m_listing.has_value()) {
                  selectNames({name});
                } else {
                  goSelecting(dir, {name});
                }
              },
          .invalidate =
              [this] {
                if (m_host.invalidate) {
                  m_host.invalidate();
                }
              },
          .thumbnails = m_options.thumbnails,
      });
}

FileBrowser::~FileBrowser() {
  m_thumbWake.reset();
  FileIcon::removePeekListener(m_peekListener);
  *m_alive = false;
}

void FileBrowser::setScale(float scale) {
  m_options.scale = scale;
  m_ui->scale = scale;
  for (Page& page : m_ui->pages) {
    page.iconsAdapter->setScale(scale);
    page.listAdapter->setScale(scale);
  }
}

InputArea* FileBrowser::focusArea() const noexcept { return m_ui->focus; }

// ---- builds -------------------------------------------------------------------------------------------------------

namespace {
  // The header accessory: the tools (view switch, circles, sort) fold away when they and the search at its minimum do
  // not fit, so a narrow window never draws them over the More button; they stay in the More menu and on the keys.
  // The header tools fold one at a time as the window narrows (rulebook 9.12, Finder toolbar): first the host circles
  // after the first one (they are in the More menu too), then sort, then the search capsule becomes a magnifier circle,
  // then the first host circle (the job pill when a job runs), and the view switch last.
  class HeaderAccessory final : public Flex {
  public:
    std::function<bool()> searchMode;
    Flex** tools = nullptr;
    Flex** search = nullptr;
    Input** searchField = nullptr;
    InputArea* searchHit = nullptr; // over the collapsed capsule: a click opens the search
    float searchMin = 0.0F;
    float searchMax = 0.0F;
    float searchPadding = 0.0F;
    float iconWidth = 0.0F;
    std::size_t hostBegin = 1; // tools children [hostBegin, hostEnd) are the host's; the last child is sort
    std::size_t hostEnd = 1;
    bool keepFirstAction = false;

    // Every tool and the search at its full width: what the header gives the accessory when there is room.
    [[nodiscard]] float preferred(Renderer& renderer) {
      float sum = gap() + searchMax;
      if (tools == nullptr || *tools == nullptr) {
        return sum;
      }
      int n = 0;
      for (const auto& kid : (*tools)->children()) {
        sum += kid->measure(renderer, {}).width;
        ++n;
      }
      return sum + (*tools)->gap() * static_cast<float>(std::max(0, n - 1));
    }

    void setCollapsed(bool collapsed) {
      if (search == nullptr || *search == nullptr) {
        return;
      }
      Flex* capsule = *search;
      // The only place that sets these. An open search takes the width the header leaves it, never one of its own.
      const bool open = searchMode && searchMode();
      capsule->setMinWidth(collapsed ? iconWidth : open ? 0.0F : searchMin);
      capsule->setMaxWidth(collapsed ? iconWidth : open ? 0.0F : searchMax);
      if (collapsed == m_collapsed) {
        return;
      }
      m_collapsed = collapsed;
      capsule->setPadding(0.0F, collapsed ? 0.0F : searchPadding);
      capsule->setJustify(collapsed ? FlexJustify::Center : FlexJustify::Start);
      if (searchField != nullptr && *searchField != nullptr) {
        (*searchField)->setVisible(!collapsed);
        (*searchField)->setParticipatesInLayout(!collapsed);
      }
      if (searchHit != nullptr) {
        searchHit->setVisible(collapsed);
      }
      capsule->markLayoutDirty();
    }

  protected:
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      if (tools != nullptr && *tools != nullptr && searchMode) {
        fold(renderer, rect.width);
      }
      Flex::doArrange(renderer, rect);
      if (searchHit != nullptr && search != nullptr && *search != nullptr) {
        searchHit->setSize((*search)->width(), (*search)->height());
      }
    }

  private:
    void fold(Renderer& renderer, float width) {
      Flex* t = *tools;
      const auto& kids = t->children();
      const auto show = [](Node* node, bool visible) {
        node->setVisible(visible);
        node->setParticipatesInLayout(visible);
      };
      if (searchMode()) {
        setCollapsed(false);
        for (std::size_t i = 0; i < kids.size(); ++i) {
          show(kids[i].get(), i == 0); // only the view switch stays beside the open search
        }
        // And the switch only while it leaves the field its least width: iconWidth is the back button.
        const float field = width - iconWidth - gap();
        show(t, !kids.empty() && field - gap() - kids.front()->measure(renderer, {}).width >= searchMin);
        if (search != nullptr && *search != nullptr) {
          show(*search, true);
        }
        return;
      }
      show(t, true);
      // A picker action can shed its label before it yields the entire button.
      // Use the button's full measured width on every pass so resizing back restores
      // the translated label. The button keeps its accessible name and tooltip.
      Button* action = keepFirstAction && hostEnd > hostBegin ? dynamic_cast<Button*>(kids[hostBegin].get()) : nullptr;
      Label* caption = action && action->glyph() ? action->label() : nullptr;
      if (caption) {
        show(caption, true);
      }
      std::vector<float> widths(kids.size(), 0.0F);
      std::vector<bool> shown(kids.size(), true);
      for (std::size_t i = 0; i < kids.size(); ++i) {
        show(kids[i].get(), true);
        widths[i] = kids[i]->measure(renderer, {}).width;
      }
      bool collapsed = false;
      const auto total = [&] {
        float sum = 0.0F;
        int n = 0;
        for (std::size_t i = 0; i < kids.size(); ++i) {
          if (shown[i]) {
            sum += widths[i];
            ++n;
          }
        }
        sum += t->gap() * static_cast<float>(std::max(0, n - 1));
        return sum + (n > 0 ? gap() : 0.0F) + (collapsed ? iconWidth : searchMin);
      };
      constexpr std::size_t kSearch = static_cast<std::size_t>(-1);
      std::vector<std::size_t> order;
      for (std::size_t i = hostEnd; i-- > hostBegin + 1;) {
        order.push_back(i);
      }
      if (kids.size() > hostEnd) {
        order.push_back(kids.size() - 1); // sort
      }
      order.push_back(kSearch);
      if (hostEnd > hostBegin && !keepFirstAction) {
        order.push_back(hostBegin);
      }
      order.push_back(0); // the view switch
      if (hostEnd > hostBegin && keepFirstAction) {
        order.push_back(hostBegin);
      }
      for (const std::size_t step : order) {
        if (total() <= width) {
          break;
        }
        if (step == kSearch) {
          collapsed = true;
        } else if (step == hostBegin && caption) {
          show(caption, false);
          widths[step] = action->measure(renderer, {}).width;
          // Below two buttons, the search can still be opened with Ctrl+F.
          shown[step] = widths[step] <= width;
        } else if (step < kids.size()) {
          shown[step] = false;
        }
      }
      for (std::size_t i = 0; i < kids.size(); ++i) {
        show(kids[i].get(), shown[i]);
      }
      show(t, std::ranges::any_of(shown, [](bool b) { return b; }));
      setCollapsed(collapsed);
      if (search != nullptr && *search != nullptr) {
        show(*search, total() <= width); // too narrow even for the circle: Ctrl+F still opens the search
      }
    }

    bool m_collapsed = false;
  };

  // The header path: [… chevron] part chevron part … current. Layout hides the leading parts that do not fit.
  class HeaderPath final : public Flex {
  public:
    std::vector<Button*> parts;
    std::vector<Node*> chevrons; // chevrons[i] stands after parts[i]
    Node* more = nullptr;
    std::size_t first = 0;

    void forget() {
      parts.clear();
      chevrons.clear();
      more = nullptr;
      first = 0;
    }

  protected:
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
      showFrom(0);
      return Flex::doMeasure(renderer, constraints);
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      if (!parts.empty() && more != nullptr) {
        showFrom(0);
        parts.back()->setMaxWidth(0.0F);
        std::vector<float> widths;
        widths.reserve(parts.size());
        for (Button* part : parts) {
          widths.push_back(static_cast<Node*>(part)->measure(renderer, {}).width);
        }
        more->setVisible(true);
        more->setParticipatesInLayout(true);
        const float moreWidth = more->measure(renderer, {}).width;
        const float chevron = chevrons.empty() ? 0.0F : chevrons.front()->measure(renderer, {}).width;
        const float available = rect.width - paddingLeft() - paddingRight();
        first = path_fold::firstShown(widths, chevron, moreWidth, available);
        showFrom(first);
        const float before = first > 0 ? moreWidth + chevron : 0.0F;
        if (first + 1 == parts.size() && before + widths.back() > available) {
          parts.back()->setMaxWidth(std::max(1.0F, available - before)); // the folder's name ellipsizes
        }
      }
      Flex::doArrange(renderer, rect);
    }

  private:
    void showFrom(std::size_t from) {
      const auto show = [](Node* node, bool visible) {
        if (node != nullptr) {
          node->setVisible(visible);
          node->setParticipatesInLayout(visible);
        }
      };
      show(more, from > 0);
      for (std::size_t i = 0; i < parts.size(); ++i) {
        show(parts[i], i >= from);
      }
      for (std::size_t i = 0; i < chevrons.size(); ++i) {
        show(chevrons[i], i + 1 >= from); // the one after the last hidden part follows "…"
      }
    }
  };
} // namespace

std::unique_ptr<Node> FileBrowser::buildHeaderAccessory() { return buildHeaderAccessory(false); }

std::unique_ptr<Node> FileBrowser::buildHeaderAccessory(bool keepFirstAction) {
  const float s = m_ui->scale;
  // Right-aligned in the header; its minimum keeps the search at search_width_min (the header ellipsizes the title
  // only past that). The tools fold away first (HeaderAccessory).
  const float gap = Tokens::spaceP8 * s;
  auto row = std::make_unique<HeaderAccessory>();
  row->setDirection(FlexDirection::Horizontal);
  row->setAlign(FlexAlign::Center);
  row->setJustify(FlexJustify::End);
  row->setGap(gap);
  // The header ellipsizes the title before the view switch and the search circle fold.
  row->setMinWidth(4.0F * Tokens::componentFilesViewItemWidth * s + 5.0F * Tokens::componentFilesViewPadding * s + gap +
                   Tokens::sizeControlM * s);
  row->searchMin = Tokens::componentFilesSearchWidthMin * s;
  row->searchMax = Tokens::componentFilesSearchWidth * s;
  row->searchPadding = Tokens::spaceP12 * s;
  row->iconWidth = Tokens::sizeControlM * s;
  row->tools = &m_ui->tools;
  row->search = &m_ui->search;
  row->searchMode = [this] { return m_ui->searchMode; };
  m_ui->accessoryPreferred = [accessory = row.get()](Renderer& renderer) { return accessory->preferred(renderer); };
  auto tools = ui::row({.out = &m_ui->tools, .align = FlexAlign::Center, .gap = gap});
  // Mockup .seg: 32 high r16 fill_1, padding 2, gap 2; items 36 x 28 r14; the current one = lens + 0.5 stroke.
  const float itemH = Tokens::componentFilesViewItemHeight * s;
  const float itemW = Tokens::componentFilesViewItemWidth * s;
  auto views = ui::segmented({
      .out = &m_ui->views,
      .options = std::vector<ui::SegmentedOption>{{.glyph = "layout-grid", .tooltip = i18n::tr("file-browser.view.icons")},
                                                  {.glyph = "list", .tooltip = i18n::tr("file-browser.view.list")},
                                                  {.glyph = "columns-3", .tooltip = i18n::tr("file-browser.view.columns")},
                                                  {.tooltip = i18n::tr("file-browser.view.gallery")}},
      .selectedIndex = static_cast<std::size_t>(m_options.view),
      .text = Segmented::Text::Symbol,
      .scale = s,
      .height = Tokens::sizeControlM * s,
      .onChange = [this](std::size_t i) { setView(static_cast<View>(i)); },
      .configure = [s](Segmented& control) {
        control.setGap(Tokens::componentFilesViewPadding * s);
        control.setSegmentWidth(Tokens::componentFilesViewItemWidth);
      },
  });
  // Mockup #gal: a screen with a filmstrip under it (no tabler glyph draws it), centred in its segment.
  const float screenW = Tokens::sizeSymbolInline * s * 1.25F;
  const float screenH = Tokens::spaceP8 * s;
  const float dashW = Tokens::spaceP2 * s * 1.25F;
  const float dashH = Tokens::spaceP2 * s * 0.75F;
  const float dashGap = Tokens::spaceP2 * s * 1.5F;
  const float x0 = std::round((itemW - screenW) / 2.0F);
  const float y0 = std::round((itemH - screenH - Tokens::spaceP2 * s - dashH) / 2.0F);
  const auto place = [&](std::size_t d, float x, float y, float w, float h, float r) {
    auto box = ui::box({.out = &m_ui->galleryMarks[d], .radius = r});
    box->setPosition(x, y);
    box->setSize(w, h);
    views->addMark(static_cast<std::size_t>(View::Gallery), std::move(box));
  };
  place(0, x0, y0, screenW, screenH, Tokens::spaceP2 * s);
  const float stripW = dashW * 3.0F + dashGap * 2.0F;
  for (std::size_t d = 1; d < m_ui->galleryMarks.size(); ++d) {
    place(d, std::round((itemW - stripW) / 2.0F) + static_cast<float>(d - 1) * (dashW + dashGap),
          y0 + screenH + Tokens::spaceP2 * s, dashW, dashH, 0.0F);
  }
  tools->addChild(std::move(views));
  refreshViewSwitch();
  row->keepFirstAction = keepFirstAction;
  row->hostBegin = tools->children().size();
  if (m_host.headerButtons) {
    m_host.headerButtons(*tools, s);
  }
  row->hostEnd = tools->children().size();
  const Button::ButtonStateColors circle{.bg = clearColorSpec(), .border = clearColorSpec(),
                                         .label = colorSpecFromRole(ColorRole::Label1)};
  Button::ButtonStateColors circleHover = circle;
  circleHover.bg = colorSpecFromRole(ColorRole::Fill1);
  Button::ButtonStateColors circlePressed = circle;
  circlePressed.bg = colorSpecFromRole(ColorRole::Fill2);
  tools->addChild(ui::button({
      .out = &m_ui->sortButton,
      .glyph = std::string("sort-descending"),
      .glyphSize = Tokens::sizeSymbol * s,
      .variant = ButtonVariant::Ghost,
      .customPalette = Button::ButtonPalette{.normal = circle, .hover = circleHover, .pressed = circlePressed,
                                             .disabled = circle},
      .tooltip = i18n::tr("file-browser.sort"),
      .radius = Tokens::sizeControlM * s / 2.0F,
      .width = Tokens::sizeControlM * s,
      .height = Tokens::sizeControlM * s,
      .onClick =
          [this] {
            // The host's View Options popover (FILES-UI-SPEC §16); without one, cycle Name, Date, Size, Kind.
            if (m_host.viewOptions) {
              m_host.viewOptions(m_ui->sortButton);
              return;
            }
            static constexpr std::array kOrder{FileSortKey::Name, FileSortKey::Modified, FileSortKey::Size, FileSortKey::Kind};
            const auto* it = std::ranges::find(kOrder, m_sort.key);
            setSort(it + 1 < kOrder.end() ? *(it + 1) : kOrder.front());
          },
  }));
  // Search mode (mockup §5 search frame): a back chevron and the full-width capsule replace the tools.
  row->addChild(ui::button({
      .out = &m_ui->searchBack,
      .glyph = std::string("chevron-left"),
      .glyphSize = Tokens::sizeSymbol * s,
      .variant = ButtonVariant::Ghost,
      .customPalette = Button::ButtonPalette{.normal = circle, .hover = circleHover, .pressed = circlePressed,
                                             .disabled = circle},
      .tooltip = i18n::tr("file-browser.back"),
      .radius = Tokens::sizeControlM * s / 2.0F,
      .width = Tokens::sizeControlM * s,
      .height = Tokens::sizeControlM * s,
      .onClick = [this] { closeSearch(); },
  }));
  row->addChild(std::move(tools));
  // The folder filter (mockup .srch, Dolphin filter): 240 x 32 r16 fill_2, padding 0 12, gap 8; the free width in
  // search mode.
  const float searchH = Tokens::sizeControlM * s;
  auto search = ui::row({.out = &m_ui->search, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                         .paddingH = row->searchPadding, .fill = colorSpecFromRole(ColorRole::Fill2),
                         .radius = searchH / 2.0F, .height = searchH, .flexGrow = 1.0F});
  search->addChild(ui::glyph({.glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label1)}));
  search->addChild(ui::input({
      .out = &m_ui->searchField,
      .value = m_filter,
      .placeholder = i18n::tr("file-browser.search.placeholder", "name", title()),
      .fontSize = Style::fontSizeBody * s,
      .controlHeight = searchH,
      .horizontalPadding = 0.0F,
      .frameVisible = false,
      .flexGrow = 1.0F,
      .onChange = [this](const std::string& text) { setFilter(text); },
      .onSubmit = [this](const std::string&) { focusList(); },
      .onKeyEvent =
          [this](std::uint32_t sym, std::uint32_t) {
            if (sym == XKB_KEY_Escape) {
              if (m_filter.empty()) {
                focusList();
              } else {
                m_ui->searchField->setValue({});
                setFilter({});
              }
              return true;
            }
            if (sym == XKB_KEY_Down) {
              focusList();
              return true;
            }
            return false;
          },
  }));
  // Mockup .search: the × takes the capsule's label_2.
  Button::ButtonStateColors clearInk = circle;
  clearInk.label = colorSpecFromRole(ColorRole::Label2);
  Button::ButtonStateColors clearHover = clearInk;
  clearHover.label = colorSpecFromRole(ColorRole::Label1);
  search->addChild(ui::button({
      .out = &m_ui->searchClear,
      .glyph = std::string("x"),
      .glyphSize = Tokens::sizeSymbolInline * s,
      .variant = ButtonVariant::Ghost,
      .customPalette = Button::ButtonPalette{.normal = clearInk, .hover = clearHover, .pressed = clearHover,
                                             .disabled = clearInk},
      .tooltip = i18n::tr("file-browser.search.clear"),
      .radius = Tokens::spaceP20 * s / 2.0F,
      .width = Tokens::spaceP20 * s,
      .height = Tokens::spaceP20 * s,
      .onClick =
          [this] {
            if (m_filter.empty()) {
              closeSearch();
              return;
            }
            m_ui->searchField->setValue({});
            setFilter({});
            focusSearch();
          },
  }));
  auto hit = ui::inputArea({.cursorShape = CursorShape::Default, .participatesInLayout = false});
  hit->setVisible(false);
  hit->setOnClick([this, accessory = row.get()](const InputArea::PointerData&) {
    accessory->setCollapsed(false);
    focusSearch();
  });
  row->searchHit = hit.get();
  row->searchField = &m_ui->searchField;
  search->addChild(std::move(hit));
  // Letters belong to the field, not to the window's type-ahead.
  m_ui->searchField->inputArea()->setCapturesAllKeys(true);
  m_ui->searchField->setTextColorOverride(std::nullopt, colorForRole(ColorRole::Label2));
  // The window's scene outlives the browser: at close, the field loses focus after the browser is gone.
  m_ui->searchField->setOnFocusGain([this, alive = m_alive] {
    if (*alive) {
      setSearchFocused(true);
    }
  });
  m_ui->searchField->setOnFocusLoss([this, alive = m_alive] {
    if (!*alive) {
      return;
    }
    if (InputDispatcher::inSceneTeardown()) {
      // A window rebuild, not a blur: the search keeps the keys once the new scene is up.
      DeferredCall::callLater([this, alive] {
        if (*alive && m_ui->searchFocused && m_ui->searchField != nullptr && m_host.focus &&
            !(m_host.modal && m_host.modal())) {
          m_host.focus(m_ui->searchField->inputArea());
        }
      });
      return;
    }
    setSearchFocused(false);
  });
  row->addChild(std::move(search));
  syncSearchMode();
  return row;
}

void FileBrowser::syncSearchMode() {
  const bool on = m_ui->searchFocused || !m_filter.empty();
  const bool changed = on != m_ui->searchMode;
  m_ui->searchMode = on;
  const auto show = [](Node* node, bool visible) {
    if (node != nullptr) {
      node->setVisible(visible);
      node->setParticipatesInLayout(visible);
    }
  };
  show(m_ui->searchBack, on);
  show(m_ui->searchClear, on);
  if (m_ui->searchField != nullptr) {
    // Mockup .search b: the typed text 500, the placeholder 400.
    m_ui->searchField->setFontWeight(m_filter.empty() ? FontWeight::Normal : FontWeight::Medium);
  }
  if (Flex* search = m_ui->search; search != nullptr) {
    search->markLayoutDirty(); // HeaderAccessory gives it its width
  }
  if (!changed) {
    return;
  }
  kLog.debug("search mode {}", on ? "on" : "off");
  if (m_host.searchMode) {
    m_host.searchMode(on);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::closeSearch() {
  if (m_ui->searchField != nullptr) {
    m_ui->searchField->setValue({});
  }
  setFilter({});
  focusList();
}

void FileBrowser::refreshViewSwitch() {
  if (m_ui->views == nullptr) {
    return;
  }
  m_ui->views->setSelectedIndex(static_cast<std::size_t>(m_options.view));
  const ColorSpec ink = colorSpecFromRole(m_options.view == View::Gallery ? ColorRole::Label1 : ColorRole::Label2);
  for (std::size_t d = 0; d < m_ui->galleryMarks.size(); ++d) {
    Box* mark = m_ui->galleryMarks[d];
    if (d == 0) {
      mark->setFill(clearColorSpec());
      mark->setBorder(ink, Style::focusRingWidth * m_ui->scale * 0.75F);
    } else {
      mark->setFill(ink);
    }
  }
}

std::optional<FileBrowser::SearchState> FileBrowser::searchState() const {
  if (m_filter.empty() && m_searchKind == SearchKind::All) {
    return std::nullopt;
  }
  return SearchState{.text = m_filter, .scope = m_searchScope, .kind = m_searchKind};
}

void FileBrowser::setSearchFocused(bool focused) {
  m_ui->searchFocused = focused;
  showChips();
}

bool FileBrowser::searchingEverywhere() const {
  return m_host.search && !m_filter.empty() && (m_searchScope == SearchScope::Everywhere || m_listingId == "this-pc");
}

bool FileBrowser::searchingHost() const {
  return m_host.search && !m_filter.empty() && (searchingEverywhere() || (!m_listing.has_value() && m_searchScope == SearchScope::Folder));
}

void FileBrowser::setSearchScope(SearchScope scope) {
  if (scope == m_searchScope) {
    return;
  }
  m_searchScope = scope;
  m_searchRows.clear();
  m_searchText.clear();
  kLog.debug("search scope {}", scope == SearchScope::Everywhere ? "pc" : scope == SearchScope::Level ? "level" : "folder");
  refreshChips();
  querySearch();
  if (m_modelView != nullptr && !m_listing.has_value()) {
    m_modelView->setFilter(scope == SearchScope::Everywhere ? std::string() : m_filter);
  }
  refreshRows();
  refreshChrome();
  syncSearchView();
}

void FileBrowser::setSearchKind(SearchKind kind) {
  if (kind == m_searchKind) {
    return;
  }
  m_searchKind = kind;
  m_searchText.clear();
  static constexpr std::array kNames{"all", "pdf", "image", "doc", "sheet", "recent"};
  kLog.debug("search kind {}", kNames[static_cast<std::size_t>(kind)]);
  refreshChips();
  querySearch();
  refreshRows();
}

void FileBrowser::setSearchResults(const fs::path& folder, const std::string& text,
                                   std::vector<std::shared_ptr<const FileInfo>> rows) {
  if (!searchingHost() || text != m_filter || folder != (searchingEverywhere() ? fs::path() : m_location)) {
    return;
  }
  m_searchText = text;
  m_searchRows = std::move(rows);
  kLog.debug("search results {}", m_searchRows.size());
  if (const auto inside = std::ranges::count_if(m_searchRows, [](const auto& row) { return row->textMatch; }); inside > 0) {
    kLog.debug("search text matches {}", inside);
  }
  refreshRows();
  refreshChrome();
}

void FileBrowser::refreshSearch() { querySearch(); }

// Adds the host's rows to the folder's own matches, which show at once; Home shows the host's rows alone.
void FileBrowser::addSearchRows() {
  if (searchingEverywhere()) {
    m_rows.clear();
  }
  std::set<fs::path> shown;
  for (const auto& row : m_rows) {
    shown.insert(pathOf(*row));
  }
  const bool answered = m_searchText == m_filter;
  const std::string needle = TypeAhead::fold(m_filter);
  const bool listed = m_model != nullptr && m_model->status() == FileModel::Status::Ready;
  for (const auto& row : m_searchRows) {
    const fs::path path = pathOf(*row);
    // Until the new answer is there, the rows of the one before stay when their name fits the new text.
    if (!answered && TypeAhead::fold(path.filename().string()).find(needle) == std::string::npos) {
      continue;
    }
    // The open folder's own listing knows first that a file in it is gone or has a new name.
    if (listed && path.parent_path() == m_location && m_model->find(path.filename().string()) == nullptr) {
      continue;
    }
    if (shown.insert(path).second) {
      m_rows.push_back(row);
    }
  }
}

void FileBrowser::syncSearchView() {
  // Search results are a list with a Where column (mockup §5); the folder's own view comes back after.
  m_searchViewSwitch = true;
  if (searchingHost() && !m_viewBeforeSearch.has_value()) {
    m_viewBeforeSearch = m_options.view;
    setView(View::List);
  } else if (!searchingHost() && m_viewBeforeSearch.has_value()) {
    const View back = *m_viewBeforeSearch;
    m_viewBeforeSearch.reset();
    setView(back);
  }
  m_searchViewSwitch = false;
}

void FileBrowser::querySearch() {
  if (!searchingHost()) {
    return;
  }
  static constexpr std::array<std::string_view, 6> kWords{"", "pdf", "image", "doc", "sheet", ""};
  m_host.search(searchingEverywhere() ? fs::path() : m_location, m_filter, kWords[static_cast<std::size_t>(m_searchKind)]);
}

void FileBrowser::showChips() {
  syncSearchMode();
  Flex* chips = m_ui->chips;
  const bool show = m_ui->searchFocused || !m_filter.empty();
  if (chips == nullptr || chips->visible() == show) {
    return;
  }
  chips->setVisible(show);
  chips->setParticipatesInLayout(show);
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

// Rebuilds the chips for a new scope or kind; a focus change only shows or hides them (showChips), so a press on a
// chip that takes focus from the field keeps its button.
void FileBrowser::refreshChips() {
  Flex* chips = m_ui->chips;
  if (chips == nullptr) {
    return;
  }
  chips->setVisible(false);
  showChips();
  while (!chips->children().empty()) {
    (void)chips->removeChild(chips->children().back().get());
  }
  m_ui->chipNodes.clear();
  const float s = m_ui->scale;
  if (m_host.search) {
    const bool pcPage = m_listingId == "this-pc";
    std::vector<ui::SegmentedOption> places;
    std::vector<SearchScope> scopes;
    const auto offer = [&](std::string label, SearchScope what) {
      places.push_back({.label = std::move(label)});
      scopes.push_back(what);
    };
    if (m_listing.has_value() && !pcPage) { // a list such as Recents is no folder: its segment carries its name
      offer(m_listing->title, SearchScope::Folder);
    } else if (!pcPage) {
      offer(i18n::tr("file-browser.search.this-level"), SearchScope::Level);
      offer(i18n::tr("file-browser.search.this-folder"), SearchScope::Folder);
    }
    offer(i18n::tr("file-browser.place.home"), SearchScope::Everywhere); // what the index covers
    const auto picked = std::ranges::find(scopes, m_searchScope);
    auto scope = ui::segmented({
        .options = places,
        .selectedIndex = picked == scopes.end() ? 0 : static_cast<std::size_t>(picked - scopes.begin()),
        .scale = s,
        // The new scope rebuilds this control, so it waits until the control's own click has ended.
        .onChange =
            [this, scopes, alive = std::weak_ptr<bool>(m_alive)](std::size_t index) {
              DeferredCall::callLater([this, alive, scope = scopes[index]] {
                if (const auto live = alive.lock(); live != nullptr && *live) {
                  setSearchScope(scope);
                }
              });
            },
    });
    std::size_t place = 0;
    for (const auto& child : scope->children()) {
      if (auto* segment = dynamic_cast<Button*>(child.get()); segment != nullptr && place < places.size()) {
        m_ui->chipNodes.emplace_back(segment, places[place++].label);
      }
    }
    chips->addChild(std::move(scope));
  }
  auto kinds = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  const auto chip = [&](std::string text, bool on, std::function<void()> click) {
    // Mockup .findbar .chip: 24 high r12, padding 0 10, 500 12; off no fill, label_2; on the selection tint, label_1.
    const ColorSpec tint = selectionTint();
    const Button::ButtonStateColors colors{.bg = on ? tint : clearColorSpec(), .border = clearColorSpec(),
                                           .label = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2)};
    Button::ButtonStateColors hover = colors;
    hover.bg = on ? tint : colorSpecFromRole(ColorRole::Fill1);
    Button::ButtonStateColors pressed = colors;
    pressed.bg = on ? tint : colorSpecFromRole(ColorRole::Fill2);
    Button* button = nullptr;
    kinds->addChild(ui::button({
        .out = &button,
        .text = std::move(text),
        .fontSize = Style::fontSizeCaption * s,
        .controlHeight = Tokens::spaceP24 * s, // a capsule: the default control height would leave r12 on a taller chip
        .customPalette = Button::ButtonPalette{.normal = colors, .hover = hover, .pressed = pressed, .disabled = colors},
        .paddingH = Tokens::spaceP8 * s + 2.0F * s,
        .radius = Tokens::spaceP12 * s,
        .height = Tokens::spaceP24 * s,
        .onClick = std::move(click),
    }));
    if (Label* label = button->label(); label != nullptr) {
      label->setFontWeight(FontWeight::Medium);
    }
    m_ui->chipNodes.emplace_back(button, button->label() != nullptr ? button->label()->text() : std::string());
  };
  static constexpr std::array<std::pair<const char*, SearchKind>, 6> kKinds{
      {{"file-browser.kind.all", SearchKind::All}, {"file-browser.kind.pdfs", SearchKind::Pdf}, {"file-browser.kind.images", SearchKind::Image}, {"file-browser.kind.docs", SearchKind::Doc},
       {"file-browser.kind.sheets", SearchKind::Sheet}, {"file-browser.kind.last-30-days", SearchKind::Recent}}};
  for (const auto& [name, kind] : kKinds) {
    chip(i18n::tr(name), m_searchKind == kind, [this, kind] { setSearchKind(kind); });
  }
  chips->addChild(std::move(kinds));
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::setFilter(std::string text) {
  if (text == m_filter) {
    return;
  }
  if (m_host.pathTyped && (text.starts_with('/') || text.starts_with('~'))) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
      text.pop_back(); // a pasted path often ends in a newline
    }
    if (m_ui->searchField != nullptr) {
      m_ui->searchField->setValue({});
    }
    m_filter.clear();
    showChips();
    refreshRows();
    refreshChrome();
    m_host.pathTyped(text);
    return;
  }
  m_filter = std::move(text);
  if (m_filter.empty()) {
    m_searchRows.clear();
    m_searchText.clear();
  }
  showChips();
  querySearch();
  const auto start = std::chrono::steady_clock::now();
  if (m_modelView != nullptr && !m_listing.has_value()) {
    m_modelView->setFilter(searchingEverywhere() ? std::string() : m_filter);
  }
  if (m_modelView == nullptr || m_listing.has_value() || m_host.search || m_searchKind != SearchKind::All) {
    refreshRows();
    refreshChrome();
  }
  syncSearchView();
  kLog.debug("filter took {:.2f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

void FileBrowser::focusSearch() {
  if (m_ui->searchField != nullptr && m_host.focus) {
    m_host.focus(m_ui->searchField->inputArea());
    m_ui->searchField->selectAll();
  }
}

void FileBrowser::focusList() {
  if (m_host.focus) {
    m_host.focus(m_ui->focus);
  }
}

std::unique_ptr<Node> FileBrowser::buildSidebar(float width) {
  const float s = m_ui->scale;
  releaseSidebar();
  m_ui->sidebarWidth = width;
  auto side = ui::column({.align = FlexAlign::Stretch, .padding = Tokens::componentSidebarPadding * s, .width = width});
  m_ui->sidebarList = static_cast<SelectionList*>(side->addChild(std::make_unique<SelectionList>(s)));
  refreshSidebar();
  return side;
}

void FileBrowser::releaseSidebar() {
  m_ui->sidebarList = nullptr;
  m_ui->sidebarKeys.clear();
  m_ui->sidebarRows.clear();
  m_ui->sidebarCaptions.clear();
  m_ui->sidebarCurrent = nullptr;
  m_ui->sidebarPick = nullptr;
  m_placeCue = nullptr;
}

void FileBrowser::releaseChrome() {
  releaseSidebar();
  m_ui->views = nullptr;
  m_ui->galleryMarks = {};
  m_ui->sortButton = nullptr;
  m_ui->search = nullptr;
  m_ui->searchField = nullptr;
  m_ui->searchClear = nullptr;
  m_ui->tools = nullptr;
  m_ui->searchBack = nullptr;
  m_ui->accessoryPreferred = {};
  releaseHeaderPath();
}

void FileBrowser::releaseHeaderPath() {
  if (!m_ui->pathInHeader) {
    return;
  }
  m_ui->pathRow = nullptr;
  m_ui->segments.clear(); // drop targets
  m_ui->chevrons.clear();
  m_ui->pathFolded = {};
  m_ui->pathShown.reset();
}

FileBrowser::Place FileBrowser::placeFor(const fs::path& folder) {
  Place place{.label = folder.has_filename() ? folder.filename().string() : folder.string(), .glyph = "folder", .path = folder, .art = "folder"};
  if (folder == fs::path(g_get_home_dir())) {
    place.label = homeName();
    place.glyph = place.art = "home";
    return place;
  }
  for (const auto& [dir, label] : kUserFolders) {
    if (const char* path = g_get_user_special_dir(dir); path != nullptr && folder == fs::path(path)) {
      place.label = i18n::tr(label.first);
      place.art = label.second;
    }
  }
  return place;
}

// A user folder can be on a mount that does not answer: a worker says which are gone.
void FileBrowser::lookForUserFolders() {
  if (std::exchange(m_folderLook.busy, true)) {
    m_folderLook.again = true;
    return;
  }
  std::vector<fs::path> folders;
  for (const auto& [dir, label] : kUserFolders) {
    if (const char* path = g_get_user_special_dir(dir); path != nullptr) {
      folders.emplace_back(path);
    }
  }
  BlockingPool::instance().run<std::set<fs::path>>(
      folders, m_alive,
      [folders] {
        std::set<fs::path> gone;
        for (const fs::path& folder : folders) {
          std::error_code ec;
          if (!fs::is_directory(folder, ec)) {
            gone.insert(folder);
          }
        }
        return gone;
      },
      [this](const std::set<fs::path>& gone) {
        m_folderLook.busy = false;
        g_goneUserFolders = gone;
        if (gone != m_goneFolders) {
          m_goneFolders = gone;
          refreshSidebar(false);
        }
        if (std::exchange(m_folderLook.again, false)) {
          lookForUserFolders();
        }
      }
  );
}

void FileBrowser::refreshSidebar(bool look) {
  Flex* list = m_ui->sidebarList;
  if (list == nullptr) {
    return;
  }
  if (look) {
    lookForUserFolders();
  }
  struct Entry { // a place, or the caption of a group
    std::string caption;
    std::optional<Place> place;
  };
  std::vector<Entry> entries;
  const auto row = [&](Place place) { entries.push_back({.caption = {}, .place = std::move(place)}); };
  const auto caption = [&](std::string text) { entries.push_back({.caption = std::move(text), .place = std::nullopt}); };
  // Group rows the user did not hide; a group with none has no title either.
  const auto shown = [&](Place::Group group) {
    return [this, group](const Place& place) {
      return place.group == group && !m_behavior.hiddenPlaces.contains(group == Place::Group::Tags ? std::string("tags") : place.id);
    };
  };
  const auto rowsOf = [&](Place::Group group, std::optional<std::string> title) {
    if (!std::ranges::any_of(m_options.extraPlaces, shown(group))) {
      return;
    }
    if (title.has_value()) {
      caption(std::move(*title));
    }
    for (const Place& place : m_options.extraPlaces) {
      if (shown(group)(place)) {
        row(place);
      }
    }
  };
  rowsOf(Place::Group::OpenNow, i18n::tr("file-browser.place.open-now"));
  const std::size_t openNow = entries.size();
  caption(i18n::tr("file-browser.place.favourites"));
  rowsOf(Place::Group::Favourites, std::nullopt);
  const fs::path home = g_get_home_dir();
  if (!m_behavior.hiddenPlaces.contains("home")) {
    row({.label = homeName(), .glyph = "home", .path = home, .art = "home", .group = Place::Group::Favourites});
  }
  for (const auto& [dir, label] : kUserFolders) {
    const char* path = g_get_user_special_dir(dir);
    // An unset XDG user dir falls back to $HOME, which is already listed.
    if (!m_behavior.hiddenPlaces.contains(label.second) && path != nullptr && fs::path(path) != home && !m_goneFolders.contains(path)) {
      row({.label = i18n::tr(label.first), .glyph = "folder", .path = path, .art = label.second, .group = Place::Group::Favourites});
    }
  }
  if (entries.size() == openNow + 1) {
    entries.pop_back(); // every row under the title is hidden
  }
  rowsOf(Place::Group::Locations, i18n::tr("file-browser.place.locations"));
  rowsOf(Place::Group::Tags, i18n::tr("file-browser.place.tags"));
  rowsOf(Place::Group::Last, ""); // a gap: the last group has no title
  std::vector<std::string> keys;
  for (const Entry& entry : entries) {
    keys.push_back(entry.place.has_value() ? std::format("{}\n{}", entry.place->id, entry.place->path.string())
                                           : "caption " + entry.caption);
  }

  if (keys == m_ui->sidebarKeys) { // the same places: a row changes in place, so the selection slides to the new one
    std::size_t at = 0;
    for (Entry& entry : entries) {
      if (entry.place.has_value()) {
        auto& [node, place] = m_ui->sidebarRows[at++];
        const bool same = sameLook(place, *entry.place);
        place = std::move(*entry.place);
        if (!same) {
          fillSidebarRow(*node, place);
        }
      }
    }
    selectSidebarRow(true);
    return;
  }

  for (const auto& [node, place] : m_ui->sidebarRows) {
    (void)list->removeChild(node);
  }
  for (Node* node : std::exchange(m_ui->sidebarCaptions, {})) {
    (void)list->removeChild(node);
  }
  m_ui->sidebarRows.clear();
  m_ui->sidebarCurrent = nullptr;
  m_ui->sidebarPick = nullptr;
  m_placeCue = nullptr;
  for (Entry& entry : entries) {
    if (entry.place.has_value()) {
      Node* node = list->addChild(buildSidebarRow());
      m_ui->sidebarRows.emplace_back(node, std::move(*entry.place));
      fillSidebarRow(*node, m_ui->sidebarRows.back().second);
    } else {
      m_ui->sidebarCaptions.push_back(list->addChild(buildSidebarCaption(entry.caption, m_ui->sidebarRows.empty())));
    }
  }
  m_ui->sidebarKeys = std::move(keys);
  selectSidebarRow(false);
}

// A narrow window gives an icon rail (AppWindow::Config::narrowBelow): icons only, each at the height it has in the whole
// sidebar, so the captions keep their room.
bool FileBrowser::sidebarRail() const { return m_ui->sidebarWidth < 120.0F * m_ui->scale; }

// Mockup .ghd: 600 11/16 label_2, padding 16 8 4 (12 on top for the first); the last group has no caption.
std::unique_ptr<Node> FileBrowser::buildSidebarCaption(const std::string& text, bool first) const {
  const float s = m_ui->scale;
  auto head = ui::row({.align = FlexAlign::Center, .opacity = sidebarRail() ? 0.0F : 1.0F});
  const float top = (first ? Tokens::spaceP12 : Tokens::componentSidebarGroupTop) * s;
  if (text.empty()) {
    head->setPadding(top, 0.0F, 0.0F, 0.0F);
    return head;
  }
  head->setPadding(top, Tokens::spaceP8 * s, Tokens::componentSidebarGroupBottom * s, Tokens::spaceP8 * s);
  head->addChild(ui::label({
      .text = text,
      .fontSize = Tokens::typeCaption.size * s,
      .fontWeight = FontWeight::SemiBold,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
  }));
  return head;
}

const FileBrowser::Place* FileBrowser::sidebarPlace(const Node* row) const {
  const auto it = std::ranges::find(m_ui->sidebarRows, row, [](const auto& entry) { return static_cast<const Node*>(entry.first); });
  return it != m_ui->sidebarRows.end() ? &it->second : nullptr;
}

// Marks the insertion line on the reorderable row under the scene point, next to `dragged`, and returns that place and
// whether the line is after it; nullopt clears every line.
std::optional<std::pair<FileBrowser::Place, bool>>
FileBrowser::markReorder(const Place& dragged, std::optional<std::pair<float, float>> scene) {
  std::optional<std::pair<Place, bool>> hit;
  for (const auto& [node, other] : m_ui->sidebarRows) {
    if (!other.onReorder || other.group != dragged.group) {
      continue;
    }
    std::optional<bool> after;
    float lx = 0.0F;
    float ly = 0.0F;
    if (scene.has_value() && other.id != dragged.id && Node::mapFromScene(node, scene->first, scene->second, lx, ly)
        && ly >= 0.0F && ly < node->height()) {
      after = ly >= node->height() / 2.0F;
      hit = {other, *after};
    }
    static_cast<SidebarRow*>(node)->showDropLine(after);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
  return hit;
}

// Mockup .srow: 32 high, r 8. The list draws the hover and selection; the row's place is sidebarPlace(row).
std::unique_ptr<Node> FileBrowser::buildSidebarRow() {
  const float s = m_ui->scale;
  auto flex = std::make_unique<SidebarRow>();
  flex->setDirection(FlexDirection::Horizontal);
  flex->setAlign(FlexAlign::Center);
  flex->setGap(Tokens::spaceP8 * s);
  flex->setPadding(0.0F, Tokens::spaceP8 * s);
  if (sidebarRail()) {
    flex->setJustify(FlexJustify::Center);
  }
  flex->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
  flex->setMinHeight(kSidebarRow * s);
  flex->setMaxHeight(kSidebarRow * s);
  const Node* row = flex.get();
  auto area = ui::inputArea({.cursorShape = CursorShape::Default, .participatesInLayout = false});
  // A reorderable row: a press, a move past the slop, then the release drops it next to the row under the pointer.
  enum class Drag : std::uint8_t { Idle, Pressed, Moving, Dropped };
  struct Reorder {
    Drag phase = Drag::Idle;
    float x = 0.0F;
    float y = 0.0F;
  };
  auto drag = std::make_shared<Reorder>();
  area->setOnMotion([this, row, drag, s](const InputArea::PointerData& d) {
    if (drag->phase == Drag::Pressed
        && std::hypot(d.sceneX - drag->x, d.sceneY - drag->y) > Style::dragStartThreshold * s) {
      drag->phase = Drag::Moving;
    }
    if (const Place* place = sidebarPlace(row); place != nullptr && drag->phase == Drag::Moving) {
      (void)markReorder(*place, std::pair{d.sceneX, d.sceneY});
    }
  });
  area->setOnPress([this, row, drag](const InputArea::PointerData& d) {
    const Place* place = sidebarPlace(row);
    if (place == nullptr || !place->onReorder || sidebarRail()) {
      return;
    }
    if (d.pressed) {
      if (d.button == BTN_LEFT) {
        *drag = {.phase = Drag::Pressed, .x = d.sceneX, .y = d.sceneY};
      }
      return;
    }
    if (drag->phase != Drag::Moving) {
      drag->phase = Drag::Idle;
      return;
    }
    drag->phase = Drag::Dropped;
    const auto hit = markReorder(*place, std::pair{d.sceneX, d.sceneY});
    (void)markReorder(*place, std::nullopt);
    if (hit.has_value()) {
      // The host changes the places, which can destroy this row.
      DeferredCall::callLater([onReorder = place->onReorder, hit = *hit, alive = std::weak_ptr<bool>(m_alive)] {
        if (!alive.expired()) {
          onReorder(hit.first, hit.second);
        }
      });
    }
  });
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  area->setOnClick([this, row, drag](const InputArea::PointerData& d) {
    if (std::exchange(drag->phase, Drag::Idle) == Drag::Dropped) {
      return;
    }
    const Place* found = sidebarPlace(row);
    if (found == nullptr) {
      return;
    }
    if (d.button == BTN_RIGHT) {
      if (m_host.placeMenu) {
        m_host.placeMenu(Place(*found), d.sceneX, d.sceneY);
      }
      return;
    }
    m_ui->sidebarPick = row;
    // A place can change the sidebar, which can destroy this row: it opens after the click returns.
    DeferredCall::callLater([this, place = *found, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return;
      }
      if (place.onClick) {
        place.onClick();
      } else {
        jump(place.path);
      }
      if (m_host.placeOpened && !alive.expired()) {
        m_host.placeOpened();
      }
    });
  });
  area->accessibleState().role = AccessibleRole::ListItem;
  flex->area = static_cast<InputArea*>(flex->addChild(std::move(area)));
  return flex;
}

// What a row shows: place art 20, label 13/500, trailing meta label_3, usage, eject.
void FileBrowser::fillSidebarRow(Node& node, const Place& place) {
  auto& row = static_cast<SidebarRow&>(node);
  const float s = m_ui->scale;
  const bool rail = sidebarRail();
  for (std::size_t i = row.children().size(); i-- > 0;) {
    if (Node* child = row.children()[i].get(); child != row.area) {
      (void)row.removeChild(child);
    }
  }
  row.glyph = nullptr;
  row.dropLine = nullptr;
  row.area->setTooltip(!place.tooltip.empty() ? place.tooltip : rail ? place.label : std::string()); // the rail shows no labels
  row.area->accessibleState().name = place.label;
  if (place.dot.has_value()) {
    // Tags: a 12 px dot centred in the 20 px icon slot.
    auto slot = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = Tokens::spaceP20 * s,
                         .height = Tokens::spaceP20 * s});
    const float dot = Tokens::componentFilesTagDot * s;
    slot->addChild(ui::box({.fill = fixedColorSpec(*place.dot), .radius = dot / 2.0F, .width = dot, .height = dot}));
    row.addChild(std::move(slot));
  } else if (!place.art.empty()) {
    row.addChild(std::make_unique<PlaceIcon>(place.art, Tokens::spaceP20 * s));
  } else {
    row.addChild(ui::glyph({.out = &row.glyph, .glyph = place.glyph, .glyphSize = Tokens::sizeSymbol * s,
                            .color = colorSpecFromRole(&node == m_ui->sidebarCurrent ? ColorRole::Label1 : ColorRole::AccentText)}));
  }
  if (!rail) {
    row.addChild(ui::label({.text = place.label, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
                            .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                            .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
  }
  if (!place.caption.empty() && !rail) {
    row.addChild(ui::label({.text = place.caption, .fontSize = Style::fontSizeCaption * s,
                            .color = colorSpecFromRole(ColorRole::Label3)}));
  }
  if (place.usage.has_value() && !rail) {
    // Mockup .use: 40 x 4 r2 fill_2 track, accent level.
    const float useW = Tokens::componentFilesUsageWidth * s;
    const float useH = Tokens::componentFilesUsageHeight * s;
    auto track = ui::row({.align = FlexAlign::Stretch, .fill = colorSpecFromRole(ColorRole::Fill2), .radius = useH / 2.0F,
                          .clipChildren = true, .width = useW, .height = useH});
    track->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = useH / 2.0F,
                             .width = std::round(useW * std::clamp(*place.usage, 0.0F, 1.0F)), .height = useH}));
    row.addChild(std::move(track));
  }
  if (place.eject && place.onEject && !rail) {
    Button* eject = nullptr;
    row.addChild(ui::button({
        .out = &eject,
        .glyph = std::string("player-eject"),
        .glyphSize = Tokens::sizeSymbolInline * s,
        .variant = ButtonVariant::Ghost,
        .tooltip = i18n::tr("file-browser.eject"),
        .radius = Tokens::spaceP20 * s / 2.0F,
        .width = Tokens::spaceP20 * s,
        .height = Tokens::spaceP20 * s,
        .onClick =
            [this, at = &node] {
              if (const Place* found = sidebarPlace(at); found != nullptr && found->onEject) {
                DeferredCall::callLater(found->onEject);
              }
            },
    }));
    eject->setZIndex(1); // above the row's input area
  }
  if (place.group == Place::Group::Favourites && !rail) {
    Box* line = nullptr;
    row.addChild(ui::box({.out = &line,
                          .fill = colorSpecFromRole(ColorRole::Accent),
                          .radius = Style::focusRingWidth * s / 2.0F,
                          .height = Style::focusRingWidth * s,
                          .visible = false,
                          .participatesInLayout = false}));
    row.dropLine = line;
  }
}

// The row of the folder or listing on screen takes the selection.
void FileBrowser::selectSidebarRow(bool animate) {
  // A pinned folder can also have a row of its own: the one clicked wins, then the one that has the selection.
  Node* current = nullptr;
  for (const auto& [node, place] : m_ui->sidebarRows) {
    const bool shows = place.id.empty() ? !m_listing.has_value() && !place.path.empty() && place.path == m_location
                                        : place.id == m_listingId;
    if (shows && (current == nullptr || node == m_ui->sidebarPick || (node == m_ui->sidebarCurrent && current != m_ui->sidebarPick))) {
      current = node;
    }
  }
  for (const auto& entry : m_ui->sidebarRows) {
    auto* row = static_cast<SidebarRow*>(entry.first);
    const bool on = row == current;
    row->area->accessibleState().selected = on;
    if (row->glyph != nullptr) {
      row->glyph->setColor(colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::AccentText));
    }
  }
  Node* cue = std::exchange(m_placeCue, nullptr);
  showPlaceCue(cue, false);
  m_ui->sidebarCurrent = current;
  m_ui->sidebarList->setSelected(current, animate);
  setPlaceCue(cue);
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::setPathBarAbove(bool above) { m_ui->pathBarAbove = above; }

void FileBrowser::setPathInHeader(bool header) { m_ui->pathInHeader = header; }

float FileBrowser::headerAccessoryPreferred(Renderer& renderer) const {
  return m_ui->accessoryPreferred ? m_ui->accessoryPreferred(renderer) : 0.0F;
}

std::unique_ptr<Node> FileBrowser::buildHeaderPath() {
  const float s = m_ui->scale;
  // One 32 high field (fill_1, r8) in the title's place; its empty end belongs to the host's title click.
  auto field = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                        .radius = Style::scaledRadius(Tokens::radiusR8, s), .minHeight = Tokens::sizeControlM * s,
                        .maxHeight = Tokens::sizeControlM * s, .clipChildren = true});
  auto path = std::make_unique<HeaderPath>(); // its own row: a new place replaces all of its children
  path->setDirection(FlexDirection::Horizontal);
  path->setAlign(FlexAlign::Center);
  path->setFlexGrow(1.0F);
  m_ui->pathRow = path.get();
  m_ui->pathFolded = [row = path.get()] { return row->first; };
  m_ui->pathShown.reset();
  refreshPath();
  field->addChild(std::move(path));
  return field;
}

std::unique_ptr<Node> FileBrowser::buildContent(bool pathBar, bool crumbs) {
  const float s = m_ui->scale;
  auto content = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  content->addChild(ui::row({.out = &m_ui->crumbRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                             .paddingH = Tokens::spaceP16 * s, .clipChildren = true, .height = kPathBar * s,
                             .visible = crumbs, .participatesInLayout = crumbs}));
  m_ui->crumbs = crumbs;
  m_ui->slidePending = false;
  m_ui->sliding = false;
  m_ui->slideFrom = 0.0F;
  m_ui->slideShown = 0.0F;
  m_ui->columnsFrom.reset();
  // Mockup .tabs: 40 high, padding 4 8, gap 4.
  auto tabStrip = std::make_unique<TabStrip>();
  tabStrip->setDirection(FlexDirection::Horizontal);
  tabStrip->setAlign(FlexAlign::Center);
  tabStrip->setGap(Tokens::spaceP4 * s);
  tabStrip->setPadding(Tokens::spaceP4 * s, Tokens::spaceP8 * s);
  tabStrip->setMinHeight(Tokens::spaceP40 * s);
  tabStrip->setMaxHeight(Tokens::spaceP40 * s);
  tabStrip->setVisible(false);
  m_ui->tabStrip = tabStrip.get();
  content->addChild(std::move(tabStrip));
  // Mockup .findbar: 12 under the search field, 8 above the table header, gap 16; shown while the field has focus or
  // text. The header centres the field, so part of the 12 is already below it.
  const float underField =
      (Tokens::componentWindowHeader - Tokens::componentWindowHeaderTop - Tokens::sizeControlM) / 2.0F;
  content->addChild(ui::row({.out = &m_ui->chips, .align = FlexAlign::Center, .gap = Tokens::spaceP16 * s,
                             .visible = false}));
  m_ui->chips->setPadding((Tokens::spaceP12 - underField) * s, Tokens::spaceP16 * s, Tokens::spaceP8 * s,
                          Tokens::spaceP16 * s);
  refreshChips();

  auto focus = ui::inputArea({.out = &m_ui->focus, .focusable = true, .participatesInLayout = false});
  focus->setVisible(false);
  content->addChild(std::move(focus));

  auto stage = std::make_unique<FillNode>();
  stage->setClipChildren(true);
  stage->setFlexGrow(1.0F);
  m_ui->stage = stage.get();

  for (std::size_t i = 0; i < 2; ++i) {
    Page& page = m_ui->pages[i];
    auto root = ui::node({.clipChildren = true});
    page.root = root.get();
    root->addChild(ui::box({.out = &page.background, .fill = colorSpecFromRole(ColorRole::SolidRegular),
                            .participatesInLayout = false}));
    page.custom = nullptr;
    page.customId.clear();
    page.banner = nullptr;
    page.bannerId.clear();

    root->addChild(ui::virtualGridView({
        .out = &page.icons,
        .state = &page.iconsScroll,
        .contentScale = s,
        .columns = 0,
        .minCellWidth = FileIconCell::cellWidth(m_iconSize, s),
        .cellHeight = FileIconCell::cellHeight(m_iconSize, s),
        .squareCells = false,
        .columnGap = kIconGap * s,
        .rowGap = kIconGap * s,
        .overscanRows = 1,
        .itemCursorShape = CursorShape::Default,
        .scrollbarVisible = true,
        .adapter = page.iconsAdapter.get(),
        .configure = [](VirtualGridView& grid) { grid.setFixedCellWidth(true); },
    }));

    auto listBox = ui::column({.out = &page.listBox, .align = FlexAlign::Stretch});
    // Mockup .thead: 32 high, text 16 from the pane edge like the rows, 500 12 label_2, columns as FileListRow.
    auto header = ui::row({.out = &page.listHeader, .align = FlexAlign::Center, .paddingH = FileListRow::textInset(s), .height = kListHeader * s});
    const std::array<std::pair<const char*, FileSortKey>, 4> cols{
        {{"file-browser.column.name", FileSortKey::Name}, {"file-browser.column.date-modified", FileSortKey::Modified},
         {"file-browser.column.size", FileSortKey::Size}, {"file-browser.column.kind", FileSortKey::Kind}}};
    for (std::size_t c = 0; c < cols.size(); ++c) {
      const Button::ButtonStateColors colors{.bg = clearColorSpec(), .border = clearColorSpec(),
                                             .label = colorSpecFromRole(ColorRole::Label2)};
      header->addChild(ui::button({
          .out = &page.sortButtons[c],
          .text = i18n::tr(cols[c].first),
          .fontSize = Style::fontSizeCaption * s,
          .contentAlign = c == 2 ? ButtonContentAlign::End : ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = Button::ButtonPalette{.normal = colors, .hover = colors, .pressed = colors, .disabled = colors},
          .paddingH = 0.0F,
          .paddingLeft = c == 3 ? Tokens::componentFilesColumnKindPad * s : 0.0F,
          .height = kListHeader * s,
          .flexGrow = c == 0 ? 1.0F : 0.0F,
          .onClick = [this, key = cols[c].second] {
            if (!std::exchange(m_headerDragged, false)) {
              setSort(key);
            }
          },
      }));
      if (Label* text = page.sortButtons[c]->label(); text != nullptr) {
        text->setFontWeight(FontWeight::Medium);
      }
      page.sortButtons[c]->setOnRightClickWithPointer(
          [this](float x, float y, std::uint32_t, std::uint32_t) { columnsMenu(x, y); });
      if (c == 0) {
        header->addChild(ui::button({
            .out = &page.whereHeader,
            .text = i18n::tr("file-browser.column.where"),
            .fontSize = Style::fontSizeCaption * s,
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .customPalette = Button::ButtonPalette{.normal = colors, .hover = colors, .pressed = colors, .disabled = colors},
            .paddingH = 0.0F,
            .height = kListHeader * s,
            .visible = false,
            .participatesInLayout = false,
        }));
        if (Label* text = page.whereHeader->label(); text != nullptr) {
          text->setFontWeight(FontWeight::Medium);
        }
      }
    }
    static constexpr std::array<const char*, 3> kExtra{"file-browser.column.dimensions", "file-browser.column.duration",
                                                         "file-browser.column.artist"};
    for (std::size_t c = 0; c < kExtra.size(); ++c) {
      const Button::ButtonStateColors colors{.bg = clearColorSpec(), .border = clearColorSpec(),
                                             .label = colorSpecFromRole(ColorRole::Label2)};
      header->addChild(ui::button({
          .out = &page.extraHeaders[c],
          .text = i18n::tr(kExtra[c]),
          .fontSize = Style::fontSizeCaption * s,
          .contentAlign = c == 1 ? ButtonContentAlign::End : ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = Button::ButtonPalette{.normal = colors, .hover = colors, .pressed = colors, .disabled = colors},
          .paddingH = 0.0F,
          .paddingLeft = c == 2 ? Tokens::componentFilesColumnKindPad * s : 0.0F,
          .height = kListHeader * s,
          .visible = false,
          .participatesInLayout = false,
      }));
      if (Label* text = page.extraHeaders[c]->label(); text != nullptr) {
        text->setFontWeight(FontWeight::Medium);
      }
      page.extraHeaders[c]->setOnRightClickWithPointer(
          [this](float x, float y, std::uint32_t, std::uint32_t) { columnsMenu(x, y); });
    }
    page.headerOrder = ListColumnLayout{}.order;
    addColumnGrips(page, *header);
    listBox->addChild(std::move(header));
    page.listRule = listBox->addChild(ui::separator({.gradientEdges = false}));
    // Mockup .trows: 4 above the first row.
    listBox->addChild(ui::row({.minHeight = Tokens::spaceP4 * s, .maxHeight = Tokens::spaceP4 * s}));
    listBox->addChild(ui::virtualGridView({
        .out = &page.list,
        .state = &page.listScroll,
        .contentScale = s,
        .columns = 1,
        .cellHeight = std::ceil(Tokens::sizeRowCompact * s),
        .squareCells = false,
        .columnGap = 0.0F,
        .rowGap = 0.0F,
        .overscanRows = 3,
        .itemCursorShape = CursorShape::Default,
        .scrollbarVisible = true,
        .adapter = page.listAdapter.get(),
        .flexGrow = 1.0F,
    }));
    root->addChild(std::move(listBox));
    for (VirtualGridView* grid : {page.icons, page.list}) {
      Accessible& a = grid->accessibleState();
      a.role = AccessibleRole::List;
      a.name = i18n::tr("file-browser.files");
    }
    // Ctrl+wheel or a Ctrl+touchpad scroll sizes the icons like Ctrl+= / Ctrl+-: up is larger, one step per notch
    // (a touchpad steps at the rate-capped detent pace). Without Ctrl the grid scrolls.
    page.icons->scrollView().setAxisFilter([this](const InputArea::PointerData& d) {
      if (!m_host.modifiers || (m_host.modifiers() & KeyMod::Ctrl) == 0 || d.axis != PointerAxis::Vertical) {
        return false;
      }
      if (d.scrollSteps() != 0.0F) {
        setIconSize(iconSize() - (d.scrollSteps() * Tokens::spaceP16));
      }
      return true;
    });

    auto skeleton = ui::node({.visible = false});
    page.skeleton = skeleton.get();
    root->addChild(std::move(skeleton));

    auto empty = ui::inputArea({.cursorShape = CursorShape::Default});
    empty->setVisible(false);
    empty->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    empty->setOnPress([this](const InputArea::PointerData& d) {
      if (d.pressed && d.button == BTN_RIGHT) {
        backgroundMenu(d.sceneX, d.sceneY);
      }
    });
    page.emptyState = nullptr;
    page.emptyKey.clear();
    page.empty = static_cast<InputArea*>(root->addChild(std::move(empty)));
    stage->addChild(std::move(root));
  }

  auto renameBox = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .visible = false});
  renameBox->setZIndex(50);
  m_ui->renameBox = renameBox.get();
  renameBox->addChild(ui::input({
      .out = &m_ui->renameField,
      .fontSize = Style::fontSizeCaption * s,
      .controlHeight = Tokens::sizeControlS * s,
      .horizontalPadding = Tokens::spaceP4 * s,
      .onChange =
          [this](const std::string& value) {
            kLog.debug("rename field {}", Private{value});
            if (m_rename.has_value()) {
              m_rename->text = value;
              m_rename->edited = true;
            }
            if (m_rename.has_value() && !m_rename->error.empty()) {
              m_rename->error.clear();
              m_ui->renameField->setInvalid(false);
              m_ui->renameError->setVisible(false);
            }
          },
      .onSubmit = [this](const std::string&) { commitRename(false); },
      .onKeyEvent =
          [this](std::uint32_t sym, std::uint32_t mods) {
            if (sym == XKB_KEY_Escape) {
              cancelRename();
              return true;
            }
            if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
              commitRename(true);
              return true;
            }
            if (sym == XKB_KEY_F2 && m_rename.has_value() && m_ui->renameField != nullptr) {
              m_ui->renameField->selectAll(); // F2 twice: the whole name
              return true;
            }
            (void)mods;
            return false;
          },
  }));
  // The field owns plain keys while focused: the window's list keys and type-ahead must not take them.
  m_ui->renameField->inputArea()->setCapturesAllKeys(true);
  m_ui->renameField->inputArea()->setCapturesTab(true);
  renameBox->addChild(ui::label({.out = &m_ui->renameError, .fontSize = Style::fontSizeCaption * s,
                                 .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2, .visible = false}));
  stage->addChild(std::move(renameBox));
  auto columnsNode = m_columns->build(s);
  columnsNode->setVisible(m_options.view == View::Columns);
  m_ui->columnsNode = columnsNode.get();
  stage->addChild(std::move(columnsNode));
  auto gallery = std::make_unique<FileGallery>(s, m_options.thumbnails, m_animations,
                                               FileGallery::Host{.invalidate = [this] {
                                                                   if (m_host.invalidate) {
                                                                     m_host.invalidate();
                                                                   }
                                                                 },
                                                                 .back = [this] { leaveGallery(); },
                                                                 .select = [this](std::size_t i) {
                                                                   galleryStep(static_cast<int>(i) -
                                                                               static_cast<int>(m_galleryCurrent));
                                                                 },
                                                                 .action = [this](std::string_view action, float x,
                                                                                  float y) { galleryAction(action, x, y); },
                                                                 .starred = m_host.starred,
                                                                 .phoneName = m_host.phoneName,
                                                                 .info = m_host.galleryInfo,
                                                                 .playVideo = m_host.galleryPlayVideo,
                                                                 .placeVideo = m_host.galleryPlaceVideo,
                                                                 .toggleVideo = m_host.galleryToggleVideo,
                                                                 .stopVideo = m_host.galleryStopVideo,
                                                                 .motionVideo = m_host.galleryMotionVideo,
                                                                 .editable = m_host.galleryEditable,
                                                                 .photoEdit = m_host.galleryEdit,
                                                                 .menu = m_host.buttonMenu,
                                                                 .focus = m_host.focus},
                                               m_galleryState);
  gallery->setVisible(m_options.view == View::Gallery);
  gallery->setZIndex(2);
  m_ui->gallery = gallery.get();
  m_galleryItems.clear(); // the new node starts empty: the next sync fills it
  stage->addChild(std::move(gallery));

  stage->onLayout = [this](Renderer& renderer, float w, float h) {
    if (w != m_ui->stageWidth) {
      m_ui->stageWidth = w;
      if (const bool narrow = w < kBarLabelsMin * m_ui->scale; narrow != m_barNarrow) {
        m_barNarrow = narrow;
        DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
          if (!alive.expired()) {
            refreshBarActions();
          }
        });
      }
      syncListHeader(); // before the pages arrange below, so a narrow split pane drops Date and Kind at once
    }
    if (m_options.thumbnails != nullptr) {
      (void)m_options.thumbnails->uploadPending(renderer.textureManager());
      if (const auto revision = m_options.thumbnails->uploadRevision(); revision != m_thumbRevision) {
        m_thumbRevision = revision;
        redrawPages();
      }
    }
    const float pad = kContentPad * m_ui->scale;
    for (std::size_t i = 0; i < 2; ++i) {
      Page& page = m_ui->pages[i];
      if (page.root == nullptr) {
        continue;
      }
      page.iconsAdapter->setRenderer(&renderer);
      page.listAdapter->setRenderer(&renderer);
      page.root->setPosition(0.0F, 0.0F);
      page.root->setSize(w, h);
      page.root->setOpacity(page.opacity);
      page.background->setSize(w, h);
      const bool icons = m_options.view == View::Icons;
      float top = 0.0F; // under the banner
      if (page.banner != nullptr) {
        top = page.banner->measure(renderer, LayoutConstraints::available(w, h)).height;
        page.banner->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = w, .height = top});
      }
      if (page.custom != nullptr) {
        page.icons->setVisible(false);
        page.listBox->setVisible(false);
        if (m_listing.has_value() && m_listing->pageOfRows && m_options.view == View::Gallery) {
          page.root->setVisible(false);
          continue;
        }
        page.root->setVisible(true);
        page.custom->arrange(renderer, LayoutRect{.x = 0.0F, .y = top, .width = w, .height = h - top});
        continue;
      }
      if (m_options.view == View::Columns || m_options.view == View::Gallery) {
        page.root->setVisible(false);
      }
      page.icons->setVisible(icons || m_ui->viewAnim != 0);
      page.listBox->setVisible(m_options.view == View::List || m_ui->viewAnim != 0);
      page.icons->setOpacity(icons ? m_ui->viewMix : 1.0F - m_ui->viewMix);
      page.listBox->setOpacity(icons ? 1.0F - m_ui->viewMix : m_ui->viewMix);
      page.icons->arrange(renderer, LayoutRect{.x = pad, .y = top + pad, .width = w - pad - pad, .height = h - top - pad});
      page.listBox->arrange(renderer, LayoutRect{.x = 0.0F, .y = top, .width = w, .height = h - top});
      if (m_ui->columnsFrom != nullptr) {
        layoutLeavingColumns(renderer, page.headerLine(), *m_ui->columnsFrom);
      }
      placeColumnGrips(page);
      if (m_ui->slideFrom > w) { // it spans every width the motion shows
        page.listRule->arrange(renderer, LayoutRect{.x = Style::rtl() ? w - m_ui->slideFrom : 0.0F, .y = page.listRule->y(),
                                                    .width = m_ui->slideFrom, .height = page.listRule->height()});
      }
      page.empty->arrange(renderer, LayoutRect{.x = 0.0F, .y = top, .width = w, .height = h - top});
      if (page.emptyState != nullptr) {
        page.emptyState->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = w, .height = h - top});
      }
      page.skeleton->setSize(w, h);
      page.skeleton->layout(renderer);
    }
    const bool galleryShown = m_options.view == View::Gallery && !ownPageShown();
    m_ui->gallery->setVisible(galleryShown);
    if (galleryShown) {
      m_ui->gallery->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = w, .height = h});
    }
    const bool columns = m_options.view == View::Columns && !ownPageShown();
    m_ui->columnsNode->setVisible(columns);
    if (columns) {
      m_columns->setRenderer(&renderer);
      m_ui->columnsNode->setZIndex(2);
      m_columns->setViewport(w, h);
      m_ui->columnsNode->arrange(renderer, LayoutRect{.x = 0.0F, .y = 0.0F, .width = w, .height = h});
      m_columns->afterLayout(m_rename && m_rename->revealPending);
    }
    if (m_rename.has_value()) {
      placeRenameField();
      m_ui->renameBox->layout(renderer);
      m_rename->revealPending = false;
    }
    m_ui->sliding = std::exchange(m_ui->slidePending, false) || m_ui->sliding;
    logGeometry();
  };
  content->addChild(std::move(stage));
  refreshTabs();

  auto rule = ui::separator({.gradientEdges = false});
  m_ui->pathBarWanted = pathBar;
  m_ui->pathRule = m_ui->pathBarAbove ? content->insertChildAt(0, std::move(rule)) : content->addChild(std::move(rule));
  // Command bar (.agent/scratch/design-files-selbar concept B): one row high in every state, so the grid never moves.
  // Crumbs and status, or the selection chip and its size; then the icon-size slider and the host's commands.
  auto path = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP8 * s,
                       .height = Tokens::sizeRow * s});
  const float chipH = Tokens::sizeControlM * s - Tokens::spaceP4 * s;
  auto chip = ui::row({.out = &m_ui->selChip, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                       .paddingH = Tokens::spaceP8 * s, .fill = selectionTint(),
                       .radius = chipH / 2.0F, .height = chipH, .visible = false});
  chip->addChild(ui::label({.out = &m_ui->selCount, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::SemiBold,
                            .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
  chip->addChild(ui::button({.glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s,
                             .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("file-browser.clear-selection"),
                             .radius = Tokens::sizeControlS * s / 2.0F, .width = Tokens::sizeControlS * s,
                             .height = Tokens::sizeControlS * s, .onClick = [this] {
                               DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
                                 if (!alive.expired()) {
                                   clearSelection();
                                 }
                               });
                             }}));
  path->addChild(std::move(chip));
  if (!m_ui->pathInHeader) {
    path->addChild(ui::row({.out = &m_ui->pathRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                            .clipChildren = true, .flexGrow = 1.0F}));
    m_ui->pathShown.reset();
  }
  path->addChild(ui::label({.out = &m_ui->status, .fontSize = Style::fontSizeCaption * s,
                            .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
  // With the path in the header the status leads the bar and this takes the free width in every state.
  path->addChild(ui::row({.out = &m_ui->selGrow, .flexGrow = 1.0F, .visible = m_ui->pathInHeader}));
  path->addChild(ui::slider({
      .out = &m_ui->zoom,
      .minValue = Tokens::componentFilesIconMin,
      .maxValue = Tokens::componentFilesIconMax,
      .step = Tokens::spaceP16,
      .value = iconSize(),
      .trackHeight = Tokens::componentFilesZoomTrack * s,
      .thumbSize = Tokens::componentFilesZoomKnob * s,
      .controlHeight = Tokens::sizeControlS * s,
      .width = Tokens::componentFilesZoomWidth * s,
      .visible = m_options.view == View::Icons,
      .onValueChanged = [this](double v) { setIconSize(static_cast<float>(v)); },
  }));
  m_ui->zoom->accessibleState().name = i18n::tr("file-browser.icon-size");
  path->addChild(ui::row({.out = &m_ui->actions, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s}));
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] { // the host's browser pointer is set by then
    if (!alive.expired()) {
      refreshBarActions();
    }
  });
  m_ui->pathBar = static_cast<Flex*>(m_ui->pathBarAbove ? content->insertChildAt(0, std::move(path))
                                                        : content->addChild(std::move(path)));
  syncPathBar();

  // The old nodes owned the running springs, and their completions were dropped with them: settle at the targets.
  ++m_presentGen;
  for (std::size_t i = 0; i < 2; ++i) {
    Page& page = m_ui->pages[i];
    const bool current = i == m_ui->current;
    page.fadeAnim = 0;
    page.opacity = 1.0F;
    page.root->setVisible(current);
    page.root->setZIndex(current ? 1 : 0);
    if (!current) {
      page.rows.clear();
    }
    page.icons->notifyDataChanged();
    page.list->notifyDataChanged();
  }
  m_ui->viewAnim = 0;
  m_ui->viewMix = 1.0F;
  m_pressAnim = 0;
  m_pressScale = 1.0F;
  m_pressName.clear();
  m_pressIndex.reset();
  applyViewMix();
  if (m_location.empty() && !m_listing.has_value() && !m_awaitsLocation) {
    navigate({.path = g_get_home_dir()}, Motion::None);
  } else {
    if (m_skeletonShown) {
      showSkeleton(true);
    } else {
      refreshRows();
    }
    refreshChrome();
  }
  restoreRename();
  return content;
}

void FileBrowser::syncPathBar() {
  const bool shown = m_ui->pathBarWanted && (m_ui->pathBarAbove || m_options.view != View::Gallery) &&
      !(m_listing.has_value() && m_listing->pageOfRows);
  m_ui->pathBar->setVisible(shown);
  m_ui->pathRule->setVisible(shown);
}

void FileBrowser::showPathBar(bool shown) {
  m_ui->pathBarWanted = shown;
  if (m_ui->pathBar != nullptr) {
    syncPathBar();
  }
}

bool FileBrowser::pathBarShown() const noexcept { return m_ui->pathBar != nullptr && m_ui->pathBar->visible(); }

void FileBrowser::showCrumbs(bool shown) {
  if (m_ui->crumbRow == nullptr || m_ui->crumbs == shown) {
    return;
  }
  m_ui->crumbs = shown;
  m_ui->crumbRow->setParticipatesInLayout(shown);
  m_ui->crumbRow->parent()->markLayoutDirty();
  if (shown) { // showSlide hides it once it has left
    m_ui->crumbRow->setVisible(true);
  }
  refreshChrome();
}

std::shared_ptr<const ListLinePlaces> FileBrowser::listColumnsFrom() const { return m_ui->columnsFrom; }

void FileBrowser::stopVideo() {
  if (m_ui->gallery != nullptr) {
    m_ui->gallery->stopVideo();
  }
}

void FileBrowser::beginSlide() {
  Ui& ui = *m_ui;
  if (ui.stage == nullptr || ui.stageWidth <= 0.0F) {
    return;
  }
  const Page& page = ui.cur();
  ui.slideFrom = ui.slideShown > 0.0F ? ui.slideShown : ui.stageWidth;
  ui.slidePending = true;
  ui.columnsFrom = page.listBox->visible() ? std::make_shared<const ListLinePlaces>(drawnPlaces(page.headerLine())) : nullptr;
  if (page.icons->visible()) {
    page.icons->glideNextLayout();
  }
  if (ui.columnsNode->visible()) {
    m_columns->beginSlide();
  }
}

void FileBrowser::showSlide(float shown, float crumbs) {
  Ui& ui = *m_ui;
  if (ui.stage == nullptr || ui.slidePending || ui.stageWidth <= 0.0F) {
    return;
  }
  const bool rtl = Style::rtl();
  const bool travels = !MotionService::instance().reduced();
  const float w = ui.stageWidth;
  const float h = ui.stage->height();
  const float rowHeight = ui.crumbRow->height();
  float room = travels ? shown - w : 0.0F;
  room = std::abs(room) < 0.01F ? 0.0F : room;
  float drop = travels ? rowHeight * (crumbs - (ui.crumbs ? 1.0F : 0.0F)) : 0.0F;
  drop = std::abs(drop) < 0.01F ? 0.0F : drop;

  ui.crumbRow->setOpacity(crumbs);
  if (!ui.crumbs) {
    ui.crumbRow->setVisible(ui.crumbRow->visible() && crumbs > 0.0F);
  }
  if (room == 0.0F && drop == 0.0F && !ui.sliding) {
    return;
  }
  ui.sliding = room != 0.0F || drop != 0.0F;
  ui.slideShown = room != 0.0F ? shown : 0.0F;
  // The row keeps its last layout while it leaves.
  ui.crumbRow->setTranslation(rtl && !ui.crumbs ? w - ui.crumbRow->width() : 0.0F, 0.0F);
  for (Node* under : {static_cast<Node*>(ui.tabStrip), static_cast<Node*>(ui.chips), static_cast<Node*>(ui.stage)}) {
    under->setTranslation(0.0F, drop);
  }

  // A turn keeps its speed and passes the width it started from by a little.
  constexpr float kPast = 1.5F;
  const float way = ui.slideFrom - w;
  const float left = ui.slideFrom > 0.0F && std::abs(way) >= 1.0F ? std::clamp(room / way, 0.0F, kPast) : 0.0F;
  const float out = std::max(0.0F, room);
  const float below = std::max(0.0F, -drop);
  ui.stage->setClipOutset(rtl ? out : 0.0F, rtl ? 0.0F : out, -drop);
  static const ListLinePlaces kLaid;
  const ListLinePlaces& from = ui.columnsFrom != nullptr ? *ui.columnsFrom : kLaid;
  const float columnsLeft = ui.columnsFrom != nullptr ? left : 0.0F;
  for (Page& page : ui.pages) {
    if (page.root == nullptr) {
      continue;
    }
    page.root->setClipOutset(rtl ? out : 0.0F, rtl ? 0.0F : out, below);
    page.background->setFrameSize(w + out, h + below);
    page.background->setTranslation(rtl ? -out : 0.0F, 0.0F);
    if (page.emptyState != nullptr) {
      page.emptyState->setTranslation((rtl ? -room : room) / 2.0F, -drop / 2.0F);
    }
    for (VirtualGridView* grid : {page.icons, page.list}) {
      grid->scrollView().showRoom(room, below);
      for (Node* header : grid->sectionHeaders()) {
        static_cast<FileGroupHeader*>(header)->slide(room);
      }
    }
    slideColumns(page.headerLine(), from, columnsLeft);
    for (Node* row : page.list->tiles()) {
      static_cast<FileListRow*>(row)->slide(from, columnsLeft, room);
    }
  }
  m_columns->showRoom(room, below, left);
  ui.gallery->showRoom(room, -drop);
  if (!ui.sliding) {
    ui.columnsFrom.reset();
    ui.slideFrom = 0.0F;
  }
}

FileBrowser::PathBarParts FileBrowser::pathBar() const noexcept {
  // A selection's chip and size lead the row; without one the status is the first of the trailing controls.
  const Node* trail = m_ui->selGrow->visible() ? static_cast<const Node*>(m_ui->zoom) : m_ui->status;
  return {.row = m_ui->pathBar, .rule = m_ui->pathRule, .trail = trail};
}

InputArea* FileBrowser::searchArea() const noexcept {
  return m_ui->searchField != nullptr ? m_ui->searchField->inputArea() : nullptr;
}

void FileBrowser::focusRename() {
  if (m_rename.has_value() && !m_rename->busy && m_ui->renameField != nullptr && m_host.focus) {
    m_host.focus(m_ui->renameField->inputArea());
  }
}

void FileBrowser::restoreRename() {
  if (!m_rename.has_value() || m_rename->busy) {
    return;
  }
  // The host rebuilt the content (a toast, a resize) while the field was open: the new field takes over.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired() || !m_rename.has_value() || m_ui->renameField == nullptr) {
      return;
    }
    const auto index = indexOf(m_rename->name);
    if (!index.has_value()) {
      return;
    }
    if (!m_rename->edited) {
      startRename(*index, false);
      return;
    }
    const Rename keep = *m_rename;
    startRename(*index, false);
    m_rename->text = keep.text;
    m_rename->edited = true;
    m_ui->renameField->setValue(keep.text);
  });
}

// ---- navigation ---------------------------------------------------------------------------------------------------

FileBrowser::HistoryEntry FileBrowser::current() const { return {.path = m_location, .listing = m_listing}; }

FileBrowser::Tab FileBrowser::tabNow() const {
  return Tab{.entry = current(), .back = m_back, .forward = m_forward,
             .selected = std::vector<std::string>(m_selected.begin(), m_selected.end()), .id = m_tabs[m_tab].id};
}

std::uint64_t FileBrowser::nextTabId() {
  static std::uint64_t last = 0;
  return ++last;
}

void FileBrowser::showTab(Tab tab) {
  m_back = std::move(tab.back);
  m_forward = std::move(tab.forward);
  navigate(std::move(tab.entry), Motion::None, std::move(tab.selected));
  refreshTabs();
}

void FileBrowser::newTab() {
  if (m_location.empty() && !m_listing.has_value()) {
    return; // no folder to open yet
  }
  m_tabs[m_tab] = tabNow();
  const std::size_t at = m_behavior.newTabAtEnd ? m_tabs.size() : m_tab + 1;
  m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(at), Tab{.entry = current()});
  m_tab = at;
  kLog.debug("tab new {} of {}", m_tab + 1, m_tabs.size());
  showTab(Tab{.entry = current()});
}

FileBrowser::SavedTab FileBrowser::savedTab(std::size_t index) const {
  const auto folders = [](const std::vector<HistoryEntry>& history) {
    std::vector<fs::path> out;
    for (const HistoryEntry& entry : history) {
      if (!entry.listing.has_value() && !entry.path.empty()) {
        out.push_back(entry.path);
      }
    }
    out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(std::min(out.size(), kSavedHistory)));
    return out;
  };
  const bool open = index == m_tab;
  const HistoryEntry& entry = open ? current() : m_tabs[index].entry;
  std::vector<fs::path> forward = folders(open ? m_forward : m_tabs[index].forward);
  return {.folder = entry.listing.has_value() ? fs::path() : entry.path,
          .back = folders(open ? m_back : m_tabs[index].back),
          .forward = std::move(forward)};
}

std::vector<FileBrowser::SavedTab> FileBrowser::savedTabs() const {
  std::vector<SavedTab> out;
  out.reserve(m_tabs.size());
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    out.push_back(savedTab(i));
  }
  return out;
}

std::vector<std::string> FileBrowser::tabListingIds() const {
  std::vector<std::string> out;
  out.reserve(m_tabs.size());
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    const HistoryEntry& entry = i == m_tab ? current() : m_tabs[i].entry;
    out.push_back(entry.listing.has_value() ? entry.listing->id : std::string());
  }
  return out;
}

void FileBrowser::restoreTabs(const std::vector<SavedTab>& tabs, std::size_t current) {
  const auto entries = [](const std::vector<fs::path>& folders) {
    std::vector<HistoryEntry> out;
    out.reserve(folders.size());
    for (const fs::path& folder : folders) {
      out.push_back({.path = folder});
    }
    return out;
  };
  // Where the window opened (the last place): a first tab that is a listing (Recents) or is gone keeps it.
  const HistoryEntry opened = this->current();
  std::vector<Tab> restored;
  std::vector<TabFolder> folders;
  std::vector<fs::path> paths;
  std::size_t shown = 0;
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    const bool folder = !tabs[i].folder.empty();
    if (i > 0 && !folder) {
      continue;
    }
    // History folders are not checked: Back to a gone folder shows its error.
    Tab tab{.entry = folder ? HistoryEntry{.path = tabs[i].folder} : opened,
            .back = entries(tabs[i].back),
            .forward = entries(tabs[i].forward)};
    if (i == 0) {
      tab.id = m_tabs[m_tab].id;
    }
    if (folder) {
      folders.emplace_back(tab.id, tabs[i].folder);
      paths.push_back(tabs[i].folder);
    }
    if (i <= current) {
      shown = restored.size();
    }
    restored.push_back(std::move(tab));
  }
  if (restored.empty()) {
    return;
  }
  const std::uint64_t first = restored.front().id;
  m_tabs = std::move(restored);
  m_tab = shown;
  m_fallback.reset(); // the look below covers the shown folder
  kLog.debug("tabs restored {} of {}", m_tab + 1, m_tabs.size());
  Tab& tab = m_tabs[m_tab];
  if (tab.entry.path != m_location || tab.entry.listing.has_value() != m_listing.has_value()) {
    showTab(std::move(tab));
  } else {
    m_back = std::move(tab.back);
    m_forward = std::move(tab.forward);
    refreshTabs();
    notifyChanged();
  }
  // A folder can be on a mount that does not answer: the tabs show at once, and a worker says which are gone.
  BlockingPool::instance().run<std::vector<TabFolder>>(
      paths, m_alive,
      [folders = std::move(folders)]() mutable {
        std::erase_if(folders, [](const TabFolder& asked) {
          std::error_code ec;
          return fs::is_directory(asked.second, ec);
        });
        return folders;
      },
      [this, first, opened](const std::vector<TabFolder>& gone) { dropGoneTabs(gone, first, opened); }
  );
}

void FileBrowser::dropGoneTabs(
    const std::vector<TabFolder>& gone, std::uint64_t first, const HistoryEntry& opened
) {
  bool changed = false;
  for (const auto& [id, folder] : gone) {
    const auto it = std::ranges::find(m_tabs, id, &Tab::id);
    if (it == m_tabs.end()) {
      continue;
    }
    const auto index = static_cast<std::size_t>(it - m_tabs.begin());
    const HistoryEntry entry = index == m_tab ? current() : it->entry;
    if (entry.listing.has_value() || entry.path != folder) {
      continue; // the user took this tab elsewhere
    }
    changed = true;
    if (id == first || m_tabs.size() == 1) {
      const HistoryEntry to = opened.listing.has_value() || opened.path != folder
          ? opened
          : HistoryEntry{.path = g_get_home_dir()};
      if (index == m_tab) {
        navigate(to, Motion::None);
      } else {
        it->entry = to;
      }
      continue;
    }
    m_tabs.erase(it);
    if (index == m_tab) {
      m_tab = index > 0 ? index - 1 : 0;
      showTab(std::move(m_tabs[m_tab]));
    } else if (index < m_tab) {
      --m_tab;
    }
  }
  if (changed) {
    refreshTabs();
    notifyChanged();
  }
}

void FileBrowser::fallBackTo(fs::path dir) {
  m_fallback = std::move(dir);
  (void)fallBack();
}

bool FileBrowser::fallBack() {
  if (!m_fallback.has_value() || m_model == nullptr || m_model->status() == FileModel::Status::Loading) {
    return false;
  }
  if (m_model->status() != FileModel::Status::Missing && m_model->status() != FileModel::Status::Error) {
    m_fallback.reset();
    return false;
  }
  // Later: navigate() destroys the model that may be the caller.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_fallback.has_value()) {
      navigate({.path = *m_fallback}, Motion::None);
    }
  });
  return true;
}

void FileBrowser::openInNewTab(std::size_t index) {
  if (m_waiting || index >= m_rows.size() || !m_rows[index]->isDir || !rowEnabled(*m_rows[index])) {
    return;
  }
  openPathInNewTab(pathOf(*m_rows[index]));
}

void FileBrowser::openPathInNewTab(const fs::path& dir) {
  newTab();
  jump(dir);
}

void FileBrowser::rememberClosed(Tab tab, std::size_t index) {
  m_closedTabs.push_back({.tab = std::move(tab), .index = index});
  if (m_closedTabs.size() > kClosedTabs) {
    m_closedTabs.erase(m_closedTabs.begin());
  }
}

bool FileBrowser::closeTab() {
  if (m_tabs.size() < 2) {
    return false;
  }
  rememberClosed(tabNow(), m_tab);
  m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(m_tab));
  m_tab = std::min(m_tab, m_tabs.size() - 1);
  kLog.debug("tab close, now {} of {}", m_tab + 1, m_tabs.size());
  showTab(std::move(m_tabs[m_tab]));
  return true;
}

void FileBrowser::closeTabAt(std::size_t index) {
  if (index >= m_tabs.size() || m_tabs.size() < 2) {
    return;
  }
  if (index == m_tab) {
    (void)closeTab();
    return;
  }
  rememberClosed(std::move(m_tabs[index]), index);
  m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(index));
  m_tab -= index < m_tab ? 1 : 0;
  kLog.debug("tab close, now {} of {}", m_tab + 1, m_tabs.size());
  tabsChanged();
}

void FileBrowser::closeOtherTabs(std::size_t index) {
  if (index >= m_tabs.size() || m_tabs.size() < 2) {
    return;
  }
  selectTab(index);
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    if (i != m_tab) {
      rememberClosed(std::move(m_tabs[i]), i);
    }
  }
  m_tabs.assign(1, Tab{.id = m_tabs[m_tab].id});
  m_tab = 0;
  kLog.debug("tab close, now 1 of 1");
  tabsChanged();
}

void FileBrowser::duplicateTab(std::size_t index) {
  if (index >= m_tabs.size()) {
    return;
  }
  m_tabs[m_tab] = tabNow();
  Tab copy = m_tabs[index];
  m_tab = index + 1;
  m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(m_tab), Tab{});
  kLog.debug("tab new {} of {}", m_tab + 1, m_tabs.size());
  showTab(std::move(copy));
}

void FileBrowser::moveTab(std::size_t from, std::size_t to) {
  if (from >= m_tabs.size() || to >= m_tabs.size() || from == to) {
    return;
  }
  Tab moved = std::move(m_tabs[from]);
  m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(from));
  m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
  if (m_tab == from) {
    m_tab = to;
  } else {
    m_tab -= from < m_tab ? 1 : 0;
    m_tab += to <= m_tab ? 1 : 0;
  }
  kLog.debug("tab move {} to {}", from + 1, to + 1);
  tabsChanged();
}

void FileBrowser::moveTabToWindow(std::size_t index) {
  if (!m_host.tabToWindow || index >= m_tabs.size() || m_tabs.size() < 2) {
    return;
  }
  const SavedTab tab = savedTab(index);
  if (tab.folder.empty()) {
    return; // Recents, the Trash: a window opens on a folder
  }
  kLog.debug("tab to window {}", Private{tab.folder.string()});
  closeTabAt(index);
  m_closedTabs.pop_back(); // it lives on in its window
  m_host.tabToWindow(tab);
}

bool FileBrowser::reopenTab() {
  if (m_closedTabs.empty()) {
    return false;
  }
  ClosedTab closed = std::move(m_closedTabs.back());
  m_closedTabs.pop_back();
  m_tabs[m_tab] = tabNow();
  m_tab = std::min(closed.index, m_tabs.size());
  m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(m_tab), Tab{});
  kLog.debug("tab reopen {} of {}", m_tab + 1, m_tabs.size());
  showTab(std::move(closed.tab));
  return true;
}

void FileBrowser::setTabsAlways(bool always) {
  if (m_tabsAlways != always) {
    m_tabsAlways = always;
    refreshTabs();
  }
}

void FileBrowser::tabsChanged() {
  refreshTabs();
  if (m_host.changed) {
    m_host.changed(); // the host saves the tabs
  }
}

void FileBrowser::selectTab(std::size_t index) {
  if (index >= m_tabs.size() || index == m_tab) {
    return;
  }
  m_tabs[m_tab] = tabNow();
  m_tab = index;
  kLog.debug("tab select {} of {}", m_tab + 1, m_tabs.size());
  showTab(std::move(m_tabs[m_tab]));
}

void FileBrowser::stepTab(int delta) {
  if (m_tabs.size() < 2) {
    return;
  }
  const auto n = static_cast<int>(m_tabs.size());
  selectTab(static_cast<std::size_t>(((static_cast<int>(m_tab) + delta) % n + n) % n));
}

std::string FileBrowser::tabTitle(std::size_t index) const {
  const HistoryEntry entry = index == m_tab ? current() : m_tabs[index].entry;
  if (entry.listing.has_value()) {
    return entry.listing->title;
  }
  return entry.path == fs::path(g_get_home_dir()) ? homeName()
      : entry.path.has_filename()                 ? entry.path.filename().string()
                                                  : entry.path.string(); // "/"
}

void FileBrowser::refreshTabs() {
  TabStrip* strip = m_ui->tabStrip;
  if (strip == nullptr) {
    return;
  }
  const float s = m_ui->scale;
  if (std::ranges::contains(m_ui->tabs, m_placeCue)) {
    m_placeCue = nullptr;
  }
  m_ui->tabs.clear();
  m_ui->tabLine = nullptr;
  strip->begin(s);
  // The Gallery is full-bleed: there the strip shows only when there is a choice.
  const bool shown = m_tabs.size() >= 2 || (m_tabsAlways && m_options.view != View::Gallery);
  strip->setVisible(shown);
  strip->setParticipatesInLayout(shown);
  if (!shown) {
    strip->forget();
    if (m_host.invalidate) {
      m_host.invalidate();
    }
    return;
  }
  // Mockup .tab: 32 high r8, padding 0 8, gap 8, 500 12; off = fill_1 label_2, on = lens + 0.5 stroke label_1.
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    const bool on = i == m_tab;
    auto tab = std::make_unique<SidebarRow>();
    tab->setDirection(FlexDirection::Horizontal);
    tab->setAlign(FlexAlign::Center);
    tab->setGap(Tokens::spaceP8 * s);
    // A lone tab keeps the room of its close button, so it stays as it is when a second one brings the button.
    const float closeRoom = m_tabs.size() < 2 ? (Tokens::spaceP8 + Tokens::spaceP20) * s : 0.0F;
    tab->setPadding(0.0F, Tokens::spaceP8 * s + closeRoom, 0.0F, Tokens::spaceP8 * s);
    tab->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
    tab->setFill(on ? clearColorSpec() : colorSpecFromRole(ColorRole::Fill1));
    tab->setMinHeight(Tokens::sizeControlM * s);
    tab->setMaxHeight(Tokens::sizeControlM * s);
    tab->setMaxWidth(Tokens::componentFilesTabWidth * s);
    const ColorSpec ink = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2);
    tab->addChild(ui::glyph({.glyph = std::string("folder"), .glyphSize = Tokens::sizeSymbolInline * s, .color = ink}));
    tab->addChild(ui::label({.text = tabTitle(i), .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                             .color = ink, .maxLines = 1, .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
    auto areaOwned = ui::inputArea({.cursorShape = CursorShape::Default, .participatesInLayout = false});
    tab->area = areaOwned.get();
    // Left selects, or drags: along the strip to a new place, off it into a window. Middle closes, right has the menu.
    struct Drag {
      bool down = false;
      bool moving = false;
      float x = 0.0F;
      float y = 0.0F;
    };
    auto drag = std::make_shared<Drag>();
    const auto later = [this](std::function<void()> run) { // the strip is built again, which destroys this tab
      DeferredCall::callLater([run = std::move(run), alive = std::weak_ptr<bool>(m_alive)] {
        if (!alive.expired()) {
          run();
        }
      });
    };
    areaOwned->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}));
    areaOwned->setOnPress([this, i, drag, later, body = tab.get()](const InputArea::PointerData& d) {
      if (d.button != BTN_LEFT) {
        return;
      }
      if (d.pressed) {
        *drag = {.down = true, .moving = false, .x = d.sceneX, .y = d.sceneY};
        return;
      }
      drag->down = false;
      if (!drag->moving) {
        return;
      }
      body->setOpacity(1.0F);
      const auto to = markTabDrop(i, std::pair{d.sceneX, d.sceneY});
      (void)markTabDrop(i, std::nullopt);
      if (to.has_value()) {
        later([this, i, to = *to] { moveTab(i, to); });
      } else {
        later([this, i] { moveTabToWindow(i); });
      }
    });
    areaOwned->setOnMotion([this, i, drag, s, body = tab.get()](const InputArea::PointerData& d) {
      if (drag->down && !drag->moving && m_tabs.size() > 1 &&
          std::hypot(d.sceneX - drag->x, d.sceneY - drag->y) > Style::dragStartThreshold * s) {
        drag->moving = true;
      }
      if (drag->moving) {
        // Off the strip the tab fades: a release there gives it a window of its own.
        body->setOpacity(markTabDrop(i, std::pair{d.sceneX, d.sceneY}).has_value() ? 1.0F : 0.5F);
      }
    });
    areaOwned->setOnClick([this, i, drag, later](const InputArea::PointerData& d) {
      if (std::exchange(drag->moving, false)) {
        return;
      }
      if (d.button == BTN_RIGHT) {
        tabMenu(i, d.sceneX, d.sceneY);
      } else if (d.button == BTN_MIDDLE) {
        later([this, i] { closeTabAt(i); });
      } else {
        later([this, i] { selectTab(i); });
      }
    });
    Accessible& a = areaOwned->accessibleState();
    a.role = AccessibleRole::Tab;
    a.name = tabTitle(i);
    a.selected = on;
    tab->addChild(std::move(areaOwned));
    m_ui->tabs.push_back(tab.get());
    if (m_tabs.size() < 2) { // closing the last tab closes the window, which has its own button
      strip->addTab(m_tabs[i].id, std::move(tab), on);
      break;
    }
    Button* close = nullptr;
    tab->addChild(ui::button({
        .out = &close,
        .glyph = std::string("x"),
        .glyphSize = Tokens::sizeSymbolInline * s,
        .variant = ButtonVariant::Ghost,
        .tooltip = i18n::tr("file-browser.tab.close"),
        .radius = Tokens::spaceP20 * s / 2.0F,
        .width = Tokens::spaceP20 * s,
        .height = Tokens::spaceP20 * s,
        .onClick =
            [this, i] {
              DeferredCall::callLater([this, i, alive = std::weak_ptr<bool>(m_alive)] {
                if (!alive.expired()) {
                  closeTabAt(i);
                }
              });
            },
    }));
    close->setZIndex(1); // above the tab's input area
    strip->addTab(m_tabs[i].id, std::move(tab), on);
  }
  strip->addChild(ui::button({
      .glyph = std::string("plus"),
      .glyphSize = Tokens::sizeSymbolInline * s,
      .variant = ButtonVariant::Ghost,
      .tooltip = i18n::tr("file-browser.tab.new-tooltip"),
      .radius = Style::scaledRadius(Tokens::radiusR8, s),
      .width = Tokens::componentFilesTabAdd * s,
      .height = Tokens::sizeControlM * s,
      .onClick = [this] { DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
                   if (!alive.expired()) {
                     newTab();
                   }
                 }); },
  }));
  Box* line = nullptr;
  strip->addChild(ui::box({.out = &line, .fill = colorSpecFromRole(ColorRole::Accent),
                           .radius = Style::focusRingWidth * s / 2.0F, .width = Style::focusRingWidth * s,
                           .height = Tokens::sizeControlM * s, .visible = false, .participatesInLayout = false}));
  m_ui->tabLine = line;
  strip->built();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

std::optional<std::size_t> FileBrowser::markTabDrop(std::size_t from, std::optional<std::pair<float, float>> scene) {
  const Flex* strip = m_ui->tabStrip;
  std::optional<std::size_t> to;
  bool move = false;
  float x = 0.0F;
  float y = 0.0F;
  const float s = m_ui->scale;
  // Half a strip of slack above and below: a drag along the strip is rarely level.
  if (scene.has_value() && strip != nullptr && from < m_ui->tabs.size() &&
      [&] {
        (void)Node::mapFromScene(strip, scene->first, scene->second, x, y); // false off the strip, with x and y set
        return y > -strip->height() / 2.0F && y < strip->height() * 1.5F;
      }()) {
    std::size_t before = m_ui->tabs.size();
    for (std::size_t i = 0; i < m_ui->tabs.size(); ++i) {
      if (x < m_ui->tabs[i]->x() + m_ui->tabs[i]->width() / 2.0F) {
        before = i;
        break;
      }
    }
    to = before > from ? before - 1 : before;
    move = *to != from;
    if (move && m_ui->tabLine != nullptr) {
      const Node* next = before < m_ui->tabs.size() ? m_ui->tabs[before] : m_ui->tabs.back();
      const float edge = before < m_ui->tabs.size() ? next->x() : next->x() + next->width() + Tokens::spaceP4 * s;
      m_ui->tabLine->setPosition(edge - (Tokens::spaceP4 * s + m_ui->tabLine->width()) / 2.0F, next->y());
    }
  }
  if (m_ui->tabLine != nullptr) {
    m_ui->tabLine->setVisible(move);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
  return to;
}

void FileBrowser::tabMenu(std::size_t index, float sceneX, float sceneY) {
  if (!m_host.contextMenu || index >= m_tabs.size()) {
    return;
  }
  enum Id : std::int32_t { New = 1, Duplicate, ToWindow, Reopen, Close, CloseOthers };
  const bool several = m_tabs.size() > 1;
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = New, .label = i18n::tr("file-browser.tab.new"), .shortcut = "Ctrl+T", .glyph = "plus"});
  entries.push_back({.id = Duplicate, .label = i18n::tr("file-browser.tab.duplicate"), .glyph = "copy"});
  if (m_host.tabToWindow) {
    entries.push_back({.id = ToWindow, .label = i18n::tr("file-browser.tab.move-to-window"),
                       .enabled = several && !savedTab(index).folder.empty(), .glyph = "app-window"});
  }
  entries.push_back({.id = Reopen, .label = i18n::tr("file-browser.tab.reopen"), .shortcut = "Ctrl+Shift+T",
                     .enabled = canReopenTab(), .glyph = "history"});
  entries.push_back({.separator = true});
  entries.push_back({.id = Close, .label = i18n::tr("file-browser.tab.close"), .shortcut = "Ctrl+W", .enabled = several, .glyph = "x"});
  entries.push_back({.id = CloseOthers, .label = i18n::tr("file-browser.tab.close-others"), .enabled = several});
  kLog.debug("menu tab {}", index + 1);
  m_host.contextMenu(std::move(entries), sceneX, sceneY, [this, index](std::int32_t id) {
    switch (id) {
    case New:
      selectTab(index); // the new tab opens beside this one
      newTab();
      break;
    case Duplicate: duplicateTab(index); break;
    case ToWindow: moveTabToWindow(index); break;
    case Reopen: (void)reopenTab(); break;
    case Close: closeTabAt(index); break;
    case CloseOthers: closeOtherTabs(index); break;
    default: break;
    }
  });
}

void FileBrowser::pushHistory() {
  // The first listing of a browser has nothing to go back to.
  if (m_location.empty() && !m_listing.has_value()) {
    return;
  }
  m_back.push_back(current());
  m_forward.clear();
}

void FileBrowser::go(const fs::path& dir) { goSelecting(dir, {}); }

void FileBrowser::goSelecting(const fs::path& dir, std::vector<std::string> select) {
  if (!m_listing.has_value() && dir == m_location) {
    return;
  }
  pushHistory();
  navigate({.path = dir}, Motion::None, std::move(select));
}

void FileBrowser::jump(const fs::path& dir) {
  if (!m_listing.has_value() && dir == m_location) {
    return;
  }
  pushHistory();
  navigate({.path = dir}, Motion::None);
}

void FileBrowser::showListing(Listing listing) {
  if (m_listingId == listing.id && m_listing.has_value()) {
    m_listing = std::move(listing);
    // The new listing's page and banner may differ (a status page that changed): build them again.
    if (!m_listing->pageOfRows) {
      m_ui->cur().customId.clear();
    }
    m_ui->cur().bannerId.clear();
    refreshRows();
    return;
  }
  pushHistory();
  navigate({.path = m_location, .listing = std::move(listing)}, Motion::None);
}

void FileBrowser::back() {
  if (m_back.empty()) {
    return;
  }
  m_forward.push_back(current());
  HistoryEntry target = std::move(m_back.back());
  m_back.pop_back();
  // Back to an ancestor puts the cursor on the child we came through.
  std::vector<std::string> select;
  if (!target.listing.has_value() && !m_listing.has_value()) {
    const fs::path rel = m_location.lexically_relative(target.path);
    if (!rel.empty() && rel != "." && *rel.begin() != "..") {
      select.push_back(rel.begin()->string());
    }
  }
  navigate(std::move(target), Motion::None, std::move(select));
}

void FileBrowser::forward() {
  if (m_forward.empty()) {
    return;
  }
  m_back.push_back(current());
  HistoryEntry target = std::move(m_forward.back());
  m_forward.pop_back();
  navigate(std::move(target), Motion::None);
}

void FileBrowser::up() {
  if (m_listing.has_value() || !m_location.has_relative_path()) {
    return;
  }
  // The folder we came from gets the cursor.
  goSelecting(m_location.parent_path(), {m_location.filename().string()});
}

void FileBrowser::navigate(HistoryEntry target, Motion motion, std::vector<std::string> select) {
  if (m_viewBeforeSearch.has_value()) { // leaving search results: the folder view comes back first
    m_searchViewSwitch = true;
    const View back = *m_viewBeforeSearch;
    m_viewBeforeSearch.reset();
    setView(back);
    m_searchViewSwitch = false;
  }
  m_awaitsLocation = false;
  m_fallback.reset();
  m_location = std::move(target.path);
  m_listing = std::move(target.listing);
  // The folder's own view is read on a worker; the listing is revealed once it is applied.
  m_viewRead.cancel();
  m_folderView.reset();
  m_viewChosen = 0;
  if (!m_listing.has_value() && m_host.viewFor) {
    m_folderView.emplace();
    readFolderView();
  }
  if (m_listing.has_value() && m_listing->sort.has_value()) {
    m_sort = *m_listing->sort;
    m_sort.foldersFirst = m_behavior.foldersFirst;
  }
  m_searchRows.clear();
  m_searchText.clear();
  if (!m_filter.empty()) { // a filter belongs to the folder it was typed in
    m_filter.clear();
    if (m_ui->searchField != nullptr) {
      m_ui->searchField->setValue({});
    }
    showChips();
  }
  if (m_ui->searchField != nullptr) {
    m_ui->searchField->setPlaceholder(i18n::tr(
        "file-browser.search.placeholder", "name",
        m_listing.has_value() ? m_listing->title : m_location.filename().string()
    ));
  }
  m_listingId = m_listing.has_value() ? m_listing->id : std::string();
  refreshChips();
  m_navigateAt = m_listing.has_value() ? std::chrono::steady_clock::time_point{} : std::chrono::steady_clock::now();
  m_listedLogged = false;
  m_expanded.clear();
  m_rowMarks.clear();
  m_selected.clear();
  m_anchor.reset();
  m_cursor.reset();
  m_openedSelection.clear();
  m_pendingSelect = {.names = std::move(select), .opened = true};
  m_typeAhead.reset();
  m_pendingMotion = motion;
  m_skeletonTimer.stop();
  kLog.debug("location {}", Private{m_listing.has_value() ? m_listingId : m_location.string()});
  attachModel();
  if (m_ui->pathBar != nullptr) {
    syncPathBar();
  }
  refreshSidebar();
  if (m_tabs.size() > 1 || m_tabsAlways) {
    refreshTabs();
  }
  notifyChanged();
}

void FileBrowser::attachModel() {
  ++m_namesRevision;
  m_statHoldSince = {}; // a stat hold belongs to the model it held: the new folder's sizes start their own 2 s
  m_allStats.reset();
  m_modelView.reset();
  m_modelEdits.reset();
  m_model.reset();
  if (m_listing.has_value()) {
    present(m_pendingMotion);
    return;
  }
  m_model = FileModel::open(m_location, m_watcher);
  // A file still being written (a download, a recording) changes every batch: its preview decodes once it has been
  // quiet for a second, not on every change.
  // Ahead of the view: whoever the view tells of new names reads the new namesRevision.
  m_modelEdits = m_model->subscribe([this, dir = m_location](const FileModel::Change& change) {
    if (!change.statOnly) {
      ++m_namesRevision;
    }
    if (m_options.thumbnails == nullptr || change.modified.empty()) {
      return;
    }
    for (const std::string& name : change.modified) {
      m_staleThumbs.insert((dir / name).string());
    }
    m_staleTimer.start(std::chrono::seconds(1), [this] {
      for (const std::string& path : std::exchange(m_staleThumbs, {})) {
        m_options.thumbnails->reload(path);
      }
    });
  });
  m_modelView = std::make_unique<FileModelView>(m_model, m_sort, m_options.showHidden);
  m_modelView->setChangedCallback([this] { onModelChanged(); });
  m_modelView->setRowsPatchedCallback([this](std::span<const std::size_t> rows) { onRowsPatched(rows); });
  if (m_model->status() != FileModel::Status::Loading && !m_folderView.has_value()) {
    present(m_pendingMotion);
    return;
  }
  // Keep the old listing on screen until the new one and its view land; a slow one gets a skeleton after 200 ms.
  m_waiting = true;
  m_skeletonTimer.start(kSkeletonDelay, [this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired() || !m_waiting) {
      return;
    }
    // The skeleton takes the old listing's place; the new listing then crossfades in over it (M17).
    m_pendingMotion = Motion::Fade;
    showSkeleton(true);
  });
}

void FileBrowser::onRowsPatched(std::span<const std::size_t> rows) {
  // In place only while m_rows is exactly the model view's rows: no listing, expansion, search, kind filter or groups.
  const bool kindFilter = m_searchKind != SearchKind::All && (!m_filter.empty() || m_ui->searchFocused);
  const bool grouped = m_group != FileGroupBy::None && m_options.view != View::Columns;
  if (m_model == nullptr || m_model->status() != FileModel::Status::Ready || m_waiting || m_skeletonShown ||
      m_listing.has_value() || (expandable() && !m_expanded.empty()) || searchingHost() || kindFilter || grouped ||
      m_rows.size() != m_modelView->rows().size() || m_ui->cur().rows.size() != m_rows.size()) {
    onModelChanged();
    return;
  }
  logLoadTimes(!rows.empty());
  Page& page = m_ui->cur();
  const auto& view = m_modelView->rows();
  // Of a row's stat the rest of the window shows only what a selected row, the gallery and the columns take from it.
  bool told = rows.empty() || !m_model->statPending() || m_options.view == View::Gallery || m_options.view == View::Columns;
  for (const std::size_t r : rows) {
    told = told || m_selected.contains(view[r]->name);
    m_rows[r] = view[r];
    page.rows[r] = view[r];
    if (page.icons != nullptr) {
      page.icons->notifyItemChanged(r);
      page.list->notifyItemChanged(r);
    }
  }
  if (told) {
    refreshChrome();
    notifyChanged();
  }
}

void FileBrowser::updateStatDemand(bool selecting) {
  // A big folder stats only its visible rows; these need every row: date and size groups, the gallery's days, the
  // Recent filter and the selection's total size.
  const bool groups = (m_group == FileGroupBy::Date || m_group == FileGroupBy::Size) && m_options.view != View::Columns;
  const bool recent = m_searchKind == SearchKind::Recent && (!m_filter.empty() || m_ui->searchFocused);
  const bool need = m_model != nullptr && m_model->statPending() &&
                    (groups || recent || m_options.view == View::Gallery || selecting);
  m_allStats = need ? (m_allStats != nullptr ? m_allStats : m_model->needAllStats()) : nullptr;
}

void FileBrowser::logLoadTimes(bool rowsStatted) {
  // tests/e2e/files_speed.sh reads these: names listed, then every stat read (FB-SPEED budgets).
  if (m_navigateAt != std::chrono::steady_clock::time_point{}) {
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_navigateAt).count();
    if (!m_listedLogged) {
      m_listedLogged = true;
      kLog.debug("listed {} in {:.1f} ms", m_model->entries().size(), ms);
    }
    // A big folder stats only its visible rows: the first of them counts as statted.
    if (!m_model->statPending() || rowsStatted) {
      kLog.debug("statted {} in {:.1f} ms", m_model->entries().size(), ms);
      m_navigateAt = {};
    }
  }
}

void FileBrowser::onModelChanged() {
  if (m_model == nullptr || m_model->status() == FileModel::Status::Loading) {
    return;
  }
  if (m_waiting && m_model->relisting()) {
    return; // the pending reveal waits for the new listing, not for a change to the old one
  }
  if (fallBack()) {
    return;
  }
  if (m_folderView.has_value()) {
    if (!m_folderView->arrived || m_applyingView) {
      return; // the first drawn listing already has the folder's view
    }
    applyFolderView();
  }
  logLoadTimes();
  if (m_waiting) {
    present(m_pendingMotion);
    return;
  }
  if (m_skeletonShown && m_skeletonHeld) {
    return; // the hold timer presents
  }
  // Size and date sorts hold stat-only updates, so rows do not jump while sizes arrive (FB-SPEED). Structural
  // changes (a new count, a state change) always show, and a stat that never ends (a hung mount) holds 2 s at most.
  const bool statSort = m_sort.key == FileSortKey::Size || m_sort.key == FileSortKey::Modified ||
                        m_sort.key == FileSortKey::Added;
  const bool structural = m_modelView == nullptr || m_modelView->rows().size() != m_rows.size()
      || m_model->status() != FileModel::Status::Ready;
  if (m_model->statPending() && statSort && !structural) {
    const auto now = std::chrono::steady_clock::now();
    if (m_statHoldSince == std::chrono::steady_clock::time_point{}) {
      m_statHoldSince = now;
    }
    if (now - m_statHoldSince < std::chrono::seconds(2)) {
      return;
    }
  }
  m_statHoldSince = {};
  refreshRows();
}

void FileBrowser::wantStat(const std::shared_ptr<const FileInfo>& row, std::size_t index) {
  if (m_model == nullptr || !m_model->statPending()) {
    return;
  }
  if (row->pendingStat) {
    m_statWanted.push_back(row);
  }
  m_statShown = m_statShown ? std::pair{std::min(m_statShown->first, index), std::max(m_statShown->second, index)}
                            : std::pair{index, index};
  if (m_statPosted) {
    return;
  }
  m_statPosted = true;
  // The cells bound in one frame are the viewport: ask for their stat first, in one call, and then for the rows a
  // scroll brings next, so that those are filled in once.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired()) {
      return;
    }
    m_statPosted = false;
    auto rows = std::exchange(m_statWanted, {});
    const auto shown = std::exchange(m_statShown, std::nullopt);
    if (m_model == nullptr || !shown) {
      return;
    }
    constexpr std::size_t kAhead = 96;
    for (std::size_t i = 1; i <= kAhead; ++i) {
      if (shown->second + i < m_rows.size() && m_rows[shown->second + i]->pendingStat) {
        rows.push_back(m_rows[shown->second + i]);
      }
      if (i <= shown->first && shown->first - i < m_rows.size() && m_rows[shown->first - i]->pendingStat) {
        rows.push_back(m_rows[shown->first - i]);
      }
    }
    if (!rows.empty()) {
      m_model->prioritizeStat(rows);
    }
  });
}

void FileBrowser::present(Motion motion) {
  const bool loaded = m_listing.has_value() || (m_model != nullptr && m_model->status() != FileModel::Status::Loading);
  if (loaded) {
    m_waiting = false;
    m_skeletonTimer.stop();
    if (m_skeletonShown && m_skeletonHeld) {
      return; // the hold timer presents
    }
    // A shown skeleton stays on the outgoing page until its fade ends (hideOut clears it), so no frame is blank.
    const bool skeleton = m_skeletonShown;
    m_skeletonShown = false;
    m_skeletonHoldTimer.stop();
    if (skeleton && motion == Motion::None) {
      clearSkeleton(m_ui->cur());
    }
  }
  m_pendingMotion = Motion::None;
  if (m_options.view == View::Columns || m_options.view == View::Gallery) {
    motion = Motion::None; // the columns view scrolls; the Gallery swaps the photo
  }
  Ui& ui = *m_ui;
  if (motion != Motion::None && ui.stage != nullptr && ui.stageWidth > 0.0F) {
    // The current page becomes the outgoing one; the other page takes the new listing.
    Page& out = ui.cur();
    out.iconsAdapter->setLive(false);
    out.listAdapter->setLive(false);
    ui.current = 1 - ui.current;
  }
  Page& in = ui.cur();
  in.iconsAdapter->setLive(true);
  in.listAdapter->setLive(true);
  in.iconsScroll = {};
  in.listScroll = {};
  refreshRows();
  if (in.icons != nullptr) { // another folder: its rows do not move from the places of the last one's
    in.icons->settleItems();
    in.list->settleItems();
    in.iconsAdapter->dropBefore();
    in.listAdapter->dropBefore();
    m_animations.cancel(in.emptyAnim); // the whole page fades
    in.empty->setOpacity(1.0F);
  }

  Page& out = ui.other();
  const std::uint64_t gen = ++m_presentGen;
  const auto animateOpacity = [this](Page& page, float from, float to, const Tokens::Spring& spring,
                                     std::string_view label, std::function<void()> done) {
    page.opacity = from;
    MotionTraceLabel trace(label);
    page.fadeAnim = m_animations.drive(
        page.fadeAnim, from, to, Style::spring(spring),
        [&page](float v) {
          page.opacity = v;
          if (page.root != nullptr) {
            page.root->setOpacity(v);
          }
        },
        std::move(done), page.root
    );
  };
  // Only the latest navigation hides its outgoing page: an older one's callback would hit a page in use.
  const auto hideOut = [this, gen] {
    if (gen != m_presentGen) {
      return;
    }
    Page& gone = m_ui->other();
    m_animations.cancel(gone.fadeAnim);
    gone.fadeAnim = 0;
    gone.opacity = 1.0F;
    if (gone.root == nullptr) {
      return;
    }
    gone.root->setPosition(0.0F, 0.0F);
    gone.root->setOpacity(1.0F);
    gone.root->setVisible(false);
    clearSkeleton(gone);
    gone.rows.clear();
    gone.iconsAdapter->dropBefore();
    gone.listAdapter->dropBefore();
    gone.icons->notifyDataChanged();
    gone.list->notifyDataChanged();
  };

  if (in.root != nullptr) {
    in.root->setVisible(true);
    in.root->setHitTestVisible(true);
    in.root->setZIndex(1);
  }
  // The outgoing page stays drawn until its fade ends but takes no input from now.
  if (out.root != nullptr && &out != &in) {
    out.root->setHitTestVisible(false);
  }
  if (motion == Motion::None || out.root == nullptr || in.root == nullptr) {
    m_animations.cancel(in.fadeAnim);
    in.fadeAnim = 0;
    in.opacity = 1.0F;
    if (in.root != nullptr) {
      in.root->setPosition(0.0F, 0.0F);
      in.root->setOpacity(1.0F);
    }
    if (out.root != nullptr && &out != &in && !m_waiting) {
      hideOut();
    }
  } else {
    in.root->setPosition(0.0F, 0.0F);
    // The opaque incoming page fades in over the outgoing one, which stays as it is: one picture blends into the next.
    out.root->setZIndex(0);
    animateOpacity(in, 0.0F, 1.0F, Tokens::springFade, "files.page.in", hideOut);
  }
  refreshChrome();
  notifyChanged();
}

void FileBrowser::showEmpty(Page& page, bool show, bool replacesRows) {
  if (page.empty->visible() == show) {
    return;
  }
  page.empty->setVisible(show);
  m_animations.cancel(page.emptyAnim);
  page.emptyAnim = 0;
  const bool fades = show && replacesRows;
  page.empty->setOpacity(fades ? 0.0F : 1.0F);
  if (fades) {
    page.emptyAnim = m_animations.drive(
        0, 0.0F, 1.0F, Style::spring(Tokens::springFade), [empty = page.empty](float v) { empty->setOpacity(v); }, {},
        page.empty
    );
  }
}

void FileBrowser::clearSkeleton(Page& page) {
  if (page.skeleton == nullptr) {
    return;
  }
  page.skeleton->setVisible(false);
  while (!page.skeleton->children().empty()) {
    (void)page.skeleton->removeChild(page.skeleton->children().back().get());
  }
  const bool showRows = page.status.empty();
  page.empty->setVisible(!showRows);
  page.icons->setVisible(showRows && (m_options.view == View::Icons || m_ui->viewAnim != 0));
  page.listBox->setVisible(showRows && (m_options.view == View::List || m_ui->viewAnim != 0));
}

void FileBrowser::showSkeleton(bool show) {
  Page& page = m_ui->cur();
  m_skeletonShown = show;
  if (show && !m_skeletonHeld) {
    m_skeletonHeld = true;
    m_skeletonHoldTimer.start(kSkeletonHold, [this, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return;
      }
      m_skeletonHeld = false;
      if (!m_waiting) {
        present(Motion::Fade);
      } else {
        m_pendingMotion = Motion::Fade;
      }
    });
  }
  if (!show) {
    m_skeletonHeld = false;
    m_skeletonHoldTimer.stop();
  }
  if (page.skeleton == nullptr) {
    return;
  }
  page.skeleton->setVisible(show);
  while (!page.skeleton->children().empty()) {
    (void)page.skeleton->removeChild(page.skeleton->children().back().get());
  }
  if (!show) {
    return;
  }
  const float s = m_ui->scale;
  const float pad = kContentPad * s;
  const float w = std::max(m_ui->stageWidth, 1.0F);
  if (m_options.view == View::Icons) {
    const float cw = FileIconCell::cellWidth(m_iconSize, s);
    const float ch = FileIconCell::cellHeight(m_iconSize, s);
    const float g = kIconGap * s;
    const auto cols = static_cast<std::size_t>(std::max(1.0F, std::floor((w - 2.0F * pad + g) / (cw + g))));
    for (std::size_t i = 0; i < cols * 3; ++i) {
      page.skeleton->addChild(ui::box({
          .fill = colorSpecFromRole(ColorRole::Fill1),
          .radius = Style::scaledRadius(Tokens::radiusR8, s),
          .width = cw,
          .height = ch,
          .configure =
              [=](Box& b) {
                b.setPosition(pad + static_cast<float>(i % cols) * (cw + g), pad + static_cast<float>(i / cols) * (ch + g));
              },
      }));
    }
  } else {
    const float rh = std::ceil(Tokens::sizeRowCompact * s);
    for (std::size_t i = 0; i < 8; ++i) {
      const float y = (kListHeader + 1.0F) * s + static_cast<float>(i) * rh + 10.0F * s;
      for (const auto& [x, bw] : {std::pair{Tokens::spaceP16, 0.40F}, std::pair{0.62F, 0.14F}, std::pair{0.82F, 0.10F}}) {
        const float left = x < 1.0F ? w * x : x * s;
        page.skeleton->addChild(ui::box({
            .fill = colorSpecFromRole(ColorRole::Fill1),
            .radius = Style::scaledRadius(Tokens::radiusR4, s),
            .width = w * bw,
            .height = Tokens::spaceP12 * s,
            .configure = [=](Box& b) { b.setPosition(left, y); },
        }));
      }
    }
  }
  if (show) {
    page.icons->setVisible(false);
    page.listBox->setVisible(false);
    page.empty->setVisible(false);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

// ---- rows ---------------------------------------------------------------------------------------------------------

FileModel::Status FileBrowser::status() const {
  if (m_listing.has_value()) {
    return FileModel::Status::Ready;
  }
  return m_model != nullptr ? m_model->status() : FileModel::Status::Loading;
}

void FileBrowser::refreshRows() {
  if (m_listing.has_value()) {
    auto rows = m_listing->rows;
    std::ranges::stable_sort(rows, [this](const auto& a, const auto& b) { return FileModelView::before(*a, *b, m_sort); });
    if (!m_options.showHidden) {
      std::erase_if(rows, [](const auto& r) { return r->hidden; });
    }
    if (!m_filter.empty()) {
      const std::string needle = TypeAhead::fold(m_filter);
      std::erase_if(rows, [&](const auto& r) { return TypeAhead::fold(r->displayName()).find(needle) == std::string::npos; });
    }
    m_rows = std::move(rows);
  } else {
    if (!m_waiting) { // while a listing loads, the old rows stay on screen
      m_rows = m_modelView != nullptr ? m_modelView->rows() : std::vector<std::shared_ptr<const FileInfo>>{};
      if (expandable() && !m_expanded.empty()) {
        // Expanded folders list their items after them; a row name is its path relative to the location.
        std::vector<std::shared_ptr<const FileInfo>> rows;
        const std::function<void(const std::vector<std::shared_ptr<const FileInfo>>&, const std::string&)> add =
            [&](const std::vector<std::shared_ptr<const FileInfo>>& level, const std::string& prefix) {
              for (const auto& row : level) {
                std::shared_ptr<const FileInfo> shown = row;
                if (!prefix.empty()) {
                  auto copy = std::make_shared<FileInfo>(*row);
                  copy->setNameKeepLabel(prefix + row->name);
                  shown = copy;
                }
                rows.push_back(shown);
                if (const auto it = m_expanded.find(shown->name); shown->isDir && it != m_expanded.end()) {
                  add(it->second.view->rows(), shown->name + "/");
                }
              }
            };
        add(m_rows, {});
        m_rows = std::move(rows);
        kLog.debug("expanded rows {}", m_rows.size());
      }
    }
  }
  if (searchingHost()) {
    addSearchRows();
  }
  if (m_searchKind != SearchKind::All && (!m_filter.empty() || m_ui->searchFocused)) {
    std::erase_if(m_rows, [this](const auto& r) { return !matchesKind(*r, m_searchKind); });
  }
  if (!m_selected.empty()) {
    std::set<std::string> kept;
    for (const auto& row : m_rows) {
      if (m_selected.contains(row->name)) {
        kept.insert(row->name);
      }
    }
    m_selected = std::move(kept);
  }
  if (!m_filter.empty()) {
    kLog.debug("filter \"{}\" shows {}", Private{m_filter}, m_rows.size());
  }
  groupRows();

  Page& page = m_ui->cur();
  const auto before = std::make_shared<const std::vector<std::shared_ptr<const FileInfo>>>(std::move(page.rows));
  page.rows = m_rows;
  if (!m_pressName.empty()) {
    m_pressIndex = indexOf(m_pressName);
  }
  const FileModel::Status st = status();
  const bool answerDue = searchingHost() && m_searchText != m_filter; // "No results" waits for the answer
  page.status = answerDue && (st == FileModel::Status::Ready || st == FileModel::Status::Loading) ? ""
      : st == FileModel::Status::Denied           ? "denied"
      : st == FileModel::Status::Missing          ? "missing"
      : st == FileModel::Status::Error            ? "error"
      : st == FileModel::Status::Ready && m_rows.empty() && !(m_listing.has_value() && m_listing->page && m_filter.empty()) ? "empty"
                                                  : "";
  syncCustomPage(page);
  if (page.icons != nullptr && page.custom != nullptr) {
    page.empty->setVisible(false);
    page.icons->setVisible(false);
    page.listBox->setVisible(false);
    page.iconsAdapter->dropBefore();
    page.listAdapter->dropBefore();
  } else if (page.icons != nullptr) {
    std::vector<std::size_t> starts;
    starts.reserve(page.groups.size());
    for (const auto& group : page.groups) {
      starts.push_back(group.first);
    }
    page.icons->setSections(starts, Tokens::componentFilesGroupHeader * m_ui->scale);
    page.list->setSections(std::move(starts), std::ceil(Tokens::sizeRowCompact * m_ui->scale));
    const bool showRows = page.status.empty() && !m_skeletonShown;
    showEmpty(page, !page.status.empty() && !m_skeletonShown, !before->empty());
    const auto show = [&](VirtualGridView& grid, FileItemAdapter& adapter, Node& box, View view) {
      const bool wasShown = box.visible();
      box.setVisible(showRows && (m_options.view == view || m_ui->viewAnim != 0));
      grid.notifyItemsChanged();
      if (wasShown && box.visible()) {
        adapter.keepBefore(before);
      } else {
        grid.settleItems(); // the rows of another view or of an empty page: nothing to move from
        adapter.dropBefore();
      }
    };
    show(*page.icons, *page.iconsAdapter, *page.icons, View::Icons);
    show(*page.list, *page.listAdapter, *page.listBox, View::List);
    const auto setEmpty = [&](std::string glyph, std::string title, std::string body, bool searchAll = false,
                              const EmptyPage* hosts = nullptr) {
      std::string key = std::format("{}\n{}\n{}\n{}\n{}", glyph, title, body, searchAll, hosts != nullptr ? hosts->action : "");
      if (key == page.emptyKey) {
        return;
      }
      page.emptyKey = std::move(key);
      if (page.emptyState != nullptr) {
        (void)page.empty->removeChild(page.emptyState);
      }
      std::unique_ptr<Node> action;
      if (searchAll) {
        // The wider search shows another empty view or none: it starts after the click returns.
        action = ui::button({.text = i18n::tr("file-browser.search.home"), .fontSize = Tokens::typeBody.size * m_ui->scale, .controlHeight = Tokens::sizeControlM * m_ui->scale,
                             .variant = ButtonVariant::Default, .onClick = [this] {
                               DeferredCall::callLaterIfAlive(m_alive, [this] { setSearchScope(SearchScope::Everywhere); });
                             }});
      } else if (hosts != nullptr && !hosts->action.empty()) {
        action = ui::button({.text = hosts->action, .fontSize = Tokens::typeBody.size * m_ui->scale, .controlHeight = Tokens::sizeControlM * m_ui->scale,
                             .variant = ButtonVariant::Default, .onClick = [this, run = hosts->run] {
                               DeferredCall::callLaterIfAlive(m_alive, run);
                             }});
      }
      std::unique_ptr<Node> picture;
      if (hosts != nullptr && !hosts->title.empty()) {
        picture = std::make_unique<PlaceIcon>(hosts->art, Tokens::componentEmptySymbol * m_ui->scale);
      }
      page.emptyState = page.empty->addChild(ui::emptyState({.glyph = std::move(glyph), .picture = std::move(picture), .title = std::move(title), .body = std::move(body),
                                                             .action = std::move(action), .scale = m_ui->scale}));
    };
    if (page.status == "empty" && !m_filter.empty()) {
      setEmpty("search", i18n::tr("file-browser.empty.no-results", "query", m_filter),
               searchingEverywhere() ? i18n::tr("file-browser.empty.searched-home")
               : searchingHost()     ? i18n::tr("file-browser.empty.searched-inside", "name", title())
                                     : i18n::tr("file-browser.empty.searched", "name", title()),
               m_host.search && !searchingEverywhere());
    } else if (const auto hosts = m_host.emptyPage && !m_listing.has_value() && (page.status == "empty" || page.status == "error")
                   ? m_host.emptyPage(m_location, page.status == "error")
                   : std::nullopt) {
      setEmpty(hosts->art, hosts->title, hosts->body, false, &*hosts);
    } else if (page.status == "empty") {
      setEmpty(m_listingId == "trash" ? "trash" : "folder", i18n::tr(m_listingId == "trash" ? "file-browser.empty.trash" : "file-browser.empty.folder"),
               m_listing.has_value() || !m_ui->showEmptyDropHint ? std::string() : i18n::tr("file-browser.empty.drop"));
    } else if (page.status == "denied") {
      setEmpty("lock", i18n::tr("file-browser.empty.no-permission"), i18n::tr("file-browser.empty.no-permission-detail"));
    } else if (page.status == "missing") {
      setEmpty("folder-off", i18n::tr("file-browser.empty.missing"),
               i18n::tr("file-browser.empty.missing-detail", "name", m_location.filename().string()));
    } else if (page.status == "error") {
      setEmpty("alert-triangle", i18n::tr("file-browser.empty.unreadable"), m_model != nullptr ? m_model->error() : std::string());
    }
  }
  if (VirtualGridView* column = m_options.view == View::Columns ? m_columns->currentGrid() : nullptr) {
    column->notifyItemsChanged();
  }

  if (m_rename.has_value() && !indexOf(m_rename->name).has_value() && !m_rename->busy) {
    cancelRename();
  }
  if (!m_renamePending.empty() && st != FileModel::Status::Loading && !m_waiting) {
    if (const auto index = indexOf(m_renamePending)) {
      m_renamePending.clear();
      m_selected = {m_rows[*index]->name};
      m_anchor = m_rows[*index]->name;
      setCursor(*index, true);
      startRename(*index, false);
    }
  }
  if (!m_pendingSelect.names.empty() && st != FileModel::Status::Loading && !m_waiting) { // the old rows are not theirs
    const auto pending = std::exchange(m_pendingSelect, {});
    if (pending.opened) {
      m_openedSelection = {pending.names.begin(), pending.names.end()};
    }
    selectMatching(pending.names, pending.exact);
    if (const auto photo = std::exchange(m_pendingGallery, {}); !photo.empty()) {
      (void)openInGallery(m_location / photo);
    }
    return;
  }
  refreshChrome();
  notifyChanged();
}

void FileBrowser::groupRows() {
  Page& page = m_ui->cur();
  std::vector<std::pair<std::size_t, std::string>> groups;
  if (m_group != FileGroupBy::None && m_options.view != View::Columns && !searchingHost() && !m_rows.empty()) {
    GDateTime* now = g_date_time_new_now_local();
    GDateTime* midnight = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
                                                g_date_time_get_day_of_month(now), 0, 0, 0.0);
    const std::int64_t midnightNs = g_date_time_to_unix(midnight) * 1000000000LL;
    const int year = g_date_time_get_year(now);
    g_date_time_unref(midnight);
    g_date_time_unref(now);
    std::vector<GroupKey> keys;
    keys.reserve(m_rows.size());
    for (const auto& row : m_rows) {
      const FileInfo& info = *row;
      constexpr int kLast = 1 << 20; // rows whose stat has not come yet, untagged rows
      switch (m_group) {
      case FileGroupBy::Kind:
        keys.push_back(kindGroup(info));
        break;
      case FileGroupBy::Date:
        keys.push_back(info.pendingStat ? GroupKey{kLast, i18n::tr("file-browser.group.other")} : dateGroup(info, midnightNs, year));
        break;
      case FileGroupBy::Size:
        keys.push_back(info.pendingStat && !info.isDir ? GroupKey{kLast, i18n::tr("file-browser.group.other")} : sizeGroup(info));
        break;
      case FileGroupBy::Tags: {
        const auto tag = m_host.tagOf ? m_host.tagOf(pathOf(info)) : std::nullopt;
        keys.push_back(tag.has_value() ? GroupKey{tag->first, tag->second} : GroupKey{kLast, i18n::tr("file-browser.group.no-tags")});
        break;
      }
      case FileGroupBy::None:
        break;
      }
    }
    std::vector<std::size_t> order(m_rows.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
      order[i] = i;
    }
    // Stable: the sort order stays inside each group. Tags of equal rank (unlisted) group by name.
    std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b) {
      return keys[a].rank != keys[b].rank ? keys[a].rank < keys[b].rank : keys[a].label < keys[b].label;
    });
    std::vector<std::shared_ptr<const FileInfo>> rows;
    rows.reserve(m_rows.size());
    std::string log;
    for (const std::size_t i : order) {
      if (groups.empty() || groups.back().second != keys[i].label) {
        groups.emplace_back(rows.size(), keys[i].label);
        log += (log.empty() ? "" : ", ") + keys[i].label;
      }
      rows.push_back(m_rows[i]);
    }
    m_rows = std::move(rows);
    kLog.debug("groups {}", Private{log});
  }
  page.groups = std::move(groups);
}

bool FileBrowser::ownPageShown() const {
  return m_ui->cur().custom != nullptr && !(m_listing.has_value() && m_listing->pageOfRows && m_options.view == View::Gallery);
}

void FileBrowser::syncCustomPage(Page& page) {
  if (page.root == nullptr) {
    return;
  }
  // A typed query shows its results in place of the page (This PC).
  const bool wanted = m_listing.has_value() && m_listing->page && m_filter.empty();
  if (!(wanted && page.customId == m_listing->id && page.custom != nullptr)) {
    if (page.custom != nullptr) {
      (void)page.root->removeChild(page.custom);
      page.custom = nullptr;
      kLog.debug("page {} hidden", page.customId);
      page.customId.clear();
    }
    if (wanted) {
      page.custom = page.root->addChild(m_listing->page(m_ui->scale));
      page.customId = m_listing->id;
      kLog.debug("page {} shown", page.customId);
    }
  }
  const bool bannerWanted = m_listing.has_value() && m_listing->banner;
  if (bannerWanted && page.bannerId == m_listing->id && page.banner != nullptr) {
    return;
  }
  if (page.banner != nullptr) {
    (void)page.root->removeChild(page.banner);
    page.banner = nullptr;
    page.bannerId.clear();
  }
  if (bannerWanted) {
    page.banner = page.root->addChild(m_listing->banner(m_ui->scale));
    page.banner->setZIndex(3);
    page.bannerId = m_listing->id;
  }
}

void FileBrowser::redrawPages() {
  const Page& page = m_ui->cur();
  if (page.icons != nullptr) {
    page.icons->notifyDataChanged();
    page.list->notifyDataChanged();
  }
  if (VirtualGridView* column = m_options.view == View::Columns ? m_columns->currentGrid() : nullptr) {
    column->notifyDataChanged();
  }
  rebindPages();
}

void FileBrowser::rebindPages() {
  if (VirtualGridView* column = m_options.view == View::Columns ? m_columns->currentGrid() : nullptr) {
    column->notifyStateChanged();
  }
  if (m_options.view == View::Gallery && m_ui->gallery != nullptr) {
    m_ui->gallery->markLayoutDirty(); // a thumbnail arrived
  }
  const Page& page = m_ui->cur();
  if (page.icons != nullptr) {
    page.icons->notifyStateChanged();
    page.list->notifyStateChanged();
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::syncListHeader() {
  Ui& ui = *m_ui;
  Page& page = ui.cur();
  static constexpr std::array kKeys{FileSortKey::Name, FileSortKey::Modified, FileSortKey::Size, FileSortKey::Kind};
  static constexpr std::array kNames{"file-browser.column.name", "file-browser.column.date-modified", "file-browser.column.size",
                                     "file-browser.column.kind"};
  const bool where = searchingHost();
  const FileListRow::Columns cols =
      FileListRow::columnsFor(ui.stageWidth > 0.0F ? ui.stageWidth : 1000.0F, ui.scale, where, m_listColumns, m_listLayout.get());
  if (const auto order = m_listLayout != nullptr ? m_listLayout->order : ListColumnLayout{}.order;
      page.listHeader != nullptr && order != page.headerOrder) {
    page.headerOrder = order;
    for (std::size_t i = 0; i < order.size(); ++i) {
      page.listHeader->insertChildAt(2 + i, page.listHeader->removeChild(page.columnHeader(order[i]))); // after Name and Where
    }
  }
  for (std::uint8_t c = 0; c < ListColumnLayout::kCount; ++c) {
    if (Button* b = page.columnHeader(c); b != nullptr) {
      b->setPadding(0.0F, 0.0F, 0.0F, FileListRow::leadPad(c, cols, m_listLayout.get(), ui.scale));
    }
  }
  const std::array<float, 4> widths{0.0F, cols.date, cols.size, cols.kind};
  const std::array<float, 3> extra{cols.dimensions, cols.duration, cols.artist};
  for (std::size_t c = 0; c < extra.size(); ++c) {
    if (Button* b = page.extraHeaders[c]; b != nullptr) {
      b->setVisible(extra[c] > 0.0F);
      b->setParticipatesInLayout(extra[c] > 0.0F);
      b->setMinWidth(extra[c]);
      b->setMaxWidth(extra[c]);
    }
  }
  if (page.whereHeader != nullptr) {
    page.whereHeader->setVisible(where);
    page.whereHeader->setParticipatesInLayout(where);
    page.whereHeader->setMinWidth(cols.where);
    page.whereHeader->setMaxWidth(cols.where);
  }
  for (std::size_t c = 0; c < kKeys.size(); ++c) {
    Button* b = page.sortButtons[c];
    if (b == nullptr) {
      continue;
    }
    const bool active = m_sort.key == kKeys[c];
    const std::string name = i18n::tr(kNames[c]);
    b->setText(active ? std::format("{} {}", name, m_sort.descending ? "↓" : "↑") : name);
    if (c > 0) {
      b->setVisible(widths[c] > 0.0F);
      b->setParticipatesInLayout(widths[c] > 0.0F);
      b->setMinWidth(widths[c]);
      b->setMaxWidth(widths[c]);
    }
  }
}

void FileBrowser::refreshChrome() {
  syncColumns();
  syncGallery();
  Ui& ui = *m_ui;
  const float s = ui.scale;
  refreshViewSwitch();
  const bool selecting = !m_selected.empty();
  updateStatDemand(selecting);
  if (ui.zoom != nullptr) {
    const bool zoom = !ui.pathBarAbove && m_options.view == View::Icons && !selecting;
    ui.zoom->setVisible(zoom);
    ui.zoom->setParticipatesInLayout(zoom);
  }
  // Split panes show their own paths; the bar they share holds the status.
  const bool ownCrumbs = ui.crumbRow != nullptr && ui.crumbs;
  if (ui.selChip != nullptr) {
    const bool chip = selecting && !ui.pathBarAbove;
    ui.selChip->setVisible(chip);
    ui.selGrow->setVisible(chip || ui.pathInHeader || ownCrumbs);
    if (ui.pathRow != nullptr && !ui.pathInHeader) {
      ui.pathRow->setVisible(!chip && !ownCrumbs);
    }
    ui.selCount->setText(i18n::tr("file-browser.selected", "count", m_selected.size()));
  }
  syncListHeader();

  refreshPath();
  if (ownCrumbs) {
    // Mockup .crumb: 500 12 label_2, 12 px chevrons; the last part 600 label_1, accent text in the active pane.
    while (!ui.crumbRow->children().empty()) {
      (void)ui.crumbRow->removeChild(ui.crumbRow->children().back().get());
    }
    const auto parts = m_listing.has_value() ? std::vector<std::pair<std::string, fs::path>>{{m_listing->title, {}}}
                                             : pathSegments(m_location, m_behavior.fullPath);
    for (std::size_t i = 0; i < parts.size(); ++i) {
      const bool last = i + 1 == parts.size();
      if (i > 0) {
        ui.crumbRow->addChild(ui::glyph({.glyph = std::string("chevron-right"), .glyphSize = Tokens::sizeSymbolInline * s,
                                         .color = colorSpecFromRole(ColorRole::Label2)}));
      }
      ui.crumbRow->addChild(ui::label({
          .text = parts[i].first,
          .fontSize = Style::fontSizeCaption * s,
          .fontWeight = last ? FontWeight::SemiBold : FontWeight::Medium,
          .color = colorSpecFromRole(!last ? ColorRole::Label2 : m_crumbAccent ? ColorRole::AccentText : ColorRole::Label1),
          .maxLines = 1,
      }));
    }
  }
  if (ui.status != nullptr && ui.cur().custom != nullptr) {
    ui.status->setText({});
  } else if (ui.status != nullptr) {
    std::string text = i18n::trp("file-browser.items", static_cast<long>(m_rows.size()));
    if (selecting) {
      std::uint64_t bytes = 0;
      for (const auto& row : m_rows) {
        bytes += m_selected.contains(row->name) ? row->size : 0;
      }
      text = bytes > 0 ? formatFileSize(bytes) : std::string();
    } else if (!m_listing.has_value()) {
      readFreeSpace();
      if (m_freeFor == m_location && m_free.has_value()) {
        text += " · " + i18n::tr("file-browser.free", "size", formatFileSize(*m_free));
      }
      if (m_model != nullptr && m_model->status() == FileModel::Status::Ready && !m_model->live()) {
        text += " · " + i18n::tr("file-browser.not-live");
      }
    }
    if (!m_statusNote.empty() && !selecting) {
      text += "   " + m_statusNote;
    }
    if (!m_statusSuffix.empty()) {
      text += "   " + m_statusSuffix;
    }
    ui.status->setText(text);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::refreshPath() {
  Ui& ui = *m_ui;
  if (ui.pathRow == nullptr) {
    return;
  }
  // A selection change keeps the parts: only another place or scale builds them again.
  std::pair<std::string, float> key{m_listing.has_value() ? "listing:" + m_listing->title : m_location.string(), ui.scale};
  if (ui.pathShown == key) {
    return;
  }
  ui.pathShown = std::move(key);
  const float s = ui.scale;
  const bool header = ui.pathInHeader;
  auto* field = header ? static_cast<HeaderPath*>(ui.pathRow) : nullptr;
  while (!ui.pathRow->children().empty()) {
    (void)ui.pathRow->removeChild(ui.pathRow->children().back().get());
  }
  ui.segments.clear();
  ui.chevrons.clear();
  if (field != nullptr) {
    field->forget();
  }
  const float fontSize = (header ? Style::fontSizeBody : Style::fontSizeCaption) * s;
  if (m_listing.has_value()) {
    auto title = ui::label({.text = m_listing->title, .fontSize = fontSize,
                            .fontWeight = header ? FontWeight::SemiBold : FontWeight::Medium,
                            .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End});
    if (header) {
      auto pad = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s});
      pad->addChild(std::move(title));
      ui.pathRow->addChild(std::move(pad));
    } else {
      ui.pathRow->addChild(std::move(title));
    }
    return;
  }
  const ColorSpec clear = clearColorSpec();
  const auto partColors = [&clear](ColorRole ink, bool lit) {
    const Button::ButtonStateColors rest{.bg = clear, .border = clear, .label = colorSpecFromRole(ink)};
    Button::ButtonStateColors over = rest;
    over.bg = colorSpecFromRole(ColorRole::Fill1);
    return Button::ButtonPalette{.normal = rest, .hover = lit ? over : rest, .pressed = rest, .disabled = rest};
  };
  // A press on a part may end in a navigation that builds the path again: every action runs after the callback.
  const auto later = [this](std::function<void()> run) {
    DeferredCall::callLater([run = std::move(run), alive = std::weak_ptr<bool>(m_alive)] {
      if (!alive.expired()) {
        run();
      }
    });
  };
  const auto segments = pathSegments(m_location, m_behavior.fullPath);
  if (field != nullptr) {
    Button* more = nullptr;
    ui.pathRow->addChild(ui::button({
        .out = &more,
        .text = std::string("…"),
        .fontSize = fontSize,
        .variant = ButtonVariant::Ghost,
        .customPalette = partColors(ColorRole::Label2, true),
        .tooltip = i18n::tr("file-browser.path.above"),
        .paddingH = Tokens::spaceP4 * s,
        .radius = Style::scaledRadius(Tokens::radiusR4, s),
        .height = Tokens::sizeControlS * s,
    }));
    more->setOnClick([this, more] { foldedMenu(more); });
    field->more = more;
  }
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const bool last = i + 1 == segments.size();
    const fs::path& dir = segments[i].second;
    if (i > 0 && !header) {
      ui.pathRow->addChild(ui::glyph({.glyph = std::string("chevron-right"), .glyphSize = Tokens::sizeSymbolInline * s,
                                      .color = colorSpecFromRole(ColorRole::Label1)}));
    }
    Button* part = nullptr;
    ui.pathRow->addChild(ui::button({
        .out = &part,
        .text = segments[i].first,
        .fontSize = fontSize,
        .variant = ButtonVariant::Ghost,
        .customPalette = partColors(last ? ColorRole::Label1 : ColorRole::Label2, !last || (header && m_host.pathTyped)),
        .paddingH = Tokens::spaceP4 * s,
        .radius = Style::scaledRadius(Tokens::radiusR4, s),
        .height = Tokens::sizeControlS * s,
        .onClick = [this, later, dir, last] {
          if (!last) {
            later([this, dir] { go(dir); });
          } else if (m_ui->pathInHeader && m_host.pathTyped) {
            m_host.pathTyped({}); // a long path leaves no empty end to click
          }
        },
    }));
    if (Label* label = part->label(); label != nullptr) {
      label->setFontWeight(header && last ? FontWeight::SemiBold : FontWeight::Medium);
    }
    ui.segments.emplace_back(part, dir);
    if (field == nullptr) {
      continue;
    }
    field->parts.push_back(part);
    part->setOnRightClickWithPointer(
        [this, dir](float x, float y, std::uint32_t, std::uint32_t) { partMenu(dir, x, y); });
    // Middle click opens the part in a new tab, as on a folder in the view.
    part->setOnMiddleClick([this, later, dir] { later([this, dir] { openPathInNewTab(dir); }); });
    if (last) {
      continue;
    }
    Button* chevron = nullptr;
    ui.pathRow->addChild(ui::button({
        .out = &chevron,
        .glyph = std::string("chevron-right"),
        .glyphSize = Tokens::sizeSymbolInline * s,
        .variant = ButtonVariant::Ghost,
        .customPalette = partColors(ColorRole::Label2, true),
        .tooltip = i18n::tr("file-browser.path.folders-in", "name", segments[i].first),
        .paddingH = 0.0F,
        .radius = Style::scaledRadius(Tokens::radiusR4, s),
        .width = Tokens::spaceP20 * s,
        .height = Tokens::sizeControlS * s,
    }));
    chevron->setOnClick([this, dir, child = segments[i + 1].second, chevron] { subfolderMenu(dir, child, chevron); });
    chevron->setTabStop(false); // Tab walks the parts; the menu is a shortcut for the pointer
    field->chevrons.push_back(chevron);
    ui.chevrons.emplace_back(chevron, dir);
  }
}

void FileBrowser::partMenu(const fs::path& dir, float sceneX, float sceneY) {
  if (!m_host.contextMenu) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = 0, .label = i18n::tr("file-browser.open"), .enabled = dir != m_location, .glyph = "folder-open"});
  constexpr std::int32_t kOpenIn = 10;
  if (m_host.openInEntry) {
    entries.push_back(m_host.openInEntry(dir, kOpenIn));
  } else {
    entries.push_back({.id = 1, .label = i18n::tr("file-browser.tab.open-in"), .glyph = "plus"});
  }
  if (m_host.copyPath) {
    entries.push_back({.separator = true});
    entries.push_back({.id = 2, .label = i18n::tr("file-browser.path.copy"), .glyph = "copy"});
  }
  m_host.contextMenu(std::move(entries), sceneX, sceneY, [this, dir](std::int32_t id) {
    if (id == 0) {
      go(dir);
    } else if (id == 1) {
      openPathInNewTab(dir);
    } else if (id == 2) {
      m_host.copyPath(dir);
    } else if (id >= kOpenIn) {
      m_host.openIn(dir, id - kOpenIn);
    }
  });
}

void FileBrowser::foldedMenu(const Node* anchor) {
  const std::size_t hidden = m_ui->pathFolded ? m_ui->pathFolded() : 0;
  if (hidden == 0 || !m_host.contextMenu) {
    return;
  }
  const auto segments = pathSegments(m_location, m_behavior.fullPath);
  std::vector<ContextMenuControlEntry> entries;
  std::vector<fs::path> dirs;
  for (std::size_t i = std::min(hidden, segments.size()); i-- > 0;) { // the nearest folder first
    entries.push_back({.id = static_cast<std::int32_t>(dirs.size()), .label = segments[i].first, .glyph = "folder"});
    dirs.push_back(segments[i].second);
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(anchor, x, y);
  m_host.contextMenu(std::move(entries), x, y + anchor->height(), [this, dirs = std::move(dirs)](std::int32_t id) {
    if (id >= 0 && static_cast<std::size_t>(id) < dirs.size()) {
      go(dirs[static_cast<std::size_t>(id)]);
    }
  });
}

void FileBrowser::subfolderMenu(const fs::path& dir, const fs::path& child, const Node* anchor) {
  if (!m_host.contextMenu) {
    return;
  }
  // The names are read on a worker: a folder on a hung mount must not freeze the window. The place is taken now, as
  // the path may be built again before they are in.
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(anchor, x, y);
  y += anchor->height();
  BlockingPool::instance().run(dir, [this, dir, child, x, y, hidden = m_options.showHidden, from = m_location,
                                     alive = std::weak_ptr<bool>(m_alive)] {
    constexpr std::size_t kRead = 16384; // entries looked at
    constexpr std::size_t kShown = 500;
    std::vector<std::string> names;
    std::error_code ec;
    std::size_t read = 0;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && read++ < kRead; it.increment(ec)) {
      std::error_code entry; // its own code: a broken link must not end the walk
      std::string name = it->path().filename().string();
      if ((hidden || !name.starts_with('.')) && it->is_directory(entry)) {
        names.push_back(std::move(name));
      }
    }
    std::ranges::sort(names, [](const std::string& a, const std::string& b) {
      const std::string foldedA = TypeAhead::fold(a);
      const std::string foldedB = TypeAhead::fold(b);
      return foldedA != foldedB ? foldedA < foldedB : a < b;
    });
    names.resize(std::min(names.size(), kShown));
    DeferredCall::callLater([this, dir, child, x, y, from, names = std::move(names), alive]() mutable {
      if (alive.expired() || m_location != from) {
        return; // the window went elsewhere while the folder was read
      }
      std::vector<ContextMenuControlEntry> entries;
      for (std::size_t i = 0; i < names.size(); ++i) {
        entries.push_back({.id = static_cast<std::int32_t>(i), .label = names[i], .checkmark = true,
                           .toggleState = dir / names[i] == child ? 1 : 0, .ellipsize = TextEllipsize::Middle});
      }
      if (entries.empty()) {
        entries.push_back({.id = -1, .label = i18n::tr("file-browser.path.no-folders"), .enabled = false});
      }
      kLog.debug("path menu {} {}", dir.string(), names.size());
      m_host.contextMenu(std::move(entries), x, y, [this, dir, names = std::move(names)](std::int32_t id) {
        if (id >= 0 && static_cast<std::size_t>(id) < names.size()) {
          go(dir / names[static_cast<std::size_t>(id)]);
        }
      });
    });
  });
}

void FileBrowser::readFreeSpace() {
  const auto now = std::chrono::steady_clock::now();
  if (m_freePending || (m_freeFor == m_location && now - m_freeAt < std::chrono::seconds(5))) {
    return;
  }
  m_freePending = true;
  BlockingPool::instance().run(m_location, [this, dir = m_location, alive = std::weak_ptr<bool>(m_alive)] {
    const auto free = freeBytes(dir);
    DeferredCall::callLater([this, dir, free, alive] {
      if (alive.expired()) {
        return;
      }
      m_freePending = false;
      const bool changed = m_freeFor != dir || m_free != free;
      m_freeFor = dir;
      m_free = free;
      m_freeAt = std::chrono::steady_clock::now();
      if (changed || dir != m_location) {
        refreshChrome();
      }
    });
  });
}

void FileBrowser::setStatusNote(std::string note) {
  if (note != m_statusNote) {
    m_statusNote = std::move(note);
    refreshChrome();
  }
}

void FileBrowser::setStatusSuffix(std::string suffix) {
  if (suffix == m_statusSuffix) {
    return;
  }
  m_statusSuffix = std::move(suffix);
  refreshChrome();
}

void FileBrowser::setCrumbAccent(bool accent) {
  if (accent == m_crumbAccent) {
    return;
  }
  m_crumbAccent = accent;
  refreshChrome();
}

std::string FileBrowser::title() const {
  if (m_listing.has_value()) {
    return m_listing->title;
  }
  if (m_location == fs::path(g_get_home_dir())) {
    return homeName();
  }
  return m_location.has_filename() ? m_location.filename().string() : m_location.string();
}

fs::path FileBrowser::pathOf(const FileInfo& info) const {
  const fs::path name(info.name);
  return name.is_absolute() ? name : m_location / name;
}

std::vector<fs::path> FileBrowser::selectedPaths() const {
  std::vector<fs::path> out;
  for (const auto& row : m_rows) {
    if (m_selected.contains(row->name)) {
      out.push_back(pathOf(*row));
    }
  }
  return out;
}

std::vector<std::shared_ptr<const FileInfo>> FileBrowser::selectedRows() const {
  std::vector<std::shared_ptr<const FileInfo>> out;
  for (const auto& row : m_rows) {
    if (m_selected.contains(row->name)) {
      out.push_back(row);
    }
  }
  return out;
}

std::optional<std::size_t> FileBrowser::indexOf(const std::string& name) const {
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    if (m_rows[i]->name == name) {
      return i;
    }
  }
  return std::nullopt;
}

// A listing's rows are named by their whole path, a folder's by their file name: the path finds either.
std::optional<std::size_t> FileBrowser::indexOfPath(const fs::path& path) const {
  const auto it = std::ranges::find_if(m_rows, [&](const auto& row) {
    return std::string_view(row->name).ends_with(path.filename().native()) && pathOf(*row) == path;
  });
  return it != m_rows.end() ? std::optional(static_cast<std::size_t>(it - m_rows.begin())) : std::nullopt;
}

std::optional<std::size_t> FileBrowser::cursorIndex() const {
  return m_cursor.has_value() ? indexOf(*m_cursor) : std::nullopt;
}

bool FileBrowser::rowEnabled(const FileInfo& info) const {
  return info.isDir || !m_options.enabled || m_options.enabled(info);
}

VirtualGridView* FileBrowser::activeGrid() const {
  const Page& page = m_ui->pages[m_ui->current];
  switch (m_options.view) {
  case View::Icons:
    return page.icons;
  case View::List:
    return page.list;
  case View::Columns:
    return m_columns->currentGrid();
  case View::Gallery:
    return page.icons; // hidden; the Gallery keeps the icons' order and cursor
  }
  return page.list;
}

void FileBrowser::syncGallery() {
  if (m_options.view != View::Gallery || m_ui->gallery == nullptr) {
    return;
  }
  const auto lower = [](std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
  };
  // Live Photos: a video with an image's name (IMG_0412.HEIC + IMG_0412.MOV) is that photo's motion, not an item.
  // A listing holds several folders, and phones count their names again in each: the folder is part of the key.
  const auto key = [&lower](const fs::path& p) { return (p.parent_path() / lower(p.stem().string())).string(); };
  std::map<std::string, fs::path> pairedVideo; // key -> video
  std::set<std::string> imageStems;
  for (const auto& row : m_rows) {
    const fs::path p = pathOf(*row);
    if (row->contentType.starts_with("image/")) {
      imageStems.insert(key(p));
    } else if (row->contentType.starts_with("video/")) {
      pairedVideo.emplace(key(p), p);
    }
  }
  std::erase_if(pairedVideo, [&](const auto& entry) { return !imageStems.contains(entry.first); });
  std::vector<fs::path> items;
  std::vector<FileGallery::ItemInfo> info;
  std::size_t current = 0;
  const auto cursor = cursorIndex();
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    const std::string& type = m_rows[i]->contentType;
    if (!type.starts_with("image/") && !type.starts_with("video/")) {
      continue;
    }
    const fs::path p = pathOf(*m_rows[i]);
    const std::string stem = key(p);
    if (type.starts_with("video/") && pairedVideo.contains(stem)) {
      continue;
    }
    if (cursor == i) {
      current = items.size();
    }
    FileGallery::ItemInfo item;
    item.video = type.starts_with("video/");
    const std::int64_t when = m_sort.key == FileSortKey::Added ? m_rows[i]->addedNs : m_rows[i]->mtimeNs;
    const std::time_t t = static_cast<std::time_t>(when / 1'000'000'000);
    std::tm local{};
    if (localtime_r(&t, &local) != nullptr) {
      item.day = (local.tm_year + 1900) * 1000 + local.tm_yday;
      item.time = t;
    }
    if (const auto video = pairedVideo.find(stem); video != pairedVideo.end()) {
      item.motion = true;
      item.motionVideo = video->second;
    } else if (type == "image/jpeg") {
      // Google motion photos carry the video inside the JPEG; their names say so (PXL_….MP.jpg, MVIMG_….jpg).
      const std::string name = lower(p.filename().string());
      item.motion = name.ends_with(".mp.jpg") || name.starts_with("mvimg_");
    }
    items.push_back(p);
    info.push_back(std::move(item));
  }
  if (!cursor.has_value() && !m_galleryItems.empty() && !items.empty()) {
    // The photo in view went away (deleted, renamed): the next one takes its place, or the one before at the end.
    const std::map<fs::path, std::size_t> left = [&] {
      std::map<fs::path, std::size_t> out;
      for (std::size_t i = 0; i < items.size(); ++i) {
        out.emplace(items[i], i);
      }
      return out;
    }();
    const auto here = m_galleryItems.begin() + static_cast<std::ptrdiff_t>(std::min(m_galleryCurrent, m_galleryItems.size() - 1));
    const auto stays = [&](const fs::path& p) { return left.contains(p); };
    if (const auto next = std::find_if(here, m_galleryItems.end(), stays); next != m_galleryItems.end()) {
      current = left.at(*next);
    } else if (const auto before = std::find_if(std::reverse_iterator(here), m_galleryItems.rend(), stays);
               before != m_galleryItems.rend()) {
      current = left.at(*before);
    }
  }
  if (items == m_galleryItems && current == m_galleryCurrent) {
    return;
  }
  m_galleryItems = items;
  m_galleryCurrent = current;
  kLog.debug("gallery {} of {}", items.empty() ? 0 : current + 1, items.size());
  m_ui->gallery->setItems(std::move(items), current, std::move(info));
  // The keys, menus and details pane act on the selection: it holds the photo in view.
  if (!m_galleryItems.empty() &&
      std::ranges::none_of(selectedPaths(), [this](const fs::path& p) { return p == m_galleryItems[m_galleryCurrent]; })) {
    galleryStep(0);
  }
}

// A click may have cleared the selection while the photo stays in view: the actions select it again.
void FileBrowser::galleryAction(std::string_view action, float sceneX, float sceneY) {
  if (!m_host.galleryAction || m_galleryItems.empty()) {
    return;
  }
  galleryStep(0);
  m_host.galleryAction(action, sceneX, sceneY);
}

void FileBrowser::showInGallery(const std::string& name) {
  if (status() == FileModel::Status::Loading || m_waiting) {
    m_pendingGallery = name;
    selectNames({name});
    return;
  }
  selectNames({name});
  (void)openInGallery(m_location / name);
}

bool FileBrowser::openInGallery(const fs::path& file) {
  if (m_options.view == View::Gallery || (m_listing.has_value() && !m_listing->activatable)) {
    return false;
  }
  const auto index = indexOfPath(file);
  if (!index.has_value()) {
    return false;
  }
  const bool photo = m_rows[*index]->contentType.starts_with("image/");
  if (!photo && !(m_listing.has_value() && m_listing->pageOfRows)) {
    return false; // videos open in the Player; from the photo library they play here
  }
  select(*index, 0);
  m_galleryTransient = true;
  setView(View::Gallery);
  if (!photo && m_ui->gallery != nullptr) {
    m_ui->gallery->togglePlay();
  }
  return true;
}

void FileBrowser::leaveGallery() {
  if (m_host.leaveGallery && m_host.leaveGallery()) {
    return;
  }
  setView(m_beforeGallery == View::Gallery ? View::Icons : m_beforeGallery);
}

void FileBrowser::galleryVideoProgress(bool playing, float progress, const std::string& time) {
  if (m_ui != nullptr && m_ui->gallery != nullptr) {
    m_ui->gallery->setVideoProgress(playing, progress, time);
  }
}

void FileBrowser::galleryVideoEnded() {
  if (m_ui != nullptr && m_ui->gallery != nullptr) {
    m_ui->gallery->videoEnded();
  }
}

bool FileBrowser::editPhoto(std::shared_ptr<PhotoEditor::Session> session) {
  if (m_options.view != View::Gallery || m_ui == nullptr || m_ui->gallery == nullptr) {
    return false;
  }
  m_ui->gallery->beginEdit(session);
  return m_ui->gallery->editing() == session;
}

std::shared_ptr<PhotoEditor::Session> FileBrowser::photoEdit() const {
  return m_ui != nullptr && m_ui->gallery != nullptr ? m_ui->gallery->editing() : nullptr;
}

void FileBrowser::syncPhotoEdit() {
  if (m_ui != nullptr && m_ui->gallery != nullptr) {
    m_ui->gallery->syncEdit();
  }
}

void FileBrowser::endPhotoEdit() {
  if (m_ui != nullptr && m_ui->gallery != nullptr) {
    m_ui->gallery->endEdit();
  }
}

bool FileBrowser::photoEditKey(const KeyboardEvent& event) {
  return m_ui != nullptr && m_ui->gallery != nullptr && m_ui->gallery->editKey(event);
}

float FileBrowser::galleryBottom() const {
  return m_options.view == View::Gallery && m_ui != nullptr && m_ui->gallery != nullptr ? m_ui->gallery->bottomControl() : 0.0F;
}

void FileBrowser::refreshGallery(bool info) {
  if (m_ui != nullptr && m_ui->gallery != nullptr) {
    if (info) {
      m_ui->gallery->reloadInfo();
    }
    m_ui->gallery->refresh();
  }
}

void FileBrowser::galleryStep(int delta) {
  const auto next = static_cast<std::ptrdiff_t>(m_galleryCurrent) + delta;
  if (next < 0 || next >= static_cast<std::ptrdiff_t>(m_galleryItems.size())) {
    return;
  }
  if (const auto index = indexOfPath(m_galleryItems[static_cast<std::size_t>(next)])) {
    m_selected = {m_rows[*index]->name};
    m_anchor = m_rows[*index]->name;
    setCursor(*index, false);
    refreshChrome();
    notifyChanged();
  }
}

void FileBrowser::syncColumns() {
  if (m_options.view != View::Columns || m_listing.has_value() || m_location.empty()) {
    return;
  }
  const FileInfo* single = nullptr;
  if (m_selected.size() == 1) {
    if (const auto index = indexOf(*m_selected.begin())) {
      single = m_rows[*index].get();
    }
  }
  m_columns->update(m_location, single, m_sort, m_options.showHidden);
}

void FileBrowser::applyViewMix() {
  const bool icons = m_options.view == View::Icons;
  for (Page& page : m_ui->pages) {
    if (page.icons == nullptr) {
      continue;
    }
    page.icons->setOpacity(icons ? m_ui->viewMix : 1.0F - m_ui->viewMix);
    page.listBox->setOpacity(icons ? 1.0F - m_ui->viewMix : m_ui->viewMix);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::setView(View view) {
  chose(kChoseView);
  if (view == m_options.view) {
    return;
  }
  const auto own = [](View v) { return v == View::Columns || v == View::Gallery; };
  const bool fromOwn = own(m_options.view);
  if (m_options.view == View::Gallery) {
    // Leaving the Gallery ends its video and an unsaved edit, and forgets its zoom, card and slideshow.
    if (m_ui != nullptr && m_ui->gallery != nullptr) {
      m_ui->gallery->dropEdit();
    }
    if (m_host.galleryStopVideo) {
      m_host.galleryStopVideo();
    }
    *m_galleryState = {};
    if (m_ui != nullptr && m_ui->gallery != nullptr) {
      m_ui->gallery->detachState();
    }
  }
  if (view == View::Gallery) {
    m_beforeGallery = m_options.view;
  } else {
    m_galleryTransient = false;
  }
  m_options.view = view;
  if (view == View::Gallery && m_ui != nullptr && m_ui->gallery != nullptr) {
    m_ui->gallery->enter(m_galleryState);
    m_galleryItems.clear(); // the next sync hands the node its items again
  }
  static constexpr std::array kNames{"icons", "list", "columns", "gallery"};
  kLog.debug("view {}", kNames[static_cast<std::size_t>(view)]);
  if (m_host.viewChanged && !m_searchViewSwitch) {
    m_host.viewChanged(view);
  }
  // Before buildContent (a window applying the folder's saved view): the content is built in this view.
  if (m_ui == nullptr || m_ui->stage == nullptr) {
    saveView();
    return;
  }
  // The columns view and the Gallery are their own surfaces: they switch at once (no crossfade between unlike layouts).
  if (own(view) || fromOwn) {
    if (m_ui->viewAnim != 0) {
      m_animations.cancel(m_ui->viewAnim);
      m_ui->viewAnim = 0;
    }
    m_ui->viewMix = 1.0F;
    m_ui->cur().root->setVisible(!own(view));
    syncPathBar();
    syncColumns();
    syncGallery();
    refreshRows();
    applyViewMix();
    saveView();
    if (m_host.changed) {
      m_host.changed();
    }
    return;
  }
  // Icons and List switch at once too (Finder): a crossfade shows both layouts through each other.
  saveView();
  if (m_ui->viewAnim != 0) {
    m_animations.cancel(m_ui->viewAnim);
    m_ui->viewAnim = 0;
  }
  m_ui->viewMix = 1.0F;
  refreshRows();
  applyViewMix();
  if (const auto c = cursorIndex()) {
    setCursor(*c, true);
  }
  if (m_skeletonShown) {
    showSkeleton(true);
  }
  refreshChrome();
}

void FileBrowser::setSort(FileSortKey key) {
  FileSort sort = m_sort;
  if (sort.key == key) {
    sort.descending = !sort.descending;
  } else {
    sort.key = key;
    sort.descending = key == FileSortKey::Modified || key == FileSortKey::Size || key == FileSortKey::Added;
  }
  setSortOrder(sort);
}

FileBrowserViewState FileBrowser::viewState() const {
  return {.view = static_cast<std::uint8_t>(m_options.view), .iconSize = m_iconSize, .sort = m_sort,
          .showHidden = m_options.showHidden, .group = m_group, .extensions = m_extensions, .columns = m_listColumns};
}

void FileBrowser::setGroupBy(FileGroupBy group) {
  chose(kChoseGroup);
  if (group == m_group) {
    return;
  }
  m_group = group;
  static constexpr std::array kNames{"none", "kind", "date", "size", "tags"};
  kLog.debug("group by {}", kNames[static_cast<std::size_t>(group)]);
  refreshRows();
  saveView();
}

void FileBrowser::regroup() {
  if (m_group != FileGroupBy::None) {
    refreshRows();
  }
}

void FileBrowser::setShowExtensions(bool show) {
  chose(kChoseExtensions);
  if (show == m_extensions) {
    return;
  }
  m_extensions = show;
  kLog.debug("extensions {}", show ? "on" : "off");
  rebindPages();
  saveView();
}

void FileBrowser::setListColumns(std::uint8_t columns) {
  chose(kChoseColumns);
  if (columns == m_listColumns) {
    return;
  }
  m_listColumns = columns;
  kLog.debug("list columns {}", columns);
  syncListHeader();
  rebindPages();
  saveView();
}

void FileBrowser::setListLayout(const ListColumnLayout& layout) {
  if (layout == (m_listLayout != nullptr ? *m_listLayout : ListColumnLayout{})) {
    return;
  }
  m_listLayout = layout == ListColumnLayout{} ? nullptr : std::make_shared<const ListColumnLayout>(layout);
  syncListHeader();
  rebindPages();
}

void FileBrowser::columnsSettled() {
  const ListColumnLayout layout = m_listLayout != nullptr ? *m_listLayout : ListColumnLayout{};
  std::string text;
  for (const std::uint8_t column : layout.order) {
    text += std::format("{}{}:{:.0f}", text.empty() ? "" : " ", column, layout.width[column]);
  }
  kLog.debug("list layout {}", text);
  if (m_host.listLayoutChanged) {
    m_host.listLayoutChanged(layout);
  }
}

void FileBrowser::folderSizesChanged() {
  if (m_options.view == View::List) {
    rebindPages();
  }
}

// A drag of a column's title moves the column; a plain click still sorts.
void FileBrowser::wireColumnHeader(Page& page, std::uint8_t column) {
  struct Drag {
    bool down = false;
    bool moving = false;
    float from = 0.0F;
    std::size_t to = 0; // among the columns shown
  };
  auto drag = std::make_shared<Drag>();
  Button* button = page.columnHeader(column);
  const auto shown = [&page] {
    std::vector<std::uint8_t> out;
    for (const std::uint8_t c : page.headerOrder) {
      if (const Button* b = page.columnHeader(c); b->visible() && b->participatesInLayout()) {
        out.push_back(c);
      }
    }
    return out;
  };
  button->setOnPointerMotion([this, &page, drag, button, shown](float x, float) {
    if (!drag->down) {
      return;
    }
    if (!drag->moving && std::abs(x - drag->from) <= Style::dragStartThreshold * m_ui->scale) {
      return;
    }
    drag->moving = true;
    const float at = button->x() + x;
    drag->to = 0;
    for (const std::uint8_t c : shown()) {
      const Button* b = page.columnHeader(c);
      const float middle = b->x() + b->width() / 2.0F;
      drag->to += (Style::rtl() ? at < middle : at > middle) ? 1U : 0U;
    }
    showColumnLine(page, drag->to);
  });
  button->setOnPress([this, &page, drag, shown, column](float x, float, bool pressed) {
    if (pressed) {
      *drag = {.down = !searchingHost(), .from = x};
      m_headerDragged = false;
      return;
    }
    const bool moved = drag->moving;
    drag->down = drag->moving = false;
    if (!moved) {
      return;
    }
    m_headerDragged = true;
    showColumnLine(page, std::nullopt);
    const auto now = shown();
    ListColumnLayout layout = m_listLayout != nullptr ? *m_listLayout : ListColumnLayout{};
    std::vector<std::uint8_t> order(layout.order.begin(), layout.order.end());
    // Before the column that is there now; past the last one shown: right after it.
    const std::optional<std::uint8_t> next = drag->to < now.size() ? std::optional(now[drag->to]) : std::nullopt;
    if (next == column || (!next.has_value() && now.back() == column)) {
      return;
    }
    std::erase(order, column);
    order.insert(next.has_value() ? std::ranges::find(order, *next) : std::next(std::ranges::find(order, now.back())), column);
    std::ranges::copy(order, layout.order.begin());
    DeferredCall::callLater([this, layout, alive = std::weak_ptr<bool>(m_alive)] { // the button that moves is in this event
      if (!alive.expired()) {
        setListLayout(layout);
        columnsSettled();
      }
    });
  });
}

// The line between two columns takes a drag: it follows the pointer, so what one side gains the other gives. The name
// takes the rest of the row, so beside it only the column changes. A double click gives both their own width again.
void FileBrowser::addColumnGrips(Page& page, Flex& header) {
  const float s = m_ui->scale;
  header.addChild(ui::box({.out = &page.columnLine, .fill = colorSpecFromRole(ColorRole::Accent),
                           .radius = Style::focusRingWidth * s / 2.0F, .width = Style::focusRingWidth * s,
                           .height = Tokens::spaceP20 * s, .visible = false, .participatesInLayout = false}));
  for (std::uint8_t c = 0; c < ListColumnLayout::kCount; ++c) {
    wireColumnHeader(page, c);
    struct Drag {
      bool down = false;
      float from = 0.0F;
      float width = 0.0F;
      float nameRoom = 0.0F; // what the name can give
      std::optional<std::uint8_t> before;
      float beforeWidth = 0.0F;
      std::uint32_t pressed = 0; // when, for the double click
    };
    auto drag = std::make_shared<Drag>();
    auto grip = ui::inputArea({.out = &page.columnGrips[c], .cursorShape = CursorShape::ColResize, .focusable = false,
                               .width = Tokens::spaceP8 * s, .height = kListHeader * s, .zIndex = 1, .visible = false,
                               .participatesInLayout = false});
    grip->setOnPress([this, &page, drag, c](const InputArea::PointerData& d) {
      if (d.button != BTN_LEFT) {
        return;
      }
      const float scale = m_ui->scale;
      if (!d.pressed) {
        if (std::exchange(drag->down, false)) {
          columnsSettled();
        }
        return;
      }
      drag->before.reset();
      for (const std::uint8_t other : page.headerOrder) {
        if (other == c) {
          break;
        }
        drag->before = page.columnHeader(other)->visible() ? std::optional(other) : drag->before;
      }
      if (drag->pressed != 0 && d.time - drag->pressed < static_cast<std::uint32_t>(kDoubleClick.count())) {
        ListColumnLayout layout = m_listLayout != nullptr ? *m_listLayout : ListColumnLayout{};
        layout.width[c] = 0.0F;
        if (drag->before.has_value()) {
          layout.width[*drag->before] = 0.0F;
        }
        setListLayout(layout);
      }
      drag->pressed = d.time;
      drag->down = true;
      drag->from = d.sceneX;
      drag->width = page.columnHeader(c)->width() / scale;
      drag->beforeWidth = drag->before.has_value() ? page.columnHeader(*drag->before)->width() / scale : 0.0F;
      drag->nameRoom = std::max(0.0F, page.sortButtons[0]->width() - FileListRow::nameMin(scale)) / scale;
    });
    grip->setOnMotion([this, drag, c](const InputArea::PointerData& d) {
      if (!drag->down) {
        return;
      }
      const float moved = std::round((Style::rtl() ? drag->from - d.sceneX : d.sceneX - drag->from) / m_ui->scale);
      if (moved == 0.0F && m_listLayout == nullptr) {
        return;
      }
      ListColumnLayout layout = m_listLayout != nullptr ? *m_listLayout : ListColumnLayout{};
      const float most = std::max(0.0F, drag->width - kColumnMin);
      if (drag->before.has_value()) {
        const float by = std::clamp(moved, -std::max(0.0F, drag->beforeWidth - kColumnMin), most);
        layout.width[*drag->before] = drag->beforeWidth + by;
        layout.width[c] = drag->width - by;
      } else {
        layout.width[c] = drag->width - std::clamp(moved, -drag->nameRoom, most);
      }
      setListLayout(layout);
    });
    header.addChild(std::move(grip));
  }
}

void FileBrowser::placeColumnGrips(Page& page) {
  const bool on = !m_ui->sliding && m_ui->columnsFrom == nullptr && !searchingHost();
  for (std::uint8_t c = 0; c < page.columnGrips.size(); ++c) {
    InputArea* grip = page.columnGrips[c];
    const Button* b = page.columnHeader(c);
    if (grip == nullptr || b == nullptr) {
      continue;
    }
    grip->setVisible(on && b->visible() && b->participatesInLayout());
    grip->setPosition((Style::rtl() ? b->x() + b->width() : b->x()) - grip->width() / 2.0F, 0.0F);
  }
}

void FileBrowser::showColumnLine(Page& page, std::optional<std::size_t> at) {
  if (page.columnLine == nullptr) {
    return;
  }
  page.columnLine->setVisible(at.has_value());
  if (at.has_value()) {
    const bool rtl = Style::rtl();
    std::size_t i = 0;
    float x = 0.0F;
    for (const std::uint8_t c : page.headerOrder) {
      const Button* b = page.columnHeader(c);
      if (!b->visible() || !b->participatesInLayout()) {
        continue;
      }
      if (i == *at) {
        x = rtl ? b->x() + b->width() : b->x();
        break;
      }
      x = rtl ? b->x() : b->x() + b->width(); // past the last one: its far edge
      ++i;
    }
    const float clear = Tokens::spaceP4 * m_ui->scale; // of the title after it
    page.columnLine->setPosition((rtl ? x + clear : x - clear) - page.columnLine->width() / 2.0F, (page.listHeader->height() - page.columnLine->height()) / 2.0F);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::columnsMenu(float sceneX, float sceneY) {
  if (!m_host.contextMenu) {
    return;
  }
  static constexpr std::array<std::pair<const char*, std::uint8_t>, 3> kItems{
      {{"file-browser.column.dimensions", file_columns::kDimensions},
       {"file-browser.column.duration", file_columns::kDuration},
       {"file-browser.column.artist", file_columns::kArtist}}};
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.label = i18n::tr("file-browser.column.title"), .enabled = false, .header = true});
  for (const auto& [label, bit] : kItems) {
    entries.push_back({.id = bit, .label = i18n::tr(label), .checkmark = true, .toggleState = (m_listColumns & bit) != 0 ? 1 : 0});
  }
  constexpr std::int32_t kReset = 100;
  entries.push_back({.separator = true});
  entries.push_back({.id = kReset, .label = i18n::tr("file-browser.column.reset"), .enabled = m_listLayout != nullptr});
  kLog.debug("columns menu");
  m_host.contextMenu(std::move(entries), sceneX, sceneY, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
    if (!alive.expired() && id == kReset) {
      setListLayout({});
      columnsSettled();
    } else if (!alive.expired() && id > 0) {
      setListColumns(static_cast<std::uint8_t>(m_listColumns ^ static_cast<std::uint8_t>(id)));
    }
  });
}

void FileBrowser::wantMedia(const std::string& path) {
  if (m_mediaPending.contains(path)) {
    return;
  }
  m_mediaPending.insert(path);
  m_mediaWanted.push_back(path);
  if (m_mediaPosted) {
    return;
  }
  m_mediaPosted = true;
  // The rows bound in one frame are the viewport: one worker reads their headers, then the rows rebind once.
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      m_mediaPosted = false;
      startMediaWorker();
    }
  });
}

void FileBrowser::startMediaWorker() {
  // One worker at a time: a fast scroll queues paths for the next batch instead of starting thread after thread.
  if (m_mediaRunning || m_mediaWanted.empty()) {
    return;
  }
  m_mediaRunning = true;
  const std::vector<fs::path> files(m_mediaWanted.begin(), m_mediaWanted.end());
  BlockingPool::instance().run(files, [this, paths = std::exchange(m_mediaWanted, {}),
                                       alive = std::weak_ptr<bool>(m_alive)] {
    std::vector<std::pair<std::string, MediaText>> out;
    out.reserve(paths.size());
    for (const std::string& path : paths) {
      if (alive.expired()) {
        return; // the browser is gone: the rest is read for no one
      }
      const MediaInfo info = readMediaInfo(path);
      MediaText text;
      if (info.size) {
        text.dimensions = std::format("{} × {}", info.size->first, info.size->second);
      }
      if (info.seconds) {
        text.duration = formatDuration(*info.seconds);
      }
      text.artist = info.artist;
      out.emplace_back(path, std::move(text));
    }
    // `this` is only touched on the main loop, after the alive check.
    DeferredCall::callLater([this, alive, out = std::move(out)]() mutable {
      if (alive.expired()) {
        return;
      }
      m_mediaRunning = false;
      for (auto& [path, text] : out) {
        kLog.debug("media {} {}", Private{fs::path(path).filename().string()}, text.dimensions);
        m_mediaPending.erase(path);
        m_media.put(std::move(path), std::move(text));
      }
      rebindPages();
      startMediaWorker();
    });
  });
}

const Node* FileBrowser::viewOptionsAnchor() const { return m_ui->sortButton; }

bool FileBrowser::searchMode() const noexcept { return m_ui->searchMode; }

void FileBrowser::saveView() {
  if (m_applyingView || m_folderView.has_value() || m_galleryTransient || m_searchViewSwitch
      || m_viewBeforeSearch.has_value() || m_listing.has_value() || m_location.empty() || !m_host.viewSaved) {
    return;
  }
  m_host.viewSaved(m_location, viewState());
}

void FileBrowser::chose(std::uint8_t part) {
  if (m_applyingView || m_searchViewSwitch) {
    return;
  }
  if (m_folderView.has_value()) {
    m_viewChosen |= part;
  } else {
    m_viewRead.cancel(); // a reload's answer is older than this pick
  }
}

void FileBrowser::readFolderView() {
  BlockingPool::instance().run<std::optional<FileBrowserViewState>>(
      m_location, m_alive, [viewFor = m_host.viewFor, folder = m_location] { return viewFor(folder); },
      [this, ticket = m_viewRead.begin()](std::optional<FileBrowserViewState> stored) {
        if (!m_viewRead.current(ticket)) {
          return;
        }
        if (m_folderView.has_value()) {
          m_folderView = FolderView{.arrived = true, .stored = stored};
          onModelChanged();
        } else if (stored.has_value()) {
          applyReloadedView(*stored);
        }
      }
  );
}

void FileBrowser::applyFolderView() {
  const std::optional<FileBrowserViewState> stored = m_folderView->stored;
  const std::uint8_t chosen = m_viewChosen;
  if (stored.has_value()) {
    const auto take = [chosen](std::uint8_t part) { return (chosen & part) == 0; };
    const FileSort sortBefore = m_sort;
    const bool hiddenBefore = m_options.showHidden;
    m_applyingView = true;
    if (take(kChoseSort)) {
      m_sort = stored->sort;
      m_sort.foldersFirst = m_behavior.foldersFirst;
    }
    if (take(kChoseHidden)) {
      m_options.showHidden = stored->showHidden;
    }
    if (take(kChoseGroup)) {
      m_group = stored->group;
    }
    if (take(kChoseExtensions)) {
      m_extensions = stored->extensions;
    }
    if (take(kChoseColumns)) {
      m_listColumns = stored->columns;
    }
    if (take(kChoseIconSize)) {
      setIconSize(stored->iconSize);
    }
    // The columns view walks folders: each step keeps it (Finder), the other views follow the folder.
    const auto view = static_cast<View>(stored->view);
    if (!take(kChoseView)) {
      // A Gallery opened meanwhile returns to the folder's view.
      if (m_options.view == View::Gallery && m_beforeGallery != View::Columns && view != View::Gallery) {
        m_beforeGallery = view;
      }
    } else if (m_viewBeforeSearch.has_value()) { // search results show now: the view comes back after them
      if (*m_viewBeforeSearch != View::Columns) {
        m_viewBeforeSearch = view;
      }
    } else if (m_options.view != View::Columns) {
      setView(view);
    }
    if (m_modelView != nullptr) {
      if (m_sort.key != sortBefore.key || m_sort.descending != sortBefore.descending
          || m_sort.foldersFirst != sortBefore.foldersFirst) {
        m_modelView->setSort(m_sort);
      }
      if (m_options.showHidden != hiddenBefore) {
        m_modelView->setShowHidden(m_options.showHidden);
      }
    }
    m_applyingView = false;
  }
  m_folderView.reset();
  if (chosen != 0) {
    saveView(); // the picks join the folder's own view
  }
}

void FileBrowser::applyReloadedView(const FileBrowserViewState& view) {
  if (m_galleryTransient || !m_filter.empty()) {
    return;
  }
  m_applyingView = true;
  setSortOrder(view.sort);
  setShowHidden(view.showHidden);
  setGroupBy(view.group);
  setShowExtensions(view.extensions);
  setListColumns(view.columns);
  setIconSize(view.iconSize);
  setView(static_cast<View>(view.view));
  m_applyingView = false;
}

void FileBrowser::setBehavior(Behavior behavior) {
  if (behavior == m_behavior) {
    return;
  }
  const Behavior old = std::exchange(m_behavior, std::move(behavior));
  if (old.foldersFirst != m_behavior.foldersFirst) {
    m_sort.foldersFirst = m_behavior.foldersFirst; // not a view of the folder: nothing to save
    applySort();
  }
  if (old.fullPath != m_behavior.fullPath) {
    m_ui->pathShown.reset();
    refreshChrome();
  }
  if (old.hiddenPlaces != m_behavior.hiddenPlaces) {
    refreshSidebar();
  }
}

void FileBrowser::reloadView() {
  if (!m_listing.has_value() && m_host.viewFor && !m_location.empty()) {
    readFolderView();
  }
}

void FileBrowser::setSortOrder(FileSort sort) {
  chose(kChoseSort);
  m_sort = sort;
  m_sort.foldersFirst = m_behavior.foldersFirst;
  saveView();
  applySort();
}

void FileBrowser::applySort() {
  for (auto& [name, e] : m_expanded) {
    e.view->setSort(m_sort);
  }
  const auto start = std::chrono::steady_clock::now();
  if (m_modelView != nullptr) {
    m_modelView->setSort(m_sort);
  } else {
    refreshRows();
  }
  kLog.debug("sort took {:.2f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

void FileBrowser::setShowHidden(bool show) {
  chose(kChoseHidden);
  m_options.showHidden = show;
  saveView();
  for (auto& [name, e] : m_expanded) {
    e.view->setShowHidden(show);
  }
  if (m_modelView != nullptr) {
    m_modelView->setShowHidden(show);
  } else {
    refreshRows();
  }
}

void FileBrowser::setRowMarks(std::map<std::string, ColorSpec> marks) {
  m_rowMarks = std::move(marks);
  rebindPages();
}

void FileBrowser::setEmptyDropHintVisible(bool visible) {
  m_ui->showEmptyDropHint = visible;
}

void FileBrowser::setExtraPlaces(std::vector<Place> places) {
  m_options.extraPlaces = std::move(places);
  refreshSidebar();
}

void FileBrowser::setEnabledPredicate(std::function<bool(const FileInfo&)> enabled) {
  m_options.enabled = std::move(enabled);
  std::erase_if(m_selected, [this](const std::string& name) {
    const auto i = indexOf(name);
    return !i.has_value() || !rowEnabled(*m_rows[*i]);
  });
  rebindPages();
  refreshChrome();
  notifyChanged();
}

void FileBrowser::reload() {
  if (m_model != nullptr) {
    m_model->reload();
  }
}

void FileBrowser::notifyChanged() {
  // Changing the row set during a gesture invalidates the indices still used by the caller.
  // Navigation replaces the view; explicit Show Hidden changes also reset its exceptions.
  if (!m_pruneRevealPosted && m_modelView && !m_modelView->revealedHidden().empty() &&
      !std::ranges::includes(m_selected, m_modelView->revealedHidden())) {
    m_pruneRevealPosted = true;
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_pruneRevealPosted = false;
      if (!m_modelView || m_waiting || m_pendingSelect.exact || m_options.showHidden) {
        return;
      }
      auto keep = m_modelView->revealedHidden();
      if (std::erase_if(keep, [this](const auto& name) { return !m_selected.contains(name); })) {
        m_modelView->setRevealedHidden(std::move(keep));
      }
    });
  }
  if (m_host.changed) {
    m_host.changed();
  }
}

// ---- selection ----------------------------------------------------------------------------------------------------

void FileBrowser::select(std::size_t index, std::uint32_t modifiers) {
  if (index >= m_rows.size() || !rowEnabled(*m_rows[index])) {
    return;
  }
  m_openedSelection.clear();
  const std::string& name = m_rows[index]->name;
  const std::optional<std::size_t> anchor = m_anchor.has_value() ? indexOf(*m_anchor) : std::nullopt;
  if ((modifiers & KeyMod::Shift) != 0 && anchor.has_value()) {
    if ((modifiers & KeyMod::Ctrl) == 0) {
      m_selected.clear();
    }
    const auto [lo, hi] = std::minmax(*anchor, index);
    for (std::size_t i = lo; i <= hi; ++i) {
      if (rowEnabled(*m_rows[i])) {
        m_selected.insert(m_rows[i]->name);
      }
    }
  } else if ((modifiers & KeyMod::Ctrl) != 0) {
    if (m_selected.erase(name) == 0) {
      m_selected.insert(name);
    }
    m_anchor = name;
  } else {
    m_selected = {name};
    m_anchor = name;
  }
  setCursor(index, true);
  kLog.debug("cursor {} selected {}", Private{name}, m_selected.size());
  refreshChrome();
  notifyChanged();
}

void FileBrowser::keepCursorInView() {
  VirtualGridView* grid = activeGrid();
  const std::optional<std::size_t> index = m_cursor.has_value() ? indexOf(*m_cursor) : std::nullopt;
  float x = 0.0F;
  float y = 0.0F;
  if (grid == nullptr || !index.has_value() || !grid->absoluteAnchorForIndex(*index, x, y)) {
    return;
  }
  float left = 0.0F;
  float top = 0.0F;
  Node::absolutePosition(grid, left, top);
  if (y >= top && y < top + grid->height()) {
    grid->scrollToIndex(*index);
  }
}

void FileBrowser::setCursor(std::size_t index, bool scroll) {
  if (index >= m_rows.size()) {
    return;
  }
  m_cursor = m_rows[index]->name;
  if (scroll) {
    if (VirtualGridView* grid = activeGrid()) {
      grid->scrollToIndex(index);
    }
  }
  rebindPages();
}

void FileBrowser::revealNames(const std::vector<std::string>& names) {
  if (m_modelView && !m_options.showHidden) {
    std::set<std::string> hidden;
    for (const auto& name : names) {
      if (name.starts_with('.') && name != "." && name != ".." && !name.contains('/')) {
        hidden.insert(name);
      }
    }
    m_modelView->setRevealedHidden(std::move(hidden));
  }
  // A fresh download can reach ShowItems before the shared folder's next watch batch.
  if (m_model != nullptr && m_model->status() != FileModel::Status::Loading &&
      (m_model->status() != FileModel::Status::Ready ||
       std::ranges::any_of(names, [this](const auto& name) { return m_model->find(name) == nullptr; }))) {
    m_waiting = true;
    m_pendingMotion = Motion::None;
    m_model->reload();
  }
  selectMatching(names, true);
}

void FileBrowser::setSelection(std::set<std::string> names) {
  m_selected = std::move(names);
  m_anchor = m_selected.empty() ? std::nullopt : std::optional(*m_selected.begin());
  m_cursor = m_anchor;
  notifyChanged();
}

void FileBrowser::selectNames(const std::vector<std::string>& names) { selectMatching(names, false); }

void FileBrowser::selectMatching(const std::vector<std::string>& names, bool exact) {
  if (status() == FileModel::Status::Loading || m_waiting) {
    m_pendingSelect = {.names = names, .exact = exact};
    return;
  }
  m_selected.clear();
  std::optional<std::size_t> first;
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    const auto& row = m_rows[i];
    if (rowEnabled(*row) && (std::ranges::contains(names, row->name) || (!exact && std::ranges::contains(names, row->displayName())))) {
      m_selected.insert(row->name);
      m_anchor = row->name;
      first = first.value_or(i);
    }
  }
  if (first.has_value()) {
    setCursor(*first, true);
  }
  kLog.debug("selected {} of {} in {}", m_selected.size(), names.size(),
             Private{m_listing.has_value() ? m_listingId : m_location.string()});
  refreshChrome();
  notifyChanged();
}

void FileBrowser::selectAll() {
  for (const auto& row : m_rows) {
    if (rowEnabled(*row)) {
      m_selected.insert(row->name);
    }
  }
  kLog.debug("selected {} of {}", m_selected.size(), m_rows.size());
  rebindPages();
  refreshChrome();
  notifyChanged();
}

void FileBrowser::invertSelection() {
  std::set<std::string> next;
  for (const auto& row : m_rows) {
    if (rowEnabled(*row) && !m_selected.contains(row->name)) {
      next.insert(row->name);
    }
  }
  m_selected = std::move(next);
  kLog.debug("selected {} of {}", m_selected.size(), m_rows.size());
  rebindPages();
  refreshChrome();
  notifyChanged();
}

std::vector<std::size_t> FileBrowser::walkSelection() const {
  std::vector<std::size_t> set;
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    if (m_selected.contains(m_rows[i]->name)) {
      set.push_back(i);
    }
  }
  return set;
}

FileBrowser::WalkPosition FileBrowser::walkPosition(const std::filesystem::path& path) const {
  const auto cur = cursorIndex();
  if (!cur || *cur >= m_rows.size() || pathOf(*m_rows[*cur]) != path || m_rows.size() > UINT32_MAX) {
    return {};
  }
  if (m_selected.size() <= 1) {
    return {static_cast<std::uint32_t>(*cur + 1), static_cast<std::uint32_t>(m_rows.size())};
  }
  const auto set = walkSelection();
  const auto it = std::ranges::find(set, *cur);
  if (it == set.end()) {
    return {};
  }
  return {static_cast<std::uint32_t>(it - set.begin() + 1), static_cast<std::uint32_t>(set.size())};
}

void FileBrowser::walk(int delta) {
  if (m_rows.empty()) {
    return;
  }
  // 2+ selected: walk that set; else the folder in view order (FILES-UX 3.6).
  if (m_selected.size() > 1) {
    const auto set = walkSelection();
    if (set.empty()) {
      return;
    }
    const auto cur = cursorIndex();
    auto it = std::ranges::find(set, cur.value_or(set.front()));
    const auto pos = static_cast<std::ptrdiff_t>(it == set.end() ? 0 : it - set.begin());
    const auto n = static_cast<std::ptrdiff_t>(set.size());
    setCursor(set[static_cast<std::size_t>(((pos + delta) % n + n) % n)], true);
    notifyChanged();
    return;
  }
  const auto cur = cursorIndex().value_or(0);
  const auto next = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(cur) + delta, 0,
                                               static_cast<std::ptrdiff_t>(m_rows.size()) - 1);
  select(static_cast<std::size_t>(next), 0);
}

std::optional<std::filesystem::path> FileBrowser::cursorPath() const {
  const auto c = cursorIndex();
  return c.has_value() ? std::optional(pathOf(*m_rows[*c])) : std::nullopt;
}

void FileBrowser::refreshBarActions() {
  if (m_ui == nullptr || m_ui->actions == nullptr) {
    return;
  }
  while (!m_ui->actions->children().empty()) {
    (void)m_ui->actions->removeChild(m_ui->actions->children().back().get());
  }
  if (m_host.barActions) {
    m_host.barActions(*m_ui->actions, m_ui->scale);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::clearSelection() {
  if (m_selected.empty()) {
    return;
  }
  m_selected.clear();
  rebindPages();
  refreshChrome();
  notifyChanged();
}

void FileBrowser::onItemPress(std::size_t index) {
  if (m_host.pressed) {
    m_host.pressed();
  }
  if (m_waiting || index >= m_rows.size()) {
    return;
  }
  m_keyboardCursor = false;
  const auto now = std::chrono::steady_clock::now();
  const std::string& name = m_rows[index]->name;
  const bool second = name == m_lastPressName && now - m_lastPressAt < kDoubleClick;
  m_lastPressName = second ? std::string() : name;
  m_lastPressAt = now;
  const std::uint32_t mods = m_host.modifiers ? m_host.modifiers() : 0;
  // A plain press on a selected item keeps the selection, so the whole selection can be dragged; a release without a
  // drag then selects only that item (Finder).
  m_collapseOnRelease.reset();
  m_openOnRelease.reset();
  if (m_behavior.singleClick && mods == 0) {
    m_openOnRelease = name;
  }
  if (!second && mods == 0 && m_selected.contains(name) && m_selected.size() > 1) {
    m_collapseOnRelease = name;
    setCursor(index, false);
  } else if (!second || !m_selected.contains(name)) {
    select(index, mods);
  }
  // The second press opens, as Finder and Explorer do: waiting for its release adds the click's hold time.
  if (second && !m_behavior.singleClick) {
    openSoon(name);
  }
}

void FileBrowser::openSoon(const std::string& name) {
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive), name] {
    if (alive.expired() || m_waiting) {
      return;
    }
    if (const auto index = indexOf(name)) {
      onItemActivate(*index);
    }
  });
}

void FileBrowser::pressItem(std::optional<std::size_t> index) {
  const bool down = index.has_value() && *index < m_rows.size();
  if (down) {
    if (m_rows[*index]->name != m_pressName) {
      if (Node* released = pressedTile()) {
        released->setScale(1.0F);
      }
      m_animations.cancel(m_pressAnim);
      m_pressAnim = 0;
      m_pressScale = 1.0F;
      m_pressName = m_rows[*index]->name;
    }
    m_pressIndex = index;
    rebindPages();
  } else if (m_pressName.empty()) {
    return;
  }
  const float press = Tokens::motionPressScaleMedium;
  MotionTraceLabel trace("files.press");
  m_pressAnim = m_animations.drive(
      m_pressAnim, m_pressScale, down ? press : 1.0F, Style::spring(Tokens::springPress),
      [this](float v) {
        m_pressScale = v;
        if (Node* tile = pressedTile()) {
          tile->setScale(v);
        }
      },
      [this] {
        m_pressAnim = 0;
        if (m_pressScale >= 1.0F) {
          m_pressName.clear();
          m_pressIndex.reset();
          rebindPages(); // the plate of an unselected item loses its fill
        }
      },
      m_ui->cur().icons, 0.0F, Unit::Px);
}

Node* FileBrowser::pressedTile() const {
  const VirtualGridView* icons = m_ui->cur().icons;
  return icons != nullptr && m_pressIndex.has_value() ? icons->nodeForIndex(*m_pressIndex) : nullptr;
}

bool FileBrowser::expandable() const {
  return m_options.view == View::List && !m_listing.has_value() && m_filter.empty() && m_group == FileGroupBy::None;
}

bool FileBrowser::listExpandable() const { return expandable(); }

void FileBrowser::setExpanded(std::size_t index, bool expanded) {
  if (index >= m_rows.size() || !m_rows[index]->isDir || !expandable()) {
    return;
  }
  const std::string name = m_rows[index]->name;
  if (expanded == m_expanded.contains(name)) {
    return;
  }
  kLog.debug("{} {}", expanded ? "expand" : "collapse", Private{name});
  if (expanded) {
    Expansion e;
    e.model = FileModel::open(m_location / name, m_watcher);
    e.view = std::make_unique<FileModelView>(e.model, m_sort, m_options.showHidden);
    e.view->setChangedCallback([this] { refreshRows(); });
    m_expanded.emplace(name, std::move(e));
  } else {
    // Collapsing drops the folder's open descendants too; a selection inside moves to the folder row.
    const std::string prefix = name + "/";
    std::erase_if(m_expanded, [&](const auto& kv) { return kv.first == name || kv.first.starts_with(prefix); });
    if (std::erase_if(m_selected, [&](const std::string& n) { return n.starts_with(prefix); }) > 0) {
      m_selected.insert(name);
    }
    if (m_cursor.has_value() && m_cursor->starts_with(prefix)) {
      m_cursor = name;
    }
  }
  refreshRows();
}

void FileBrowser::setIconSize(float size) {
  chose(kChoseIconSize);
  const float grid = Tokens::spaceP16;
  if (size <= 0.0F) {
    size = Tokens::componentGridIcon; // a view state's 0 means the default size, not the smallest
  }
  size = std::clamp(std::round(size / grid) * grid, Tokens::componentFilesIconMin, Tokens::componentFilesIconMax);
  if (size == Tokens::componentGridIcon) {
    size = 0.0F;
  }
  if (size == m_iconSize) {
    return;
  }
  m_iconSize = size;
  saveView();
  const float s = m_ui->scale;
  for (Page& page : m_ui->pages) {
    if (page.icons != nullptr) {
      page.icons->setMinCellWidth(FileIconCell::cellWidth(m_iconSize, s));
      page.icons->setCellHeight(FileIconCell::cellHeight(m_iconSize, s));
    }
  }
  refreshChrome();
  rebindPages();
}

float FileBrowser::iconSize() const noexcept { return m_iconSize > 0.0F ? m_iconSize : Tokens::componentGridIcon; }

void FileBrowser::setActive(bool active) {
  if (active == m_active) {
    return;
  }
  m_active = active;
  rebindPages();
}

void FileBrowser::onItemRelease(std::size_t index) {
  if (auto name = std::exchange(m_collapseOnRelease, std::nullopt); name && index < m_rows.size() && m_rows[index]->name == *name) {
    select(index, 0);
  }
  if (auto name = std::exchange(m_openOnRelease, std::nullopt); name && index < m_rows.size() && m_rows[index]->name == *name) {
    openSoon(*name);
  }
}

void FileBrowser::onBandStart(bool icons, float x, float y) {
  if (m_host.pressed) {
    m_host.pressed();
  }
  if (m_waiting) {
    return;
  }
  m_band = Band{.icons = icons, .x0 = x, .y0 = y, .x1 = x, .y1 = y, .moved = false,
                .mods = m_host.modifiers ? m_host.modifiers() : 0U, .before = m_selected};
}

void FileBrowser::backgroundMenu(float sceneX, float sceneY) {
  if (m_host.pressed) {
    m_host.pressed();
  }
  // Finder: the menu is about the folder, so the selection goes.
  clearSelection();
  if (m_host.backgroundMenu) {
    m_host.backgroundMenu(sceneX, sceneY);
  }
}

void FileBrowser::onBandMove(bool icons, float x, float y) {
  if (!m_band.has_value() || m_band->icons != icons) {
    return;
  }
  Band& band = *m_band;
  band.x1 = x;
  band.y1 = y;
  band.moved = true;
  Page& page = m_ui->cur();
  VirtualGridView* grid = icons ? page.icons : page.list;
  grid->setBandRect(LayoutRect{.x = std::min(band.x0, x), .y = std::min(band.y0, y),
                               .width = std::abs(x - band.x0), .height = std::abs(y - band.y0)});
  const auto hit = grid->indicesInRect(band.x0, band.y0, x, y);
  // No modifier: the band is the selection. Shift adds to the selection the band started with; Ctrl toggles it.
  std::set<std::string> next = (band.mods & (KeyMod::Ctrl | KeyMod::Shift)) != 0 ? band.before : std::set<std::string>{};
  for (const std::size_t i : hit) {
    if (i >= m_rows.size() || !rowEnabled(*m_rows[i])) {
      continue;
    }
    const std::string& name = m_rows[i]->name;
    if ((band.mods & KeyMod::Ctrl) != 0 && band.before.contains(name)) {
      next.erase(name);
    } else {
      next.insert(name);
    }
  }
  if (next != m_selected) {
    m_selected = std::move(next);
    if (!hit.empty()) {
      m_cursor = m_rows[hit.back()]->name;
      m_anchor = m_rows[hit.front()]->name;
    }
    rebindPages();
    refreshChrome();
  }
}

void FileBrowser::onBandEnd(bool icons) {
  if (!m_band.has_value()) {
    return;
  }
  const Band band = *m_band;
  m_band.reset();
  Page& page = m_ui->cur();
  (icons ? page.icons : page.list)->setBandRect(std::nullopt);
  if (!band.moved && (band.mods & (KeyMod::Ctrl | KeyMod::Shift)) == 0) {
    clearSelection(); // a click on empty space
    return;
  }
  kLog.debug("band selected {}", m_selected.size());
  notifyChanged();
}

void FileBrowser::onItemActivate(std::size_t index) {
  if (m_waiting || index >= m_rows.size() || (m_listing.has_value() && !m_listing->activatable)) {
    return;
  }
  const FileInfo& info = *m_rows[index];
  if (!rowEnabled(info)) {
    return;
  }
  if (m_listing.has_value() && m_listing->open && m_listing->open(info)) {
    return;
  }
  if (info.isDir && !m_listing.has_value()) {
    go(pathOf(info));
  } else if (info.isDir) {
    jump(pathOf(info));
  } else if (m_host.openFile) {
    m_host.openFile(pathOf(info));
  }
}

bool FileBrowser::activateSelection() {
  if (m_selected.size() != 1) {
    return false;
  }
  const auto index = indexOf(*m_selected.begin());
  if (!index.has_value()) {
    return false;
  }
  onItemActivate(*index);
  return true;
}

std::size_t FileBrowser::columns() const {
  const Page& page = m_ui->pages[m_ui->current];
  if (m_options.view == View::Icons && page.icons != nullptr) {
    return std::max<std::size_t>(1, page.icons->layoutColumns());
  }
  return 1;
}

std::ptrdiff_t FileBrowser::rowStep(int rows, std::ptrdiff_t columns) const {
  // Groups start rows of their own: the grid knows the item above or below.
  const Page& page = m_ui->pages[m_ui->current];
  const auto cur = cursorIndex();
  if (m_options.view == View::Icons && page.icons != nullptr && cur.has_value() && !page.groups.empty()) {
    if (const auto next = page.icons->indexInNextRow(*cur, rows)) {
      return static_cast<std::ptrdiff_t>(*next) - static_cast<std::ptrdiff_t>(*cur);
    }
    return 0;
  }
  return rows * columns;
}

void FileBrowser::moveCursor(std::ptrdiff_t delta, std::uint32_t modifiers) {
  if (m_rows.empty()) {
    return;
  }
  const auto cur = cursorIndex();
  std::ptrdiff_t next = cur.has_value() ? static_cast<std::ptrdiff_t>(*cur) + delta : 0;
  next = std::clamp<std::ptrdiff_t>(next, 0, static_cast<std::ptrdiff_t>(m_rows.size()) - 1);
  const auto index = static_cast<std::size_t>(next);
  if ((modifiers & KeyMod::Ctrl) != 0 && (modifiers & KeyMod::Shift) == 0) {
    setCursor(index, true); // Ctrl+Arrows move the cursor only
    return;
  }
  select(index, modifiers & KeyMod::Shift);
}

bool FileBrowser::onKey(const KeyboardEvent& event) {
  if (!event.pressed) {
    return false;
  }
  const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
  if (m_waiting) {
    return false; // the rows on screen belong to the folder we are leaving
  }
  if (event.sym == XKB_KEY_space && m_springTarget.has_value()) {
    springLoad(); // Space spring-loads the hovered folder at once
    return true;
  }
  if (event.sym == XKB_KEY_F2 && mods == 0) {
    beginRename();
    return true;
  }
  if (m_options.view == View::Gallery && mods == 0) {
    if (event.sym == XKB_KEY_Left || event.sym == XKB_KEY_Right) {
      galleryStep(event.sym == XKB_KEY_Left ? -1 : 1);
      return true;
    }
    if (event.sym == XKB_KEY_Escape) {
      leaveGallery();
      return true;
    }
    if (event.sym == XKB_KEY_f && m_ui->gallery != nullptr) {
      m_ui->gallery->toggleChrome();
      return true;
    }
    if (event.sym == XKB_KEY_space && m_ui->gallery != nullptr) {
      m_ui->gallery->togglePlay();
      return true;
    }
    if (event.sym == XKB_KEY_i && m_ui->gallery != nullptr) {
      m_ui->gallery->toggleInfo();
      return true;
    }
    if (event.sym == XKB_KEY_e && m_host.galleryAction) {
      galleryAction("edit", 0.0F, 0.0F);
      return true;
    }
    if (event.sym == XKB_KEY_r && m_host.galleryAction) {
      galleryAction("rotate", 0.0F, 0.0F);
      return true;
    }
  }
  if (event.sym == XKB_KEY_t && mods == KeyMod::Ctrl) {
    newTab();
    return true;
  }
  if ((event.sym == XKB_KEY_T || event.sym == XKB_KEY_t) && mods == (KeyMod::Ctrl | KeyMod::Shift)) {
    return reopenTab();
  }
  if (event.sym >= XKB_KEY_1 && event.sym <= XKB_KEY_9 && mods == KeyMod::Alt) {
    selectTab(event.sym - XKB_KEY_1);
    return true;
  }
  if ((event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab) && (mods & KeyMod::Ctrl) != 0 && m_tabs.size() > 1) {
    stepTab((mods & KeyMod::Shift) != 0 ? -1 : 1);
    return true;
  }
  m_keyboardCursor = true;
  const bool ctrl = (mods & KeyMod::Ctrl) != 0;
  const bool alt = (mods & KeyMod::Alt) != 0;
  const auto cols = static_cast<std::ptrdiff_t>(columns());
  const Page& page = m_ui->cur();
  const auto pageRows = static_cast<std::ptrdiff_t>(
      page.icons != nullptr ? activeGrid()->pageItemStride() : 10);

  switch (event.sym) {
  case XKB_KEY_Left:
    if (alt) {
      back();
    } else if (m_options.view == View::Icons) {
      moveCursor(-1, mods);
    } else if (m_options.view == View::Columns && !m_listing.has_value()) {
      up(); // FILES-UX 3.2: the parent column, with the folder we left selected
    } else if (expandable()) {
      // Finder: Left collapses an expanded folder, else goes to the row's parent folder row.
      const auto c = cursorIndex();
      if (!c.has_value()) {
        return false;
      }
      const std::string name = m_rows[*c]->name;
      if (m_expanded.contains(name)) {
        setExpanded(*c, false);
      } else if (const auto slash = name.rfind('/'); slash != std::string::npos) {
        if (const auto parent = indexOf(name.substr(0, slash))) {
          select(*parent, 0);
        }
      }
    } else {
      return false;
    }
    return true;
  case XKB_KEY_Right:
    if (alt) {
      forward();
    } else if (m_options.view == View::Icons) {
      moveCursor(1, mods);
    } else if (m_options.view == View::Columns) {
      // Into the one selected folder; Right on a file does nothing (the preview is not a focus stop).
      if (const auto rows = selectedRows(); rows.size() == 1 && rows.front()->isDir) {
        go(pathOf(*rows.front()));
      }
    } else if (expandable()) {
      if (const auto c = cursorIndex(); c.has_value() && m_rows[*c]->isDir) {
        setExpanded(*c, true);
      }
    } else {
      return false;
    }
    return true;
  case XKB_KEY_Up:
    if (alt) {
      up();
    } else {
      moveCursor(rowStep(-1, cols), mods);
    }
    return true;
  case XKB_KEY_Down:
    if (alt || ctrl) {
      if (const auto c = cursorIndex()) {
        onItemActivate(*c);
      }
    } else {
      moveCursor(rowStep(1, cols), mods);
    }
    return true;
  case XKB_KEY_Home:
    if (alt) {
      jump(g_get_home_dir());
    } else {
      moveCursor(-static_cast<std::ptrdiff_t>(m_rows.size()), mods);
    }
    return true;
  case XKB_KEY_End:
    moveCursor(static_cast<std::ptrdiff_t>(m_rows.size()), mods);
    return true;
  case XKB_KEY_Page_Up:
    moveCursor(-pageRows, mods);
    return true;
  case XKB_KEY_Page_Down:
    moveCursor(pageRows, mods);
    return true;
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
    if (m_selected.size() == 1 || !m_selected.empty()) {
      const auto rows = selectedRows();
      if (ctrl) { // the folders, each in a tab
        std::vector<fs::path> folders;
        for (const auto& row : rows) {
          if (row->isDir) {
            folders.push_back(pathOf(*row));
          }
        }
        for (const fs::path& folder : folders) {
          openPathInNewTab(folder);
        }
      } else if (rows.size() == 1) {
        if (const auto i = indexOf(rows.front()->name)) {
          onItemActivate(*i);
        }
      } else if (m_host.openFile) {
        for (const auto& row : rows) {
          if (!row->isDir) {
            m_host.openFile(pathOf(*row));
          }
        }
      }
    }
    return true;
  case XKB_KEY_BackSpace:
    up();
    return true;
  case XKB_KEY_Escape:
    if (!m_selected.empty()) {
      clearSelection();
      return true;
    }
    if (!m_filter.empty()) {
      closeSearch();
      return true;
    }
    return false;
  case XKB_KEY_F5:
    reload();
    return true;
  case XKB_KEY_space:
    if (ctrl) {
      if (const auto c = cursorIndex()) {
        select(*c, KeyMod::Ctrl);
      }
      return true;
    }
    // Space inside the type-ahead time is part of a name (D1); otherwise it is Quick Look.
    if (mods == 0 && m_host.quickLook && !m_typeAhead.active(std::chrono::steady_clock::now())) {
      const auto rows = selectedRows();
      const auto c = cursorIndex();
      if (rows.size() == 1 || (!rows.empty() && c.has_value())) {
        m_host.quickLook(pathOf(rows.size() == 1 ? *rows.front() : *m_rows[*c]));
        return true;
      }
    }
    break;
  default:
    break;
  }
  if (ctrl && !alt) {
    switch (event.sym) {
    case XKB_KEY_1:
      setView(View::Icons);
      return true;
    case XKB_KEY_2:
      setView(View::List);
      return true;
    case XKB_KEY_3:
      setView(View::Columns);
      return true;
    case XKB_KEY_4:
      setView(View::Gallery);
      return true;
    case XKB_KEY_a:
    case XKB_KEY_A:
      selectAll();
      return true;
    case XKB_KEY_h:
    case XKB_KEY_H:
      setShowHidden(!m_options.showHidden);
      return true;
    case XKB_KEY_r:
    case XKB_KEY_R:
      reload();
      return true;
    default:
      return false;
    }
  }
  if (event.utf32 >= 0x20 && event.utf32 != 0x7F && !ctrl && !alt) {
    if (event.utf32 == U' ' && !m_typeAhead.active()) {
      return false; // Quick Look (FB2)
    }
    if (m_behavior.typeToSearch && m_ui->searchField != nullptr) {
      std::array<char, 6> typed{};
      const std::string text(typed.data(), static_cast<std::size_t>(g_unichar_to_utf8(event.utf32, typed.data())));
      focusSearch();
      m_ui->searchField->setValue(text);
      setFilter(text);
      return true;
    }
    const auto hit = m_typeAhead.feed(
        static_cast<char32_t>(event.utf32), m_rows.size(),
        [this](std::size_t i) -> std::string_view { return m_rows[i]->displayName(); }, cursorIndex()
    );
    if (hit.has_value()) {
      select(*hit, 0);
    }
    return true;
  }
  return false;
}

// E2E scripts aim the pointer from this log (DESK_FILES_GEOMETRY=1): surface-local centres, after each layout change.
void FileBrowser::logGeometry() {
  static const bool enabled = std::getenv("DESK_FILES_GEOMETRY") != nullptr;
  if (!enabled) {
    return;
  }
  const auto centre = [](const Node* node) {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(node, node->width() / 2.0F, node->height() / 2.0F, x, y);
    return std::pair{static_cast<int>(x), static_cast<int>(y)};
  };
  std::string out;
  VirtualGridView* grid = activeGrid();
  for (std::size_t i = 0; grid != nullptr && i < std::min<std::size_t>(m_rows.size(), 32); ++i) {
    float x = 0.0F;
    float y = 0.0F;
    if (grid->absoluteAnchorForIndex(i, x, y)) {
      out += std::format("item {} {} {}\n", m_rows[i]->displayName(), static_cast<int>(x), static_cast<int>(y));
    }
  }
  if (grid != nullptr) {
    const auto [x, y] = centre(grid);
    out += std::format("view {} {}\n", x, y + static_cast<int>(grid->height() / 2.0F) - 8);
  }
  if (m_options.view == View::Columns) {
    m_columns->appendGeometry(out);
  }
  if (m_options.view == View::Gallery && m_ui->gallery != nullptr) {
    m_ui->gallery->appendGeometry(out);
  }
  for (const auto& [node, place] : m_ui->sidebarRows) {
    const auto [x, y] = centre(node);
    out += std::format("place {} {} {}\n", place.label, x, y);
  }
  for (const auto& [node, name] : m_ui->chipNodes) {
    if (node->visible() && m_ui->chips->visible()) {
      const auto [x, y] = centre(node);
      out += std::format("chip {} {} {}\n", name, x, y);
    }
  }
  if (grid != nullptr && expandable()) {
    float gx = 0.0F;
    float gy = 0.0F;
    Node::mapToScene(grid, 0.0F, 0.0F, gx, gy);
    for (std::size_t i = 0; i < std::min<std::size_t>(m_rows.size(), 32); ++i) {
      float x = 0.0F;
      float y = 0.0F;
      if (m_rows[i]->isDir && grid->absoluteAnchorForIndex(i, x, y)) {
        const auto [from, to] = FileListRow::disclosureSpan(static_cast<int>(std::ranges::count(m_rows[i]->name, '/')),
                                                            m_ui->scale);
        out += std::format("disclosure {} {} {}\n", m_rows[i]->name, static_cast<int>(gx + (from + to) / 2.0F),
                           static_cast<int>(y));
      }
    }
  }
  if (const TabStrip* strip = m_ui->tabStrip; strip != nullptr && strip->visible()) {
    for (std::size_t t = 0; t < m_ui->tabs.size(); ++t) {
      const Node* tab = m_ui->tabs[t];
      const auto [left, right] = strip->restOf(tab); // a tab that still travels is logged where it ends up
      const auto [x, y] = centre(tab);
      out += std::format("tab {} {} {} {}\n", t, tabTitle(t),
                         x + static_cast<int>((left + right) / 2.0F - tab->x() - tab->width() / 2.0F), y);
      for (const auto& part : tab->children()) {
        if (dynamic_cast<const Button*>(part.get()) != nullptr) {
          const auto [cx, cy] = centre(part.get());
          // A tab narrower than its content cuts the button off: its place comes from the end of the tab.
          const float rest = right - Tokens::spaceP8 * m_ui->scale - part->width();
          out += std::format("tab-close {} {} {}\n", t, cx + static_cast<int>(rest - tab->x() - part->x()), cy);
        }
      }
    }
    for (const auto& child : strip->children()) {
      if (dynamic_cast<const Button*>(child.get()) != nullptr) {
        const auto [x, y] = centre(child.get());
        out += std::format("tab-add {} {}\n", x, y);
      }
    }
  }
  static constexpr std::array kHeaderNames{"Name", "Date", "Size", "Kind"};
  for (std::size_t c = 0; c < kHeaderNames.size(); ++c) {
    if (const Button* b = m_ui->cur().sortButtons[c]; b != nullptr && b->visible() && m_options.view == View::List) {
      const auto [x, y] = centre(b);
      out += std::format("sort-header {} {} {}\n", kHeaderNames[c], x, y);
    }
  }
  static constexpr std::array kColumnNames{"Date", "Size", "Kind", "Dimensions", "Duration", "Artist"};
  for (std::size_t c = 0; c < kColumnNames.size(); ++c) {
    if (const InputArea* grip = m_ui->cur().columnGrips[c]; grip != nullptr && grip->visible() && m_options.view == View::List) {
      const auto [x, y] = centre(grip);
      out += std::format("column-grip {} {} {}\n", kColumnNames[c], x, y);
    }
  }
  if (const Node* banner = m_ui->cur().banner; banner != nullptr) {
    int n = 0; // the banner's buttons in tree order
    const std::function<void(const Node*)> walk = [&](const Node* node) {
      if (dynamic_cast<const Button*>(node) != nullptr) {
        const auto [x, y] = centre(node);
        out += std::format("banner-action {} {} {}\n", n++, x, y);
        return;
      }
      for (const auto& child : node->children()) {
        walk(child.get());
      }
    };
    walk(banner);
  }
  for (const auto& [node, path] : m_ui->segments) {
    if (!pathBarShown()) {
      break;
    }
    const auto [x, y] = centre(node);
    out += std::format("segment {} {} {}\n", path.string(), x, y);
  }
  for (const auto& [node, path] : m_ui->chevrons) {
    if (node->visible()) {
      const auto [x, y] = centre(node);
      out += std::format("chevron {} {} {}\n", path.string(), x, y);
    }
  }
  if (out == m_geometry) {
    return;
  }
  m_geometry = out;
  std::string_view rest = out;
  while (!rest.empty()) {
    const std::size_t nl = rest.find('\n');
    kLog.debug("geometry {}", rest.substr(0, nl));
    rest.remove_prefix(nl + 1);
  }
}

// ---- drag and drop ------------------------------------------------------------------------------------------------

void FileBrowser::onItemDrag(std::size_t index) {
  m_collapseOnRelease.reset();
  m_openOnRelease.reset();
  if (m_waiting || index >= m_rows.size() || !m_host.startDrag || m_rename.has_value()) {
    return;
  }
  // Dragging an unselected item drags only it (Finder, Explorer).
  if (!m_selected.contains(m_rows[index]->name)) {
    select(index, 0);
  }
  m_dragPaths = selectedPaths();
  if (m_dragPaths.empty() || !m_host.startDrag(m_dragPaths)) {
    m_dragPaths.clear();
    return;
  }
  // Not from the Trash or an archive: a row there would point at a place that goes away.
  m_dragFolders = !m_listing.has_value() && std::ranges::all_of(selectedRows(), [](const auto& row) { return row->isDir; });
  kLog.debug("drag {} items", m_dragPaths.size());
}

namespace {
  // A drop into one of the dragged items or below one of them would loop.
  bool insideDragged(const fs::path& target, const std::vector<fs::path>& dragged) {
    for (const fs::path& p : dragged) {
      const auto [end, _] = std::ranges::mismatch(p, target);
      if (end == p.end()) {
        return true;
      }
    }
    return false;
  }

  std::string lowerAscii(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return s;
  }

  bool writable(const fs::path& dir) { return ::access(dir.c_str(), W_OK | X_OK) == 0; }

  // The Where column of a search result: the folder, the home part as ~.
  // Mockup §5 search: the folder path from home, "Documents › Taxes 2026"; home itself is "Home".
  std::string whereLabel(const fs::path& dir) {
    const char* home = std::getenv("HOME");
    const std::string d = dir.string();
    if (home != nullptr && *home != '\0') {
      const std::string h(home);
      if (d == h) {
        return i18n::tr("file-browser.place.home");
      }
      if (d.starts_with(h + "/")) {
        std::string out;
        for (const auto& part : fs::path(d.substr(h.size() + 1))) {
          out += (out.empty() ? "" : " › ") + part.string();
        }
        return out;
      }
    }
    return d;
  }

  bool matchesKind(const FileInfo& info, FileBrowser::SearchKind kind) {
    const std::string_view t = info.contentType;
    const auto has = [&](std::string_view part) { return t.find(part) != std::string_view::npos; };
    switch (kind) {
    case FileBrowser::SearchKind::All:
      return true;
    case FileBrowser::SearchKind::Pdf:
      return t == "application/pdf";
    case FileBrowser::SearchKind::Image:
      return t.starts_with("image/");
    case FileBrowser::SearchKind::Doc:
      return !info.isDir && ((t.starts_with("text/") && t != "text/csv") || has("msword") || has("wordprocessing") ||
                             has("opendocument.text") || t == "application/rtf");
    case FileBrowser::SearchKind::Sheet:
      return t == "text/csv" || has("spreadsheet") || has("ms-excel");
    case FileBrowser::SearchKind::Recent: {
      constexpr std::int64_t kThirtyDaysNs = 30LL * 24 * 3600 * 1000000000LL;
      const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::system_clock::now().time_since_epoch()).count();
      return info.mtimeNs >= now - kThirtyDaysNs;
    }
    }
    return true;
  }

  bool contains(const Node* node, float sceneX, float sceneY) {
    float x = 0.0F;
    float y = 0.0F;
    return node != nullptr && node->visible() && Node::mapFromScene(node, sceneX, sceneY, x, y);
  }
} // namespace

// Dragged folders over the favourites: the space between two rows takes them as new rows, and so does a row that is no
// folder (Recents); the middle of a folder's row still means into that folder.
std::optional<FileBrowser::DropTarget> FileBrowser::pinDrop(const Node& row, const Place& place, float sceneX, float sceneY) const {
  if (!m_dragFolders || place.group != Place::Group::Favourites || sidebarRail()) {
    return std::nullopt;
  }
  float x = 0.0F;
  float y = 0.0F;
  (void)Node::mapFromScene(&row, sceneX, sceneY, x, y);
  const float edge = Tokens::spaceP8 * m_ui->scale;
  if (!place.path.empty() && y >= edge && y < row.height() - edge) {
    return std::nullopt;
  }
  if (!place.onReorder) {
    return DropTarget{.kind = DropTarget::Kind::Pin};
  }
  if (std::ranges::contains(m_dragPaths, place.path)) {
    return std::nullopt;
  }
  return DropTarget{.kind = DropTarget::Kind::Pin, .folder = place.path, .after = y >= row.height() / 2.0F};
}

// The insertion line where the new row lands.
void FileBrowser::markPinDrop(const std::optional<DropTarget>& target) {
  const bool on = target.has_value() && target->kind == DropTarget::Kind::Pin;
  if (!on && !std::exchange(m_pinMarked, false)) {
    return;
  }
  m_pinMarked = on;
  Node* at = nullptr;
  bool after = true;
  if (on && !target->folder.empty()) {
    after = target->after;
    for (const auto& [node, place] : m_ui->sidebarRows) {
      if (place.onReorder && place.path == target->folder) {
        at = node;
      }
    }
  } else if (on) { // after the last pinned row, else under Recents and Starred, else on top
    for (const auto& [node, place] : m_ui->sidebarRows) {
      if (place.group == Place::Group::Favourites && (place.onReorder || place.id == "recents" || place.id == "starred")) {
        at = node;
      }
    }
    if (at == nullptr && !m_ui->sidebarRows.empty()) {
      at = m_ui->sidebarRows.front().first;
      after = false;
    }
  }
  for (const auto& [node, place] : m_ui->sidebarRows) {
    static_cast<SidebarRow*>(node)->showDropLine(node == at ? std::optional(after) : std::nullopt);
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

std::optional<FileBrowser::DropTarget> FileBrowser::dragOver(float sceneX, float sceneY) {
  // A listing that takes drops writes through its host (as root), so the user's write access does not matter.
  const bool listingDrops = m_listing.has_value() && !m_listing->dropFolder.empty();
  const auto accept = [this](const fs::path& folder, bool listing = false) -> std::optional<DropTarget> {
    const auto canWrite = [this](const fs::path& dir) {
      const auto [it, added] = m_dropWritable.try_emplace(dir);
      if (added) {
        it->second = writable(dir);
      }
      return it->second;
    };
    if (folder.empty() || insideDragged(folder, m_dragPaths) || (!listing && !canWrite(folder))) {
      return std::nullopt;
    }
    // Dropping items back into the folder they come from does nothing.
    if (!m_dragPaths.empty() && std::ranges::all_of(m_dragPaths, [&](const fs::path& p) { return p.parent_path() == folder; })) {
      return std::nullopt;
    }
    return DropTarget{.kind = listing ? DropTarget::Kind::Listing : DropTarget::Kind::Folder, .folder = folder};
  };
  std::optional<DropTarget> target;
  std::optional<std::string> item;
  std::optional<Spring> spring;
  Node* placeCue = nullptr;

  if (m_ui->tabStrip != nullptr && m_ui->tabStrip->visible()) {
    for (std::size_t i = 0; i < m_ui->tabs.size(); ++i) {
      if (contains(m_ui->tabs[i], sceneX, sceneY)) {
        const HistoryEntry& entry = i == m_tab ? current() : m_tabs[i].entry;
        if (!entry.listing.has_value()) {
          target = accept(entry.path);
        }
        if (i != m_tab) { // a hold opens the tab; the shown one is the view's own folder and gets no cue
          placeCue = target.has_value() ? m_ui->tabs[i] : nullptr;
          spring = Spring{.target = DropTarget{.folder = entry.path}, .tab = i};
        }
        goto found;
      }
    }
  }
  for (const auto& [node, place] : m_ui->sidebarRows) {
    if (contains(node, sceneX, sceneY)) {
      if (auto pin = pinDrop(*node, place, sceneX, sceneY)) {
        target = std::move(pin);
        goto found;
      }
      if (place.dropFiles) {
        target = DropTarget{.kind = DropTarget::Kind::Place, .place = place.id};
        placeCue = node;
      } else if (place.dropTrash) {
        target = m_dragPaths.empty() ? std::nullopt : std::optional<DropTarget>(DropTarget{.kind = DropTarget::Kind::Trash});
      } else if (!place.path.empty()) {
        target = accept(place.path);
        spring = Spring{.target = DropTarget{.folder = place.path}, .sidebar = true};
      }
      goto found;
    }
  }
  for (const auto& [node, path] : m_ui->segments) {
    if (pathBarShown() && contains(node, sceneX, sceneY)) {
      target = accept(path);
      if (path != m_location) {
        spring = Spring{.target = DropTarget{.folder = path}};
      }
      goto found;
    }
  }
  {
    Page& page = m_ui->cur();
    VirtualGridView* grid = activeGrid();
    const bool overView = contains(page.root, sceneX, sceneY);
    if (grid != nullptr && overView) {
      if (const auto index = grid->indexAtScene(sceneX, sceneY); index && *index < m_rows.size()) {
        const FileInfo& info = *m_rows[*index];
        const fs::path path = pathOf(info);
        if (info.isDir && !std::ranges::contains(m_dragPaths, path)) {
          target = accept(path, listingDrops);
          if (target.has_value()) {
            item = info.name;
            if (!listingDrops) { // spring-loading goes to the folder as the user
              spring = Spring{.target = *target};
            }
          }
          goto found;
        }
      }
      // Empty space or a file: the view's folder. Listings (Trash, Recents) take no drops, unless they name a folder.
      if (!m_listing.has_value()) {
        target = accept(m_location);
      } else if (listingDrops) {
        target = accept(m_listing->dropFolder, true);
      }
    }
  }
found:
  markPinDrop(target);
  updateEdgeScroll(sceneX, sceneY);
  setDropCue(item);
  setPlaceCue(placeCue);
  const bool sameSpring = spring.has_value() && m_springTarget.has_value() && spring->target == m_springTarget->target &&
                          spring->tab == m_springTarget->tab;
  if (!sameSpring) {
    m_springTimer.stop();
    m_springTarget = spring;
    if (spring.has_value()) {
      m_springTimer.start(kSpringLoad, [this] { springLoad(); });
    }
  }
  if (target != m_lastDrop) {
    m_lastDrop = target;
    kLog.debug("drop target {}", !target.has_value() ? std::string("none")
                                 : target->kind == DropTarget::Kind::Trash ? std::string("trash")
                                 : target->kind == DropTarget::Kind::Place ? std::format("{}", Private{target->place})
                                 : target->kind == DropTarget::Kind::Pin
                                     ? std::format("pin {} {}", target->after ? "after" : "before", target->folder.string())
                                                         : target->folder.string());
  }
  return target;
}

void FileBrowser::setDropCue(std::optional<std::string> item) {
  if (item == m_dropItem) {
    return;
  }
  m_dropItem = std::move(item);
  rebindPages();
}

void FileBrowser::setPlaceCue(Node* row) {
  if (row == m_placeCue) {
    return;
  }
  showPlaceCue(m_placeCue, false);
  m_placeCue = row;
  showPlaceCue(row, true);
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::showPlaceCue(Node* row, bool on) {
  if (auto* cue = static_cast<SidebarRow*>(row)) {
    // The selected row already has the list's tint under it.
    cue->setFill(on && row != m_ui->sidebarCurrent ? dropTint() : clearColorSpec());
    cue->setBorder(on ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec(), on ? Style::focusRingWidth * m_ui->scale : 0.0F);
  }
}

void FileBrowser::springLoad() {
  if (!m_springTarget.has_value()) {
    return;
  }
  const Spring spring = *std::exchange(m_springTarget, std::nullopt);
  m_springTimer.stop();
  if (!m_springFrom.has_value()) {
    m_springFrom = SpringFrom{.entry = current(), .back = m_back, .forward = m_forward, .tabs = m_tabs, .tab = m_tab};
  }
  setDropCue(std::nullopt);
  kLog.debug("spring-load {}", spring.target.folder.string());
  if (spring.tab.has_value()) {
    selectTab(*spring.tab);
    return;
  }
  if (spring.sidebar) {
    jump(spring.target.folder);
  } else {
    go(spring.target.folder);
  }
}

void FileBrowser::updateEdgeScroll(float sceneX, float sceneY) {
  if (auto* grid = activeGrid()) {
    grid->scrollView().dragHover(m_edgeScroll, sceneX, sceneY);
  } else {
    m_edgeScroll.reset();
  }
}

void FileBrowser::dragLeave(bool gone) {
  if (gone && m_dragPaths.empty()) {
    m_springFrom.reset(); // another app's drag left the window: what it opened stays open
  }
  m_dropWritable.clear();
  m_edgeScroll.reset();
  m_springTimer.stop();
  m_springTarget.reset();
  m_lastDrop.reset();
  setDropCue(std::nullopt);
  setPlaceCue(nullptr);
  markPinDrop(std::nullopt);
}

void FileBrowser::dragEnded() {
  dragLeave();
  m_dragPaths.clear();
  m_dragFolders = false;
  if (auto from = std::exchange(m_springFrom, std::nullopt); from.has_value()) {
    kLog.debug("spring-load returns to {}", from->entry.path.string());
    // D15: back where the drag started, with the history it had; the spring-loaded hops leave none.
    m_tabs = std::move(from->tabs);
    m_tab = from->tab;
    showTab(Tab{.entry = std::move(from->entry), .back = std::move(from->back), .forward = std::move(from->forward)});
  }
}

float FileBrowser::dragImageSize() const noexcept {
  return (Tokens::componentGridIcon + Tokens::spaceP24) * m_ui->scale;
}

std::unique_ptr<Node> FileBrowser::buildDragImage(Renderer& renderer) const {
  const float s = m_ui->scale;
  const float plate = (Tokens::componentGridIcon + Tokens::spaceP8) * s;
  const float step = Tokens::spaceP4 * s;
  auto root = ui::node({});
  root->setSize(dragImageSize(), dragImageSize());
  const auto paths = m_dragPaths.empty() ? selectedPaths() : m_dragPaths;
  const std::size_t shown = std::min<std::size_t>(paths.size(), 3);
  // The items' own icons (folder peeks, thumbnails), stacked as Finder does.
  for (std::size_t i = shown; i-- > 0;) {
    std::shared_ptr<const FileInfo> info;
    for (const auto& row : m_rows) {
      if (pathOf(*row) == paths[i]) {
        info = row;
        break;
      }
    }
    FileInfo fallback;
    if (info == nullptr) {
      fallback.name = paths[i].filename().string();
    }
    auto icon = std::make_unique<FileIcon>(Tokens::componentGridIcon * s);
    icon->bind(renderer, info != nullptr ? *info : fallback, paths[i], m_options.thumbnails);
    const float offset = static_cast<float>(i) * step;
    icon->setPosition(offset + (plate - icon->width()) / 2.0F, Tokens::spaceP12 * s + offset + (plate - icon->height()) / 2.0F);
    icon->setOpacity(i == 0 ? 1.0F : 0.88F);
    root->addChild(std::move(icon));
  }
  if (paths.size() > 1) {
    const float badge = Tokens::spaceP24 * s;
    auto pill = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                         .paddingH = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Accent),
                         .radius = badge / 2.0F, .minWidth = badge, .height = badge});
    pill->addChild(ui::label({.text = std::to_string(paths.size()), .fontSize = Style::fontSizeCaption * s,
                              .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::OnAccent)}));
    pill->setPosition(plate - badge / 2.0F, 0.0F);
    root->addChild(std::move(pill));
  }
  return root;
}

// ---- inline rename ------------------------------------------------------------------------------------------------

void FileBrowser::beginRename() {
  if (m_waiting || (m_listing.has_value() && !m_listing->renamable) || m_selected.size() != 1 || !m_host.rename) {
    return;
  }
  if (const auto index = indexOf(*m_selected.begin())) {
    startRename(*index, false);
  }
}

void FileBrowser::renameWhenListed(std::string name) {
  m_renamePending = std::move(name);
  refreshRows();
}

void FileBrowser::startRename(std::size_t index, bool all) {
  Ui& ui = *m_ui;
  if (index >= m_rows.size() || ui.renameField == nullptr) {
    return;
  }
  const FileInfo& info = *m_rows[index];
  m_rename = Rename{.id = ++m_renames, .name = info.name, .text = info.displayName()};
  setCursor(index, true);
  Input& field = *ui.renameField;
  field.setValue(info.displayName());
  field.setInvalid(false);
  field.setFontSize((m_options.view == View::Icons ? Style::fontSizeCaption : Style::fontSizeBody) * ui.scale);
  ui.renameError->setVisible(false);
  // F2 selects the stem: "report.final.pdf" -> "report.final"; folders and dotfiles select all.
  const std::string& name = info.displayName();
  const std::size_t dot = name.rfind('.');
  if (all || info.isDir || dot == std::string::npos || dot == 0) {
    field.selectAll();
  } else {
    field.selectRange(0, dot);
  }
  // The grid resolves scrollToIndex during arrange, before the stage positions the editor; keys go to it at once.
  ui.renameBox->setVisible(false);
  if (m_host.focus) {
    m_host.focus(field.inputArea());
  }
  ui.stage->markLayoutDirty();
  kLog.debug("rename {}", Private{info.displayName()});
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::placeRenameField() {
  Ui& ui = *m_ui;
  const auto index = m_rename.has_value() ? indexOf(m_rename->name) : std::nullopt;
  const bool gallery = m_options.view == View::Gallery;
  VirtualGridView* grid = activeGrid();
  Node* cell = gallery ? static_cast<Node*>(ui.gallery->nameNode())
                       : index && grid ? grid->nodeForIndex(*index) : nullptr;
  if (!index || cell == nullptr || ui.stage == nullptr || cell->width() <= 0.0F || cell->height() <= 0.0F) {
    ui.renameBox->setVisible(false);
    return;
  }
  const float s = ui.scale;
  Node* name = gallery ? cell : m_options.view == View::Icons ? static_cast<FileIconCell*>(cell)->nameNode()
                                                               : static_cast<FileListRow*>(cell)->nameNode();
  float sx = 0.0F;
  float sy = 0.0F;
  float x = 0.0F;
  float y = 0.0F;
  float cx = 0.0F;
  float cy = 0.0F;
  Node::mapToScene(name, 0.0F, 0.0F, sx, sy);
  (void)Node::mapFromScene(ui.stage, sx, sy, x, y);
  Node::mapToScene(cell, 0.0F, 0.0F, sx, sy);
  (void)Node::mapFromScene(ui.stage, sx, sy, cx, cy);
  // The place at rest of a cell that is still moving there.
  x -= cell->translationX();
  y -= cell->translationY();
  cx -= cell->translationX();
  cy -= cell->translationY();
  const float fieldH = Tokens::sizeControlS * s;
  float width = 0.0F;
  float left = 0.0F;
  if (m_options.view == View::Icons) {
    // At least the cell, centred on it; long names widen it up to two cells.
    width = std::clamp(name->width() + Tokens::spaceP16 * s, cell->width(), cell->width() * 2.0F);
    left = cx + (cell->width() - width) / 2.0F;
  } else {
    left = x - Tokens::spaceP4 * s;
    width = std::max(name->width(), Tokens::componentFilesNameMin * s) + Tokens::spaceP8 * s;
  }
  width = std::min(width, ui.stageWidth);
  left = std::clamp(left, 0.0F, std::max(0.0F, ui.stageWidth - width));
  const float height = fieldH + (ui.renameError->visible() ? Tokens::spaceP32 * s : 0.0F);
  const float top = m_options.view == View::Icons ? y - Tokens::spaceP2 * s : cy + (cell->height() - fieldH) / 2.0F;
  ui.renameBox->setVisible(true);
  ui.renameBox->setPosition(std::round(left), std::round(std::clamp(top, 0.0F, std::max(0.0F, ui.stage->height() - height))));
  ui.renameBox->setSize(width, height);
  ui.renameField->setMinLayoutWidth(width);
}

void FileBrowser::cancelRename() {
  if (!m_rename.has_value()) {
    return;
  }
  m_rename.reset();
  if (m_ui->renameBox != nullptr) {
    m_ui->renameBox->setVisible(false);
  }
  if (m_host.focus) {
    m_host.focus(m_ui->focus);
  }
  if (m_host.changed) {
    m_host.changed(); // the host's edit commands, off while the field types, come back
  }
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

void FileBrowser::commitRename(bool next) {
  if (!m_rename.has_value() || m_rename->busy || m_ui->renameField == nullptr) {
    return;
  }
  const auto index = indexOf(m_rename->name);
  if (!index.has_value()) {
    cancelRename();
    return;
  }
  const FileInfo& info = *m_rows[*index];
  const std::string value = m_ui->renameField->value();
  const auto showError = [this](std::string error) {
    if (!m_rename.has_value()) {
      return;
    }
    m_rename->busy = false;
    m_rename->error = std::move(error);
    m_ui->renameField->setInvalid(true);
    m_ui->renameError->setText(m_rename->error);
    m_ui->renameError->setVisible(true);
    kLog.debug("rename error {}", m_rename->error);
    if (m_host.invalidate) {
      m_host.invalidate();
    }
  };
  const auto advance = [this, next, index, folder = m_location] {
    cancelRename();
    if (next && m_location == folder && *index + 1 < m_rows.size()) {
      m_selected = {m_rows[*index + 1]->name};
      m_anchor = m_rows[*index + 1]->name;
      startRename(*index + 1, false);
      refreshChrome();
    }
  };
  if (value == info.displayName()) {
    advance();
    return;
  }
  if (value.empty() || value == "." || value == "..") {
    showError(i18n::tr("file-browser.rename.empty"));
    return;
  }
  if (value.find('/') != std::string::npos) {
    showError(i18n::tr("file-browser.rename.slash"));
    return;
  }
  if (value.size() > 255) {
    showError(i18n::tr("file-browser.rename.long"));
    return;
  }
  std::error_code ec;
  const fs::path renamed = pathOf(info).parent_path() / value; // a listing row's own folder, not m_location
  if (fs::exists(renamed, ec) && value != info.displayName()) {
    // Case-only renames on the same entry are fine; another entry with that name is not.
    if (lowerAscii(value) != lowerAscii(info.displayName())) {
      showError(i18n::tr("file-browser.rename.taken", "name", value));
      return;
    }
  }
  m_rename->busy = true;
  if (!next) {
    // The renamed item stays selected once the listing has it; listing rows are named by their path.
    m_pendingSelect = {.names = {m_listing.has_value() ? renamed.string() : value}};
  }
  m_host.rename(pathOf(info), value, [this, alive = std::weak_ptr<bool>(m_alive), id = m_rename->id, advance,
                                      showError](const std::string& error) {
    // On a slow drive the field may have been left, or opened for another file, before the answer.
    if (alive.expired() || !m_rename.has_value() || m_rename->id != id) {
      return;
    }
    if (!error.empty()) {
      m_pendingSelect = {};
      showError(error);
      return;
    }
    advance();
  });
}
