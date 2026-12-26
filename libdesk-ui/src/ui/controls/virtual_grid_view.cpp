#include "ui/controls/virtual_grid_view.h"

#include "core/input/pointer_axis.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include "core/input/input_codes.h"
#include <memory>
#include <unordered_map>
#include <utility>

namespace {
  thread_local bool proofGridFast=false;
  thread_local std::uint64_t proofLayouts=0,proofSameRange=0;
  constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);
  // A longer list changes at once: findItems walks all of it.
  constexpr std::size_t kReflowMaxItems = 20000;
  // More tiles than this leaving the view at one time are gone at once; each one needs a tile of its own.
  constexpr std::size_t kMaxLeaving = 24;

  void forgetItemHover(InputArea* area) {
    if (area != nullptr && area->hovered()) {
      if (auto* input = InputDispatcher::owning(area)) {
        input->forgetHover(area);
      }
    }
  }
} // namespace

void virtualGridProofSetMode(bool enabled) noexcept {proofGridFast=enabled;}
std::uint64_t virtualGridProofLayouts() noexcept {return proofLayouts;}
std::uint64_t virtualGridProofSkipped() noexcept {return proofSameRange;}

// Internal canvas that reports a virtual size set externally and never moves
// its children during its own layout pass — VirtualGridView positions pool
// tiles and the overlay InputArea explicitly.
class VirtualGridView::Canvas : public Node {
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

  void doLayout(Renderer& /*renderer*/) override {
    // Tiles and the input overlay are positioned by VirtualGridView::doLayout.
  }

  void doArrange(Renderer& /*renderer*/, const LayoutRect& rect) override {
    setPosition(rect.x, rect.y);
    setSize(m_virtualWidth, m_virtualHeight);
  }

private:
  float m_virtualWidth = 0.0F;
  float m_virtualHeight = 0.0F;
};

// A pooled node: the keyed item it shows and its motion.
struct VirtualGridView::Item {
  Node* node = nullptr;
  std::size_t slot = kNoSlot;
  std::uint64_t key = 0;
  bool drawn = false;   // false: the next layout binds it even when tileShows() would agree
  bool leaving = false; // its item is no longer in view
  bool returned = false; // it left and came back in the change being laid out
  float opacity = 1.0F; // at rest, as bindTile left it
  float shown = 1.0F;   // the part of `opacity` a fade shows
  AnimationManager::Id moveX = 0;
  AnimationManager::Id moveY = 0;
  AnimationManager::Id fade = 0;
  AnimationManager::Id gate = 0; // waits to fade in

  [[nodiscard]] bool atRest() const { return moveX == 0 && moveY == 0 && fade == 0 && gate == 0; }
};

// Where a tile was on screen before a change, in the canvas coordinates of after it, and its speed.
struct VirtualGridView::Origin {
  float x = 0.0F;
  float y = 0.0F;
  float speedX = 0.0F;
  float speedY = 0.0F;
};

// Where a layout put the items.
struct VirtualGridView::Places {
  std::size_t columns = 1;
  float cellWidth = 0.0F;
  float cellHeight = 0.0F;
  float width = 0.0F;
  std::vector<std::size_t> sectionStarts;
  std::vector<std::size_t> sectionFirstRow;
};

struct VirtualGridView::Reflow {
  float shift = 0.0F; // how far the change itself moved the scroll offset
  float widened = 0.0F; // how much wider the change made the canvas
  std::optional<Places> before; // glideNextLayout: the places in the last layout
  bool itemsChanged = false;
  float viewTop = 0.0F;
  float viewBottom = 0.0F;
  std::vector<std::optional<Origin>> from; // per slot; nullopt: the item was not in view
  std::vector<Item*> out;
  std::unordered_map<std::uint64_t, Origin> headers;

  [[nodiscard]] bool inView(float y, float height) const { return y + height > viewTop && y < viewBottom; }
};

VirtualGridView::~VirtualGridView() = default;

VirtualGridView::VirtualGridView() {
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
  scroll->setAxisFilter([this](const InputArea::PointerData& data) {
    if (!m_strip || data.axis != PointerAxis::Vertical || data.axisSource == AxisSource::Finger
        || !m_scroll->scrollable()) {
      return false;
    }
    m_scroll->scrollBy(data.scrollDelta(Style::scrollWheelStep), data.axisLines);
    return true;
  });
  m_scroll = static_cast<ScrollView*>(addChild(std::move(scroll)));

  auto canvas = std::make_unique<Canvas>();
  m_canvas = static_cast<Canvas*>(m_scroll->content()->addChild(std::move(canvas)));

  auto inputArea = std::make_unique<InputArea>();
  inputArea->setZIndex(50);
  inputArea->setFocusable(true);
  inputArea->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}));
  inputArea->setOnEnter([this](const InputArea::PointerData& data) { onPointerEnter(data.localX, data.localY); });
  inputArea->setOnMotion([this](const InputArea::PointerData& data) { onPointerMotion(data.localX, data.localY); });
  inputArea->setOnLeave([this] { onPointerLeave(); });
  inputArea->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT) {
      if (data.pressed) {
        onPointerPress(data.localX, data.localY);
      } else {
        onPointerRelease(data.localX, data.localY);
      }
    } else if (data.pressed && data.button == BTN_RIGHT) {
      onSecondaryPointerPress(data.localX, data.localY);
    } else if (data.pressed && data.button == BTN_MIDDLE && m_adapter != nullptr) {
      if (const auto idx = indexAt(data.localX, data.localY)) {
        m_adapter->onMiddleActivate(*idx);
      }
    }
  });
  inputArea->setOnCancel([this] {
    if (m_swiping) {
      m_scroll->dragEnd();
    }
    m_swipePress = false;
    m_swiping = false;
    if (m_adapterPointerCapture && m_adapter != nullptr) {
      m_adapter->onPointerCancel();
    }
    m_adapterPointerCapture = false;
  });
  m_inputArea = static_cast<InputArea*>(m_canvas->addChild(std::move(inputArea)));
}

void VirtualGridView::bindScrollState(ScrollViewState* state) { m_scroll->bindState(state); }

void VirtualGridView::setAdapter(VirtualGridAdapter* adapter) {
  if (m_adapter == adapter) {
    return;
  }
  if (m_adapterPointerCapture && m_adapter != nullptr) {
    m_adapter->onPointerCancel();
  }
  m_adapter = adapter;
  m_proofRangeValid=false;
  m_adapterPointerCapture = false;
  // Drop the existing pool — tiles were built by the previous adapter's createTile().
  for (Node* tile : m_pool) {
    if (tile != nullptr) {
      m_canvas->removeChild(tile);
    }
  }
  for (InputArea* area : m_poolTooltipAreas) {
    if (area != nullptr) {
      m_inputArea->removeChild(area);
    }
  }
  for (const auto* parked : {&m_leaving, &m_spare}) {
    for (const auto& item : *parked) {
      m_canvas->removeChild(item->node);
    }
  }
  m_leaving.clear();
  m_spare.clear();
  m_poolTooltipAreas.clear();
  m_pool.clear();
  m_items.clear();
  m_slotBoundIndex.clear();
  m_selectedIndex.reset();
  m_hoveredIndex.reset();
  m_hoveredOverlayIndex.reset();
  markLayoutDirty();
}

void VirtualGridView::notifyDataChanged() {
  // Force every visible slot to rebind on the next layout.
  std::ranges::fill(m_slotBoundIndex, std::nullopt);
  std::ranges::fill(m_headerBound, std::nullopt);
  for (const auto& item : m_items) {
    item->drawn = false;
  }
  markLayoutDirty();
}

void VirtualGridView::notifyItemChanged(std::size_t index) {
  for (std::size_t slot = 0; slot < m_slotBoundIndex.size(); ++slot) {
    if (m_slotBoundIndex[slot] == index) {
      m_slotBoundIndex[slot].reset();
      m_items[slot]->drawn = false;
      markLayoutDirty();
      return;
    }
  }
}

void VirtualGridView::notifyStateChanged() {
  m_stateChanged = true;
  markLayoutDirty();
}

void VirtualGridView::notifyItemsChanged() {
  std::ranges::fill(m_slotBoundIndex, std::nullopt);
  std::ranges::fill(m_headerBound, std::nullopt);
  m_itemsChanged = true;
  markLayoutDirty();
}

void VirtualGridView::glideNextLayout() {
  m_glides = true;
  markLayoutDirty();
}

void VirtualGridView::swapPlaces(Places& places) {
  std::swap(places.columns, m_layoutColumns);
  std::swap(places.cellWidth, m_cellWidth);
  std::swap(places.cellHeight, m_cellHeightResolved);
  std::swap(places.width, m_virtualWidth);
  std::swap(places.sectionStarts, m_sectionStarts);
  std::swap(places.sectionFirstRow, m_sectionFirstRow);
}

void VirtualGridView::settleItems() {
  m_itemsChanged = false;
  m_glides = false;
  for (const auto& item : m_items) {
    settle(*item);
  }
  for (const auto& item : m_headerItems) {
    settle(*item);
  }
  while (!m_leaving.empty()) {
    retire(*m_leaving.back());
  }
}

std::unique_ptr<VirtualGridView::Item> VirtualGridView::makeItem() {
  auto tile = m_adapter->createTile();
  if (tile == nullptr) {
    return nullptr;
  }
  tile->setVisible(false);
  tile->setParticipatesInLayout(false);
  auto item = std::make_unique<Item>();
  item->node = m_canvas->addChild(std::move(tile));
  return item;
}

void VirtualGridView::swapSlots(std::size_t a, std::size_t b) {
  std::swap(m_pool[a], m_pool[b]);
  std::swap(m_items[a], m_items[b]);
  std::swap(m_slotBoundIndex[a], m_slotBoundIndex[b]);
  std::vector<bool>::swap(m_slotBoundSelected[a], m_slotBoundSelected[b]);
  std::vector<bool>::swap(m_slotBoundHovered[a], m_slotBoundHovered[b]);
  std::vector<bool>::swap(m_slotBoundOverlayHovered[a], m_slotBoundOverlayHovered[b]);
  m_items[a]->slot = a;
  m_items[b]->slot = b;
}

void VirtualGridView::settle(Item& item) {
  if (AnimationManager* animations = animationManager()) {
    for (const AnimationManager::Id id : {item.moveX, item.moveY, item.fade, item.gate}) {
      if (id != 0) {
        animations->cancel(id);
      }
    }
  }
  item.moveX = item.moveY = item.fade = item.gate = 0;
  item.node->setTranslation(0.0F, 0.0F);
  if (item.shown != 1.0F) {
    setShown(item, 1.0F);
  }
}

// A tile whose leaving motion ended waits, hidden, for the next slot that needs one.
void VirtualGridView::retire(Item& item) {
  settle(item);
  item.leaving = false;
  item.key = 0;
  item.drawn = false;
  item.node->setVisible(false);
  item.node->setZIndex(0);
  const auto at = std::ranges::find(m_leaving, &item, &std::unique_ptr<Item>::get);
  m_spare.push_back(std::move(*at));
  m_leaving.erase(at);
}

void VirtualGridView::setShown(Item& item, float shown) {
  item.shown = shown;
  item.node->setOpacity(item.opacity * shown);
}

// `width`: of the tile after the change.
VirtualGridView::Origin VirtualGridView::originOf(const Item& item, const Reflow& reflow, float width) const {
  const AnimationManager* animations = animationManager();
  const auto speed = [&](AnimationManager::Id id) { return animations != nullptr && id != 0 ? animations->velocity(id) : 0.0F; };
  return Origin{
      .x = item.node->x() + item.node->translationX() + (Style::rtl() ? reflow.widened + item.node->width() - width : 0.0F),
      .y = item.node->y() + item.node->translationY() + reflow.shift,
      .speedX = speed(item.moveX),
      .speedY = speed(item.moveY),
  };
}

// Moves a tile that already has its new place there from where it was, at the speed it had.
void VirtualGridView::travel(Item& item, const Origin& from) {
  Node* node = item.node;
  const float dx = from.x - node->x();
  const float dy = from.y - node->y();
  if (std::abs(dx - node->translationX()) < 0.01F && std::abs(dy - node->translationY()) < 0.01F) {
    return; // the same place: a running motion goes on
  }
  AnimationManager* animations = animationManager();
  const MotionService& motion = MotionService::instance();
  const bool moves = animations != nullptr && motion.enabled() && !motion.reduced();
  MotionTraceLabel trace("grid.reflow");
  const auto axis = [&](AnimationManager::Id Item::*id, float distance, float speed, bool vertical) {
    if (animations != nullptr && item.*id != 0) {
      animations->cancel(item.*id);
      item.*id = 0;
    }
    const auto set = [node, vertical](float v) {
      node->setTranslation(vertical ? node->translationX() : v, vertical ? v : node->translationY());
    };
    if (!moves || (std::abs(distance) < 0.5F && speed == 0.0F)) {
      set(0.0F);
      return;
    }
    set(distance);
    item.*id = animations->animateSpring(
        distance, 0.0F, Style::spring(Tokens::springMove), set,
        [this, &item, id] {
          item.*id = 0;
          if (item.leaving && item.atRest()) {
            retire(item);
          }
        },
        node, speed, Unit::Px);
  };
  axis(&Item::moveX, dx, from.speedX, false);
  axis(&Item::moveY, dy, from.speedY, true);
}

// Rulebook P13: the content of a new row waits until the others are 35 % on their way.
void VirtualGridView::fadeIn(Item& item, bool afterMove) {
  AnimationManager* animations = animationManager();
  if (animations == nullptr) {
    setShown(item, 1.0F);
    return;
  }
  const auto fade = [this, &item, animations] {
    MotionTraceLabel trace("grid.in");
    item.fade = animations->drive(
        item.fade, item.shown, 1.0F, Style::spring(Tokens::springFade), [this, &item](float v) { setShown(item, v); },
        [this, &item] {
          item.fade = 0;
          if (item.leaving && item.atRest()) {
            retire(item);
          }
        },
        item.node);
  };
  if (!afterMove) {
    fade();
    return;
  }
  item.gate = animations->animateGated(
      0.0F, 1.0F, Style::spring(Tokens::springMove), [](float) {}, Tokens::motionContentGate,
      [&item, fade] {
        item.gate = 0;
        fade();
      },
      {}, item.node);
}

void VirtualGridView::fadeOut(Item& item) {
  AnimationManager* animations = animationManager();
  if (animations == nullptr || !MotionService::instance().enabled()) {
    retire(item);
    return;
  }
  if (item.gate != 0) {
    animations->cancel(item.gate);
    item.gate = 0;
  }
  item.node->setZIndex(-1);
  MotionTraceLabel trace("grid.out");
  item.fade = animations->drive(
      item.fade, item.shown, 0.0F, Style::spring(Tokens::springFadeOut), [this, &item](float v) { setShown(item, v); },
      [this, &item] { retire(item); }, item.node);
}

void VirtualGridView::matchItems(Reflow& reflow, std::size_t firstRow, std::size_t lastRow, std::size_t poolRows) {
  std::unordered_map<std::uint64_t, Item*> old;
  for (const auto& item : m_items) {
    if (item->key != 0 && item->node->visible()) {
      old.emplace(item->key, item.get());
    }
  }
  for (const auto& item : m_leaving) {
    old.emplace(item->key, item.get());
  }
  reflow.from.resize(m_pool.size());
  const auto dropOverlayHover = [this](std::size_t slot) {
    if (m_slotBoundOverlayHovered[slot]) {
      m_adapter->applyOverlayHover(*m_pool[slot], false);
      m_slotBoundOverlayHovered[slot] = false;
    }
  };
  for (std::size_t row = firstRow; row <= lastRow; ++row) {
    for (std::size_t col = 0; col < m_layoutColumns; ++col) {
      const std::size_t slot = (row % poolRows) * m_layoutColumns + col;
      const auto index = indexAtRowCol(row, col);
      if (!index.has_value() || slot >= m_pool.size()) {
        continue;
      }
      const auto it = old.find(m_adapter->itemKey(*index));
      if (it == old.end()) {
        continue;
      }
      Item* item = it->second;
      old.erase(it);
      reflow.from[slot] = originOf(*item, reflow, m_cellWidth);
      if (item->slot == kNoSlot) { // it was on its way out: it comes back from where it is
        dropOverlayHover(slot);
        const auto at = std::ranges::find(m_leaving, item, &std::unique_ptr<Item>::get);
        std::swap(*at, m_items[slot]);
        (*at)->slot = kNoSlot;
        item->slot = slot;
        item->returned = std::exchange(item->leaving, false);
        item->node->setZIndex(0);
        m_pool[slot] = item->node;
      } else if (item->slot != slot) {
        swapSlots(item->slot, slot);
      }
    }
  }

  for (const auto& [key, item] : old) {
    if (!item->leaving && reflow.inView(originOf(*item, reflow, m_cellWidth).y, m_cellHeightResolved)) {
      reflow.out.push_back(item);
    }
  }
  // A glide leaves with what a narrower view has no room for: never more than was in view.
  if (!reflow.before.has_value() && m_leaving.size() + reflow.out.size() > kMaxLeaving) {
    reflow.out.clear();
  }
  for (Item*& item : reflow.out) {
    if (item->slot == kNoSlot) {
      item->leaving = true;
      continue;
    }
    std::unique_ptr<Item> fresh;
    if (m_spare.empty()) {
      fresh = makeItem();
    } else {
      fresh = std::move(m_spare.back());
      m_spare.pop_back();
    }
    if (fresh == nullptr) {
      item = nullptr;
      continue;
    }
    item->leaving = true;
    const std::size_t slot = item->slot;
    dropOverlayHover(slot);
    fresh->slot = slot;
    m_pool[slot] = fresh->node;
    std::swap(m_items[slot], fresh);
    item->slot = kNoSlot;
    m_leaving.push_back(std::move(fresh));
  }
  std::erase(reflow.out, nullptr);
  // Tiles that lost their slot to a returning one and have no motion of their own.
  for (std::size_t i = m_leaving.size(); i-- > 0;) {
    if (!m_leaving[i]->leaving) {
      retire(*m_leaving[i]);
    }
  }
}

void VirtualGridView::startReflow(Reflow& reflow) {
  const float viewHeight = reflow.viewBottom - reflow.viewTop;
  // From outside the view: at most one view away, so a tile never runs through a whole folder.
  const auto near = [viewHeight](Origin origin, float y) {
    origin.y = std::clamp(origin.y, y - viewHeight, y + viewHeight);
    return origin;
  };
  const auto placeOf = [&](std::size_t index) {
    Origin origin;
    cellOrigin(index, origin.x, origin.y);
    return origin;
  };
  bool moved = false;
  const auto move = [&](Item& item, const Origin& from) {
    if (reflow.inView(from.y, item.node->height()) || reflow.inView(item.node->y(), item.node->height())) {
      travel(item, from);
      moved = moved || item.moveX != 0 || item.moveY != 0;
    } else {
      settle(item);
    }
  };

  std::vector<std::uint64_t> keys;
  std::vector<Item*> entered;
  std::vector<Item*> fading;
  for (std::size_t slot = 0; slot < m_items.size(); ++slot) {
    Item& item = *m_items[slot];
    if (!m_slotBoundIndex[slot].has_value() || item.key == 0) {
      continue;
    }
    if (reflow.from[slot].has_value()) {
      move(item, *reflow.from[slot]);
      if (std::exchange(item.returned, false)) {
        fadeIn(item, false);
      }
    } else if (reflow.inView(item.node->y(), item.node->height())) {
      keys.push_back(item.key);
      entered.push_back(&item);
    }
  }
  if (!entered.empty()) {
    const auto before = m_adapter->findItems(keys, reflow.itemsChanged);
    for (std::size_t i = 0; i < entered.size(); ++i) {
      if (before[i].has_value()) {
        float cell = m_cellWidth;
        if (reflow.before.has_value()) {
          cell = reflow.before->cellWidth;
          swapPlaces(*reflow.before);
        }
        Origin origin = placeOf(*before[i]);
        if (reflow.before.has_value()) {
          swapPlaces(*reflow.before);
        }
        origin.x += Style::rtl() ? reflow.widened + cell - m_cellWidth : 0.0F;
        origin.y += reflow.shift;
        move(*entered[i], near(origin, entered[i]->node->y()));
      } else {
        setShown(*entered[i], 0.0F);
        fading.push_back(entered[i]);
      }
    }
  }

  if (!reflow.out.empty()) {
    keys.clear();
    for (const Item* item : reflow.out) {
      keys.push_back(item->key);
    }
    const auto now = m_adapter->findItems(keys, false);
    for (std::size_t i = 0; i < reflow.out.size(); ++i) {
      Item& item = *reflow.out[i];
      const Origin from = originOf(item, reflow, m_cellWidth);
      if (!now[i].has_value()) {
        item.node->setPosition(from.x - item.node->translationX(), item.node->y() + reflow.shift);
        fadeOut(item);
        continue;
      }
      const Origin to = near(placeOf(*now[i]), from.y);
      item.node->setPosition(to.x, to.y);
      travel(item, from);
      if (item.moveX == 0 && item.moveY == 0) {
        retire(item);
      } else {
        moved = true;
      }
    }
  }

  for (std::size_t i = 0; i < m_headerItems.size(); ++i) {
    Item& header = *m_headerItems[i];
    if (!m_headerBound[i].has_value() || header.key == 0) {
      continue;
    }
    if (const auto it = reflow.headers.find(header.key); it != reflow.headers.end()) {
      move(header, it->second);
    } else if (reflow.inView(header.node->y(), header.node->height())) {
      setShown(header, 0.0F);
      fading.push_back(&header);
    }
  }
  for (Item* item : fading) {
    fadeIn(*item, moved);
  }
}

void VirtualGridView::setColumns(std::size_t columns) {
  if (m_columns == columns) {
    return;
  }
  m_columns = columns;
  notifyDataChanged();
}

void VirtualGridView::setMinCellWidth(float width) {
  m_minCellWidth = std::max(1.0F, width);
  notifyDataChanged();
}

void VirtualGridView::setFixedCellWidth(bool fixed) {
  m_fixedCellWidth = fixed;
  notifyDataChanged();
}

void VirtualGridView::setCellHeight(float height) {
  const float next = std::max(1.0F, height);
  if (std::abs(m_cellHeight - next) < 0.001F) {
    return;
  }
  m_cellHeight = next;
  notifyDataChanged();
}

void VirtualGridView::setSquareCells(bool square) {
  if (m_squareCells == square) {
    return;
  }
  m_squareCells = square;
  notifyDataChanged();
}

void VirtualGridView::setColumnGap(float gap) {
  m_columnGap = std::max(0.0F, gap);
  notifyDataChanged();
}

void VirtualGridView::setRowGap(float gap) {
  m_rowGap = std::max(0.0F, gap);
  notifyDataChanged();
}

void VirtualGridView::setOverscanRows(std::size_t rows) {
  m_overscanRows = rows;
  markLayoutDirty();
}

void VirtualGridView::setSections(std::vector<std::size_t> starts, float headerHeight) {
  if (starts.empty()) {
    headerHeight = 0.0F;
  }
  if (starts.empty() || starts.front() != 0) {
    starts.insert(starts.begin(), 0);
  }
  if (starts == m_sectionWanted && std::abs(headerHeight - m_sectionHeaderH) < 0.001F) {
    return;
  }
  m_sectionWanted = std::move(starts);
  m_sectionHeaderH = std::max(0.0F, headerHeight);
  m_rowCount = layoutSections(m_layoutColumns);
  std::ranges::fill(m_headerBound, std::nullopt); // a tile keeps its item: only its place depends on the sections
  markLayoutDirty();
}

void VirtualGridView::setLead(float height) {
  height = std::max(0.0F, height);
  if (height == m_leadHeight) {
    return;
  }
  m_leadHeight = height;
  m_rowCount = layoutSections(m_layoutColumns);
  std::ranges::fill(m_headerBound, std::nullopt);
  std::ranges::fill(m_slotBoundIndex, std::nullopt);
  markLayoutDirty();
}

void VirtualGridView::setEndRoom(float height) {
  m_endRoom = std::max(0.0F, height);
  markLayoutDirty();
}

LayoutSize VirtualGridView::cellSize(std::size_t index) const noexcept {
  return index == 0 && hasLead() ? LayoutSize{m_virtualWidth, m_leadHeight} : LayoutSize{m_cellWidth, m_cellHeightResolved};
}

float VirtualGridView::leadShift() const noexcept {
  return hasLead() ? m_leadHeight - m_cellHeightResolved - m_sectionHeaderH : 0.0F;
}

std::size_t VirtualGridView::layoutSections(std::size_t columns) {
  columns = std::max<std::size_t>(1, columns);
  // Only non-empty sections count: starts past the items (the adapter shrank before new sections came) or repeated.
  m_sectionStarts.assign(1, 0);
  if (hasLead() && m_itemCount > 1) {
    m_sectionStarts.push_back(1);
  }
  for (const std::size_t start : m_sectionWanted) {
    if (start > m_sectionStarts.back() && start < m_itemCount) {
      m_sectionStarts.push_back(start);
    }
  }
  m_sectionFirstRow.resize(m_sectionStarts.size());
  std::size_t row = 0;
  for (std::size_t k = 0; k < m_sectionStarts.size(); ++k) {
    m_sectionFirstRow[k] = row;
    const std::size_t count = sectionEnd(k) - m_sectionStarts[k];
    row += (count + columns - 1) / columns;
  }
  return row;
}

std::size_t VirtualGridView::sectionEnd(std::size_t section) const noexcept {
  return section + 1 < m_sectionStarts.size() ? m_sectionStarts[section + 1] : m_itemCount;
}

std::size_t VirtualGridView::sectionOfRow(std::size_t row) const noexcept {
  const auto it = std::ranges::upper_bound(m_sectionFirstRow, row);
  return it == m_sectionFirstRow.begin() ? 0 : static_cast<std::size_t>(it - m_sectionFirstRow.begin()) - 1;
}

float VirtualGridView::sectionTop(std::size_t section) const noexcept {
  const float stride = m_cellHeightResolved + m_rowGap;
  return static_cast<float>(m_sectionFirstRow[section]) * stride + static_cast<float>(section) * m_sectionHeaderH
      + (section > 0 ? leadShift() : 0.0F);
}

float VirtualGridView::rowTop(std::size_t row) const noexcept {
  if (row == 0 && hasLead()) {
    return 0.0F;
  }
  const std::size_t k = sectionOfRow(row);
  const float stride = m_cellHeightResolved + m_rowGap;
  return static_cast<float>(row) * stride + static_cast<float>(k + 1) * m_sectionHeaderH + leadShift();
}

std::size_t VirtualGridView::rowAtY(float y) const noexcept {
  if (m_rowCount == 0) {
    return 0;
  }
  std::size_t lo = 0;
  std::size_t hi = m_sectionFirstRow.size();
  while (hi - lo > 1) { // last section whose top is at or above y
    const std::size_t mid = (lo + hi) / 2;
    (sectionTop(mid) <= y ? lo : hi) = mid;
  }
  const float stride = m_cellHeightResolved + m_rowGap;
  const float inside = std::max(0.0F, y - sectionTop(lo) - m_sectionHeaderH);
  const std::size_t last = lo + 1 < m_sectionFirstRow.size() ? m_sectionFirstRow[lo + 1] - 1 : m_rowCount - 1;
  const auto row = m_sectionFirstRow[lo] + static_cast<std::size_t>(stride > 0.0F ? std::floor(inside / stride) : 0.0F);
  return std::min(std::max(row, m_sectionFirstRow[lo]), last);
}

std::pair<std::size_t, std::size_t> VirtualGridView::rowColOf(std::size_t index) const noexcept {
  const auto it = std::ranges::upper_bound(m_sectionStarts, index);
  const std::size_t k = it == m_sectionStarts.begin() ? 0 : static_cast<std::size_t>(it - m_sectionStarts.begin()) - 1;
  const std::size_t columns = std::max<std::size_t>(1, m_layoutColumns);
  const std::size_t local = index - m_sectionStarts[k];
  return {m_sectionFirstRow[k] + local / columns, local % columns};
}

std::optional<std::size_t> VirtualGridView::indexAtRowCol(std::size_t row, std::size_t col) const noexcept {
  const std::size_t k = sectionOfRow(row);
  const std::size_t index = m_sectionStarts[k] + (row - m_sectionFirstRow[k]) * m_layoutColumns + col;
  return index < sectionEnd(k) ? std::optional(index) : std::nullopt;
}

std::optional<std::size_t> VirtualGridView::indexInNextRow(std::size_t index, int rowDelta) const {
  if (m_strip || index >= m_itemCount || m_layoutColumns == 0 || m_sectionFirstRow.size() != m_sectionStarts.size()) {
    return std::nullopt;
  }
  const auto [row, col] = rowColOf(index);
  const auto target = static_cast<std::ptrdiff_t>(row) + rowDelta;
  if (target < 0 || target >= static_cast<std::ptrdiff_t>(m_rowCount)) {
    return std::nullopt;
  }
  const auto r = static_cast<std::size_t>(target);
  if (const auto hit = indexAtRowCol(r, col)) {
    return hit;
  }
  return sectionEnd(sectionOfRow(r)) - 1;
}

void VirtualGridView::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  if (m_scroll != nullptr) {
    m_scroll->setContentScale(m_scale);
  }
}

void VirtualGridView::setItemCursorShape(CursorShape shape) {
  if (m_itemCursorShape == shape) {
    return;
  }
  m_itemCursorShape = shape;
  for (InputArea* area : m_poolTooltipAreas) {
    if (area != nullptr) {
      area->setCursorShape(shape);
    }
  }
}

void VirtualGridView::scrollToIndex(std::size_t index) {
  m_pendingScrollToIndex = true;
  m_pendingScrollIndex = index;
  markLayoutDirty();
}

void VirtualGridView::setSelectedIndex(std::optional<std::size_t> index, bool scrollToSelection) {
  if (!scrollToSelection) {
    m_pendingScrollToIndex = false;
  }
  if (m_selectedIndex == index) {
    if (scrollToSelection && m_selectedIndex.has_value()) {
      m_pendingScrollToIndex = true;
      m_pendingScrollIndex = *m_selectedIndex;
      markLayoutDirty();
    }
    return;
  }
  m_selectedIndex = index;
  if (scrollToSelection && m_selectedIndex.has_value()) {
    m_pendingScrollToIndex = true;
    m_pendingScrollIndex = *m_selectedIndex;
  } else {
    m_pendingScrollToIndex = false;
    m_pendingScrollIndex = 0;
  }
  markLayoutDirty();
  if (m_onSelectionChanged) {
    m_onSelectionChanged(m_selectedIndex);
  }
}

void VirtualGridView::setOnSelectionChanged(std::function<void(std::optional<std::size_t>)> callback) {
  m_onSelectionChanged = std::move(callback);
}

void VirtualGridView::setPaged(std::size_t rows, float pageGap) {
  pageGap = std::max(0.0F, pageGap);
  if (rows > 0 && m_strip) {
    m_strip = false;
    m_stripScrollToEnd = false;
    setFillHeight(true);
  }
  if (m_pageRows == rows && m_pageGap == pageGap) {
    return;
  }
  m_pageRows = rows;
  m_pageGap = pageGap;
  m_reportedPage.reset();
  m_reportedPageCount = 0;
  m_scroll->setOrientation(rows > 0 ? ScrollOrientation::Horizontal : ScrollOrientation::Vertical);
  m_scroll->setScrollbarVisible(rows == 0);
  if (rows == 0) {
    m_scroll->setPaging(0.0F);
    m_pageStride = 0.0F;
    m_pageCount = 1;
  }
  std::ranges::fill(m_slotBoundIndex, std::nullopt);
  markLayoutDirty();
}

void VirtualGridView::setStrip(bool strip) {
  if (m_strip == strip) {
    return;
  }
  m_strip = strip;
  m_stripScrollToEnd = strip && Style::rtl();
  if (strip && m_pageRows > 0) {
    m_pageRows = 0;
    m_pageGap = 0.0F;
    m_pageStride = 0.0F;
    m_pageCount = 1;
    m_reportedPage.reset();
    m_reportedPageCount = 0;
    m_pendingPage.reset();
    m_scroll->setPaging(0.0F);
    m_scroll->setScrollbarVisible(true);
  }
  m_scroll->setOrientation(strip ? ScrollOrientation::Horizontal : ScrollOrientation::Vertical);
  setFillHeight(!strip);
  std::ranges::fill(m_slotBoundIndex, std::nullopt);
  markLayoutDirty();
}

std::size_t VirtualGridView::currentPage() const noexcept {
  if (m_pageRows == 0 || m_pageStride <= 0.0F) {
    return 0;
  }
  const auto page = static_cast<std::size_t>(std::lround(m_scroll->scrollOffset() / m_pageStride));
  return std::min(page, m_pageCount - 1);
}

void VirtualGridView::scrollToPage(std::size_t page) {
  m_pendingPage = page;
  markLayoutDirty();
}

void VirtualGridView::setOnPageChanged(std::function<void(std::size_t, std::size_t)> callback) {
  m_onPageChanged = std::move(callback);
}

void VirtualGridView::notifyPageChanged() {
  if (m_pageRows == 0 || !m_onPageChanged) {
    return;
  }
  const std::size_t page = currentPage();
  if (m_reportedPage == page && m_reportedPageCount == m_pageCount) {
    return;
  }
  m_reportedPage = page;
  m_reportedPageCount = m_pageCount;
  m_onPageChanged(page, m_pageCount);
}

void VirtualGridView::cellOrigin(std::size_t index, float& x, float& y) const noexcept {
  if (m_strip) {
    const float lead = static_cast<float>(index) * (m_cellWidth + m_columnGap);
    x = Style::rtl() ? m_virtualWidth - m_cellWidth - lead : lead;
    y = 0.0F;
    return;
  }
  if (m_pageRows == 0) {
    const auto [row, col] = rowColOf(index);
    x = index == 0 && hasLead() ? 0.0F : static_cast<float>(visualCol(col)) * (m_cellWidth + m_columnGap);
    y = rowTop(row);
    return;
  }
  const std::size_t col = index % m_layoutColumns;
  std::size_t row = index / m_layoutColumns;
  x = static_cast<float>(visualCol(col)) * (m_cellWidth + m_columnGap);
  x += static_cast<float>(row / m_pageRows) * m_pageStride;
  row %= m_pageRows;
  y = static_cast<float>(row) * (m_cellHeightResolved + m_rowGap);
}

bool VirtualGridView::containsScene(float sceneX, float sceneY) const {
  float x = 0.0F;
  float y = 0.0F;
  return visible() && Node::mapFromScene(this, sceneX, sceneY, x, y);
}

std::optional<std::size_t> VirtualGridView::indexAtScene(float sceneX, float sceneY) const {
  if (!containsScene(sceneX, sceneY) || m_canvas == nullptr) {
    return std::nullopt;
  }
  float x = 0.0F;
  float y = 0.0F;
  (void)Node::mapFromScene(m_canvas, sceneX, sceneY, x, y);
  return indexAt(x, y);
}

std::vector<std::size_t> VirtualGridView::indicesInRect(float x0, float y0, float x1, float y1) const {
  std::vector<std::size_t> out;
  if (m_layoutColumns == 0 || m_cellWidth <= 0.0F || m_cellHeightResolved <= 0.0F || m_pageRows > 0) {
    return out;
  }
  const auto [left, right] = std::minmax(x0, x1);
  const auto [top, bottom] = std::minmax(y0, y1);
  if (m_strip) {
    if (m_itemCount == 0 || top >= m_cellHeightResolved || bottom <= 0.0F) {
      return out;
    }
    const float stride = m_cellWidth + m_columnGap;
    const float leadRight = Style::rtl() ? m_virtualWidth - left : right;
    if (leadRight < 0.0F) {
      return out;
    }
    const float leadLeft = Style::rtl() ? m_virtualWidth - right : left;
    const auto first = static_cast<std::size_t>(std::floor(std::max(0.0F, leadLeft) / stride));
    const auto last = std::min(static_cast<std::size_t>(std::floor(leadRight / stride)), m_itemCount - 1);
    for (std::size_t index = first; index <= last; ++index) {
      float x = 0.0F;
      float y = 0.0F;
      cellOrigin(index, x, y);
      if (x < right && x + m_cellWidth > left) {
        out.push_back(index);
      }
    }
    return out;
  }
  if (m_rowCount == 0) {
    return out;
  }
  const std::size_t firstRow = rowAtY(top);
  const std::size_t lastRow = rowAtY(bottom);
  for (std::size_t row = firstRow; row <= lastRow; ++row) {
    for (std::size_t col = 0; col < m_layoutColumns; ++col) {
      const auto hit = indexAtRowCol(row, col);
      if (!hit.has_value()) {
        break;
      }
      const std::size_t index = *hit;
      float x = 0.0F;
      float y = 0.0F;
      cellOrigin(index, x, y);
      const LayoutSize cell = cellSize(index);
      if (x < right && x + cell.width > left && y < bottom && y + cell.height > top) {
        out.push_back(index);
      }
    }
  }
  return out;
}

void VirtualGridView::setBandRect(std::optional<LayoutRect> rect) {
  if (!rect.has_value()) {
    if (m_band != nullptr) {
      m_band->setVisible(false);
    }
    return;
  }
  if (m_band == nullptr) {
    // FILES-UX §0.2: accent 16 % fill, 1 px accent stroke at 56 %, r 4.
    auto band = std::make_unique<Box>();
    band->setFill(dropTint());
    band->setBorder(colorSpecFromRole(ColorRole::Accent, 0.56F), Style::borderWidth);
    band->setRadius(Style::scaledRadius(Tokens::radiusR4, m_scale));
    band->setZIndex(40);
    band->setHitTestVisible(false);
    m_band = m_canvas->addChild(std::move(band));
  }
  m_band->setVisible(true);
  m_band->setPosition(rect->x, rect->y);
  m_band->setSize(rect->width, rect->height);
}

std::size_t VirtualGridView::pageItemStride() const noexcept {
  if (m_strip) {
    const float stride = m_cellWidth + m_columnGap;
    if (m_scroll == nullptr || stride <= 0.0F) {
      return 1;
    }
    return std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(m_scroll->contentViewportWidth() / stride)));
  }
  if (m_pageRows > 0) {
    return std::max<std::size_t>(1, m_layoutColumns * m_pageRows);
  }
  if (m_scroll == nullptr || m_layoutColumns == 0 || m_cellHeightResolved <= 0.0F) {
    return 1;
  }
  const float viewportH = m_scroll->contentViewportHeight();
  const float rowStride = m_cellHeightResolved + m_rowGap;
  if (rowStride <= 0.0F) {
    return m_layoutColumns;
  }
  const auto visibleRows = std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(viewportH / rowStride)));
  return std::max<std::size_t>(1, visibleRows * m_layoutColumns);
}

void VirtualGridView::doLayout(Renderer& renderer) {
  ++proofLayouts;
  m_proofRangeValid=false;
  if (m_adapter == nullptr || m_scroll == nullptr || m_canvas == nullptr || m_inputArea == nullptr) {
    Flex::doLayout(renderer);
    return;
  }

  // Step 1: estimate the canvas's virtual size so ScrollView can measure
  // content height correctly.
  const float ourW = std::max(0.0F, width());
  const float ourH = std::max(0.0F, height());
  const float padH = m_scroll->viewportPaddingLeft();
  const float padV = m_scroll->viewportPaddingV();
  const float viewportW = std::max(0.0F, ourW - padH - m_scroll->viewportPaddingRight());
  const float viewportH = std::max(0.0F, ourH - 2.0F * padV);

  const bool glides = std::exchange(m_glides, false) && m_cellWidth > 0.0F;
  std::optional<Places> before;
  std::size_t firstInView = 0;
  float firstOffset = 0.0F; // its row, from the top of the view
  if (glides) {
    before = Places{.columns = m_layoutColumns, .cellWidth = m_cellWidth, .cellHeight = m_cellHeightResolved,
                    .width = m_virtualWidth, .sectionStarts = m_sectionStarts, .sectionFirstRow = m_sectionFirstRow};
    if (m_rowCount > 0) {
      const float top = m_scroll->scrollOffset();
      std::size_t row = rowAtY(top);
      row += row + 1 < m_rowCount && rowTop(row) + m_cellHeightResolved / 2.0F < top ? 1 : 0;
      firstInView = indexAtRowCol(row, 0).value_or(0);
      firstOffset = rowTop(row) - top;
    }
  }

  m_itemCount = m_adapter->itemCount();

  struct GridMetrics {
    std::size_t columns = 1;
    float cellW = 0.0F;
    float cellH = 0.0F;
    std::size_t rowCount = 0;
    float virtualHeight = 0.0F;
  };

  auto resolveMetrics = [this](float availableW) {
    GridMetrics metrics;
    if (m_strip) {
      metrics.cellW = m_minCellWidth;
      metrics.cellH = m_squareCells ? metrics.cellW : m_cellHeight;
      metrics.rowCount = m_itemCount;
      metrics.virtualHeight = m_itemCount == 0 ? 0.0F : metrics.cellH;
      return metrics;
    }
    metrics.columns = m_columns > 0
        ? std::max<std::size_t>(1, m_columns)
        : std::max<std::size_t>(
              1,
              static_cast<std::size_t>(
                  std::floor((availableW + m_columnGap) / std::max(1.0F, m_minCellWidth + m_columnGap))
              )
          );
    const auto columnsF = static_cast<float>(metrics.columns);
    metrics.cellW = m_fixedCellWidth && m_columns == 0
        ? m_minCellWidth
        : std::max(0.0F, (availableW - (columnsF - 1.0F) * m_columnGap) / std::max(1.0F, columnsF));
    metrics.cellH = m_squareCells ? metrics.cellW : m_cellHeight;
    metrics.rowCount = m_pageRows > 0 ? (m_itemCount + metrics.columns - 1) / metrics.columns : layoutSections(metrics.columns);
    metrics.virtualHeight = metrics.rowCount == 0
        ? 0.0F
        : (static_cast<float>(metrics.rowCount) * metrics.cellH + static_cast<float>(metrics.rowCount - 1) * m_rowGap);
    if (m_pageRows == 0 && metrics.rowCount > 0) {
      metrics.virtualHeight += static_cast<float>(m_sectionStarts.size()) * m_sectionHeaderH + m_endRoom
          + (hasLead() ? m_leadHeight - metrics.cellH - m_sectionHeaderH : 0.0F);
    }
    return metrics;
  };

  const bool paged = m_pageRows > 0;
  const bool strip = m_strip;
  const GridMetrics metrics = resolveMetrics(viewportW);

  const float offsetBefore = m_scroll->scrollOffset();
  const bool scrollsToItem = m_pendingScrollToIndex;
  const std::size_t previousLayoutColumns = m_layoutColumns;
  const std::size_t columns = metrics.columns;
  const float cellW = metrics.cellW;
  const float cellH = metrics.cellH;
  const SlotLayoutInputs tileInputs = SlotLayoutInputs::of(renderer, cellW, cellH);
  const bool layoutAllTiles = tileInputs != m_tileLayoutInputs;
  // A glide starts from any earlier layout.
  SlotLayoutInputs same = tileInputs;
  same.width = glides ? m_tileLayoutInputs.width : same.width;
  same.height = glides ? m_tileLayoutInputs.height : same.height;
  const bool reflows = (m_itemsChanged || glides) && !m_strip && m_pageRows == 0
      && (glides || columns == previousLayoutColumns) && same == m_tileLayoutInputs && m_itemCount <= kReflowMaxItems;
  const float widthBefore = m_virtualWidth;
  m_tileLayoutInputs = tileInputs;
  const std::size_t rowCount = metrics.rowCount;
  float virtualHeight = metrics.virtualHeight;
  float virtualWidth = viewportW;
  if (paged) {
    const std::size_t perPage = columns * m_pageRows;
    m_pageCount = std::max<std::size_t>(1, (m_itemCount + perPage - 1) / perPage);
    m_pageStride = viewportW + m_pageGap;
    const auto pagesF = static_cast<float>(m_pageCount);
    virtualWidth = pagesF * viewportW + (pagesF - 1.0F) * m_pageGap;
    const auto rowsF = static_cast<float>(m_pageRows);
    virtualHeight = rowsF * cellH + (rowsF - 1.0F) * m_rowGap;
    m_scroll->setPaging(m_pageStride, 0.0F, m_pageGap);
  }
  if (strip) {
    const auto itemsF = static_cast<float>(m_itemCount);
    const float stripW = m_itemCount == 0 ? 0.0F : itemsF * cellW + (itemsF - 1.0F) * m_columnGap;
    virtualWidth = std::max(stripW, viewportW);
  }

  m_layoutColumns = columns;
  m_cellWidth = cellW;
  m_cellHeightResolved = cellH;
  m_rowCount = rowCount;
  if (!paged && !strip) {
    (void)layoutSections(columns); // the second resolveMetrics pass may have used another column count
  }
  m_virtualWidth = virtualWidth;
  m_virtualHeight = virtualHeight;

  // The canvas fills at least the viewport, so a press below the last row still reaches the input overlay
  // (rubber band, click to clear).
  m_canvasHeight = paged || strip ? virtualHeight : std::max(virtualHeight, viewportH);
  m_canvas->setVirtualSize(virtualWidth, m_canvasHeight);

  if (strip && m_stripScrollToEnd && m_itemCount > 0 && viewportW > 0.0F) {
    m_stripScrollToEnd = false;
    m_scroll->requestScrollToOffset(std::max(0.0F, virtualWidth - viewportW));
  }

  // Apply any pending scrollToIndex now that we know cell geometry. Keep the
  // current viewport stable when the target row is already fully visible; this
  // makes keyboard navigation scroll only at the viewport edges instead of
  // pinning each selected row to the top.
  if (reflows && glides && !m_pendingScrollToIndex && columns != previousLayoutColumns && offsetBefore > 0.0F
      && firstInView < m_itemCount) {
    m_scroll->requestScrollToOffset(std::max(0.0F, rowTop(rowColOf(firstInView).first) - firstOffset));
  }
  if (m_pendingScrollToIndex) {
    m_pendingScrollToIndex = false;
    if (paged) {
      if (m_pendingScrollIndex < m_itemCount && m_pendingScrollIndex / (columns * m_pageRows) != currentPage()) {
        m_pendingPage = m_pendingScrollIndex / (columns * m_pageRows);
      }
    } else if (strip) {
      if (m_pendingScrollIndex < m_itemCount) {
        float cellX = 0.0F;
        float cellY = 0.0F;
        cellOrigin(m_pendingScrollIndex, cellX, cellY);
        const float visibleLeft = m_scroll->scrollOffset();
        if (cellX < visibleLeft) {
          m_scroll->requestScrollToOffset(cellX);
        } else if (cellX + cellW > visibleLeft + viewportW) {
          m_scroll->requestScrollToOffset(cellX + cellW - viewportW);
        }
      }
    } else if (m_pendingScrollIndex < m_itemCount && columns > 0) {
      const std::size_t row = rowColOf(m_pendingScrollIndex).first;
      const std::size_t section = sectionOfRow(row);
      // The first row of a section brings its header along.
      const float top = row == m_sectionFirstRow[section] ? sectionTop(section) : this->rowTop(row);
      const float rowBottom = this->rowTop(row) + cellSize(m_pendingScrollIndex).height + m_endRoom;
      const float rowTop = top;
      const float visibleTop = m_scroll->scrollOffset();
      const float visibleBottom = visibleTop + viewportH;
      if (rowTop < visibleTop) {
        m_scroll->requestScrollToOffset(rowTop);
      } else if (rowBottom > visibleBottom) {
        m_scroll->requestScrollToOffset(rowBottom - viewportH);
      }
    }
  }

  // Resolve pending jumps and clamp the offset against the new canvas before binding tiles.
  Flex::doLayout(renderer);
  if (m_pendingPage.has_value()) {
    if (paged) {
      m_scroll->scrollToPage(std::min(*m_pendingPage, m_pageCount - 1));
    }
    m_pendingPage.reset();
  }

  // Step 2: determine the visible row range from the resolved scroll offset, with overscan.
  const float rowStride = cellH + m_rowGap;
  const float scrollY = m_scroll->scrollOffset();
  std::size_t firstRow = 0;
  std::size_t lastRow = 0;
  if (paged && m_pageStride > 0.0F && rowCount > 0) {
    // Whole pages that intersect the viewport: one at rest, two while sliding.
    const float offset = std::max(0.0F, scrollY);
    const auto firstPage = static_cast<std::size_t>(std::floor(offset / m_pageStride));
    const auto lastPage = static_cast<std::size_t>(std::floor((offset + std::max(0.0F, viewportW - 1.0F)) / m_pageStride));
    firstRow = std::min(firstPage * m_pageRows, rowCount - 1);
    lastRow = std::min((lastPage + 1) * m_pageRows - 1, rowCount - 1);
  } else if (strip && rowCount > 0) {
    // Rows are single items here. The window is mirrored to leading-edge coordinates in RTL.
    const float stride = cellW + m_columnGap;
    const float offset = std::max(0.0F, scrollY);
    const float lead = Style::rtl() ? std::max(0.0F, virtualWidth - offset - viewportW) : offset;
    const auto first = std::min(static_cast<std::size_t>(std::floor(lead / stride)), rowCount - 1);
    const auto last = static_cast<std::size_t>(std::floor((lead + viewportW) / stride));
    firstRow = first - std::min(first, m_overscanRows);
    lastRow = std::min(last + m_overscanRows, rowCount - 1);
  } else if (!paged && rowStride > 0.0F && rowCount > 0) {
    const auto top = static_cast<long>(rowAtY(std::max(0.0F, scrollY)));
    const auto bottom = static_cast<long>(rowAtY(std::max(0.0F, scrollY + viewportH)));
    firstRow = static_cast<std::size_t>(std::max<long>(0, top - static_cast<long>(m_overscanRows)));
    lastRow = static_cast<std::size_t>(
        std::min<long>(bottom + static_cast<long>(m_overscanRows), static_cast<long>(rowCount) - 1));
  }
  const std::size_t visibleRowCount = (rowCount == 0 || lastRow < firstRow) ? 0 : (lastRow - firstRow + 1);
  std::size_t desiredPoolSize = visibleRowCount * columns;
  if (strip) {
    // A fixed ceiling for the window, so the slot of an index never changes while it stays visible.
    const auto fitting = static_cast<std::size_t>(std::ceil(viewportW / (cellW + m_columnGap)));
    desiredPoolSize = std::max(visibleRowCount, std::min(m_itemCount, fitting + 1 + 2 * m_overscanRows));
  }

  // Step 3: grow the pool if needed. Pool is row-major (poolRows * columns)
  // so we can address slots by `row % poolRows` and keep tiles bound to the
  // same logical index while they remain in the visible window — avoids the
  // "every scroll rebinds every slot" thrash that would otherwise release
  // expensive per-tile state (e.g. wallpaper thumbnails).
  if (previousLayoutColumns != columns) {
    // Column count changed (resize): existing slot→logicalIndex mapping is stale.
    std::ranges::fill(m_slotBoundIndex, std::nullopt);
  }
  while (m_pool.size() < desiredPoolSize) {
    const std::size_t slot = m_pool.size();
    auto item = makeItem();
    if (item == nullptr) {
      break;
    }
    item->slot = slot;
    m_pool.push_back(item->node);
    m_items.push_back(std::move(item));
    m_slotBoundIndex.emplace_back();
    m_slotBoundSelected.push_back(false);
    m_slotBoundHovered.push_back(false);
    m_slotBoundOverlayHovered.push_back(false);

    // Per-cell overlay: carries the item tooltip and the item cursor shape.
    auto tooltipArea = std::make_unique<InputArea>();
    tooltipArea->setVisible(false);
    tooltipArea->setAcceptedButtons(0);
    tooltipArea->setCursorShape(m_itemCursorShape);
    tooltipArea->setOnEnter([this, slot](const InputArea::PointerData& data) {
      onPoolTooltipMotion(slot, data.localX, data.localY);
    });
    tooltipArea->setOnMotion([this, slot](const InputArea::PointerData& data) {
      onPoolTooltipMotion(slot, data.localX, data.localY);
    });
    tooltipArea->setOnLeave([this, slot] { onPoolTooltipLeave(slot); });
    tooltipArea->setTooltipProvider([this, slot] -> TooltipContent {
      if (m_tooltipSuppressed
          || m_adapter == nullptr
          || slot >= m_slotBoundIndex.size()
          || !m_slotBoundIndex[slot].has_value()) {
        return {};
      }
      const std::size_t index = *m_slotBoundIndex[slot];
      std::string tooltip = m_slotBoundOverlayHovered[slot] ? m_adapter->overlayTooltip(index) : std::string{};
      if (tooltip.empty()) {
        tooltip = m_adapter->itemTooltip(index);
      }
      return tooltip.empty() ? TooltipContent{} : TooltipContent{std::move(tooltip)};
    });
    m_poolTooltipAreas.push_back(static_cast<InputArea*>(m_inputArea->addChild(std::move(tooltipArea))));
  }

  // Step 4: bind / position pool slots, addressing by `row % poolRows`.
  const std::size_t poolRows = columns == 0 ? 0 : m_pool.size() / columns;
  m_visibleStartIndex = firstRow * columns;
  std::vector<bool> slotActive(m_pool.size(), false);

  if ((m_itemsChanged || glides) && !reflows) {
    settleItems();
    m_adapter->changeShown();
  }
  Reflow reflow;
  if (reflows) {
    const float offset = m_scroll->scrollOffset();
    reflow.shift = scrollsToItem && !glides ? 0.0F : offset - offsetBefore;
    reflow.widened = virtualWidth - widthBefore;
    reflow.before = std::move(before);
    reflow.itemsChanged = m_itemsChanged;
    reflow.viewTop = offset;
    reflow.viewBottom = offset + viewportH;
    if (poolRows > 0 && visibleRowCount > 0) {
      matchItems(reflow, firstRow, lastRow, poolRows);
    } else {
      reflow.from.resize(m_pool.size());
    }
    for (const auto& header : m_headerItems) {
      if (header->key != 0 && header->node->visible()) {
        reflow.headers.emplace(header->key, originOf(*header, reflow, virtualWidth));
      }
    }
  }

  if (poolRows > 0 && visibleRowCount > 0) {
    for (std::size_t row = firstRow; row <= lastRow; ++row) {
      const std::size_t poolRow = row % poolRows;
      for (std::size_t col = 0; col < columns; ++col) {
        const std::size_t slot = poolRow * columns + col;
        if (slot >= m_pool.size()) {
          continue;
        }
        const auto hit = paged || strip ? std::optional(row * columns + col) : indexAtRowCol(row, col);
        if (!hit.has_value() || *hit >= m_itemCount) {
          continue;
        }
        const std::size_t logicalIndex = *hit;
        Node* tile = m_pool[slot];
        if (tile == nullptr) {
          continue;
        }

        slotActive[slot] = true;

        float x = 0.0F;
        float y = 0.0F;
        cellOrigin(logicalIndex, x, y);
        const LayoutSize cell = cellSize(logicalIndex);
        tile->setPosition(x, y);
        tile->setSize(cell.width, cell.height);

        InputArea* tooltipArea = m_poolTooltipAreas[slot];
        if (tooltipArea->hovered() && (tooltipArea->x() != x || tooltipArea->y() != y ||
                                       (m_slotBoundIndex[slot] && m_slotBoundIndex[slot] != logicalIndex))) {
          forgetItemHover(tooltipArea);
        }
        tooltipArea->setPosition(x, y);
        tooltipArea->setFrameSize(cell.width, cell.height);
        tooltipArea->setVisible(true);
        const bool selected = m_selectedIndex.has_value() && *m_selectedIndex == logicalIndex;
        const bool hovered = m_hoveredIndex.has_value() && *m_hoveredIndex == logicalIndex;
        const bool overlayHovered = m_hoveredOverlayIndex.has_value() && *m_hoveredOverlayIndex == logicalIndex;
        updateTooltipAnchor(slot, logicalIndex, overlayHovered);
        // A keyed tile tells by itself whether it shows the new size.
        const bool dirty = m_stateChanged || (layoutAllTiles && m_items[slot]->key != 0)
            || !m_slotBoundIndex[slot].has_value()
            || *m_slotBoundIndex[slot] != logicalIndex
            || m_slotBoundSelected[slot] != selected
            || m_slotBoundHovered[slot] != hovered;
        bool redrawn = false;
        if (dirty) {
          Item& item = *m_items[slot];
          if (const std::uint64_t key = m_adapter->itemKey(logicalIndex); item.key != key) {
            settle(item);
            item.key = key;
            item.drawn = false;
          }
          if (!item.drawn || !m_adapter->tileShows(*tile, logicalIndex, selected, hovered)) {
            m_adapter->bindTile(*tile, logicalIndex, selected, hovered);
            redrawn = true;
            item.drawn = item.key != 0;
            item.opacity = tile->opacity();
            if (item.key != 0 && item.shown != 1.0F) {
              setShown(item, item.shown);
            }
          }
          m_slotBoundIndex[slot] = logicalIndex;
          if (tooltipArea->hovered()) {
            tooltipArea->requestTooltipRefresh(true);
          }
          m_slotBoundSelected[slot] = selected;
          m_slotBoundHovered[slot] = hovered;
        }
        if (m_slotBoundOverlayHovered[slot] != overlayHovered) {
          m_adapter->applyOverlayHover(*tile, overlayHovered);
          m_slotBoundOverlayHovered[slot] = overlayHovered;
        }
        tile->setVisible(true);
        // Canvas's doLayout is a no-op, so we lay out each pool tile explicitly
        // here — otherwise the inner glyph/label children never get measured.
        // A scroll only moves the content node: a tile that kept its row and inputs keeps its layout.
        if (redrawn || layoutAllTiles || tile->layoutDirty()) {
          tile->layout(renderer);
        }
      }
    }
  }

  m_stateChanged = false;

  for (std::size_t slot = 0; slot < m_pool.size(); ++slot) {
    if (!slotActive[slot] && m_pool[slot] != nullptr) {
      m_pool[slot]->setVisible(false);
      if (!m_items[slot]->atRest()) {
        settle(*m_items[slot]);
      }
      m_slotBoundIndex[slot].reset();
      if (slot < m_poolTooltipAreas.size() && m_poolTooltipAreas[slot] != nullptr) {
        forgetItemHover(m_poolTooltipAreas[slot]);
        m_poolTooltipAreas[slot]->setVisible(false);
      }
      m_slotBoundOverlayHovered[slot] = false;
    }
  }

  // Section headers over the visible rows, one pooled node each.
  std::size_t headersUsed = 0;
  if (!paged && !strip && m_sectionHeaderH > 0.0F && visibleRowCount > 0) {
    for (std::size_t k = std::max<std::size_t>(sectionOfRow(firstRow), hasLead() ? 1 : 0); k <= sectionOfRow(lastRow); ++k) {
      if (headersUsed == m_headerPool.size()) {
        auto header = m_adapter->createSectionHeader();
        if (header == nullptr) {
          break;
        }
        header->setParticipatesInLayout(false);
        m_headerPool.push_back(m_canvas->addChild(std::move(header)));
        m_headerBound.emplace_back();
        m_headerItems.push_back(std::make_unique<Item>());
        m_headerItems.back()->node = m_headerPool.back();
      }
      Node* header = m_headerPool[headersUsed];
      if (m_headerBound[headersUsed] != k) {
        if (const std::uint64_t key = m_adapter->sectionKey(k); m_headerItems[headersUsed]->key != key) {
          settle(*m_headerItems[headersUsed]);
          m_headerItems[headersUsed]->key = key;
        }
      }
      const float top = sectionTop(k);
      header->setPosition(0.0F, top);
      const bool resized = std::abs(header->width() - virtualWidth) > 0.5F;
      header->setSize(virtualWidth, m_sectionHeaderH);
      if (m_headerBound[headersUsed] != k || resized) {
        m_adapter->bindSectionHeader(*header, k, virtualWidth, m_sectionHeaderH);
        m_headerBound[headersUsed] = k;
        header->layout(renderer);
      }
      header->setVisible(true);
      ++headersUsed;
    }
  }
  for (std::size_t i = headersUsed; i < m_headerPool.size(); ++i) {
    m_headerPool[i]->setVisible(false);
    m_headerBound[i].reset();
  }
  if (reflows) {
    m_itemsChanged = false;
    startReflow(reflow);
    m_adapter->changeShown();
  }

  // Step 5: position the input overlay across the entire virtual canvas.
  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(virtualWidth, m_canvasHeight);
  m_proofRangeValid=proofGridFast&&!paged&&!strip&&!hasLead()&&m_sectionWanted.size()==1&&m_sectionHeaderH==0.0F&&!reflows&&!glides&&visibleRowCount>0&&m_pool.size()>=desiredPoolSize
      &&m_leaving.empty()&&std::ranges::all_of(m_items,[](const auto& item){return item&&item->atRest();});
  if(m_proofRangeValid){
    m_proofFirstRow=firstRow;m_proofLastRow=lastRow;m_proofViewportW=viewportW;m_proofViewportH=viewportH;
  }
  notifyPageChanged();
}

LayoutSize VirtualGridView::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  // Pure size report: never run doLayout from measure. The parent's measure pass
  // happens with intermediate constraints (often width=0 for a fillWidth+flexGrow
  // child); binding tiles at those phantom widths would then mark layout dirty and
  // schedule another full root re-layout, which manifests as ~6px wobble on
  // sibling labels (header titles, columns) every time the cursor moves anywhere
  // in the dialog. Tile binding belongs in the arrange pass where the final rect
  // is known.
  const float w = constraints.hasExactWidth() ? constraints.maxWidth
      : constraints.hasMaxWidth               ? constraints.maxWidth
                                              : 0.0F;
  if (m_strip) {
    const float cellH = m_squareCells ? m_minCellWidth : m_cellHeight;
    return LayoutSize{.width = w, .height = std::max(cellH + m_scroll->viewportPaddingV() * 2.0F, minHeight())};
  }
  float h = constraints.hasExactHeight() ? constraints.maxHeight
      : constraints.hasMaxHeight         ? constraints.maxHeight
                                         : 0.0F;
  if (maxHeight() > 0.0F) {
    h = std::min(h > 0.0F ? h : maxHeight(), maxHeight());
  }
  h = std::max(h, minHeight());
  return LayoutSize{.width = w, .height = h};
}

void VirtualGridView::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void VirtualGridView::onScrollChanged(float /*offset*/) {
  const bool hadPointerState=m_hoveredIndex.has_value()||m_hoveredOverlayIndex.has_value()||m_adapterPointerCapture;
  if (m_hoveredIndex) {
    for (auto* area : m_poolTooltipAreas) {
      forgetItemHover(area);
    }
  }
  if (m_adapterPointerCapture && m_adapter != nullptr) {
    m_adapter->onPointerCancel();
    m_adapterPointerCapture = false;
  }
  if (m_hoveredOverlayIndex.has_value()) {
    setOverlayHoveredForIndex(*m_hoveredOverlayIndex, false);
  }
  m_hoveredIndex.reset();
  m_hoveredOverlayIndex.reset();
  // Rows entering the view need binding; the scroll view already moved the unchanged canvas.
  bool sameRange=false;
  if(proofGridFast&&m_proofRangeValid&&!hadPointerState&&!m_stateChanged&&!m_itemsChanged&&!m_glides
      &&!m_pendingScrollToIndex&&!m_pendingPage&&!m_strip&&m_pageRows==0&&!hasLead()
      &&m_sectionWanted.size()==1&&m_sectionHeaderH==0.0F&&m_leaving.empty()&&m_adapter&&m_scroll&&m_rowCount>0
      &&m_adapter->itemCount()==m_itemCount&&m_cellHeightResolved+m_rowGap>0.0F){
    const float w=std::max(0.0F,width()-m_scroll->viewportPaddingLeft()-m_scroll->viewportPaddingRight());
    const float h=std::max(0.0F,height()-2.0F*m_scroll->viewportPaddingV());
    if(w==m_proofViewportW&&h==m_proofViewportH){
      const float y=m_scroll->scrollOffset();
      const auto top=static_cast<long>(rowAtY(std::max(0.0F,y)));
      const auto bottom=static_cast<long>(rowAtY(std::max(0.0F,y+h)));
      const auto first=static_cast<std::size_t>(std::max<long>(0,top-static_cast<long>(m_overscanRows)));
      const auto last=static_cast<std::size_t>(std::min<long>(bottom+static_cast<long>(m_overscanRows),static_cast<long>(m_rowCount)-1));
      sameRange=first==m_proofFirstRow&&last==m_proofLastRow;
    }
  }
  if(sameRange)++proofSameRange;
  else markLocalLayoutDirty();
  notifyPageChanged();
}

void VirtualGridView::onPointerEnter(float localX, float localY) { onPointerMotion(localX, localY); }

void VirtualGridView::onPointerMotion(float localX, float localY) {
  if (m_swipePress) {
    // Viewport coordinates: the canvas moves under the pointer while a page spring runs.
    if (!m_swiping
        && std::abs(localX - m_scroll->scrollPosition() - m_swipePressViewX) >= Style::dragStartThreshold * m_scale) {
      m_swiping = true;
      m_scroll->dragBegin(m_swipePressViewX);
    }
    if (m_swiping) {
      m_scroll->dragMove(localX - m_scroll->scrollPosition());
      return;
    }
  }
  const auto idx = indexAt(localX, localY);

  if (m_adapterPointerCapture && m_adapter != nullptr) {
    // A held press only becomes a drag once the pointer has travelled the same
    // distance the rest of the shell requires. Pointers emit motion between
    // press and release (and enter is replayed as motion after a scene-root
    // swap), so without this every click would reach the adapter as a
    // zero-distance drag and never as a click.
    if (!m_dragThresholdPassed) {
      if (std::hypot(localX - m_pressLocalX, localY - m_pressLocalY) < Style::dragStartThreshold * m_scale) {
        return;
      }
      m_dragThresholdPassed = true;
    }
    if (m_adapter->onPointerDrag(idx, localX, localY, m_cellWidth, m_cellHeightResolved)) {
      notifyDataChanged();
    }
    return;
  }

  std::optional<std::size_t> overlayIdx;
  if (idx.has_value() && m_adapter != nullptr) {
    float cellLocalX = 0.0F;
    float cellLocalY = 0.0F;
    cellLocalAt(localX, localY, *idx, cellLocalX, cellLocalY);
    const LayoutSize cell = cellSize(*idx);
    if (m_adapter->overlayHitTest(*idx, cellLocalX, cellLocalY, cell.width, cell.height)) {
      overlayIdx = idx;
    }
  }

  if (idx == m_hoveredIndex && overlayIdx == m_hoveredOverlayIndex) {
    return;
  }

  m_tooltipSuppressed = false;
  if (m_hoveredOverlayIndex.has_value() && m_hoveredOverlayIndex != overlayIdx) {
    setOverlayHoveredForIndex(*m_hoveredOverlayIndex, false);
  }
  if (overlayIdx.has_value() && overlayIdx != m_hoveredOverlayIndex) {
    setOverlayHoveredForIndex(*overlayIdx, true);
  }

  m_hoveredIndex = idx;
  m_hoveredOverlayIndex = overlayIdx;
  markLayoutDirty();
  if (m_selectionFollowsHover && idx.has_value()) {
    setSelectedIndex(idx, false);
  }
}

void VirtualGridView::onPointerLeave() {
  if (!m_hoveredIndex.has_value() && !m_hoveredOverlayIndex.has_value()) {
    return;
  }
  m_tooltipSuppressed = false;
  if (m_hoveredOverlayIndex.has_value()) {
    setOverlayHoveredForIndex(*m_hoveredOverlayIndex, false);
  }
  m_hoveredIndex.reset();
  m_hoveredOverlayIndex.reset();
  markLayoutDirty();
}

void VirtualGridView::onPoolTooltipMotion(std::size_t slot, float localX, float localY) {
  if (slot >= m_slotBoundIndex.size() || !m_slotBoundIndex[slot].has_value() || m_layoutColumns == 0) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  cellOrigin(*m_slotBoundIndex[slot], x, y);
  onPointerMotion(x + localX, y + localY);
}

void VirtualGridView::onPoolTooltipLeave(std::size_t slot) {
  if (slot >= m_slotBoundIndex.size() || (m_hoveredIndex.has_value() && m_slotBoundIndex[slot] == m_hoveredIndex)) {
    onPointerLeave();
  }
}

void VirtualGridView::onPointerPress(float localX, float localY) {
  const auto idx = indexAt(localX, localY);
  if (m_pageRows > 0) {
    m_swipePress = true;
    m_swiping = false;
    m_swipePressIndex = idx;
    m_swipePressViewX = localX - m_scroll->scrollPosition();
  }
  if (!idx.has_value()) {
    if (m_adapter != nullptr && m_pageRows == 0 && !m_strip && m_adapter->onEmptyPointerPress(localX, localY)) {
      m_adapterPointerCapture = true;
      m_pressLocalX = localX;
      m_pressLocalY = localY;
      m_dragThresholdPassed = false;
    }
    return;
  }
  setSelectedIndex(idx, false);
  if (m_adapter == nullptr) {
    return;
  }

  float cellLocalX = 0.0F;
  float cellLocalY = 0.0F;
  cellLocalAt(localX, localY, *idx, cellLocalX, cellLocalY);
  const LayoutSize cell = cellSize(*idx);
  if (m_adapter->onPointerPress(*idx, cellLocalX, cellLocalY, cell.width, cell.height)) {
    m_swipePress = false;
    m_adapterPointerCapture = true;
    m_pressLocalX = localX;
    m_pressLocalY = localY;
    m_dragThresholdPassed = false;
    m_tooltipSuppressed = true;
    for (std::size_t slot = 0; slot < m_pool.size(); ++slot) {
      if (m_slotBoundIndex[slot] == idx) {
        m_poolTooltipAreas[slot]->requestTooltipRefresh();
      }
    }
    return;
  }
  if (m_swipePress) {
    return; // activates on release unless the press becomes a swipe
  }
  m_adapter->onActivate(*idx);
}

void VirtualGridView::onPointerRelease(float localX, float localY) {
  if (m_swipePress) {
    m_swipePress = false;
    if (m_swiping) {
      m_swiping = false;
      m_scroll->dragEnd();
    } else if (m_adapter != nullptr && m_swipePressIndex.has_value() && indexAt(localX, localY) == m_swipePressIndex) {
      m_adapter->onActivate(*m_swipePressIndex);
    }
    return;
  }
  if (!m_adapterPointerCapture || m_adapter == nullptr) {
    return;
  }
  m_adapterPointerCapture = false;
  const auto result = m_adapter->onPointerRelease(indexAt(localX, localY));
  if (result.rebind) {
    notifyDataChanged();
  }
  if (result.activateIndex.has_value()) {
    m_adapter->onActivate(*result.activateIndex);
  }
}

void VirtualGridView::onSecondaryPointerPress(float localX, float localY) {
  const auto idx = indexAt(localX, localY);
  if (idx.has_value()) {
    setSelectedIndex(idx, false);
  }
  if (m_adapter != nullptr) {
    float wx = 0.0F;
    float wy = 0.0F;
    Node::absolutePosition(m_inputArea, wx, wy);
    wx += localX;
    wy += localY;
    if (idx.has_value()) {
      m_adapter->onSecondaryActivate(*idx, wx, wy);
    } else {
      m_adapter->onSecondaryEmpty(wx, wy);
    }
  }
}

Node* VirtualGridView::nodeForIndex(std::size_t index) const noexcept {
  for (std::size_t slot = 0; slot < m_pool.size() && slot < m_slotBoundIndex.size(); ++slot) {
    if (m_slotBoundIndex[slot] == index) {
      return m_pool[slot];
    }
  }
  return nullptr;
}

bool VirtualGridView::absoluteAnchorForIndex(std::size_t index, float& outX, float& outY) const noexcept {
  if (m_inputArea == nullptr
      || m_layoutColumns == 0
      || m_cellWidth <= 0.0F
      || m_cellHeightResolved <= 0.0F
      || index >= m_itemCount) {
    return false;
  }

  // Prefer a live pool tile when the item is currently materialized.
  for (std::size_t slot = 0; slot < m_pool.size(); ++slot) {
    if (!m_slotBoundIndex[slot].has_value() || *m_slotBoundIndex[slot] != index || m_pool[slot] == nullptr) {
      continue;
    }
    // Its place at rest: a tile that still moves there takes its input there already.
    const Node* tile = m_pool[slot];
    Node::mapToScene(m_canvas, tile->x() + tile->width() * 0.5F, tile->y() + tile->height() * 0.5F, outX, outY);
    return true;
  }

  float x = 0.0F;
  float y = 0.0F;
  cellOrigin(index, x, y);
  float wx = 0.0F;
  float wy = 0.0F;
  Node::absolutePosition(m_inputArea, wx, wy);
  const LayoutSize cell = cellSize(index);
  outX = wx + x + cell.width * 0.5F;
  outY = wy + y + cell.height * 0.5F;
  return true;
}

std::optional<std::size_t> VirtualGridView::indexAt(float localX, float localY) const noexcept {
  if (m_layoutColumns == 0 || m_cellWidth <= 0.0F || m_cellHeightResolved <= 0.0F || m_itemCount == 0) {
    return std::nullopt;
  }
  const float colStride = m_cellWidth + m_columnGap;
  if (m_strip) {
    const float lead = Style::rtl() ? m_virtualWidth - localX : localX;
    if (lead < 0.0F || localY < 0.0F || localY > m_cellHeightResolved) {
      return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(std::floor(lead / colStride));
    if (index >= m_itemCount || lead - static_cast<float>(index) * colStride > m_cellWidth) {
      return std::nullopt;
    }
    return index;
  }
  const float rowStride = m_cellHeightResolved + m_rowGap;
  if (localX < 0.0F || localY < 0.0F || colStride <= 0.0F || rowStride <= 0.0F) {
    return std::nullopt;
  }
  if (hasLead() && localY <= m_leadHeight) {
    return localX <= m_virtualWidth ? std::optional<std::size_t>(0) : std::nullopt;
  }
  std::size_t pageRowBase = 0;
  if (m_pageRows > 0 && m_pageStride > 0.0F) {
    const auto page = static_cast<std::size_t>(std::floor(localX / m_pageStride));
    localX -= static_cast<float>(page) * m_pageStride;
    if (localY >= static_cast<float>(m_pageRows) * rowStride) {
      return std::nullopt;
    }
    pageRowBase = page * m_pageRows;
  }
  const auto colF = localX / colStride;
  const auto col = static_cast<std::size_t>(std::floor(colF));
  if (col >= m_layoutColumns) {
    return std::nullopt;
  }
  const float cellLocalX = localX - static_cast<float>(col) * colStride;
  if (m_pageRows == 0) {
    if (m_rowCount == 0) {
      return std::nullopt;
    }
    const std::size_t row = rowAtY(localY);
    const float cellLocalY = localY - rowTop(row);
    // Gutters, section headers and the space past the last row hold no item.
    if (cellLocalX > m_cellWidth || cellLocalY < 0.0F || cellLocalY > m_cellHeightResolved) {
      return std::nullopt;
    }
    return indexAtRowCol(row, visualCol(col));
  }
  const auto row = static_cast<std::size_t>(std::floor(localY / rowStride));
  // Reject the gutter region between cells.
  const float cellLocalY = localY - static_cast<float>(row) * rowStride;
  if (cellLocalX > m_cellWidth || cellLocalY > m_cellHeightResolved) {
    return std::nullopt;
  }
  const std::size_t idx = (pageRowBase + row) * m_layoutColumns + visualCol(col);
  if (idx >= m_itemCount) {
    return std::nullopt;
  }
  return idx;
}

void VirtualGridView::cellLocalAt(
    float localX, float localY, std::size_t index, float& cellLocalX, float& cellLocalY
) const noexcept {
  float x = 0.0F;
  float y = 0.0F;
  cellOrigin(index, x, y);
  cellLocalX = localX - x;
  cellLocalY = localY - y;
}

void VirtualGridView::setOverlayHoveredForIndex(std::size_t index, bool hovered) {
  if (m_adapter == nullptr) {
    return;
  }
  for (std::size_t slot = 0; slot < m_pool.size(); ++slot) {
    if (!m_slotBoundIndex[slot].has_value() || *m_slotBoundIndex[slot] != index) {
      continue;
    }
    if (m_slotBoundOverlayHovered[slot] == hovered) {
      return;
    }
    m_adapter->applyOverlayHover(*m_pool[slot], hovered);
    m_slotBoundOverlayHovered[slot] = hovered;
    updateTooltipAnchor(slot, index, hovered);
    m_poolTooltipAreas[slot]->requestTooltipRefresh();
    markPaintDirty();
    return;
  }
}

void VirtualGridView::updateTooltipAnchor(std::size_t slot, std::size_t index, bool overlayHovered) {
  InputArea* area = m_poolTooltipAreas[slot];
  const auto insets = m_adapter->itemTooltipAnchorInsets(index, area->width(), area->height(), overlayHovered);
  if (insets.has_value()) {
    area->setTooltipAnchorInsets(*insets);
  } else {
    area->clearTooltipAnchorInsets();
  }
}
