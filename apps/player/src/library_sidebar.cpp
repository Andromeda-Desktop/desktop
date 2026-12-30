#include "library_sidebar.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/label.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/style.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

LibrarySidebar::LibrarySidebar(
    float scale, float width, std::vector<Entry> entries, Playlists playlists, int selected, std::function<void(int id)> onSelect
)
    : m_scale(scale), m_entries(std::move(entries)), m_selected(selected), m_onSelect(std::move(onSelect)) {
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  setPadding(Tokens::componentSidebarPadding * scale);

  auto focus = std::make_unique<InputArea>();
  focus->setParticipatesInLayout(false);
  focus->setZIndex(-1);
  focus->setFocusable(true);
  focus->setTabFocusKey("player.sidebar");
  focus->setOnFocusGain([this] { placeRing(); });
  focus->setOnFocusLoss([this] { placeRing(); });
  focus->setOnFocusVisibleChange([this] { placeRing(); });
  focus->setAccessible({.role = AccessibleRole::List, .name = i18n::tr("player.library.sections")});
  m_focus = static_cast<InputArea*>(addChild(std::move(focus)));

  auto list = std::make_unique<SelectionList>(scale);
  list->setGap(Tokens::spaceP2 * scale);
  const bool rail = isRail(scale, width);
  for (const Entry& entry : m_entries) {
    list->addChild(makeRow(entry, rail));
  }
  if (!rail && playlists.shown) {
    auto header = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlS * scale});
    header->setPadding(Tokens::spaceP16 * scale, Tokens::spaceP4 * scale, Tokens::spaceP4 * scale,
                       Tokens::componentSidebarRowInset * scale);
    header->addChild(ui::label({.text = i18n::tr("player.library.playlists"), .fontSize = Tokens::typeCaption.size * scale,
                                .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                .flexGrow = 1.0F}));
    const float side = Tokens::sizeControlS * scale;
    header->addChild(ui::button({.glyph = std::string("plus"), .glyphSize = Tokens::sizeSymbolInline * scale,
                                 .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("player.playlist.new"),
                                 .radius = side / 2.0F, .width = side, .height = side, .onClick = std::move(playlists.create)}));
    list->addChild(std::move(header));
    for (Entry& entry : playlists.entries) {
      auto row = makeRow(entry, false);
      row->setOnSecondaryClick([menu = playlists.menu, id = entry.id](float x, float y) { menu(id, x, y); });
      list->addChild(std::move(row));
      m_entries.push_back(std::move(entry));
    }
  }
  m_list = static_cast<SelectionList*>(addChild(std::move(list)));
  paintRows();
  m_list->setSelected(selectedRow(), false);
}

bool LibrarySidebar::isRail(float scale, float width) { return width < Tokens::componentSidebarWidth * scale / 2.0F; }

std::unique_ptr<StatusRow> LibrarySidebar::makeRow(const Entry& entry, bool rail) {
  auto row = std::make_unique<StatusRow>(m_scale);
  row->setOneLine(true);
  row->setMinHeight(Tokens::componentSidebarRow * m_scale);
  row->setPadding(0.0F, Tokens::componentSidebarRowInset * m_scale);
  row->setRadius(Style::scaledRadius(Tokens::componentSidebarRowRadius, m_scale));
  row->setRail(rail);
  row->setOnClick([this, id = entry.id] { m_onSelect(id); });
  m_rows.push_back(row.get());
  return row;
}

InputArea* LibrarySidebar::rename(int id, std::function<void(std::optional<std::string>)> done) {
  const auto it = std::ranges::find(m_entries, id, &Entry::id);
  if (it == m_entries.end()) {
    return nullptr;
  }
  StatusRow* row = m_rows[static_cast<std::size_t>(it - m_entries.begin())];
  row->beginRename(it->name, std::move(done));
  return row->renameArea();
}

StatusRow* LibrarySidebar::selectedRow() const {
  const auto it = std::ranges::find(m_entries, m_selected, &Entry::id);
  return it != m_entries.end() ? m_rows[static_cast<std::size_t>(it - m_entries.begin())] : nullptr;
}

void LibrarySidebar::select(int id) {
  if (id == m_selected) {
    return;
  }
  m_selected = id;
  m_list->setSelected(selectedRow(), true, [this] { paintRows(); });
}

void LibrarySidebar::paintRows() {
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    m_rows[i]->setData({.symbol = m_entries[i].symbol, .name = m_entries[i].name, .time = m_entries[i].detail,
                        .selected = m_entries[i].id == m_selected});
  }
}

bool LibrarySidebar::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Shift | KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!event.pressed || (event.modifiers & kChord) != 0 || m_entries.empty()) {
    return false;
  }
  const auto it = std::ranges::find(m_entries, m_selected, &Entry::id);
  const auto last = std::prev(m_entries.end());
  auto next = it;
  if (KeySymbol::isUp(event.sym)) {
    next = it == m_entries.end() ? last : it == m_entries.begin() ? it : std::prev(it);
  } else if (KeySymbol::isDown(event.sym)) {
    next = it == m_entries.end() ? m_entries.begin() : it == last ? it : std::next(it);
  } else if (KeySymbol::isHome(event.sym)) {
    next = m_entries.begin();
  } else if (KeySymbol::isEnd(event.sym)) {
    next = last;
  } else {
    return false;
  }
  if (next != it) {
    m_onSelect(next->id);
  }
  return true;
}

void LibrarySidebar::doLayout(Renderer& renderer) {
  Flex::doLayout(renderer);
  placeRing();
}

void LibrarySidebar::doArrange(Renderer& renderer, const LayoutRect& rect) {
  Flex::doArrange(renderer, rect);
  placeRing();
}

void LibrarySidebar::placeRing() {
  m_focus->setPosition(m_list->x(), m_list->y());
  m_focus->setFrameSize(m_list->width(), m_list->height());
  const StatusRow* row = selectedRow();
  FocusRing::Shape shape;
  if (row != nullptr) {
    shape = {.x = m_list->x() + row->x(), .y = m_list->y() + row->y(), .width = row->width(), .height = row->height(),
             .radius = row->radius()};
  }
  m_ring.sync(*this, row != nullptr && FocusRing::wanted(m_focus), shape);
}
