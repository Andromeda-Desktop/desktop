#pragma once

#include "core/input/cursor_shape.h"
#include "render/scene/node.h"
#include "ui/tooltip_content.h"
#include "ui/controls/flex.h"
#include "ui/controls/slot_layout_inputs.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

class InputArea;
class ScrollView;
struct ScrollViewState;

// Adapter that drives a VirtualGridView from an external data source.
//
// The grid only ever materializes a small pool of tiles (sized to the
// visible rows + a small overscan). Tiles are created once via createTile()
// and recycled via bindTile() as the user scrolls or the data changes.
//
// Designed so a future Lua-backed adapter can wrap script callbacks: every
// method takes/returns POD-ish data (indices, plain bools), and createTile()
// would map to a "tile template" callback in script land.
class VirtualGridAdapter {
public:
  virtual ~VirtualGridAdapter() = default;

  // Total number of logical items currently in the data source.
  [[nodiscard]] virtual std::size_t itemCount() const = 0;

  // Build one fresh tile node. Called lazily as the visible window grows.
  // Returned node becomes a child of the grid; do not retain ownership.
  [[nodiscard]] virtual std::unique_ptr<Node> createTile() = 0;

  // Bind item `index` into an existing pool tile. Implementations should
  // mutate controls inside `tile` only; never reparent or rebuild the subtree.
  virtual void bindTile(Node& tile, std::size_t index, bool selected, bool hovered) = 0;

  // Optional: respond to an activation gesture (click). The grid still
  // updates its own selection state and fires onSelectionChanged.
  virtual void onActivate(std::size_t /*index*/) {}

  // Optional tooltip for the item under the pointer.
  [[nodiscard]] virtual std::string itemTooltip(std::size_t /*index*/) const { return {}; }

  // Optional bounds, relative to a cell, for anchoring the item or hovered overlay tooltip.
  [[nodiscard]] virtual std::optional<TooltipAnchorInsets> itemTooltipAnchorInsets(
      std::size_t /*index*/, float /*cellWidth*/, float /*cellHeight*/, bool /*overlayHovered*/
  ) const {
    return std::nullopt;
  }

  // A primary press on empty space (canvas coordinates, scroll included). Return true to capture the press: the
  // drag then reaches onPointerDrag and the release onPointerRelease (rubber-band selection).
  virtual bool onEmptyPointerPress(float /*localX*/, float /*localY*/) { return false; }

  // Return true when an overlay consumed the press.
  virtual bool onPointerPress(
      std::size_t /*index*/, float /*cellLocalX*/, float /*cellLocalY*/, float /*cellWidth*/, float /*cellHeight*/
  ) {
    return false;
  }

  // Called while an adapter-consumed primary-button press is held. Returns true
  // when the adapter changed tile state and needs the visible pool rebound.
  virtual bool onPointerDrag(
      std::optional<std::size_t> /*index*/, float /*localX*/, float /*localY*/, float /*cellWidth*/,
      float /*cellHeight*/
  ) {
    return false;
  }

  struct PointerReleaseResult {
    // The visible pool needs rebinding.
    bool rebind = false;
    // Item to activate. The view activates it after rebinding, as its last
    // action, because activation may destroy the view.
    std::optional<std::size_t> activateIndex;
  };

  // Called when an adapter-consumed primary-button press is released. Must not
  // activate items itself; return the index in activateIndex instead.
  virtual PointerReleaseResult onPointerRelease(std::optional<std::size_t> /*index*/) { return {}; }
  virtual void onPointerCancel() {}

  [[nodiscard]] virtual bool overlayHitTest(
      std::size_t /*index*/, float /*cellLocalX*/, float /*cellLocalY*/, float /*cellWidth*/, float /*cellHeight*/
  ) const {
    return false;
  }

  virtual void applyOverlayHover(Node& /*tile*/, bool /*hovered*/) {}

  // Optional tooltip shown instead of itemTooltip() while the item's overlay is hovered.
  // Anchored by itemTooltipAnchorInsets().
  [[nodiscard]] virtual std::string overlayTooltip(std::size_t /*index*/) const { return {}; }

  // Optional: secondary button press (e.g. context menu). Anchor coordinates are in the panel scene graph
  // (surface-local).
  virtual void onSecondaryActivate(std::size_t /*index*/, float /*anchorX*/, float /*anchorY*/) {}
  // Optional: middle button press on an item (Files: open a folder in a new tab).
  virtual void onMiddleActivate(std::size_t /*index*/) {}
  // Optional: secondary button press on empty space (a background menu), same coordinates.
  virtual void onSecondaryEmpty(float /*anchorX*/, float /*anchorY*/) {}

  // Section headers (VirtualGridView::setSections): one pooled node per visible section, bound to section `section`.
  [[nodiscard]] virtual std::unique_ptr<Node> createSectionHeader() { return nullptr; }
  virtual void bindSectionHeader(Node& /*header*/, std::size_t /*section*/, float /*width*/, float /*height*/) {}

  // Optional, for VirtualGridView::notifyItemsChanged: a value that stays with an item while its index and content
  // change (the hash of a file's path). 0 = no key: its tile is bound again after every change and never moves. An
  // adapter with keys sets the tile's opacity at rest in every bindTile.
  [[nodiscard]] virtual std::uint64_t itemKey(std::size_t /*index*/) const { return 0; }
  [[nodiscard]] virtual std::uint64_t sectionKey(std::size_t /*section*/) const { return 0; }
  // True when `tile`, last bound to an item with the same key, already looks as bindTile would leave it.
  [[nodiscard]] virtual bool tileShows(
      const Node& /*tile*/, std::size_t /*index*/, bool /*selected*/, bool /*hovered*/
  ) const {
    return false;
  }
  // The index of each key in the items of now, or in the ones before the last notifyItemsChanged; nullopt = not there.
  // Asked once per change, for the few tiles that come into view or leave it.
  [[nodiscard]] virtual std::vector<std::optional<std::size_t>>
  findItems(std::span<const std::uint64_t> keys, bool /*before*/) const {
    return std::vector<std::optional<std::size_t>>(keys.size());
  }
  // The last change is laid out: the grid does not ask for the items before it again.
  virtual void changeShown() {}
};

class VirtualGridView : public Flex {
public:
  VirtualGridView();
  ~VirtualGridView() override;

  [[nodiscard]] InputArea* focusArea() const noexcept { return m_inputArea; }

  // Adapter is non-owning and must outlive the grid.
  void setAdapter(VirtualGridAdapter* adapter);
  // State is non-owning and must outlive the grid.
  void bindScrollState(ScrollViewState* state);

  // Notify the grid that the adapter's item count or contents changed.
  void notifyDataChanged();
  // Rebind a single tile if it is currently in the visible window.
  void notifyItemChanged(std::size_t index);
  // The next two need an adapter with item keys; without keys they equal notifyDataChanged().
  // The items are the same in the same order, some look different: only those tiles are bound again.
  void notifyStateChanged();
  // Items came, went or changed place: a tile that still shows its item stays bound, the items in view move from their
  // old place, new ones fade in and removed ones fade out.
  void notifyItemsChanged();
  // The items are of another place (a folder, a view): what moves is at rest and the pending change shows at once.
  void settleItems();
  // The next layout is the one a pane's motion ends with (a pane opens or closes beside this view): the items travel from
  // where they are drawn to their place in it, and the first one in view stays in view. Any other new width shows at once.
  void glideNextLayout();

  void setColumns(std::size_t columns); // 0 = auto from minCellWidth.
  void setMinCellWidth(float width);    // Used when columns == 0.
  // Auto columns keep minCellWidth wide and pack from the leading edge; the rest of the row stays empty.
  void setFixedCellWidth(bool fixed);
  // Columns of the last layout (auto or fixed); keyboard navigation moves by this many per row. Strip mode: 1.
  [[nodiscard]] std::size_t layoutColumns() const noexcept { return m_layoutColumns; }
  void setCellHeight(float height);     // Required unless squareCells is set.
  void setSquareCells(bool square);     // Cell height tracks cell width.
  void setColumnGap(float gap);
  void setRowGap(float gap);
  void setOverscanRows(std::size_t rows);
  // Groups (scrolling mode only): each section starts on a new row under a header `headerHeight` tall that the
  // adapter draws. `starts` = first item of each section, ascending, starts[0] = 0; empty = no sections.
  void setSections(std::vector<std::size_t> starts, float headerHeight);
  // The first item stands alone above the others, as wide as the view and `height` tall, without a section header
  // (scrolling mode only). 0 = a cell like every other.
  void setLead(float height);
  // Empty space under the last row, for a control that floats over the end of the view; a selected item stays clear of it.
  void setEndRoom(float height);
  // The item one row up (-1) or down (+1) in the same column, or the row's last item when that row is shorter;
  // nullopt past the first or last row.
  [[nodiscard]] std::optional<std::size_t> indexInNextRow(std::size_t index, int rowDelta) const;
  // wp_cursor_shape value applied while the pointer is over a cell (0 = inherit).
  void setItemCursorShape(CursorShape shape);
  // Content scale of the hosting surface: sets the scrollbar geometry scale and the pointer
  // travel threshold that separates a click from a drag on an adapter-consumed press.
  void setScale(float scale);

  void scrollToIndex(std::size_t index);
  // Pointer selection can keep the viewport stable until release.
  void setSelectedIndex(std::optional<std::size_t> index, bool scrollToSelection = true);
  [[nodiscard]] std::optional<std::size_t> selectedIndex() const noexcept { return m_selectedIndex; }
  // Surface-local anchor point for item `index` (cell center). False when layout
  // metrics are unavailable or the index is out of range.
  [[nodiscard]] bool absoluteAnchorForIndex(std::size_t index, float& outX, float& outY) const noexcept;
  // The pooled cell node bound to item `index`; nullptr while the item is not on screen.
  [[nodiscard]] Node* nodeForIndex(std::size_t index) const noexcept;
  // Items whose cells intersect the rectangle (canvas coordinates, scroll included), in index order.
  [[nodiscard]] std::vector<std::size_t> indicesInRect(float x0, float y0, float x1, float y1) const;
  // A rubber band drawn over the cells (canvas coordinates); nullopt hides it.
  void setBandRect(std::optional<LayoutRect> rect);
  // The item under a scene point; nullopt over a gap, past the items or outside the view.
  [[nodiscard]] std::optional<std::size_t> indexAtScene(float sceneX, float sceneY) const;
  [[nodiscard]] bool containsScene(float sceneX, float sceneY) const;
  // Items to move for a Page Up/Down step (one viewport of rows, at least one item).
  [[nodiscard]] std::size_t pageItemStride() const noexcept;
  // Column count from the most recent layout pass (for keyboard navigation).
  [[nodiscard]] std::size_t layoutColumnCount() const noexcept { return m_layoutColumns; }

  void setOnSelectionChanged(std::function<void(std::optional<std::size_t>)> callback);
  // The pointer moving onto an item selects it, so hover and keyboard share one highlight.
  void setSelectionFollowsHover(bool follows) noexcept { m_selectionFollowsHover = follows; }

  // Paged mode (rows > 0): pages of columns x rows slide horizontally, `pageGap` apart; a press-drag swipes,
  // and a click activates on release. rows 0 = one vertically scrolling grid.
  void setPaged(std::size_t rows, float pageGap);
  [[nodiscard]] std::size_t pageCount() const noexcept { return m_pageCount; }
  // Strip mode: one row of fixed minCellWidth cells scrolling horizontally and freely, `columnGap` apart; only the
  // cells near the viewport are bound. Sections, rubber band and paging do not apply; the last of setStrip and
  // setPaged wins. The view is one cell (plus padding and a shown scrollbar) tall, and in RTL starts at the leading
  // edge when the mode is set.
  void setStrip(bool strip);
  [[nodiscard]] bool strip() const noexcept { return m_strip; }
  [[nodiscard]] std::size_t currentPage() const noexcept;
  void scrollToPage(std::size_t page);
  // Called after a layout or scroll when the current page or the page count changes.
  void setOnPageChanged(std::function<void(std::size_t page, std::size_t pages)> callback);

  [[nodiscard]] ScrollView& scrollView() noexcept { return *m_scroll; }
  // The pooled nodes, the hidden ones too, for motion inside them.
  [[nodiscard]] const std::vector<Node*>& tiles() const noexcept { return m_pool; }
  [[nodiscard]] const std::vector<Node*>& sectionHeaders() const noexcept { return m_headerPool; }

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  class Canvas;
  struct Item;
  struct Origin;
  struct Places;
  struct Reflow;

  [[nodiscard]] std::unique_ptr<Item> makeItem();
  void swapSlots(std::size_t a, std::size_t b);
  void settle(Item& item);
  void retire(Item& item);
  void setShown(Item& item, float shown);
  void travel(Item& item, const Origin& from);
  void fadeIn(Item& item, bool afterMove);
  void fadeOut(Item& item);
  // Takes the tiles in view to the slots their items have now; the tiles of items that leave go to m_leaving.
  void matchItems(Reflow& reflow, std::size_t firstRow, std::size_t lastRow, std::size_t poolRows);
  void startReflow(Reflow& reflow);
  [[nodiscard]] Origin originOf(const Item& item, const Reflow& reflow, float width) const;
  void swapPlaces(Places& places);

  void onScrollChanged(float offset);
  void onPointerEnter(float localX, float localY);
  void onPointerMotion(float localX, float localY);
  void onPointerLeave();
  void onPointerPress(float localX, float localY);
  void onPointerRelease(float localX, float localY);
  void onPoolTooltipMotion(std::size_t slot, float localX, float localY);
  void onPoolTooltipLeave(std::size_t slot);
  void onSecondaryPointerPress(float localX, float localY);
  [[nodiscard]] std::optional<std::size_t> indexAt(float localX, float localY) const noexcept;
  void cellLocalAt(float localX, float localY, std::size_t index, float& cellLocalX, float& cellLocalY) const noexcept;
  void cellOrigin(std::size_t index, float& x, float& y) const noexcept;
  [[nodiscard]] LayoutSize cellSize(std::size_t index) const noexcept;
  [[nodiscard]] bool hasLead() const noexcept {
    return m_leadHeight > 0.0F && !m_strip && m_pageRows == 0 && m_itemCount > 0;
  }
  // How much lower the rows under the lead item start than under a first row of cells with a header.
  [[nodiscard]] float leadShift() const noexcept;
  void notifyPageChanged();
  [[nodiscard]] std::size_t visualCol(std::size_t col) const noexcept {
    return Style::rtl() ? m_layoutColumns - 1 - col : col;
  }
  void setOverlayHoveredForIndex(std::size_t index, bool hovered);
  // Section geometry for `columns` (one section from 0 without setSections); returns the row count.
  std::size_t layoutSections(std::size_t columns);
  [[nodiscard]] std::size_t sectionOfRow(std::size_t row) const noexcept;
  [[nodiscard]] std::size_t sectionEnd(std::size_t section) const noexcept;
  [[nodiscard]] float sectionTop(std::size_t section) const noexcept;
  [[nodiscard]] float rowTop(std::size_t row) const noexcept;
  [[nodiscard]] std::size_t rowAtY(float y) const noexcept;
  [[nodiscard]] std::pair<std::size_t, std::size_t> visibleScrollRows(float offset, float viewportH) const noexcept;
  [[nodiscard]] std::pair<std::size_t, std::size_t> rowColOf(std::size_t index) const noexcept;
  [[nodiscard]] std::optional<std::size_t> indexAtRowCol(std::size_t row, std::size_t col) const noexcept;
  void updateTooltipAnchor(std::size_t slot, std::size_t index, bool overlayHovered);

  ScrollView* m_scroll = nullptr;
  Canvas* m_canvas = nullptr;
  float m_canvasHeight = 0.0F; // max(content, viewport) unless paged
  Node* m_band = nullptr;
  InputArea* m_inputArea = nullptr;

  VirtualGridAdapter* m_adapter = nullptr;
  std::vector<Node*> m_pool;
  std::vector<InputArea*> m_poolTooltipAreas;
  std::vector<std::optional<std::size_t>> m_slotBoundIndex;
  std::vector<bool> m_slotBoundSelected;
  std::vector<bool> m_slotBoundHovered;
  std::vector<bool> m_slotBoundOverlayHovered;
  SlotLayoutInputs m_tileLayoutInputs;
  std::vector<std::unique_ptr<Item>> m_items;       // per slot of m_pool
  std::vector<std::unique_ptr<Item>> m_headerItems; // per node of m_headerPool
  std::vector<std::unique_ptr<Item>> m_leaving;     // out of the pool until their motion ends
  std::vector<std::unique_ptr<Item>> m_spare;       // hidden tiles for the slots that m_leaving empties
  bool m_stateChanged = false;
  bool m_itemsChanged = false;
  bool m_glides = false; // glideNextLayout

  std::size_t m_columns = 0;
  float m_minCellWidth = 96.0F;
  bool m_fixedCellWidth = false;
  float m_cellHeight = 96.0F;
  bool m_squareCells = true;
  float m_columnGap = 4.0F;
  float m_rowGap = 4.0F;
  std::size_t m_overscanRows = 2;
  std::vector<std::size_t> m_sectionWanted{0};  // as set
  std::vector<std::size_t> m_sectionStarts{0};  // the non-empty ones of the last layout
  float m_sectionHeaderH = 0.0F;
  float m_leadHeight = 0.0F;
  float m_endRoom = 0.0F;
  std::vector<std::size_t> m_sectionFirstRow{0}; // per section, for m_layoutColumns
  std::size_t m_rowCount = 0;
  std::vector<Node*> m_headerPool;
  std::vector<std::optional<std::size_t>> m_headerBound; // section bound to each header node
  std::optional<CursorShape> m_itemCursorShape;
  float m_scale = 1.0F;

  std::optional<std::size_t> m_selectedIndex;
  std::optional<std::size_t> m_hoveredIndex;
  bool m_selectionFollowsHover = false;
  std::optional<std::size_t> m_hoveredOverlayIndex;
  std::function<void(std::optional<std::size_t>)> m_onSelectionChanged;

  // Most recent layout snapshot — used by hit-testing and scrollToIndex
  // without rerunning measurement.
  std::size_t m_layoutColumns = 1;
  float m_cellWidth = 0.0F;
  float m_cellHeightResolved = 0.0F;
  float m_virtualWidth = 0.0F;
  float m_virtualHeight = 0.0F;
  std::size_t m_visibleStartIndex = 0;
  // The last completed flat-grid layout remains valid until its visible row range changes.
  bool m_scrollRangeValid = false;
  std::size_t m_scrollFirstRow = 0, m_scrollLastRow = 0;
  float m_scrollViewportW = 0.0F, m_scrollViewportH = 0.0F;
  std::size_t m_itemCount = 0;
  bool m_pendingScrollToIndex = false;
  std::size_t m_pendingScrollIndex = 0;
  bool m_adapterPointerCapture = false;
  // Press point of the captured press, and whether the pointer has travelled
  // far enough since for the gesture to count as a drag. Only meaningful while
  // m_adapterPointerCapture holds, and both are set when capture begins.
  float m_pressLocalX = 0.0F;
  float m_pressLocalY = 0.0F;
  bool m_dragThresholdPassed = false;
  // Hides the hovered item's tooltip after an adapter-consumed press, until the hover target changes.
  bool m_tooltipSuppressed = false;

  bool m_strip = false;
  bool m_stripScrollToEnd = false;
  std::size_t m_pageRows = 0;
  float m_pageGap = 0.0F;
  float m_pageStride = 0.0F; // viewport width + page gap, from the last layout
  std::size_t m_pageCount = 1;
  std::optional<std::size_t> m_reportedPage;
  std::size_t m_reportedPageCount = 0;
  std::optional<std::size_t> m_pendingPage;
  std::function<void(std::size_t, std::size_t)> m_onPageChanged;
  // Paged mode: a left press not taken by the adapter; it swipes once past the drag threshold.
  bool m_swipePress = false;
  bool m_swiping = false;
  std::optional<std::size_t> m_swipePressIndex;
  float m_swipePressViewX = 0.0F;
};
