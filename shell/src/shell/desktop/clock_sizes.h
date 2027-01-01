#pragma once

#include "shell/desktop/clock_model.h"
#include "shell/desktop/widget_layout.h"

#include <optional>
#include <utility>
#include <vector>

class ConfigService;
class RenderContext;
class WaylandConnection;

// The own size of a clock or a text, for the layouts of the desktop and of the lock screen.
class ClockSizes {
public:
  // `config` and `wayland` may be null; without a render context nothing has a size of its own.
  void initialize(RenderContext* context, const ConfigService* config, const WaylandConnection* wayland);
  // `layout` sizes its clocks and texts here, which has to outlive it, and its cards by their designs.
  void sizeIn(desktop_widgets::WidgetLayout& layout);
  // A new config may change the language of the date.
  void clear() { m_known.clear(); }

private:
  struct Measured {
    desktop_clock::Settings settings;
    bool hour24 = false;
    float outputScale = 1.0F;
    float scale = 1.0F;

    bool operator==(const Measured&) const = default;
  };

  std::optional<desktop_widgets::WidgetExtent>
  size(GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box);
  void fit(GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box);

  RenderContext* m_context = nullptr;
  const ConfigService* m_config = nullptr;
  const WaylandConnection* m_wayland = nullptr;
  // The last few.
  std::vector<std::pair<Measured, desktop_widgets::WidgetExtent>> m_known;
};
