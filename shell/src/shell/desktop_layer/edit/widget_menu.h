#pragma once

#include "shell/desktop/widget_layout.h"
#include "ui/controls/context_menu.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The menu of a widget on the desktop. No Wayland, no I/O.
namespace desktop_edit {

  enum class MenuCommand : std::int32_t { None = 0, Own, Settings, Remove, EditWidgets, Small, Medium, Large };

  // What a widget of this type is called.
  [[nodiscard]] std::string widgetName(std::string_view type);
  // The sizes of the shown widget `id` that its type has and that have room on its screen, its own included.
  [[nodiscard]] std::vector<desktop_widgets::WidgetSize>
  sizesOf(const desktop_widgets::WidgetLayout& layout, std::string_view id);
  [[nodiscard]] std::optional<desktop_widgets::WidgetSize> sizeOf(MenuCommand command) noexcept;

  // `own` is what the widget itself adds, first. A layout of a newer version offers only that.
  [[nodiscard]] std::vector<ContextMenuControlEntry> widgetMenu(
      const desktop_widgets::WidgetLayout& layout, std::string_view id, const std::optional<std::string>& own,
      bool hasSettings
  );

} // namespace desktop_edit
