#include "shell/bar/widgets/app_menu_rows.h"

ContextMenuControlEntry appMenuRow(const DbusMenuNode& node) {
  ContextMenuControlEntry row{
      .id = node.id,
      .label = node.label,
      .shortcut = node.shortcut,
      .enabled = node.enabled,
      .separator = node.separator,
      .hasSubmenu = node.submenu || !node.children.empty(),
      .checkmark = node.checkmark,
      .radio = node.radio,
      .toggleState = node.toggleState,
  };
  for (const auto& child : node.children) {
    if (child.visible) {
      row.children.push_back(appMenuRow(child));
    }
  }
  return row;
}

std::vector<ContextMenuControlEntry> AppMenuRows::rows() {
  std::vector<ContextMenuControlEntry> result;
  if (!loaded()) {
    return result;
  }
  for (const auto& top : m_source->root().children) {
    if (top.visible && !top.separator && !top.label.empty()) {
      result.push_back(appMenuRow(top));
      number(result.back());
    }
  }
  return result;
}

bool AppMenuRows::loadsSubmenus() const noexcept { return m_source->fillsOnOpen(); }

void AppMenuRows::loadSubmenu(std::int32_t row, std::function<void(std::vector<ContextMenuControlEntry>)> ready) {
  const std::int32_t* id = appId(row);
  if (id == nullptr) {
    ready({});
    return;
  }
  m_source->prepare(DbusMenuNode{.id = *id}, [this, ready = std::move(ready)](const DbusMenuNode& node) {
    std::vector<ContextMenuControlEntry> children = appMenuRow(node).children;
    for (auto& child : children) {
      number(child);
    }
    ready(std::move(children));
  });
}

void AppMenuRows::closed(std::int32_t row) {
  if (const std::int32_t* id = appId(row)) {
    m_source->closed(*id);
  }
}

void AppMenuRows::activate(std::int32_t row) {
  if (const std::int32_t* id = appId(row)) {
    m_source->activate(*id);
  }
}

void AppMenuRows::number(ContextMenuControlEntry& row) {
  const auto [known, added] =
      m_rowIds.try_emplace(row.id, kFirstId + static_cast<std::int32_t>(m_appIds.size()));
  if (added) {
    m_appIds.push_back(row.id);
  }
  row.id = known->second;
  for (auto& child : row.children) {
    number(child);
  }
}

const std::int32_t* AppMenuRows::appId(std::int32_t row) const {
  const auto index = static_cast<std::size_t>(row - kFirstId);
  return owns(row) && index < m_appIds.size() ? &m_appIds[index] : nullptr;
}
