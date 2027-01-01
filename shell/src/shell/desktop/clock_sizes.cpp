#include "shell/desktop/clock_sizes.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "design_tokens.h"
#include "render/render_target.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/desktop/widget_catalogue.h"
#include "time/time_format.h"
#include "widgets/desktop_widget_layout.h"

#include <algorithm>
#include <cmath>

using desktop_widgets::LayoutScreen;
using desktop_widgets::WidgetBox;
using desktop_widgets::WidgetExtent;

void ClockSizes::initialize(RenderContext* context, const ConfigService* config, const WaylandConnection* wayland) {
  m_context = context;
  m_config = config;
  m_wayland = wayland;
}

void ClockSizes::sizeIn(desktop_widgets::WidgetLayout& layout) {
  layout.setOwnSize(
      [this](GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) {
        return size(widget, screen, box);
      },
      [this](GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) { fit(widget, screen, box); }
  );
  layout.setFitShape(desktop_edit::fitShape);
}

void ClockSizes::fit(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) {
  const bool words = widget.type == desktop_clock::kWordsType;
  const float least = words ? Tokens::componentDesktopClockWordsMin : Tokens::componentDesktopClockSizeMin;
  // The date and the margin do not grow with the digits: the second step makes up for them.
  for (int step = 0; step < 3; ++step) {
    const auto now = size(widget, screen, box);
    if (!now || !(now->width > 0.0F) || !(now->height > 0.0F)) {
      return;
    }
    const float digits = desktop_clock::settingsFrom(widget.type, widget.settings).size;
    const float grown =
        digits * std::min(box.width / screen.grid.scale / now->width, box.height / screen.grid.scale / now->height);
    const float next = std::clamp(std::round(grown), least, static_cast<float>(Tokens::componentDesktopClockSizeMax));
    if (next == digits) {
      return;
    }
    widget.settings.insert_or_assign("size", static_cast<double>(next));
  }
}

std::optional<WidgetExtent>
ClockSizes::size(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) {
  if (!desktop_clock::drawn(widget.type, widget.settings) || m_context == nullptr) {
    return std::nullopt;
  }
  if (widget.type == desktop_clock::kClockType && !widget.settings.contains("size")) {
    widget.settings.insert_or_assign(
        "size", static_cast<double>(std::round(desktop_clock::sizeFromBox(box.width, box.height, screen.grid.scale)))
    );
  }
  const WaylandOutput* output =
      m_wayland != nullptr ? desktop_widgets::findOutputByKey(*m_wayland, screen.key) : nullptr;
  const Measured wanted{
      .settings = desktop_clock::settingsFrom(widget.type, widget.settings),
      .hour24 = m_config == nullptr || formatIs24Hour(localeSettings(m_config->config()).timeFormat),
      .outputScale = output != nullptr ? output->configuredScale() : 1.0F,
      .scale = screen.grid.scale,
  };
  const auto known = std::ranges::find(m_known, wanted, &std::pair<Measured, WidgetExtent>::first);
  if (known != m_known.end()) {
    return known->second;
  }
  ScaledRenderer renderer(*m_context, wanted.outputScale);
  const auto [width, height] = clockBox(renderer, wanted.settings, wanted.hour24, wanted.scale);
  const WidgetExtent extent{width / wanted.scale, height / wanted.scale};
  constexpr std::size_t kKept = 16;
  if (m_known.size() >= kKept) {
    m_known.erase(m_known.begin());
  }
  m_known.emplace_back(wanted, extent);
  return extent;
}
