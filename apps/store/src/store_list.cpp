#include "store_list.h"

#include "ui/builders.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>

namespace {

  // One part of the list.
  constexpr std::uint32_t kPart = 60;

  // One row of the list: an app in each column.
  class AppsRow final : public Flex {
  public:
    struct Cell {
      Flex* box = nullptr;
      StoreRow* row = nullptr;
    };
    std::vector<Cell> cells;
  };

} // namespace

StoreList::StoreList(
    StoreParts& parts, std::string place, std::string order, std::uint32_t& rows, std::size_t columns, float columnGap
)
    : m_parts(parts), m_place(std::move(place)), m_order(std::move(order)), m_rows(rows), m_columns(columns),
      m_columnGap(columnGap) {
  setAdapter(this);
  // A job's progress: the rows whose state changed are bound again, by their revision.
  m_parts.watch([this] { markLayoutDirty(); });
}

void StoreList::take() {
  const StoreData::List& found = m_parts.data().browse(m_place, m_order, m_rows);
  if (found.apps.size() > m_apps.size()) {
    m_apps.insert(m_apps.end(), found.apps.begin() + static_cast<std::ptrdiff_t>(m_apps.size()), found.apps.end());
    markLayoutDirty();
  }
  if (m_onTotal) {
    m_onTotal(found.total);
  }
  m_parts.await(StoreData::listKey(m_place, m_order), [this] { take(); });
}

void StoreList::more() {
  if (scrollView().maxScrollOffset() - scrollView().scrollOffset() > 2.0F * height()) {
    return;
  }
  const StoreData::List& found = m_parts.data().browse(m_place, m_order, m_rows);
  if (!found.loading && found.total > found.apps.size()) {
    m_rows = static_cast<std::uint32_t>(found.apps.size()) + kPart;
    (void)m_parts.data().browse(m_place, m_order, m_rows);
  }
}

std::size_t StoreList::itemCount() const { return (m_apps.size() + m_columns - 1) / m_columns; }

// All that a row shows: its apps, the state of each, and whether a separator goes under it.
std::uint64_t StoreList::itemRevision(std::size_t index) const {
  std::uint64_t seen = index + 1 < itemCount() ? 1 : 2;
  const auto mix = [&seen](std::uint64_t value) { seen ^= value + 0x9e3779b97f4a7c15ULL + (seen << 6U) + (seen >> 2U); };
  const std::hash<std::string> hash;
  for (std::size_t at = index * m_columns; at < std::min(m_apps.size(), (index + 1) * m_columns); ++at) {
    const StoreData::State state = m_parts.data().state(m_apps[at].id);
    mix(hash(m_apps[at].id));
    mix(static_cast<std::uint64_t>(state.kind));
    mix(state.done);
    mix(state.total);
    mix(hash(state.reason));
    mix((state.fixed ? 2U : 0U) + (state.stayed ? 1U : 0U));
  }
  return seen;
}

float StoreList::measureItem(Renderer&, std::size_t, float) {
  // A StoreRow: its least height and the line under it.
  return (Tokens::spaceP64 + 1.0F) * m_parts.scale();
}

std::unique_ptr<Node> StoreList::createItem() {
  auto item = std::make_unique<AppsRow>();
  item->setDirection(FlexDirection::Horizontal);
  item->setAlign(FlexAlign::Stretch);
  item->setJustify(FlexJustify::SpaceBetween);
  item->setGap(m_columnGap);
  for (std::size_t i = 0; i < m_columns; ++i) {
    auto box = ui::column({.align = FlexAlign::Stretch});
    auto row = std::make_unique<StoreRow>(m_parts);
    StoreRow* made = row.get();
    box->addChild(std::move(row));
    item->cells.push_back({.box = static_cast<Flex*>(item->addChild(std::move(box))), .row = made});
  }
  return item;
}

void StoreList::bindItem(Renderer&, Node& node, std::size_t index, float width, bool) {
  auto& item = static_cast<AppsRow&>(node);
  const float cell = std::floor((width - m_columnGap * static_cast<float>(m_columns - 1)) / static_cast<float>(m_columns));
  const bool line = index + 1 < itemCount();
  for (std::size_t i = 0; i < m_columns; ++i) {
    const std::size_t at = index * m_columns + i;
    const AppsRow::Cell& into = item.cells[i];
    into.box->setMinWidth(cell);
    into.box->setMaxWidth(cell);
    into.row->setVisible(at < m_apps.size());
    if (at < m_apps.size()) {
      into.row->show(m_apps[at], line);
    }
  }
  item.markLayoutDirty();
}
