#include "shell/bar/bar.h"

#include "config/config_service.h"
#include "shell/bar/bar_widget_registry.h"
#include "shell/bar/widget.h"
#include "shell/focus/pressables.h"

#include <array>
#include <utility>

// The bar's part in keyboard reach (shell/focus/shell_focus.h): an island lane is one row.

std::vector<ShellFocusSurfaces::Row> Bar::focusRows(wl_output* output) {
  std::vector<Row> rows;
  for (const auto& instance : m_instances) {
    if (instance->output != output || instance->surface == nullptr || instance->forcedHidden) {
      continue;
    }
    const std::string& position = instance->barConfig.position;
    const std::array lanes{&instance->startWidgets, &instance->centerWidgets, &instance->endWidgets};
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
      Row row{
          .surface = instance->surface->wlSurface(),
          .dispatcher = &instance->inputDispatcher,
          .index = instance->barIndex * lanes.size() + lane,
          .items = {},
          .vertical = position == "left" || position == "right",
      };
      for (const auto& widget : *lanes[lane]) {
        if (Node* node = widget->outerNode(); node != nullptr) {
          shell_focus::appendPressables(*node, row.items);
        }
      }
      if (!row.items.empty()) {
        rows.push_back(std::move(row));
      }
    }
  }
  return rows;
}

void Bar::holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) {
  for (const auto& instance : m_instances) {
    if (instance->surface == nullptr || instance->surface->wlSurface() != surface) {
      continue;
    }
    instance->keyboardHeld = mode != LayerShellKeyboard::None;
    // Lifted before it asks for the keys: a fullscreen window keeps them from the layer under it.
    instance->surface->setLayer(effectiveBarLayer(*instance));
    instance->surface->setKeyboardInteractivity(mode);
    updateHiding(*instance);
    return;
  }
}

void Bar::syncFocusRows(BarInstance& instance) {
  for (const auto* widgets : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
    for (const auto& widget : *widgets) {
      if (Node* node = widget->outerNode(); node != nullptr) {
        shell_focus::markPressables(
            *node, settings::widgetReferenceInfo(m_config->config(), widget->configName(), false).title
        );
      }
    }
  }
  if (m_rowsChangedCallback) {
    m_rowsChangedCallback();
  }
}
