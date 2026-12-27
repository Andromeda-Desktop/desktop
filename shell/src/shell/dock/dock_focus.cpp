#include "shell/dock/dock.h"

#include "shell/dock/dock_geometry.h"
#include "shell/dock/dock_instance.h"
#include "shell/focus/pressables.h"
#include "wayland/layer_surface.h"

#include <utility>

// The dock's part in keyboard reach (shell/focus/shell_focus.h): each dock is one row.

std::vector<ShellFocusSurfaces::Row> Dock::focusRows(wl_output* output) {
  std::vector<Row> rows;
  if (m_overlayDisplaySuppressed) {
    return rows;
  }
  for (const auto& instance : m_instances) {
    if (instance->output != output || instance->surface == nullptr || instance->sceneRoot == nullptr
        || instance->visibility.aside()) {
      continue;
    }
    Row row{
        .surface = instance->surface->wlSurface(),
        .dispatcher = &instance->inputDispatcher,
        .index = 0,
        .items = {},
        .vertical = shell::dock::isVerticalEdge(instance->config.position),
    };
    shell_focus::appendPressables(*instance->sceneRoot, row.items);
    if (!row.items.empty()) {
      rows.push_back(std::move(row));
    }
  }
  return rows;
}

void Dock::holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) {
  for (const auto& instance : m_instances) {
    if (instance->surface == nullptr || instance->surface->wlSurface() != surface) {
      continue;
    }
    instance->keyboardHeld = mode != LayerShellKeyboard::None;
    // Above a fullscreen window before it asks for the keys, which that window keeps from the layer under it.
    instance->surface->setLayer(instance->keyboardHeld ? LayerShellLayer::Overlay : LayerShellLayer::Top);
    instance->surface->setKeyboardInteractivity(mode);
    scheduleSmartAutoHideReevaluation();
    return;
  }
}
