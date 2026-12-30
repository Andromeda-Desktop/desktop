#include "app/sidebar_strip.h"

#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/style.h"

SidebarStrip::SidebarStrip(float scale, std::function<void(std::size_t)> onClick)
    : m_scale(scale), m_onClick(std::move(onClick)) {
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  setPadding(Tokens::componentSidebarPadding * scale);
}

std::unique_ptr<Node> SidebarStrip::show(const SidebarSections& what) {
  std::unique_ptr<Node> dropped;
  const bool same = m_list != nullptr && what.sections == m_sections;
  if (!same) {
    if (m_list != nullptr) {
      dropped = removeChild(m_list);
    }
    m_sections = what.sections;
    m_rows.clear();
    auto list = std::make_unique<SelectionList>(m_scale);
    list->setGap(Tokens::spaceP2 * m_scale);
    for (std::size_t i = 0; i < m_sections.size(); ++i) {
      auto row = std::make_unique<StatusRow>(m_scale);
      row->setOneLine(true);
      row->setMinHeight(Tokens::componentSidebarRow * m_scale);
      row->setPadding(0.0F, Tokens::componentSidebarRowInset * m_scale);
      row->setRadius(Style::scaledRadius(Tokens::componentSidebarRowRadius, m_scale));
      row->setRail(true);
      row->setOnClick([this, i] { m_onClick(i); });
      m_rows.push_back(row.get());
      list->addChild(std::move(row));
    }
    m_list = static_cast<SelectionList*>(addChild(std::move(list)));
  }
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    m_rows[i]->setData({.symbol = m_sections[i].symbol, .name = m_sections[i].name, .selected = i == what.selected});
  }
  m_list->setSelected(what.selected < m_rows.size() ? m_rows[what.selected] : nullptr, same);
  return dropped;
}

std::optional<std::size_t> SidebarStrip::at(float sceneX, float sceneY) const {
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    float x = 0.0F;
    float y = 0.0F;
    (void)Node::mapFromScene(m_rows[i], sceneX, sceneY, x, y); // beside the symbol counts too
    if (y >= 0.0F && y < m_rows[i]->height() + m_list->gap()) {
      return i;
    }
  }
  return std::nullopt;
}
