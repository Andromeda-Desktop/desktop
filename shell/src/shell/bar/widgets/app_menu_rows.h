#pragma once

#include "shell/bar/widgets/dbus_menu_client.h"
#include "ui/controls/context_menu.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

[[nodiscard]] ContextMenuControlEntry appMenuRow(const DbusMenuNode& node);

// A window's own menus as rows of another menu: File, Edit and the rest in the right-click menu of the app's dock icon.
// The rows have ids of their own, so they never meet the ids of the rows beside them.
class AppMenuRows {
public:
  static constexpr std::int32_t kFirstId = 1'000'000;
  [[nodiscard]] static constexpr bool owns(std::int32_t id) noexcept { return id >= kFirstId; }

  explicit AppMenuRows(std::shared_ptr<AppMenuSource> source) : m_source(std::move(source)) {}

  [[nodiscard]] AppMenuSource& source() const noexcept { return *m_source; }
  [[nodiscard]] bool loaded() const noexcept { return m_source->loaded(); }
  // One row for each top-level menu; none before the app has answered.
  [[nodiscard]] std::vector<ContextMenuControlEntry> rows();
  // True when the app fills in a menu as it opens: its rows then come through loadSubmenu.
  [[nodiscard]] bool loadsSubmenus() const noexcept;
  void loadSubmenu(std::int32_t row, std::function<void(std::vector<ContextMenuControlEntry>)> ready);
  void closed(std::int32_t row);
  void activate(std::int32_t row);

private:
  void number(ContextMenuControlEntry& row);
  [[nodiscard]] const std::int32_t* appId(std::int32_t row) const;

  std::shared_ptr<AppMenuSource> m_source;
  std::vector<std::int32_t> m_appIds; // by row id, from kFirstId
  std::unordered_map<std::int32_t, std::int32_t> m_rowIds;
};
