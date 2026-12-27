#pragma once

#include "render/scene/node.h"
#include "ui/controls/flex.h"
#include "ui/controls/slot_layout_inputs.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <functional>
#include <vector>

class Renderer;
class ScrollView;
struct ScrollViewState;

// Adapter that drives a VirtualListView from an external data source.
//
// The list materializes only the visible items plus a small overscan. Items are
// created once via createItem() and recycled via bindItem() as the user scrolls
// or the data changes. Rows may have variable heights; measureItem() must be
// pure measurement work and should not mutate scene children or upload textures.
class VirtualListAdapter {
public:
  virtual ~VirtualListAdapter() = default;

  [[nodiscard]] virtual std::size_t itemCount() const = 0;
  [[nodiscard]] virtual std::uint64_t itemKey(std::size_t index) const { return static_cast<std::uint64_t>(index); }
  [[nodiscard]] virtual std::uint64_t itemRevision(std::size_t /*index*/) const { return 0; }
  [[nodiscard]] virtual bool itemInteractive(std::size_t /*index*/) const { return false; }

  [[nodiscard]] virtual float measureItem(Renderer& renderer, std::size_t index, float width) = 0;
  // The height the list lays the item out at, asked on every layout; measured is the cached measureItem result. An
  // adapter animates an item's height here and marks the list layout dirty each frame.
  [[nodiscard]] virtual float itemHeightOverride(std::size_t /*index*/, float measured) { return measured; }
  [[nodiscard]] virtual std::unique_ptr<Node> createItem() = 0;
  virtual void bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) = 0;
  virtual void onActivate(std::size_t /*index*/) {}
  // True: items take the right button, and a right click calls onItemMenu with the click in the root node's space
  // (Node::absolutePosition), as AppWindow::openContextMenu takes it.
  [[nodiscard]] virtual bool hasItemMenu() const { return false; }
  virtual void onItemMenu(std::size_t /*index*/, float /*sceneX*/, float /*sceneY*/) {}
  // True: every item has the height of the first and itemHeightOverride() is not used. The list then measures one item
  // and asks for the key and revision of the items in view only, so a layout costs the same at any length.
  [[nodiscard]] virtual bool itemsShareHeight() const { return false; }
};

class VirtualListView : public Flex {
public:
  VirtualListView();

  // Adapter is non-owning and must outlive the list.
  void setAdapter(VirtualListAdapter* adapter);
  // State is non-owning and must outlive the list.
  void bindScrollState(ScrollViewState* state);

  // Measures and binds every item again. An adapter whose itemRevision() covers all an item shows calls
  // markLayoutDirty() instead: only the items that changed are measured.
  void notifyDataChanged();
  void notifyItemChanged(std::size_t index);

  void setItemGap(float gap);
  // A node above the first item, as wide as the items and as high as it needs, that scrolls with them. Call it once.
  void setHeader(std::unique_ptr<Node> header);
  // Empty space under the last item.
  void setEndRoom(float height);
  // The item with the keyboard focus stays bound while it is out of view, with the ones beside it, so Tab goes on
  // from it; a focus that moves by Tab is scrolled into view.
  void keyboardFocusEntered(const Node& focused) override;
  // Items shorter than the viewport sit at its bottom (a chat log).
  void setAnchorBottom(bool anchor);
  void setOverscanItems(std::size_t items);
  // Content scale of the hosting surface; scales the scrollbar geometry.
  void setContentScale(float scale);
  void scrollToIndex(std::size_t index);

  [[nodiscard]] ScrollView& scrollView() noexcept { return *m_scroll; }
  // Runs after the scroll offset changed (user scroll, stick to bottom or a programmatic scroll).
  void setOnScrolled(std::function<void()> callback) { m_onScrolled = std::move(callback); }
  // Scrollbar marks at these items' tops.
  void setMarkedItems(std::vector<std::size_t> items);

protected:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

private:
  class Canvas;
  class Slot;

  struct HeightCache {
    std::uint64_t key = 0;
    std::uint64_t revision = 0;
    int widthKey = 0;
    float height = 0.0F;
    bool valid = false;
  };

  void onScrollChanged(float offset);
  void setHoveredIndex(std::optional<std::size_t> index);
  void activateSlot(const Slot& slot);
  void recomputeMetrics(Renderer& renderer, float width);
  void clearSlotBindings();
  void clearHeightCache(std::size_t index);
  [[nodiscard]] std::size_t firstVisibleIndex(float scrollY) const noexcept;
  [[nodiscard]] std::size_t visibleEndIndex(std::size_t first, float scrollBottom) const noexcept;
  // The slot that `node` is in; nullptr outside the items.
  [[nodiscard]] const Slot* slotOf(const Node* node) const noexcept;
  // The items to hold in slots: the ones from `first` to `end`, and those around the keyboard focus.
  [[nodiscard]] std::vector<std::size_t> wantedItems(std::size_t first, std::size_t end) const;
  void orderSlots();

  ScrollView* m_scroll = nullptr;
  Node* m_header = nullptr;
  float m_headerHeight = 0.0F;
  float m_endRoom = 0.0F;
  Canvas* m_canvas = nullptr;

  VirtualListAdapter* m_adapter = nullptr;
  std::vector<Slot*> m_pool;
  std::vector<std::optional<std::size_t>> m_slotBoundIndex;
  std::vector<std::uint64_t> m_slotBoundKey;
  std::vector<std::uint64_t> m_slotBoundRevision;
  std::vector<int> m_slotBoundWidthKey;
  std::vector<bool> m_slotBoundHovered;
  SlotLayoutInputs m_slotLayoutInputs;

  std::vector<HeightCache> m_heightCache;
  std::vector<float> m_itemHeights;
  std::vector<float> m_itemOffsets;

  std::function<void()> m_onScrolled;
  std::vector<std::size_t> m_markedItems;
  float m_itemGap = 0.0F;
  bool m_anchorBottom = false;
  float m_virtualWidth = 0.0F;
  float m_virtualHeight = 0.0F;
  std::size_t m_overscanItems = 3;
  std::size_t m_itemCount = 0;
  std::optional<std::size_t> m_hoveredIndex;
  bool m_pendingScrollToIndex = false;
  std::size_t m_pendingScrollIndex = 0;
};
