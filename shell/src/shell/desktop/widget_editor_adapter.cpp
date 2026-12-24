#include "shell/desktop/widget_editor_adapter.h"

#include "shell/desktop/widget_layout.h"

#include <algorithm>
#include <cmath>

namespace desktop_widgets {
  namespace {

    bool differs(float a, float b) { return std::abs(a - b) > 0.5F; }

  } // namespace

  std::vector<DesktopWidgetState> editorWidgets(const WidgetLayout& layout) {
    std::vector<DesktopWidgetState> widgets;
    for (PlacedWidget& placed : layout.shown()) {
      const LayoutScreen* screen = layout.screenFor(placed.screen);
      DesktopWidgetState state;
      state.id = std::move(placed.widget.id);
      state.type = std::move(placed.widget.type);
      state.outputName = std::move(placed.screen);
      state.cx = placed.box.x + placed.box.width / 2.0F;
      state.cy = placed.box.y + placed.box.height / 2.0F;
      if (screen != nullptr) {
        state.placementWidth = screen->width;
        state.placementHeight = screen->height;
      }
      state.boxWidth = placed.box.width;
      state.boxHeight = placed.box.height;
      state.enabled = placed.widget.enabled;
      state.settings = std::move(placed.widget.settings);
      widgets.push_back(std::move(state));
    }
    return widgets;
  }

  bool applyEditorWidgets(
      WidgetLayout& layout, std::vector<DesktopWidgetState>& base, std::vector<DesktopWidgetState>& edited
  ) {
    const std::vector<GridWidgetState> before = layout.widgets();
    for (const DesktopWidgetState& known : base) {
      if (!std::ranges::contains(edited, known.id, &DesktopWidgetState::id)) {
        layout.remove(known.id);
      }
    }
    for (const DesktopWidgetState& widget : edited) {
      const auto known = std::ranges::find(base, widget.id, &DesktopWidgetState::id);
      const LayoutScreen* screen = layout.screenFor(widget.outputName);
      if (known == base.end()) {
        if (screen != nullptr) {
          GridWidgetState added;
          added.id = widget.id;
          added.type = widget.type;
          added.enabled = widget.enabled;
          added.settings = widget.settings;
          const WidgetSize size = nearestSize(screen->grid, widget.boxWidth, widget.boxHeight);
          layout.add(std::move(added), screen->key, size, widget.cx, widget.cy);
        }
        continue;
      }
      if (widget.type != known->type || widget.enabled != known->enabled || widget.settings != known->settings) {
        layout.update(widget.id, widget.type, widget.enabled, widget.settings);
      }
      if (screen == nullptr) {
        continue;
      }
      if (differs(widget.boxWidth, known->boxWidth) || differs(widget.boxHeight, known->boxHeight)) {
        layout.resize(widget.id, nearestSize(screen->grid, widget.boxWidth, widget.boxHeight));
      }
      if (widget.outputName != known->outputName || differs(widget.cx, known->cx) || differs(widget.cy, known->cy)) {
        layout.move(widget.id, screen->key, widget.cx, widget.cy);
      }
    }
    edited = editorWidgets(layout);
    base = edited;
    return layout.widgets() != before;
  }

} // namespace desktop_widgets
