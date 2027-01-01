#include "shell/desktop_layer/edit/widget_menu.h"

#include "i18n/i18n.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop_layer/edit/widget_catalogue.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace desktop_edit {

  using desktop_widgets::WidgetSize;

  namespace {

    struct SizeRow {
      WidgetSize size;
      MenuCommand command;
      std::string_view nameKey;
    };

    constexpr SizeRow kSizes[] = {
        {WidgetSize::Small, MenuCommand::Small, "desktop-widgets.edit.size-small"},
        {WidgetSize::Medium, MenuCommand::Medium, "desktop-widgets.edit.size-medium"},
        {WidgetSize::Large, MenuCommand::Large, "desktop-widgets.edit.size-large"},
    };

  } // namespace

  std::string widgetName(std::string_view type) {
    const CatalogueEntry* entry = entryOf(type);
    return entry != nullptr ? i18n::tr(entry->nameKey) : desktop_settings::desktopWidgetTypeLabel(type);
  }

  std::vector<WidgetSize> sizesOf(const desktop_widgets::WidgetLayout& layout, std::string_view id) {
    const auto shown = layout.shown();
    const auto placed = std::ranges::find_if(shown, [id](const auto& p) { return p.widget.id == id; });
    if (placed == shown.end()) {
      return {};
    }
    if (layout.hasOwnSize(id)) {
      return {};
    }
    const CatalogueEntry* entry = entryOf(placed->widget.type);
    std::vector<WidgetSize> sizes;
    for (const SizeRow& row : kSizes) {
      if (entry == nullptr || std::ranges::contains(entry->sizes, row.size)) {
        sizes.push_back(row.size);
      }
    }
    return sizes;
  }

  std::optional<WidgetSize> sizeNow(const desktop_widgets::WidgetLayout& layout, std::string_view id) {
    const auto it = std::ranges::find(layout.widgets(), id, &GridWidgetState::id);
    const auto* spot = it != layout.widgets().end() ? std::get_if<FreeSpot>(&it->spot) : nullptr;
    if (spot == nullptr) {
      return std::nullopt;
    }
    const auto row = std::ranges::find_if(kSizes, [spot](const SizeRow& each) {
      const desktop_widgets::WidgetExtent named = desktop_widgets::extentOf(each.size);
      return std::abs(named.width - spot->width) < 0.5F && std::abs(named.height - spot->height) < 0.5F;
    });
    return row != std::ranges::end(kSizes) ? std::optional(row->size) : std::nullopt;
  }

  std::optional<WidgetSize> sizeOf(MenuCommand command) noexcept {
    const auto* row = std::ranges::find(kSizes, command, &SizeRow::command);
    return row != std::ranges::end(kSizes) ? std::optional(row->size) : std::nullopt;
  }

  std::vector<ContextMenuControlEntry> widgetMenu(
      const desktop_widgets::WidgetLayout& layout, std::string_view id, const std::optional<std::string>& own,
      bool hasSettings
  ) {
    std::vector<ContextMenuControlEntry> entries;
    const auto add = [&entries](MenuCommand command, std::string label) -> ContextMenuControlEntry& {
      return entries.emplace_back(ContextMenuControlEntry{.id = std::to_underlying(command), .label = std::move(label)});
    };
    const auto rule = [&entries] {
      if (!entries.empty()) {
        entries.push_back({.separator = true});
      }
    };
    if (own) {
      add(MenuCommand::Own, *own);
    }
    const auto shown = layout.shown();
    const auto placed = std::ranges::find_if(shown, [id](const auto& p) { return p.widget.id == id; });
    if (layout.readOnly() || placed == shown.end()) {
      return entries;
    }
    // A widget of one size has none to choose.
    if (const std::vector<WidgetSize> sizes = sizesOf(layout, id); sizes.size() > 1) {
      rule();
      for (const SizeRow& row : kSizes) {
        if (std::ranges::contains(sizes, row.size)) {
          ContextMenuControlEntry& entry = add(row.command, i18n::tr(row.nameKey));
          entry.radio = true;
          entry.toggleState = sizeNow(layout, id) == row.size ? 1 : 0;
        }
      }
    }
    rule();
    if (hasSettings) {
      add(MenuCommand::Settings, i18n::tr("desktop-widgets.menu.settings"));
    }
    add(MenuCommand::Remove, i18n::tr("desktop-widgets.menu.remove"));
    rule();
    add(MenuCommand::EditWidgets, i18n::tr("desktop-icons.edit-widgets"));
    return entries;
  }

} // namespace desktop_edit
