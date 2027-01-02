#include "ui/controls/virtual_list_view.h"

#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"
#include "ui/tooltip/tooltip_manager.h"

#include <algorithm>
#include <cmath>
#include "core/input/input_codes.h"
#include <memory>

class VirtualListView::Canvas : public Node {
public:
  Canvas() = default;

  void setVirtualSize(float width, float height) {
    m_virtualWidth = std::max(0.0F, width);
    m_virtualHeight = std::max(0.0F, height);
    setSize(m_virtualWidth, m_virtualHeight);
  }

protected:
  LayoutSize doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) override {
    return constraints.constrain(LayoutSize{.width = m_virtualWidth, .height = m_virtualHeight});
  }

  void doLayout(Renderer& /*renderer*/) override {}

  void doArrange(Renderer& /*renderer*/, const LayoutRect& rect) override {
    setPosition(rect.x, rect.y);
    setSize(m_virtualWidth, m_virtualHeight);
  }

private:
  float m_virtualWidth = 0.0F;
  float m_virtualHeight = 0.0F;
};

class VirtualListView::Slot : public InputArea {
public:
  explicit Slot(std::unique_ptr<Node> item) {
    if (item != nullptr) {
      m_item = addChild(std::move(item));
    }
  }

  [[nodiscard]] Node* item() const noexcept { return m_item; }
  [[nodiscard]] std::optional<std::size_t> boundIndex() const noexcept { return m_boundIndex; }

  void setBoundIndex(std::optional<std::size_t> index) { m_boundIndex = index; }

  void setItemGeometry(float width, float height) {
    setSize(width, height);
    if (m_item != nullptr) {
      m_item->setPosition(0.0F, 0.0F);
      m_item->setSize(width, height);
    }
  }

private:
  Node* m_item = nullptr;
  std::optional<std::size_t> m_boundIndex;
};

namespace {

  int widthCacheKey(float width) { return static_cast<int>(std::lround(std::max(0.0F, width))); }

  float saneHeight(float height) {
    if (!std::isfinite(height)) {
      return 1.0F;
    }
    return std::max(1.0F, height);
  }

} // namespace

VirtualListView::VirtualListView() {
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  setGap(0.0F);
  setPadding(0.0F);
  setFillWidth(true);
  setFillHeight(true);

  auto scroll = std::make_unique<ScrollView>();
  scroll->setFlexGrow(1.0F);
  scroll->setViewportPaddingH(0.0F);
  scroll->setViewportPaddingV(0.0F);
  scroll->setOnScrollChanged([this](float offset) { onScrollChanged(offset); });
  m_scroll = static_cast<ScrollView*>(addChild(std::move(scroll)));

  auto canvas = std::make_unique<Canvas>();
  m_canvas = static_cast<Canvas*>(m_scroll->content()->addChild(std::move(canvas)));
}

void VirtualListView::bindScrollState(ScrollViewState* state) { m_scroll->bindState(state); }

void VirtualListView::setAdapter(VirtualListAdapter* adapter) {
  if (m_adapter == adapter) {
    return;
  }
  m_adapter = adapter;
  if (m_canvas != nullptr) {
    for (Slot* slot : m_pool) {
      if (slot != nullptr) {
        m_canvas->removeChild(slot);
      }
    }
  }
  m_pool.clear();
  m_slotBoundIndex.clear();
  m_slotBoundKey.clear();
  m_slotBoundRevision.clear();
  m_slotBoundWidthKey.clear();
  m_slotBoundHovered.clear();
  m_heightCache.clear();
  m_itemHeights.clear();
  m_itemOffsets.clear();
  m_hoveredIndex.reset();
  markLayoutDirty();
}

void VirtualListView::notifyDataChanged() {
  clearSlotBindings();
  m_heightCache.clear();
  m_itemHeights.clear();
  m_itemOffsets.clear();
  markLayoutDirty();
}

void VirtualListView::notifyItemChanged(std::size_t index) {
  clearHeightCache(index);
  for (auto& boundIndex : m_slotBoundIndex) {
    if (boundIndex.has_value() && *boundIndex == index) {
      boundIndex.reset();
      markLocalLayoutDirty(); // the view's own size comes from its parent alone
    }
  }
}

void VirtualListView::setAnchorBottom(bool anchor) {
  if (m_anchorBottom != anchor) {
    m_anchorBottom = anchor;
    markLayoutDirty();
  }
}

void VirtualListView::setItemGap(float gap) {
  const float next = std::max(0.0F, gap);
  if (m_itemGap == next) {
    return;
  }
  m_itemGap = next;
  markLayoutDirty();
}

void VirtualListView::setOverscanItems(std::size_t items) {
  if (m_overscanItems == items) {
    return;
  }
  m_overscanItems = items;
  markLayoutDirty();
}

void VirtualListView::setContentScale(float scale) {
  if (m_scroll != nullptr) {
    m_scroll->setContentScale(scale);
  }
}

void VirtualListView::scrollToIndex(std::size_t index) {
  m_pendingScrollToIndex = true;
  m_pendingScrollIndex = index;
  markLayoutDirty();
}

void VirtualListView::setHeader(std::unique_ptr<Node> header) {
  m_header = m_scroll->content()->insertChildAt(0, std::move(header));
  m_scroll->content()->setAlign(FlexAlign::Stretch);
  markLayoutDirty();
}

void VirtualListView::setEndRoom(float height) {
  if (m_endRoom != height) {
    m_endRoom = height;
    markLayoutDirty();
  }
}

const VirtualListView::Slot* VirtualListView::slotOf(const Node* node) const noexcept {
  while (node != nullptr && node->parent() != m_canvas) {
    node = node->parent();
  }
  return static_cast<const Slot*>(node);
}

std::vector<std::size_t> VirtualListView::wantedItems(std::size_t first, std::size_t end) const {
  std::vector<std::size_t> wanted;
  for (std::size_t index = first; index < end; ++index) {
    wanted.push_back(index);
  }
  const InputDispatcher* input = InputDispatcher::owning(this);
  const Slot* held = input != nullptr ? slotOf(input->focusedArea()) : nullptr;
  if (held == nullptr || !held->boundIndex().has_value() || *held->boundIndex() >= m_itemCount) {
    return wanted;
  }
  const std::size_t at = *held->boundIndex();
  for (std::size_t index = at == 0 ? 0 : at - 1; index < std::min(at + 2, m_itemCount); ++index) {
    if (index < first || index >= end) {
      wanted.push_back(index);
    }
  }
  return wanted;
}

void VirtualListView::orderSlots() {
  std::vector<std::pair<std::size_t, Slot*>> shown;
  for (const auto& child : m_canvas->children()) {
    auto* slot = static_cast<Slot*>(child.get());
    if (slot->visible() && slot->boundIndex().has_value()) {
      shown.emplace_back(*slot->boundIndex(), slot);
    }
  }
  const auto byIndex = &std::pair<std::size_t, Slot*>::first;
  if (std::ranges::is_sorted(shown, {}, byIndex)) {
    return;
  }
  std::ranges::sort(shown, {}, byIndex);
  for (const auto& [index, slot] : shown) {
    m_canvas->moveChildToEnd(slot);
  }
}

void VirtualListView::keyboardFocusEntered(const Node& focused) {
  const Slot* slot = slotOf(&focused);
  if (slot == nullptr || !slot->boundIndex().has_value() || *slot->boundIndex() >= m_itemCount) {
    return;
  }
  const std::size_t index = *slot->boundIndex();
  // With room for the focus ring; the first item brings the header with it.
  const float ring = Style::focusRingGap + Style::focusRingWidth;
  const float top = index == 0 ? 0.0F : m_headerHeight + m_itemOffsets[index] - ring;
  const float bottom = m_headerHeight + m_itemOffsets[index] + m_itemHeights[index] + ring;
  const float view = std::max(0.0F, height() - 2.0F * m_scroll->viewportPaddingV());
  if (top < m_scroll->scrollOffset()) {
    m_scroll->setScrollOffset(top);
  } else if (bottom > m_scroll->scrollOffset() + view) {
    m_scroll->setScrollOffset(bottom - view);
  }
}

void VirtualListView::doLayout(Renderer& renderer) {
  if (m_adapter == nullptr || m_scroll == nullptr || m_canvas == nullptr) {
    Flex::doLayout(renderer);
    return;
  }

  const float ourW = std::max(0.0F, width());
  const float ourH = std::max(0.0F, height());
  // The view's width caps its content column, so it is set before the padding is read.
  m_scroll->setFrameSize(ourW, ourH);
  const float padH = m_scroll->viewportPaddingLeft();
  const float padV = m_scroll->viewportPaddingV();
  const float viewportW = std::max(0.0F, ourW - padH - m_scroll->viewportPaddingRight());
  const float viewportH = std::max(0.0F, ourH - 2.0F * padV);
  recomputeMetrics(renderer, viewportW);
  if (m_anchorBottom && m_virtualHeight < viewportH) {
    const float shift = viewportH - m_virtualHeight;
    for (float& offset : m_itemOffsets) {
      offset += shift;
    }
    m_virtualHeight = viewportH;
  }
  m_canvas->setVirtualSize(m_virtualWidth, m_virtualHeight + m_endRoom);
  if (m_header != nullptr) {
    LayoutConstraints asWide;
    asWide.setExactWidth(viewportW);
    m_headerHeight = m_header->measure(renderer, asWide).height;
  }
  std::vector<float> marks;
  for (const std::size_t index : m_markedItems) {
    if (index < m_itemCount && m_virtualHeight > 0.0F) {
      marks.push_back((m_headerHeight + m_itemOffsets[index]) / (m_headerHeight + m_virtualHeight + m_endRoom));
    }
  }
  m_scroll->setMarks(std::move(marks));

  if (m_pendingScrollToIndex) {
    m_pendingScrollToIndex = false;
    if (m_pendingScrollIndex < m_itemCount && m_pendingScrollIndex < m_itemOffsets.size()) {
      m_scroll->requestScrollToOffset(m_headerHeight + m_itemOffsets[m_pendingScrollIndex]);
    }
  }

  // Where the view is over the items, which start under the header.
  const float scrollY = m_scroll->scrollOffset() - m_headerHeight;
  const float scrollBottom = scrollY + viewportH;
  std::size_t first = firstVisibleIndex(scrollY);
  std::size_t end = visibleEndIndex(first, scrollBottom);
  if (first > m_overscanItems) {
    first -= m_overscanItems;
  } else {
    first = 0;
  }
  end = std::min(m_itemCount, end + m_overscanItems);

  const std::vector<std::size_t> wanted = wantedItems(first, end);
  while (m_pool.size() < wanted.size()) {
    auto item = m_adapter->createItem();
    if (item == nullptr) {
      break;
    }
    auto slot = std::make_unique<Slot>(std::move(item));
    Slot* slotPtr = slot.get();
    slot->setVisible(false);
    slot->setParticipatesInLayout(false);
    slot->setOnEnter([this, slotPtr](const InputArea::PointerData&) { setHoveredIndex(slotPtr->boundIndex()); });
    slot->setOnMotion([this, slotPtr](const InputArea::PointerData&) { setHoveredIndex(slotPtr->boundIndex()); });
    slot->setOnLeave([this, slotPtr] {
      if (m_hoveredIndex == slotPtr->boundIndex()) {
        setHoveredIndex(std::nullopt);
      }
    });
    if (m_adapter->hasItemMenu()) {
      slot->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
    }
    slot->setOnPress([this, slotPtr](const InputArea::PointerData& data) {
      if (!data.pressed && data.button == BTN_LEFT) {
        activateSlot(*slotPtr);
      } else if (!data.pressed && data.button == BTN_RIGHT && m_adapter != nullptr && slotPtr->boundIndex().has_value()) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(slotPtr, x, y);
        m_adapter->onItemMenu(*slotPtr->boundIndex(), x + data.localX, y + data.localY);
      }
    });
    m_pool.push_back(static_cast<Slot*>(m_canvas->addChild(std::move(slot))));
    m_slotBoundIndex.emplace_back();
    m_slotBoundKey.push_back(0);
    m_slotBoundRevision.push_back(0);
    m_slotBoundWidthKey.push_back(0);
    m_slotBoundHovered.push_back(false);
  }

  // A slot that has a wanted item keeps it, so what stays in view is not bound again; the others take the new ones.
  std::vector<bool> slotActive(m_pool.size(), false);
  std::vector<std::size_t> slotOfItem(wanted.size(), m_pool.size());
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    for (std::size_t slotIndex = 0; slotIndex < m_pool.size(); ++slotIndex) {
      if (!slotActive[slotIndex] && m_pool[slotIndex]->boundIndex() == wanted[i]) {
        slotOfItem[i] = slotIndex;
        slotActive[slotIndex] = true;
        break;
      }
    }
  }
  for (std::size_t i = 0, next = 0; i < wanted.size(); ++i) {
    if (slotOfItem[i] != m_pool.size()) {
      continue;
    }
    while (next < m_pool.size() && slotActive[next]) {
      ++next;
    }
    if (next < m_pool.size()) {
      slotOfItem[i] = next;
      slotActive[next] = true;
    }
  }

  if (!wanted.empty()) {
    const int bindWidthKey = widthCacheKey(viewportW);
    // Item heights vary, so the width alone keys the shared inputs; a height change resizes the slot and dirties it.
    const SlotLayoutInputs slotInputs = SlotLayoutInputs::of(renderer, viewportW, 0.0F);
    const bool layoutAllSlots = slotInputs != m_slotLayoutInputs;
    m_slotLayoutInputs = slotInputs;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
      const std::size_t index = wanted[i];
      const std::size_t slotIndex = slotOfItem[i];
      if (slotIndex >= m_pool.size() || index >= m_itemHeights.size() || index >= m_itemOffsets.size()) {
        continue;
      }
      Slot* slot = m_pool[slotIndex];

      const float itemH = m_itemHeights[index];
      const float itemY = m_itemOffsets[index];
      const std::uint64_t key = m_adapter->itemKey(index);
      const std::uint64_t revision = m_adapter->itemRevision(index);
      const bool hovered = m_hoveredIndex.has_value() && *m_hoveredIndex == index;
      const bool dirty = !m_slotBoundIndex[slotIndex].has_value()
          || *m_slotBoundIndex[slotIndex] != index
          || m_slotBoundKey[slotIndex] != key
          || m_slotBoundRevision[slotIndex] != revision
          || m_slotBoundWidthKey[slotIndex] != bindWidthKey
          || m_slotBoundHovered[slotIndex] != hovered;

      // The slot's own index: notifyDataChanged() clears m_slotBoundIndex, and the keys stay.
      const bool otherItem =
          slot->boundIndex().has_value() && (*slot->boundIndex() != index || m_slotBoundKey[slotIndex] != key);
      const bool moved = slot->visible() && std::abs(slot->y() - itemY) >= 0.5F;
      if (otherItem || moved) {
        TooltipManager::instance().onContentMoved(slot, !moved);
      }

      slot->setBoundIndex(index);
      slot->setEnabled(m_adapter->itemInteractive(index));
      slot->setPosition(0.0F, itemY);
      slot->setItemGeometry(viewportW, itemH);

      if (dirty && slot->item() != nullptr) {
        m_adapter->bindItem(renderer, *slot->item(), index, viewportW, hovered);
        m_slotBoundIndex[slotIndex] = index;
        m_slotBoundKey[slotIndex] = key;
        m_slotBoundRevision[slotIndex] = revision;
        m_slotBoundWidthKey[slotIndex] = bindWidthKey;
        m_slotBoundHovered[slotIndex] = hovered;
      }

      slot->setVisible(true);
      // A scroll only moves the content: a slot that kept its item and inputs keeps its layout.
      if (dirty || layoutAllSlots || slot->layoutDirty()) {
        slot->layout(renderer);
      }
    }
  }

  for (std::size_t slotIndex = 0; slotIndex < m_pool.size(); ++slotIndex) {
    if (slotActive[slotIndex] || m_pool[slotIndex] == nullptr) {
      continue;
    }
    if (m_pool[slotIndex]->visible()) {
      TooltipManager::instance().onContentMoved(m_pool[slotIndex], false);
    }
    m_pool[slotIndex]->setVisible(false);
    m_pool[slotIndex]->setBoundIndex(std::nullopt);
    m_pool[slotIndex]->setEnabled(false);
    m_slotBoundIndex[slotIndex].reset();
  }
  orderSlots();

  Flex::doLayout(renderer);
}

LayoutSize VirtualListView::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  const float w = constraints.hasExactWidth() ? constraints.maxWidth
      : constraints.hasMaxWidth               ? constraints.maxWidth
                                              : 0.0F;
  const float h = constraints.hasExactHeight() ? constraints.maxHeight
      : constraints.hasMaxHeight               ? constraints.maxHeight
                                               : 0.0F;
  return LayoutSize{.width = w, .height = h};
}

void VirtualListView::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void VirtualListView::onScrollChanged(float /*offset*/) {
  // Rows entering the view need binding; the rest of the window keeps its layout.
  markLocalLayoutDirty();
  if (m_onScrolled) {
    m_onScrolled();
  }
}

void VirtualListView::setMarkedItems(std::vector<std::size_t> items) {
  if (items != m_markedItems) {
    m_markedItems = std::move(items);
    markLayoutDirty();
  }
}

void VirtualListView::setHoveredIndex(std::optional<std::size_t> index) {
  if (m_hoveredIndex == index) {
    return;
  }
  m_hoveredIndex = index;
  markLocalLayoutDirty();
}

void VirtualListView::activateSlot(const Slot& slot) {
  if (m_adapter == nullptr || !slot.boundIndex().has_value()) {
    return;
  }
  m_adapter->onActivate(*slot.boundIndex());
}

void VirtualListView::recomputeMetrics(Renderer& renderer, float width) {
  m_itemCount = m_adapter != nullptr ? m_adapter->itemCount() : 0;
  m_virtualWidth = std::max(0.0F, width);
  m_itemHeights.resize(m_itemCount);
  m_itemOffsets.resize(m_itemCount + 1);
  if (m_itemCount > 0 && m_adapter->itemsShareHeight()) {
    const float height = saneHeight(m_adapter->measureItem(renderer, 0, width));
    std::ranges::fill(m_itemHeights, height);
    for (std::size_t index = 0; index < m_itemCount; ++index) {
      m_itemOffsets[index] = static_cast<float>(index) * (height + m_itemGap);
    }
    m_virtualHeight = m_itemOffsets[m_itemCount - 1] + height;
    m_itemOffsets[m_itemCount] = m_virtualHeight;
    return;
  }

  m_heightCache.resize(m_itemCount);
  const int widthKey = widthCacheKey(width);
  float cursor = 0.0F;
  for (std::size_t index = 0; index < m_itemCount; ++index) {
    const std::uint64_t key = m_adapter->itemKey(index);
    const std::uint64_t revision = m_adapter->itemRevision(index);
    HeightCache& cache = m_heightCache[index];
    if (!cache.valid || cache.key != key || cache.revision != revision || cache.widthKey != widthKey) {
      cache.key = key;
      cache.revision = revision;
      cache.widthKey = widthKey;
      cache.height = saneHeight(m_adapter->measureItem(renderer, index, width));
      cache.valid = true;
    }

    m_itemOffsets[index] = cursor;
    m_itemHeights[index] = saneHeight(m_adapter->itemHeightOverride(index, cache.height));
    cursor += m_itemHeights[index];
    if (index + 1 < m_itemCount) {
      cursor += m_itemGap;
    }
  }

  m_itemOffsets[m_itemCount] = cursor;
  m_virtualHeight = cursor;
}

void VirtualListView::clearSlotBindings() {
  for (auto& index : m_slotBoundIndex) {
    index.reset();
  }
}

void VirtualListView::clearHeightCache(std::size_t index) {
  if (index < m_heightCache.size()) {
    m_heightCache[index].valid = false;
  }
}

std::size_t VirtualListView::firstVisibleIndex(float scrollY) const noexcept {
  if (m_itemCount == 0 || m_itemOffsets.empty()) {
    return 0;
  }
  const auto begin = m_itemOffsets.begin();
  const auto end = m_itemOffsets.begin() + static_cast<std::ptrdiff_t>(m_itemCount);
  auto it = std::upper_bound(begin, end, std::max(0.0F, scrollY));
  std::size_t index = it == begin ? 0 : static_cast<std::size_t>((it - begin) - 1);
  while (index + 1 < m_itemCount
         && index < m_itemHeights.size()
         && m_itemOffsets[index] + m_itemHeights[index] < scrollY) {
    ++index;
  }
  return std::min(index, m_itemCount - 1);
}

std::size_t VirtualListView::visibleEndIndex(std::size_t first, float scrollBottom) const noexcept {
  std::size_t index = first;
  while (index < m_itemCount && index < m_itemOffsets.size() && m_itemOffsets[index] < scrollBottom) {
    ++index;
  }
  return index;
}
