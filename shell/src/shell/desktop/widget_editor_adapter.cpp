#include "shell/desktop/widget_editor_adapter.h"

#include "shell/desktop/clock_model.h"
#include "shell/desktop/widget_layout.h"

#include <algorithm>
#include <cmath>

namespace desktop_widgets {
  namespace {

    bool differs(float a, float b) { return std::abs(a - b) > 0.5F; }

    bool isGlassClock(const DesktopWidgetState& widget) {
      return widget.type == "clock" && desktop_clock::drawsClock(widget.settings);
    }

    // A glass clock's box is its footprint, so resizing the box resizes its digits by as much.
    std::unordered_map<std::string, WidgetSettingValue>
    resizedClock(const DesktopWidgetState& edited, const DesktopWidgetState& known) {
      auto settings = edited.settings;
      const float factor = std::sqrt((edited.boxWidth / known.boxWidth) * (edited.boxHeight / known.boxHeight));
      const float size = std::clamp(
          desktop_clock::settingsFrom(settings).size * factor, Tokens::componentDesktopClockSizeMin,
          Tokens::componentDesktopClockSizeMax
      );
      settings.insert_or_assign("size", static_cast<double>(std::round(size)));
      return settings;
    }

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
          if (isGlassClock(widget)) {
            added.settings.try_emplace("size", static_cast<double>(Tokens::componentDesktopClockSize));
          }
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
        if (isGlassClock(widget) && known->boxWidth > 0.0F && known->boxHeight > 0.0F) {
          layout.update(widget.id, widget.type, widget.enabled, resizedClock(widget, *known));
        } else {
          layout.resize(widget.id, nearestSize(screen->grid, widget.boxWidth, widget.boxHeight));
        }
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
